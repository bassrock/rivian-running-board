#include "cfgstore.h"
#include "config.h"
#include "../../common/flash.h"
#include "../../common/hal.h"
#include "../../common/layout.h"
#include <string.h>

static uint32_t slot_addr(int bank, int slot) { return CFG_BASE + (uint32_t)bank * CFG_BANK_SIZE + (uint32_t)slot * 256u; }

static int slot_valid(int bank, int slot)
{
	return cfg_check(hal_flash_ptr(slot_addr(bank, slot))) == CFG_OK;
}

struct bank_scan { int newest; int nvalid; int used; };   /* newest valid slot, count, slots not blank */

static void scan(int bank, struct bank_scan *b)
{
	b->newest = -1; b->nvalid = 0; b->used = 0;
	for (int s = 0; s < CFGS_SLOTS; s++) {
		if (!fl_is_blank(slot_addr(bank, s), 256)) b->used = s + 1;
		if (slot_valid(bank, s)) { b->newest = s; b->nvalid++; }
	}
}

/* Returns the active bank (holding the newest valid copy), or -1 if none. */
static int active(struct bank_scan sc[2])
{
	scan(0, &sc[0]);
	scan(1, &sc[1]);
	if (sc[0].nvalid && !sc[1].nvalid) return 0;
	if (sc[1].nvalid && !sc[0].nvalid) return 1;
	if (!sc[0].nvalid) return -1;
	if (sc[0].used == CFGS_SLOTS && sc[1].used < CFGS_SLOTS) return 1;
	if (sc[1].used == CFGS_SLOTS && sc[0].used < CFGS_SLOTS) return 0;
	return 0;   /* cannot happen through cfgs_write */
}

int cfgs_active_slot(void)
{
	struct bank_scan sc[2];
	int a = active(sc);
	return a < 0 ? -1 : a * CFGS_SLOTS + sc[a].newest;
}

int cfgs_load(uint8_t out[256])
{
	struct bank_scan sc[2];
	int a = active(sc);
	if (a < 0) return 0;
	memcpy(out, hal_flash_ptr(slot_addr(a, sc[a].newest)), 256);
	return 1;
}

static int erase_bank(int bank)
{
	/* invalidate copies newest first so a cut never leaves an older copy as the only valid one */
	for (int s = CFGS_SLOTS - 1; s >= 0; s--) {
		uint32_t a = slot_addr(bank, s);
		if (rd16(hal_flash_ptr(a)) == CFG_MAGIC) {
			int rc = fl_program16(a, 0x0000);
			if (rc != FL_OK) return rc;
		}
	}
	for (int p = 0; p < 2; p++) {
		int rc = fl_erase_page(CFG_BASE + (uint32_t)bank * CFG_BANK_SIZE + (uint32_t)p * PAGE_SIZE);
		if (rc != FL_OK) return rc;
	}
	return FL_OK;
}

static int put(int bank, int slot, const uint8_t blob[256])
{
	uint32_t a = slot_addr(bank, slot);
	/* magic last: a torn copy never has a valid header */
	int rc = fl_program(a + 2, blob + 2, 254);
	if (rc == FL_OK) rc = fl_program(a, blob, 2);
	if (rc == FL_OK && memcmp(hal_flash_ptr(a), blob, 256) != 0) rc = FL_ERR_PROG;
	return rc;
}

int cfgs_write(const uint8_t blob[256])
{
	struct bank_scan sc[2];
	int a = active(sc);
	if (a < 0) {
		/* nothing valid anywhere: start bank 0 clean */
		int rc = FL_OK;
		if (sc[0].used || sc[1].used) {
			if (sc[1].used) rc = erase_bank(1);
			if (rc == FL_OK) rc = erase_bank(0);
		}
		return rc == FL_OK ? put(0, 0, blob) : rc;
	}
	int o = !a;
	if (sc[a].used < CFGS_SLOTS) {
		/* finish an interrupted switch first: the other bank must be empty */
		if (sc[o].used) { int rc = erase_bank(o); if (rc != FL_OK) return rc; }
		return put(a, sc[a].used, blob);
	}
	/* active bank full: new copy into the other bank, then retire the old one */
	if (sc[o].used) { int rc = erase_bank(o); if (rc != FL_OK) return rc; }
	int rc = put(o, 0, blob);
	if (rc != FL_OK) return rc;
	return erase_bank(a);
}
