#include "config.h"
#include "../../common/crc.h"
#include "../../common/layout.h"
#include <string.h>

static void rule(uint8_t *r, uint16_t id, uint8_t byte, uint8_t mask, uint8_t vo, uint8_t vc, uint8_t side)
{
	memset(r, 0, 16);
	wr16(r, id); r[2] = byte; r[3] = mask; r[4] = vo; r[5] = vc; r[6] = side;
	r[7] = 1; r[8] = 1; r[9] = 0x0F; r[10] = 2; r[11] = 1; wr16(r + 12, 500);
}

void cfg_seal(uint8_t b[CFG_SIZE]) { wr32(b + CO_CRC, crc32_update(0, b, CO_CRC)); }

void cfg_defaults(uint8_t b[CFG_SIZE], uint8_t mode)
{
	memset(b, 0, CFG_SIZE);
	wr16(b + 0, CFG_MAGIC); wr16(b + 2, CFG_VERSION); wr16(b + 4, CFG_SIZE);
	b[6] = mode; b[7] = 0;
	wr16(b + 8, 1000); wr16(b + 10, 2600); wr16(b + 12, 2300); wr16(b + 14, 80); wr16(b + 16, 800);
	wr16(b + 18, 200); wr16(b + 20, 600); wr16(b + 22, 105); wr16(b + 24, 2000); wr16(b + 26, 1800);
	b[28] = 20; b[29] = 4; wr16(b + 30, 0);
	rule(b + 32, 0x245, 2, 0xC0, 0x40, 0x80, SIDE_LEFT);
	rule(b + 48, 0x245, 2, 0x30, 0x10, 0x20, SIDE_RIGHT);
	rule(b + 64, 0x245, 2, 0x0C, 0x04, 0x08, SIDE_LEFT);
	rule(b + 80, 0x245, 2, 0x03, 0x01, 0x02, SIDE_RIGHT);
	uint8_t *s = b + CO_SPEED;
	wr16(s, 0x208); s[2] = 6; s[3] = 2; s[4] = 1; s[5] = 0; wr16(s + 6, 100); wr16(s + 8, 500); wr16(s + 10, 1500);
	cfg_seal(b);
}

static int in(uint32_t v, uint32_t lo, uint32_t hi) { return v >= lo && v <= hi; }

int cfg_check(const uint8_t b[CFG_SIZE])
{
	if (rd16(b) != CFG_MAGIC || rd16(b + 2) != CFG_VERSION || rd16(b + 4) != CFG_SIZE ||
	    crc32_update(0, b, CO_CRC) != rd32(b + CO_CRC))
		return CFG_BAD_CRC;
	/* hard limits: config may only tighten the compiled safety limits */
	int ok = b[6] <= 3 && b[7] <= 2 &&
		 rd16(b + 8) <= 10000 &&                 /* dwell */
		 in(rd16(b + 10), 500, 3500) &&          /* max run */
		 rd16(b + 12) <= 2300 &&                  /* over-current threshold may only go down */
		 in(rd16(b + 14), 5, 80) &&              /* hold */
		 rd16(b + 16) <= 800 &&                  /* blanking may only shrink */
		 in(rd16(b + 18), 200, 2000) &&          /* break-before-make dead time */
		 in(rd16(b + 20), 100, 4095) &&          /* weld */
		 in(rd16(b + 22), 90, 150) &&            /* min supply */
		 in(rd16(b + 24), 500, 10000) &&         /* CAN silent */
		 (rd16(b + 26) == 0 || in(rd16(b + 26), 300, 7200)) &&   /* silent open retract (0 = never) */
		 in(b[28], 1, 24) && b[29] <= 12 &&
		 rd16(b + 30) <= 10000 &&                /* retract delay */
		 (b[CO_OPTIONS] & ~(CFG_OPT_NO_SLEEP | CFG_OPT_BENCH_SLEEP)) == 0;
	for (int i = 0; ok && i < b[29]; i++) {
		const uint8_t *r = b + CO_RULES + 16 * i;
		ok = rd16(r) <= 0x7FF && r[2] <= 7 && r[6] <= 2 && r[7] <= 1 && r[8] <= 7 &&
		     r[10] <= 50 && r[11] <= 1 && in(rd16(r + 12), 50, 10000);
	}
	const uint8_t *s = b + CO_SPEED;
	ok = ok && rd16(s) <= 0x7FF && (s[3] == 1 || s[3] == 2) && s[2] + s[3] <= 8 && s[4] <= 1 && s[5] <= 1;
	return ok ? CFG_OK : CFG_BAD_RANGE;
}

void cfg_to_motor(const uint8_t b[CFG_SIZE], struct motor_cfg *m)
{
	motor_default_cfg(m);
	m->dwell_ms = rd16(b + 8);
	m->max_run_ms = rd16(b + 10);
	m->oc_counts = rd16(b + 12);
	m->oc_hold_ms = rd16(b + 14);
	m->oc_blank_ms = rd16(b + 16);
	m->dead_ms = rd16(b + 18);
	m->weld_counts = rd16(b + 20);
	m->min_supply_dv = rd16(b + 22);
	m->silent_ms = rd16(b + 24);
	m->silent_open_retract_ms = rd16(b + 26) * 1000u;
	m->max_moves_per_min = b[28];
	m->retract_delay_ms = rd16(b + 30);
	m->auto_enabled = b[6] == MODE_AUTO;
	motor_clamp_cfg(m);
}

void cfg_to_doors(const uint8_t b[CFG_SIZE], struct doors *d)
{
	uint8_t n = b[29] > DOOR_MAX_RULES ? DOOR_MAX_RULES : b[29];
	for (int i = 0; i < DOOR_MAX_RULES; i++) {
		const uint8_t *r = b + CO_RULES + 16 * i;
		struct door_rule nr = { .id = rd16(r), .byte = r[2], .mask = r[3], .v_open = r[4], .v_closed = r[5],
			.side = r[6], .csum = r[7], .ctr_byte = r[8], .ctr_mask = r[9], .debounce = r[10],
			.timeout_ms = rd16(r + 12), .enabled = (uint8_t)(i < n && r[11]) };
		const struct door_rule *o = &d->rule[i];
		if (nr.id != o->id || nr.byte != o->byte || nr.mask != o->mask || nr.v_open != o->v_open ||
		    nr.v_closed != o->v_closed || nr.side != o->side || nr.csum != o->csum || nr.ctr_byte != o->ctr_byte ||
		    nr.ctr_mask != o->ctr_mask || nr.debounce != o->debounce || nr.timeout_ms != o->timeout_ms ||
		    nr.enabled != o->enabled) {
			d->rule[i] = nr;
			memset(&d->st[i], 0, sizeof d->st[i]);
		}
	}
	d->n = n;
}

void cfg_to_speed(const uint8_t b[CFG_SIZE], struct speed_rule *s)
{
	const uint8_t *p = b + CO_SPEED;
	s->id = rd16(p); s->byte = p[2]; s->len = p[3]; s->big_endian = p[4]; s->enabled = p[5];
	s->scale_x100 = rd16(p + 6); s->deploy_max = rd16(p + 8); s->retract_above = rd16(p + 10);
}
