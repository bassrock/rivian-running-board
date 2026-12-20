#include "slots.h"
#include "crc.h"
#include "flash.h"
#include "hal.h"
#include <string.h>

uint32_t flash_crc32(uint32_t addr, uint32_t n)
{
	uint32_t c = 0;
	while (n) {
		uint32_t k = n > 1024 ? 1024 : n;
		c = crc32_update(c, hal_flash_ptr(addr), k);
		addr += k; n -= k;
		hal_wdt_feed();
	}
	return c;
}

int slot_vectors_ok(int slot, uint32_t size)
{
	const uint8_t *v = hal_flash_ptr(slot_base(slot));
	uint32_t sp = rd32(v), rv = rd32(v + 4), base = slot_base(slot);
	if (sp < SRAM_BASE + 0x400 || sp > SP_MAX || (sp & 3)) return 0;
	if (!(rv & 1)) return 0;                       /* Thumb */
	rv &= ~1u;
	return rv >= base + 8 && rv < base + size;
}

int slot_desc_ok(int slot, uint32_t size)
{
	struct image_desc d;
	memcpy(&d, hal_flash_ptr(slot_base(slot) + DESC_OFFSET), sizeof d);
	return d.magic == DESC_MAGIC && d.hw_id == HW_ID && d.slot == slot && d.size == size &&
	       size >= IMAGE_MIN_SIZE && size <= SLOT_IMAGE_MAX;
}

void slot_read(int slot, struct slot_info *si)
{
	const uint8_t *t = hal_flash_ptr(slot_trailer(slot));
	struct install_rec r;
	memcpy(&r, t, sizeof r);
	memset(si, 0, sizeof *si);
	si->rec = r.magic == INST_MAGIC && r.seq != 0 && r.seq != 0xFFFFFFFFu &&
		  r.size >= IMAGE_MIN_SIZE && r.size <= SLOT_IMAGE_MAX;
	for (int i = 0; i < 3; i++) si->tries_left += rd16(t + TR_TRY + 2 * i) == 0xFFFF;
	si->confirmed = rd16(t + TR_CONFIRM) == 0x0000;
	si->bad = rd16(t + TR_BAD) != 0xFFFF;
	if (!si->rec) return;
	si->seq = r.seq;
	si->size = r.size;
	si->crc32 = r.crc32;
	si->valid = flash_crc32(slot_base(slot), r.size) == r.crc32;
	si->vectors = si->valid && slot_vectors_ok(slot, r.size) && slot_desc_ok(slot, r.size);
	if (si->valid) {
		struct image_desc d;
		memcpy(&d, hal_flash_ptr(slot_base(slot) + DESC_OFFSET), sizeof d);
		si->version = d.version;
		si->git = d.git;
	}
}

int slot_bootable(const struct slot_info *si)
{
	return si->valid && si->vectors && !si->bad && (si->confirmed || si->tries_left);
}

static int pick(const struct slot_info si[2], int confirmed_only, int skip_best)
{
	int order[2] = { -1, -1 }, n = 0;
	int a = slot_bootable(&si[0]) && (!confirmed_only || si[0].confirmed);
	int b = slot_bootable(&si[1]) && (!confirmed_only || si[1].confirmed);
	if (a && b) { order[0] = si[1].seq > si[0].seq; order[1] = !order[0]; n = 2; }
	else if (a) { order[0] = 0; n = 1; }
	else if (b) { order[0] = 1; n = 1; }
	if (skip_best) return n == 2 ? order[1] : -1;
	return n ? order[0] : -1;
}

int slot_best(void)
{
	struct slot_info si[2];
	slot_read(0, &si[0]);
	slot_read(1, &si[1]);
	return pick(si, 0, 0);
}

int dfu_target(void)
{
	struct slot_info si[2];
	slot_read(0, &si[0]);
	slot_read(1, &si[1]);
	int keep = pick(si, 1, 0);
	if (keep < 0) keep = pick(si, 0, 0);
	if (keep < 0) keep = 1;
	return !keep;
}

int boot_decide(int skip_best)
{
	struct slot_info si[2];
	for (int s = 0; s < 2; s++) {
		slot_read(s, &si[s]);
		/* unconfirmed with every try burned: mark bad (rollback) */
		if (si[s].valid && !si[s].confirmed && !si[s].tries_left && !si[s].bad) {
			fl_program16(slot_trailer(s) + TR_BAD, 0x0000);
			si[s].bad = 1;
		}
	}
	for (int attempt = 0; attempt < 2; attempt++) {
		int s = pick(si, 0, skip_best);
		if (s < 0) return -1;
		if (si[s].confirmed) return s;
		uint32_t t = slot_trailer(s);
		for (int i = 0; i < 3; i++) {
			uint32_t a = t + TR_TRY + 2u * (uint32_t)i;
			if (rd16(hal_flash_ptr(a)) != 0xFFFF) continue;
			fl_program16(a, 0x0000);
			/* any change counts as burned (a cut mid-program reads as burned too) */
			if (rd16(hal_flash_ptr(a)) != 0xFFFF) return s;
			break;
		}
		/* could not burn a try: never boot an unconfirmed image without burning one */
		si[s].tries_left = 0;
		si[s].bad = 1;
		skip_best = 0;
	}
	return -1;
}

void slot_info_put(const struct slot_info *si, uint8_t o[20])
{
	o[0] = si->valid; o[1] = si->confirmed; o[2] = si->tries_left; o[3] = si->bad;
	wr32(o + 4, si->valid ? si->seq : 0);
	wr32(o + 8, si->valid ? si->version : 0);
	wr32(o + 12, si->valid ? si->git : 0);
	wr32(o + 16, si->valid ? si->size : 0);
}
