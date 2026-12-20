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

int doors_feed(struct doors *d, uint32_t now, uint16_t id, const uint8_t *data, uint8_t len)
{
	int acc = 0;
	for (int i = 0; i < d->n; i++) {
		const struct door_rule *r = &d->rule[i];
		struct door_state *s = &d->st[i];
		if (!r->enabled || r->id != id || r->byte >= len) continue;
		s->frames++;
		if (s->seen && ms_since(now, s->last_ms) > r->timeout_ms) {   /* after a gap: start over */
			s->val = DOOR_INVALID; s->cand = DOOR_INVALID; s->cand_n = 0; s->have_ctr = 0;
		}
		if (!csum_ok(r->csum, id, data, len)) { s->csum_fail++; continue; }
		if (r->ctr_mask) {
			uint8_t c = data[r->ctr_byte] & r->ctr_mask;
			if (s->have_ctr && c == s->last_ctr) { s->ctr_fail++; continue; } /* stale/repeated */
			s->last_ctr = c; s->have_ctr = 1;
		}
		s->raw = data[r->byte];
		uint8_t f = data[r->byte] & r->mask;
		uint8_t v = f == r->v_open ? DOOR_OPEN : f == r->v_closed ? DOOR_CLOSED : DOOR_INVALID;
		if (v == s->cand) { if (s->cand_n < 255) s->cand_n++; }
		else { s->cand = v; s->cand_n = 1; }
		if (s->cand_n >= (r->debounce ? r->debounce : 1)) s->val = s->cand;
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
