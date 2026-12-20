#pragma once
/*
 * Event log ring in pages 119-127 (9 KB). Storage format (device-internal):
 * page = 32 B header + 62 records of 16 B. Header: magic 'ELG1' (written last), base_seq, and the
 * lifetime counters at the start of the page (boots, runs L/R, timeouts L/R), crc32 over them.
 * Record on flash: time_s u32, check u16 (CRC-16 over the record and its seq), commit u16 (0x0000,
 * written last), type, side, a u16, b u32. The seq of a record is base_seq + its index, so a torn
 * record is simply invalid and skipped. On the wire a record is the 16 B of PROTOCOL_V2.md section 6.
 * Lifetime counters (boot_count, runs, timeouts) = head page header + matching records in the head page.
 */
#include <stdint.h>

#define EV_PER_PAGE 62
enum ev_type { EV_BOOT = 1, EV_DOOR = 2, EV_MOVE_START = 3, EV_MOVE_END = 4, EV_FAULT = 5, EV_CAN_SILENT = 6,
	       EV_MODE = 7, EV_CFG = 8, EV_OTA = 9, EV_SLEEP = 10, EV_WAKE = 11, EV_RULE_STALE = 12, EV_SNAPSHOT = 13,
	       EV_TIMELINE = 14, EV_TIMELINE_ID = 15, EV_TIMELINE_DOOR = 16 };
enum wake_src { WAKE_PA0 = 0, WAKE_RTC = 1, WAKE_RESET = 2, WAKE_CAN = 3 };
enum snap_reason { SNAP_R_SILENT_MOVE = 1, SNAP_R_STALE_DEPLOYED = 2, SNAP_R_CHECK_BURST = 3, SNAP_R_WAKE_RETRACT = 4 };

struct ev_rec { uint32_t time_s, seq; uint8_t type, side; uint16_t a; uint32_t b; };
struct ev_counters { uint32_t boots, runs[2], timeouts[2]; };

void ev_init(void);                        /* scan the ring (no flash writes) */
uint32_t ev_head(void);                    /* seq of the next record */
uint32_t ev_oldest(void);
const struct ev_counters *ev_counts(void); /* including records appended since */
/* Write one record now (caller checked the flash guard). Assigns r->seq. Returns FL_OK or an error;
 * on error the seq is consumed (the slot may be torn) and the counters are not updated. */
int ev_append(struct ev_rec *r);
/* Read up to max valid records with seq >= from. Returns the count. */
int ev_read(uint32_t from, int max, struct ev_rec *out);
void ev_wire(const struct ev_rec *r, uint8_t out[16]);
/* Last valid record of a type (scans backwards), 1 if found. */
int ev_last(uint8_t type, struct ev_rec *out);
