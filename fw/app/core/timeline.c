#include "timeline.h"
#include "tm.h"
#include <string.h>

const uint16_t tl_watch_ids[TL_N_WATCH] = { 0x54F, 0x541, 0x40A, 0x20B, 0x50F, 0x130, 0x140, 0x150 };

void tl_init(struct tlrec *t, uint32_t now)
{
	memset(t, 0, sizeof *t);
	t->t_door_acc = now;
}

static uint16_t sat16(uint32_t v) { return v > 0xFFFF ? 0xFFFF : (uint16_t)v; }

static void start(struct tlrec *t, uint32_t now, uint8_t trig)
{
	memset(&t->cur, 0, sizeof t->cur);
	t->cur.trigger = trig;
	t->cur.t0 = now;
	t->cur.door_acc_dt = t->cur.door_valid_dt = 0xFFFF;
	t->active = 1;
	t->have_door = 0;
	t->raw_cur.ndf = t->raw_cur.nch = 0;
	memset(t->w, 0, sizeof t->w);
}

static void finish(struct tlrec *t)
{
	t->saved[1] = t->saved[0];
	t->saved[0] = t->cur;
	t->saved[0].valid = 1;
	t->raw_saved = t->raw_cur;
	t->new_saved = 1;
	t->active = 0;
}

/* background: an ID seen TL_BG_COUNT times since the bus fell asleep (counts it) */
static int bg(struct tlrec *t, uint16_t id)
{
	for (int i = 0; i < t->bg_n; i++)
		if (t->bg[i].id == id) {
			if (t->bg[i].count < 0xFFFF) t->bg[i].count++;
			return t->bg[i].count > TL_BG_COUNT;
		}
	if (t->bg_n < TL_BG_N) { t->bg[t->bg_n].id = id; t->bg[t->bg_n].count = 1; t->bg_n++; }
	return 0;
}

void tl_tick(struct tlrec *t, uint32_t now)
{
	if (!t->active) return;
	uint32_t dt = ms_since(now, t->cur.t0);
	if (!t->have_door) {
		/* no valid door reading: kept if door frames came (they show why), else dropped */
		if (dt > TL_CAND_TIMEOUT_MS) { if (t->raw_cur.ndf) finish(t); else t->active = 0; }
	} else if (ms_since(now, t->t_door_valid) >= TL_AFTER_DOOR_MS && dt >= TL_CH_MS) {
		finish(t);
	}
}

static int asleep_now(struct tlrec *t, uint32_t now, uint32_t last_door)
{
	if (ms_since(now, last_door) < TL_ASLEEP_MS) { t->asleep = 0; return 0; }
	if (!t->asleep) { t->asleep = 1; t->bg_n = 0; }
	return 1;
}

void tl_edge(struct tlrec *t, uint32_t now, uint8_t trigger)
{
	tl_tick(t, now);
	if (!t->active && asleep_now(t, now, t->t_door_acc)) start(t, now, trigger);
}

void tl_frame(struct tlrec *t, uint32_t now, uint16_t id, uint8_t dlc, const uint8_t *d,
	      int door_acc, int door_valid, uint8_t door_raw, uint8_t door_vals, const struct door_dbg *dd)
{
	tl_tick(t, now);
	uint32_t prev = t->t_door_acc;
	if (door_acc) t->t_door_acc = now;
	int is_bg;
	if (!t->active) {
		if (!asleep_now(t, now, prev)) return;
		is_bg = bg(t, id);
		if (is_bg) return;
		start(t, now, TL_TRIG_FRAME);
	} else {
		is_bg = t->asleep && bg(t, id);
	}
	struct timeline *c = &t->cur;
	uint32_t dt = ms_since(now, c->t0);
	if (!is_bg) {
		int k;
		for (k = 0; k < c->n && c->e[k].id != id; k++) {}
		if (k == c->n && c->n < TL_MAX_IDS) {
			struct tl_ent *e = &c->e[c->n++];
			e->id = id;
			e->dt = sat16(dt);
			e->dlc = dlc > 8 ? 8 : dlc;
			memset(e->data, 0, 8);
			memcpy(e->data, d, e->dlc);
		}
	}
	uint8_t n8 = dlc > 8 ? 8 : dlc;
	struct tl_raw *r = &t->raw_cur;
	if (dd && (dd->flags & DF_MATCH) && r->ndf < TL_MAX_DF) {
		struct tl_df *f = &r->df[r->ndf++];
		f->dt = sat16(dt); f->flags = dd->flags; f->vals = dd->vals; f->dlc = n8;
		memset(f->data, 0, 8);
		memcpy(f->data, d, n8);
	}
	if (dt < TL_CH_MS && r->nch < TL_MAX_CH)
		for (int i = 0; i < TL_N_WATCH; i++) {
			if (tl_watch_ids[i] != id) continue;
			if (t->w[i].seen && t->w[i].dlc == n8 && !memcmp(t->w[i].data, d, n8)) break;
			t->w[i].seen = 1; t->w[i].dlc = n8;
			memcpy(t->w[i].data, d, n8);
			if (t->w[i].n >= TL_CH_PER_ID) break;
			t->w[i].n++;
			struct tl_ent *e = &r->ch[r->nch++];
			e->id = id; e->dt = sat16(dt); e->dlc = n8;
			memset(e->data, 0, 8);
			memcpy(e->data, d, n8);
			break;
		}
	if (door_acc && c->door_acc_dt == 0xFFFF) c->door_acc_dt = sat16(dt);
	if (door_valid && !t->have_door) {
		t->have_door = 1;
		t->t_door_valid = now;
		c->door_valid_dt = sat16(dt);
		c->door_raw = door_raw;
		c->door_vals = door_vals;
	}
	tl_tick(t, now);
}
