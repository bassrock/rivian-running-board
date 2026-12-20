#pragma once
/*
 * Wake timeline (1.0.5, ARCHITECTURE.md section 5): when the bus goes from asleep (no door frame accepted for
 * TL_ASLEEP_MS: silent, or only a background flood such as the 0x634 repeat) to awake, record for the first
 * TL_MAX_IDS distinct IDs the time each first appears (ms since the start: the first non-background frame or
 * the edge that woke the MCU) with its first data bytes, and the times of the first accepted and the first
 * valid door frame. Goal: find a signal that precedes 0x245 after a door-handle pull.
 * Fed from the CAN interrupt; the last two complete timelines are kept in RAM.
 */
#include <stdint.h>

#define TL_MAX_IDS         32
#define TL_ASLEEP_MS       10000u   /* no accepted door frame for this long: the bus counts as asleep */
#define TL_CAND_TIMEOUT_MS 10000u   /* a start with no door frame within this is dropped */
#define TL_AFTER_DOOR_MS   1000u    /* keep recording this long after the first valid door reading */
#define TL_BG_N            8
#define TL_BG_COUNT        50u      /* frames seen while asleep: from then on a background ID */

enum tl_trigger { TL_TRIG_FRAME = 1, TL_TRIG_PA0 = 2, TL_TRIG_CAN_EDGE = 3 };

struct tl_ent { uint16_t id, dt; uint8_t dlc, data[8]; };

struct timeline {
	uint8_t valid, trigger, n, door_raw, door_vals;   /* door_vals: rules 0..3, 2 bits each (FL<<6 ...) */
	uint16_t door_acc_dt, door_valid_dt;              /* ms from the start, 0xFFFF = none */
	uint32_t t0;
	struct tl_ent e[TL_MAX_IDS];
};

struct tlrec {
	struct timeline cur, saved[2];      /* saved[0] = latest */
	uint8_t active, asleep, have_door, new_saved;
	uint32_t t_door_acc, t_door_valid;
	struct { uint16_t id, count; } bg[TL_BG_N];
	uint8_t bg_n;
};

void tl_init(struct tlrec *t, uint32_t now);
/* every received frame (interrupt): door_acc = a rule accepted it; door_valid = a rule has a valid value now */
void tl_frame(struct tlrec *t, uint32_t now, uint16_t id, uint8_t dlc, const uint8_t *d,
	      int door_acc, int door_valid, uint8_t door_raw, uint8_t door_vals);
void tl_edge(struct tlrec *t, uint32_t now, uint8_t trigger);   /* MCU woken by an edge (sleep loop) */
void tl_tick(struct tlrec *t, uint32_t now);                     /* timeouts (main loop, irq masked) */
