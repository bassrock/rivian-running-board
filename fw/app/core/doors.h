#pragma once
/*
 * Configurable CAN door decoding (ARCHITECTURE.md section 6).
 * A rule extracts a field (byte & mask) from one CAN ID and compares it with open/closed values.
 * A frame is used only if its checksum passes and its counter advanced; a value must hold for
 * `debounce` consecutive frames (1.0.6: the first valid value after none counts at once when its frame advanced
 * the counter from an accepted frame, e.g. after the sender reported the field as 0 for a while; never on the
 * first frame after a gap); a signal older than `timeout_ms` is invalid. After such a gap (bus lost,
 * sleep) the rule starts over: any counter value is accepted once and the value must be debounced again,
 * so a value from before the gap is never reported as current.
 */
#include <stdbool.h>
#include <stdint.h>

#define DOOR_MAX_RULES 12

enum door_val { DOOR_INVALID = 0, DOOR_OPEN = 1, DOOR_CLOSED = 2 };
enum side { SIDE_LEFT = 0, SIDE_RIGHT = 1, SIDE_NONE = 2 };
enum csum_profile { CSUM_NONE = 0, CSUM_RIVIAN_CRC8 = 1 };

struct door_rule {
	uint16_t id;
	uint8_t byte, mask, v_open, v_closed;
	uint8_t side;           /* enum side */
	uint8_t csum;           /* enum csum_profile; checksum in data[0] */
	uint8_t ctr_byte, ctr_mask; /* ctr_mask 0 = no counter check */
	uint8_t debounce;       /* frames */
	uint16_t timeout_ms;
	uint8_t enabled;
};

struct door_state {
	uint8_t val;            /* debounced enum door_val */
	uint8_t cand, cand_n;   /* candidate value and how many frames it held */
	uint8_t last_ctr, have_ctr;
	uint32_t last_ms;       /* time of last accepted frame */
	uint8_t seen;
	uint8_t raw;             /* data[byte] of the last accepted frame (diagnostics) */
	uint32_t csum_fail, ctr_fail, frames;
};

struct doors {
	struct door_rule rule[DOOR_MAX_RULES];
	struct door_state st[DOOR_MAX_RULES];
	uint8_t n;
};

void doors_default(struct doors *d);           /* Rivian Gen1 0x245 byte 2, four doors */
/* Per-frame decode result (diagnostics, wake timeline): for the first rule whose ID matched. */
enum { DF_MATCH = 1, DF_CSUM_OK = 2, DF_CTR_OK = 4, DF_ACCEPTED = 8, DF_GAP_RESET = 16 };
struct door_dbg { uint8_t flags; uint8_t vals; };   /* vals: field decode of rules 0..3, 2 bits each, FL<<6 */
/* returns the number of rules that accepted the frame (checksum and counter good); dbg may be NULL */
int doors_feed(struct doors *d, uint32_t now_ms, uint16_t id, const uint8_t *data, uint8_t len,
	       struct door_dbg *dbg);
/* Per side: DOOR_OPEN if any valid door on that side is open; DOOR_CLOSED if every door on that side
 * is valid and closed; otherwise DOOR_INVALID. */
uint8_t doors_side(const struct doors *d, uint32_t now_ms, uint8_t side);
uint8_t doors_rule_val(const struct doors *d, uint32_t now_ms, int i);
