#include "dfu.h"
#include "../common/crc.h"
#include "../common/flash.h"
#include "../common/hal.h"
#include "../common/layout.h"
#include "../common/session.h"
#include "../common/sha256.h"
#include "../common/slots.h"
#include <string.h>

void dfu_init(struct dfu *d, const uint8_t *key)
{
	memset(d, 0, sizeof *d);
	d->key = key;
	d->target = dfu_target();
	d->page = 0xFFFF;
}

static void buf_clear(struct dfu *d) { d->page = 0xFFFF; d->have = 0; }

static uint32_t page_addr(const struct dfu *d, uint16_t page) { return slot_base(d->target) + page * PAGE_SIZE; }

static int erase_trailer(const struct dfu *d)
{
	return fl_erase_page(slot_trailer(d->target));    /* no-op if blank */
}

static uint8_t page_end(struct dfu *d, uint16_t page, uint32_t crc, uint8_t *missing)
{
	uint32_t a = page_addr(d, page);
	*missing = 0;
	if (flash_crc32(a, PAGE_SIZE) == crc) {
		buf_clear(d);
		d->st_pages_skipped++;
		return 0;
	}
	if (d->page != page || d->have != 0xFF) {
		*missing = d->page == page ? (uint8_t)~d->have : 0xFF;
		return 1;
	}
	if (crc32_update(0, d->buf, PAGE_SIZE) != crc) { buf_clear(d); return 2; }
	uint8_t st = 0;
	if (erase_trailer(d) != FL_OK || fl_erase_page(a) != FL_OK || fl_program(a, d->buf, PAGE_SIZE) != FL_OK ||
	    memcmp(hal_flash_ptr(a), d->buf, PAGE_SIZE) != 0)
		st = 3;
	else
		d->st_pages_written++;
	buf_clear(d);
	return st;
}

static uint8_t finish(struct dfu *d, uint32_t size, const uint8_t *tag)
{
	int s = d->target;
	uint32_t base = slot_base(s);
	if (!d->key) return 1;
	if (size < IMAGE_MIN_SIZE || size > SLOT_IMAGE_MAX || !slot_desc_ok(s, size)) return 2;
	if (!slot_vectors_ok(s, size)) return 3;
	uint8_t mac[32];
	struct hmac h;
	hmac_init(&h, d->key, 16);
	for (uint32_t off = 0; off < size; off += 1024) {
		hmac_update(&h, hal_flash_ptr(base + off), size - off < 1024 ? size - off : 1024);
		hal_wdt_feed();
	}
	hmac_final(&h, mac);
	if (!ct_equal(mac, tag, 32)) return 1;
	/* seq = other slot's record seq + 1 */
	struct install_rec other, r;
	memcpy(&other, hal_flash_ptr(slot_trailer(!s)), sizeof other);
	r.magic = INST_MAGIC;
	r.seq = (other.magic == INST_MAGIC && other.seq != 0xFFFFFFFFu ? other.seq : 0) + 1;
	r.size = size;
	r.crc32 = flash_crc32(base, size);
	memcpy(r.tag, tag, 32);
	uint32_t t = slot_trailer(s);
	if (erase_trailer(d) != FL_OK) return 4;
	/* order: seq, size, crc32, tag, then magic as the final word */
	if (fl_program(t + 4, (const uint8_t *)&r + 4, sizeof r - 4) != FL_OK) return 4;
	if (fl_program(t, &r, 4) != FL_OK) return 4;
	if (memcmp(hal_flash_ptr(t), &r, sizeof r) != 0) return 4;
	return 0;
}

static void fw_info(uint8_t *o, uint32_t boot_ver, uint8_t rr)
{
	struct slot_info si;
	o[0] = 0xFF;
	wr32(o + 1, boot_ver);
	for (int s = 0; s < 2; s++) {
		slot_read(s, &si);
		slot_info_put(&si, o + 5 + 20 * s);
	}
	o[45] = rr;
	wr32(o + 46, 0);
}

int dfu_handle(struct dfu *d, uint8_t type, const uint8_t *p, size_t n, uint8_t *r, uint8_t *rtype,
	       uint8_t reset_reason)
{
	*rtype = (uint8_t)(type | 0x80);
	switch (type) {
	case T_FW_INFO:
		if (n) break;
		fw_info(r, d->boot_ver, reset_reason);
		return 50;
	case T_DFU_INFO:
		if (n) break;
		r[0] = (uint8_t)d->target;
		wr32(r + 1, slot_base(d->target));
		wr32(r + 5, SLOT_IMAGE_MAX);
		wr16(r + 9, PAGE_SIZE);
		return 11;
	case T_PAGE_CRCS: {
		if (n != 3) break;
		uint16_t first = rd16(p);
		uint8_t cnt = p[2];
		if (cnt < 1 || cnt > 32 || first + cnt > SLOT_PAGES) break;
		wr16(r, first);
		r[2] = cnt;
		for (uint8_t i = 0; i < cnt; i++)
			wr32(r + 3 + 4 * i, flash_crc32(page_addr(d, (uint16_t)(first + i)), PAGE_SIZE));
		return 3 + 4 * cnt;
	}
	case T_DATA: {
		if (n != 131) return -1;
		uint16_t page = rd16(p);
		uint8_t frag = p[2];
		if (page >= SLOT_PAGES || frag > 7) return -1;
		if (d->page != page) { d->page = page; d->have = 0; }
		memcpy(d->buf + frag * 128u, p + 3, 128);
		d->have |= (uint8_t)(1u << frag);
		d->st_data++;
		return -1;
	}
	case T_PAGE_END: {
		if (n != 6) break;
		uint16_t page = rd16(p);
		if (page >= SLOT_PAGES) break;
		uint8_t missing;
		uint8_t st = page_end(d, page, rd32(p + 2), &missing);
		wr16(r, page);
		r[2] = st;
		r[3] = missing;
		return 4;
	}
	case T_FINISH:
		if (n != 36) break;
		r[0] = finish(d, rd32(p), p + 4);
		return 1;
	case T_BOOT:
	case T_REBOOT:
		if (n) break;
		if (slot_best() < 0) return sess_err(r, rtype, type, E_STATE);
		d->boot_req = 1;
		r[0] = 0;
		return 1;
	default:
		return sess_err(r, rtype, type, E_UNSUPPORTED);
	}
	return sess_err(r, rtype, type, E_BAD_ARG);
}
