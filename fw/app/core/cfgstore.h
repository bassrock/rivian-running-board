#pragma once
/*
 * Config store: two 2-page banks at 0x0801CC00, 8 slots of 256 B each (PROTOCOL_V2.md section 7).
 * Copies are appended; the newest valid copy (CRC and ranges) wins. When the active bank is full the next
 * copy goes to slot 0 of the other bank, then the old bank's copies are invalidated (magic programmed to
 * 0x0000, newest first) and the old bank is erased.
 * Choosing between banks: if only one bank holds a valid copy, it wins. If both do (a cut after the new
 * copy but before the old bank was invalidated), the old bank is the one that is full (every slot used)
 * and the other bank wins. Before any write, leftovers of an interrupted switch are cleaned up.
 */
#include <stdint.h>

#define CFGS_SLOTS 8
int cfgs_load(uint8_t out[256]);           /* 1 if a valid copy was found */
int cfgs_write(const uint8_t blob[256]);   /* FL_OK or a flash error */
/* for tests: where the newest valid copy lives (bank*8+slot), or -1 */
int cfgs_active_slot(void);
