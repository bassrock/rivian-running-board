#include "canmon.h"
#include "../../common/layout.h"
#include <string.h>

#define LINK_BPS_HALF 300u    /* bytes/s for the subscription stream: about half the BLE link */

void canmon_init(struct canmon *c) { memset(c, 0, sizeof *c); c->snap_state = 4; }

static void q_put(struct canmon *c, const uint8_t *b, uint16_t n)
{
	uint16_t used = (uint16_t)((c->qh - c->qt + sizeof c->q) % sizeof c->q);
	if (used + n >= sizeof c->q) { if (c->drops < 0xFFFF) c->drops++; return; }
	for (uint16_t i = 0; i < n; i++) { c->q[c->qh] = b[i]; c->qh = (uint16_t)((c->qh + 1) % sizeof c->q); }
}

void canmon_frame(struct canmon *c, uint32_t now, uint16_t id, uint8_t dlc, const uint8_t *data)
{
	if (dlc > 8) dlc = 8;
	c->frames++;
	c->fps_frames++;
	c->last_ms = now;
	/* census */
	int i;
	for (i = 0; i < c->n_census && c->census[i].id != id; i++) {}
	if (i == c->n_census) {
		if (c->n_census < CENSUS_MAX) { memset(&c->census[i], 0, sizeof c->census[i]); c->census[i].id = id; c->n_census++; }
		else { c->census_full++; i = -1; }
	}
	if (i >= 0) {
		struct census_ent *e = &c->census[i];
		if (e->count) {
			uint32_t dt = now - e->last_ms;
			e->period_ms = e->period_ms ? (e->period_ms * 7 + dt) / 8 : dt;
		}
		e->count++;
		e->last_ms = now;
		e->dlc = dlc;
		memset(e->data, 0, 8);
		memcpy(e->data, data, dlc);
	}
	/* subscriptions */
	for (int k = 0; k < c->n_sub; k++) {
		struct sub_ent *s = &c->sub[k];
		if (s->id != id) continue;
		int changed = !s->have;
		for (int b = 0; b < 8; b++) {
			uint8_t v = b < dlc ? data[b] : 0;
			if ((v ^ s->last[b]) & s->mask[b]) changed = 1;
		}
		if (!changed || (s->have && now - s->last_sent < s->min_ms)) continue;
		uint8_t rec[13];
		uint32_t dt = now - c->q_last_ms;
		wr16(rec, (uint16_t)(dt > 0xFFFF ? 0xFFFF : dt));
		wr16(rec + 2, id);
		rec[4] = dlc;
		memcpy(rec + 5, data, dlc);
		q_put(c, rec, (uint16_t)(5 + dlc));
		c->q_last_ms = now;
		memset(s->last, 0, 8);
		memcpy(s->last, data, dlc);
		s->have = 1;
		s->last_sent = now;
	}
	/* snapshot ring */
	if (c->snap_state == 1 || c->snap_state == 3 || c->snap_state == 4) {
		struct snap_ent *e = &c->snap[c->snap_w];
		e->t = now; e->id = id; e->dlc = dlc;
		memset(e->data, 0, 8);
		memcpy(e->data, data, dlc);
		uint16_t pos = c->snap_w;
		c->snap_w = (uint16_t)((c->snap_w + 1) % SNAP_N);
		if (c->snap_count < SNAP_N) c->snap_count++;
		if (c->snap_state == 1 && id == c->snap_trigger) {
			c->snap_state = 3;
			c->snap_trig_pos = pos;
			c->snap_trig_t = now;
			c->snap_post = (uint16_t)(SNAP_N - c->snap_pre - 1);
		} else if (c->snap_state == 3) {
			if (c->snap_post) c->snap_post--;
			c->snap_post_n++;
		}
		if (c->snap_state == 3 && !c->snap_post) c->snap_state = 2;
	}
}

int canmon_freeze(struct canmon *c, uint8_t reason, uint32_t now)
{
	if (c->snap_state != 4) return 0;
	c->snap_state = 3;
	c->snap_auto = 1;
	c->snap_reason = reason;
	c->snap_post = SNAP_AUTO_POST;
	c->snap_post_n = 0;
	c->snap_trig_t = now;
	return 1;
}

void canmon_tick(struct canmon *c, uint32_t now)
{
	if (c->snap_state == 3 && c->snap_auto && now - c->snap_trig_t >= SNAP_AUTO_POST_MS) c->snap_state = 2;
	if (now - c->fps_t0 >= 1000) {
		c->fps = (uint16_t)(c->fps_frames > 0xFFFF ? 0xFFFF : c->fps_frames);
		c->fps_frames = 0;
		c->fps_t0 = now;
	}
}

int canmon_census(struct canmon *c, uint8_t start, uint8_t *o)
{
	o[0] = c->n_census;
	o[1] = start;
	uint8_t n = 0;
	for (int i = start; i < c->n_census && n < 7; i++, n++) {
		struct census_ent e = c->census[i];   /* (copy: the ISR may update it) */
		uint8_t *r = o + 3 + 17 * n;
		wr16(r, e.id); wr32(r + 2, e.count);
		wr16(r + 6, (uint16_t)(e.period_ms > 0xFFFF ? 0xFFFF : e.period_ms));
		r[8] = e.dlc;
		memcpy(r + 9, e.data, 8);
	}
	o[2] = n;
	return 3 + 17 * n;
}

