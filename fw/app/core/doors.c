#include "doors.h"
#include "crc8.h"
#include "tm.h"
#include <string.h>

void doors_default(struct doors *d)
{
	static const struct { uint8_t mask, o, c, side; } r[4] = {
		{ 0xC0, 0x40, 0x80, SIDE_LEFT },  /* FL driver */
		{ 0x30, 0x10, 0x20, SIDE_RIGHT }, /* FR passenger */
		{ 0x0C, 0x04, 0x08, SIDE_LEFT },  /* RL */
		{ 0x03, 0x01, 0x02, SIDE_RIGHT }, /* RR */
	};
	memset(d, 0, sizeof(*d));
	for (int i = 0; i < 4; i++) {
		d->rule[i] = (struct door_rule){ .id = 0x245, .byte = 2, .mask = r[i].mask, .v_open = r[i].o,
			.v_closed = r[i].c, .side = r[i].side, .csum = CSUM_RIVIAN_CRC8, .ctr_byte = 1,
			.ctr_mask = 0x0F, .debounce = 2, .timeout_ms = 500, .enabled = 1 };
	}
	d->n = 4;
}

static bool csum_ok(uint8_t prof, uint16_t id, const uint8_t *data, uint8_t len)
{
	if (prof == CSUM_NONE) return true;
	if (prof == CSUM_RIVIAN_CRC8) {
		if (len < 2) return false;
		uint8_t buf[9] = { (uint8_t)(id & 0xFF), (uint8_t)(id >> 8) };
		memcpy(buf + 2, data + 1, len - 1);
		return crc8(0x1D, 0x00, buf, (size_t)len + 1) == data[0];
	}
	return false;
}

int doors_feed(struct doors *d, uint32_t now, uint16_t id, const uint8_t *data, uint8_t len,
	       struct door_dbg *dbg)
{
	int acc = 0, first = 1;
	if (dbg) { dbg->flags = 0; dbg->vals = 0; }
	for (int i = 0; i < d->n; i++) {
		const struct door_rule *r = &d->rule[i];
		struct door_state *s = &d->st[i];
		if (!r->enabled || r->id != id || r->byte >= len) continue;
		s->frames++;
		uint8_t f = data[r->byte] & r->mask;
		uint8_t v = f == r->v_open ? DOOR_OPEN : f == r->v_closed ? DOOR_CLOSED : DOOR_INVALID;
		int me = dbg && first;
		first = 0;
		if (dbg && i < 4) dbg->vals = (uint8_t)(dbg->vals | v << (6 - 2 * i));
		if (me) dbg->flags |= DF_MATCH;
		/* After a gap (sleep, bus lost): start over. The first frame with a good checksum is taken whatever
		 * its counter; counter continuity is checked from then on, so no frames are spent resyncing. */
		if (s->seen && ms_since(now, s->last_ms) > r->timeout_ms) {
			s->val = DOOR_INVALID; s->cand = DOOR_INVALID; s->cand_n = 0; s->have_ctr = 0;
			if (me) dbg->flags |= DF_GAP_RESET;
		}
		if (!csum_ok(r->csum, id, data, len)) { s->csum_fail++; continue; }
		if (me) dbg->flags |= DF_CSUM_OK;
		int fresh = 0;   /* the counter advanced from an accepted frame within the timeout */
		if (r->ctr_mask) {
			uint8_t c = data[r->ctr_byte] & r->ctr_mask;
			fresh = s->have_ctr;
			if (s->have_ctr && c == s->last_ctr) { s->ctr_fail++; continue; } /* stale/repeated */
			s->last_ctr = c; s->have_ctr = 1;
		}
		if (me) dbg->flags |= DF_CTR_OK | DF_ACCEPTED;
		s->raw = data[r->byte];
		if (v == s->cand) { if (s->cand_n < 255) s->cand_n++; }
		else { s->cand = v; s->cand_n = 1; }
		/* Debounce. Exception: the first valid value after none (e.g. the sender reported the field as 0 for a
		 * while after waking) counts at once if this frame advanced the counter from an accepted one, so the
		 * data is fresh. The first frame after a gap always waits for a second one: that keeps a stuck counter
		 * (one accepted frame per timeout) from ever producing a valid value. */
		if (s->cand_n >= (r->debounce ? r->debounce : 1) || (fresh && s->val == DOOR_INVALID && v != DOOR_INVALID))
			s->val = s->cand;
		s->last_ms = now;
		s->seen = 1;
		acc++;
	}
	return acc;
}

uint8_t doors_rule_val(const struct doors *d, uint32_t now, int i)
{
	const struct door_state *s = &d->st[i];
	if (!d->rule[i].enabled || !s->seen) return DOOR_INVALID;
	if (ms_since(now, s->last_ms) > d->rule[i].timeout_ms) return DOOR_INVALID;
	return s->val;
}

uint8_t doors_side(const struct doors *d, uint32_t now, uint8_t side)
{
	bool any = false, all_closed = true;
	for (int i = 0; i < d->n; i++) {
		if (!d->rule[i].enabled || d->rule[i].side != side) continue;
		any = true;
		uint8_t v = doors_rule_val(d, now, i);
		if (v == DOOR_OPEN) return DOOR_OPEN;
		if (v != DOOR_CLOSED) all_closed = false;
	}
	return (any && all_closed) ? DOOR_CLOSED : DOOR_INVALID;
}