int canmon_subscribe(struct canmon *c, const uint8_t *p, size_t n, uint32_t now)
{
	if (n < 1 || p[0] > SUB_MAX || n != 1u + 12u * p[0]) return -1;
	for (int k = 0; k < p[0]; k++) if (rd16(p + 1 + 12 * k) > 0x7FF) return -1;
	c->n_sub = 0;
	c->qh = c->qt = 0;
	c->drops = 0;
	c->q_last_ms = now;
	for (int k = 0; k < p[0]; k++) {
		const uint8_t *e = p + 1 + 12 * k;
		struct sub_ent *s = &c->sub[k];
		memset(s, 0, sizeof *s);
		s->id = rd16(e);
		memcpy(s->mask, e + 2, 8);
		s->min_ms = rd16(e + 10);
	}
	c->n_sub = p[0];
	return 0;
}

void canmon_unsubscribe(struct canmon *c) { c->n_sub = 0; c->qh = c->qt = 0; }

int canmon_records(struct canmon *c, uint32_t now, uint8_t *out)
{
	/* token bucket refill */
	uint32_t dt = now - c->tok_ms;
	c->tok_ms = now;
	c->tokens += dt * LINK_BPS_HALF / 1000u;
	if (c->tokens > 400) c->tokens = 400;
	if (c->qh == c->qt || c->tokens < 136) return 0;
	wr16(out, c->drops);
	c->drops = 0;
	int n = 2;
	while (c->qh != c->qt) {
		uint8_t dlc = c->q[(c->qt + 4) % sizeof c->q];
		int len = 5 + dlc;
		if (n + len > 136) break;
		for (int i = 0; i < len; i++) { out[n++] = c->q[c->qt]; c->qt = (uint16_t)((c->qt + 1) % sizeof c->q); }
	}
	c->tokens -= (uint32_t)n + 10;
	return n;
}

int canmon_snapshot(struct canmon *c, const uint8_t *p, size_t n, uint8_t *o, uint32_t now)
{
	if (n < 1) return -1;
	if (p[0] == 0) {
		if (n != 4) return -1;
		c->snap_state = 0;
		c->snap_w = 0; c->snap_count = 0;
		c->snap_auto = 0; c->snap_reason = 0; c->snap_post_n = 0; c->snap_trig_t = now;
		c->snap_trigger = rd16(p + 1);
		c->snap_pre = p[3];
		if (c->snap_trigger == 0xFFFF) {
			/* trigger now: everything from here on is "post"; pre is empty */
			c->snap_pre = 0;
			c->snap_trig_pos = 0;
			c->snap_post = SNAP_N;
			c->snap_state = 3;
		} else {
			c->snap_state = 1;
		}
	} else if (p[0] == 1) {
		if (n != 1) return -1;
	} else if (p[0] == 3) {
		/* clear: back to the rolling black box */
		if (n != 1) return -1;
		c->snap_w = 0; c->snap_count = 0; c->snap_auto = 0; c->snap_reason = 0; c->snap_post_n = 0;
		c->snap_state = 4;
	} else if (p[0] == 2) {
		if (n != 4 || p[3] > 8) return -1;
		uint16_t idx = rd16(p + 1);
		uint8_t max = p[3], k = 0;
		uint16_t total = c->snap_state >= 2 ? c->snap_count : 0;
		/* chronological order: the oldest frame is at snap_w when the ring wrapped, else at 0 */
		uint16_t first = c->snap_count == SNAP_N ? c->snap_w : 0;
		wr16(o, idx);
		for (; k < max && idx + k < total; k++) {
			const struct snap_ent *e = &c->snap[(first + idx + k) % SNAP_N];
			uint8_t *r = o + 3 + 15 * k;
			wr32(r, e->t); wr16(r + 4, e->id); r[6] = e->dlc; memcpy(r + 7, e->data, 8);
		}
		o[2] = k;
		return 3 + 15 * k;
	} else {
		return -1;
	}
	/* wire state: 0 idle, 1 armed, 2 done, 3 rolling, 4 freezing (automatic trigger, post frames) */
	uint8_t st = c->snap_state;
	o[0] = st == 3 ? (c->snap_auto ? 4 : 1) : st == 4 ? 3 : st;
	wr16(o + 1, c->snap_count);
	o[3] = c->snap_auto ? c->snap_reason : 0;
	/* chronological index of the first frame at/after the trigger (manual: the trigger frame) */
	uint16_t ti = 0;
	if (st == 2 || st == 3) {
		uint16_t after = (uint16_t)(c->snap_post_n + (c->snap_auto ? 0 : 1));
		ti = c->snap_count >= after ? (uint16_t)(c->snap_count - after) : 0;
	}
	wr16(o + 4, ti);
	wr32(o + 6, st == 2 || st == 3 ? now - c->snap_trig_t : 0);
	return 10;
}
