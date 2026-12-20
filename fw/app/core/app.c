#include "app.h"
#include "cfgstore.h"
#include "hw.h"
#include "relay.h"
#include "tm.h"
#include "../../common/flash.h"
#include "../../common/hal.h"
#include "../../common/layout.h"
#include "../../common/prov.h"
#include "../../common/slots.h"
#include <string.h>

struct app app;

/* ------------------------------------------------------------------ helpers */

static int relays_on(void) { return app.motor.s[0].coil != COIL_OFF || app.motor.s[1].coil != COIL_OFF; }
/* Below 5.0 V the 12 V regulator cannot be what powers the MCU: the board is fed from the 3.3 V debug header
 * (the bench unit reads about 3.3 V here, back-fed through the regulator). PROTOCOL_V2 section 7. */
static int no_12v(void) { return app.supply_dv < 50; }

/* Flash guard (PROTOCOL_V2 section 7 supply rule): no relay on, PVD clear, supply >= 9.0 V or no 12 V at all. */
int app_flash_ok(void)
{
	return !relays_on() && !app.pend_cmd[0] && !app.pend_cmd[1] && !hw_pvd_low() &&
	       (no_12v() || app.supply_dv >= 90);
}

static uint16_t motor_supply(void)
{
	if (hw_pvd_low()) return 0;
	return no_12v() ? 0xFFFF : app.supply_dv;   /* bench: no 12 V sense, not a brown-out */
}

static void queue_ev(uint8_t type, uint8_t side, uint16_t a, uint32_t b)
{
	struct ev_rec r = { (app.now - app.t_boot) / 1000u, ev_head() + app.evq_n, type, side, a, b };
	if (app.evq_n < sizeof app.evq / sizeof app.evq[0]) app.evq[app.evq_n++] = r;
	else app.ev_dropped++;
	uint8_t w[16];
	ev_wire(&r, w);
	sess_notify(&app.sess, T_N_EVENT, w, 16);
}

static void update_inputs(void);

static void apply_cfg(void)
{
	struct motor_cfg mc;
	cfg_to_motor(app.cfg, &mc);
	uint32_t k = hw_irq_save();
	motor_set_cfg(&app.motor, &mc);
	cfg_to_doors(app.cfg, &app.doors);
	cfg_to_speed(app.cfg, &app.speed);
	hw_irq_restore(k);
	app.mode = app.cfg[CO_MODE];
	app.options = app.cfg[CO_OPTIONS];
	uint16_t ids[DOOR_MAX_RULES + 1];
	int n = 0;
	for (int i = 0; i < app.doors.n; i++) {
		if (!app.doors.rule[i].enabled) continue;
		int dup = 0;
		for (int j = 0; j < n; j++) dup |= ids[j] == app.doors.rule[i].id;
		if (!dup) ids[n++] = app.doors.rule[i].id;
	}
	if (app.speed.enabled) {
		int dup = 0;
		for (int j = 0; j < n; j++) dup |= ids[j] == app.speed.id;
		if (!dup) ids[n++] = app.speed.id;
	}
	hw_can_config(app.cfg[CO_BITRATE], ids, n);
	update_inputs();
}

static int write_cfg(const uint8_t b[CFG_SIZE])
{
	if (!app_flash_ok()) return FL_ERR_GUARD;
	int rc = cfgs_write(b);
	if (rc != FL_OK) app.flash_errors++;
	return rc;
}

static int speed_valid(void)
{
	return app.speed.enabled && app.speed_seen && ms_since(app.now, app.speed_ms) < 500;
}

/* ------------------------------------------------------------------ status */

void app_status(uint8_t o[64])
{
	memset(o, 0, 64);
	const struct ev_counters *c = ev_counts();
	wr32(o, (app.now - app.t_boot) / 1000u);
	o[4] = app.mode;
	o[5] = (uint8_t)((app.can_alive ? 1 : 0) | (app.inhibit_pb0 ? 2 : 0) | (hw_pb14() ? 4 : 0) |
			 (app.safe_mode ? 8 : 0) | (!app.confirmed ? 16 : 0) | (speed_valid() ? 32 : 0) |
			 (sess_authed(&app.sess) ? 64 : 0) | (no_12v() ? 128 : 0));
	uint8_t d = 0;
	for (int i = 0; i < 4; i++) d = (uint8_t)(d | doors_rule_val(&app.doors, app.now, i) << (6 - 2 * i));
	o[6] = d;
	for (int s = 0; s < 2; s++) {
		const struct side_ctl *sc = &app.motor.s[s];
		o[7 + s] = sc->st; o[9 + s] = sc->fault; o[11 + s] = sc->last_end;
		wr16(o + 18 + 2 * s, app.adc[s ? 2 : 0]);
		wr16(o + 22 + 2 * s, sc->peak);
		uint32_t stock_r = app.prov ? (s ? app.prov->stock_runs_r : app.prov->stock_runs_l) : 0;
		uint32_t stock_t = app.prov ? (s ? app.prov->stock_timeouts_r : app.prov->stock_timeouts_l) : 0;
		wr32(o + 26 + 4 * s, stock_r + c->runs[s]);
		wr32(o + 34 + 4 * s, stock_t + c->timeouts[s]);
	}
	wr16(o + 14, app.supply_dv);
	o[16] = (uint8_t)app.temp_c;
	wr16(o + 42, app.can.fps);
	uint32_t age = app.can.frames ? ms_since(app.now, app.can.last_ms) : 0xFFFF;
	wr16(o + 44, (uint16_t)(age > 0xFFFF ? 0xFFFF : age));
	uint8_t rec, tec, lec;
	hw_can_errors(&rec, &tec, &lec);
	o[46] = rec; o[47] = lec;
	wr16(o + 48, speed_valid() ? app.speed_kph_x100 : 0);
	wr32(o + 50, app.boot.fw_version);
	wr32(o + 54, ev_head());
	o[58] = app.cfg[CO_BITRATE];
	o[13] = adc_restarts;
	o[17] = (uint8_t)((app_adc_valid() ? 1 : 0) | (app.sleep_busy ? 2 : 0));
}

/* ------------------------------------------------------------------ protocol */

static void hello_info(uint8_t o[33])
{
	o[0] = 2; o[1] = 0; o[2] = 0;
	wr32(o + 3, (1u << 0) | (1u << 2) | (1u << 3) | (1u << 4));
	wr16(o + 7, HW_ID);
	wr32(o + 9, app.boot.fw_version);
	wr32(o + 13, app.boot.git);
	memset(o + 17, 0, 16);
	if (app.prov) memcpy(o + 17, app.prov->serial, 16);
}

static size_t entropy(uint8_t o[16])
{
	wr32(o, hw_entropy());
	wr32(o + 4, app.now);
	wr16(o + 8, app.adc[0]); wr16(o + 10, app.adc[3]);
	wr32(o + 12, ev_counts()->boots);
	return 16;
}

static void ended(int idle)
{
	app.status_sub = 0;
	canmon_unsubscribe(&app.can);
	memcpy(app.staging, app.cfg, CFG_SIZE);
	if (idle) { hw_ble_power(0); app.pulse_until = app.now + 1000; }
}

static void on_auth(void) { memcpy(app.staging, app.cfg, CFG_SIZE); }

static void fw_info(uint8_t *o)
{
	struct slot_info si;
	o[0] = app.boot.running_slot;
	wr32(o + 1, app.boot.boot_version);
	for (int s = 0; s < 2; s++) { slot_read(s, &si); slot_info_put(&si, o + 5 + 20 * s); }
	o[45] = app.boot.reset_reason;
	wr32(o + 46, ev_counts()->boots);
}

static int moves_allowed(void)
{
	return (app.mode == MODE_AUTO || app.mode == MODE_MANUAL) && !app.safe_mode && app.prov &&
	       !app.inhibit_pb0 && app.action == ACT_NONE;
}

static int handle(uint8_t t, const uint8_t *p, size_t n, uint8_t *r, uint8_t *rt)
{
	*rt = (uint8_t)(t | 0x80);
	switch (t) {
	case T_STATUS:
		if (n) break;
		app_status(r);
		return 64;
	case T_FW_INFO:
		if (n) break;
		fw_info(r);
		return 50;
	case T_MOVE: {
		if (n != 3 || p[0] < 1 || p[0] > 3 || p[1] < 1 || p[1] > 2 || p[2] > 1) break;
		if (!moves_allowed()) return sess_err(r, rt, t, E_STATE);
		if (p[1] == 1 && app.speed.enabled) {
			if (speed_valid() ? app.speed_kph_x100 > app.speed.deploy_max : !p[2]) return sess_err(r, rt, t, E_STATE);
		}
		uint16_t sup = motor_supply();
		if (sup < app.motor.cfg.min_supply_dv) return sess_err(r, rt, t, E_BUSY);
		uint32_t k = hw_irq_save();
		for (int s = 0; s < 2; s++)
			if (p[0] & (1 << s)) app.pend_cmd[s] = p[1] == 1 ? CMD_DEPLOY : CMD_RETRACT;
		hw_irq_restore(k);
		r[0] = 0;
		return 1;
	}
	case T_STOP: {
		if (n != 1 || p[0] > 3) break;
		uint32_t k = hw_irq_save();
		for (int s = 0; s < 2; s++)
			if (p[0] & (1 << s)) app.pend_cmd[s] = CMD_STOP;
		hw_irq_restore(k);
		r[0] = 0;
		return 1;
	}
	case T_SET_MODE: {
		if (n != 1 || p[0] > 3) break;
		if (app.safe_mode) return sess_err(r, rt, t, E_STATE);
		if (p[0] != app.mode || !app.have_cfg) {
			uint8_t b[CFG_SIZE];
			memcpy(b, app.cfg, CFG_SIZE);
			b[CO_MODE] = p[0];
			cfg_seal(b);
			if (!app_flash_ok()) return sess_err(r, rt, t, E_BUSY);
			if (write_cfg(b) != FL_OK) return sess_err(r, rt, t, E_FLASH);
			memcpy(app.cfg, b, CFG_SIZE);
			app.have_cfg = 1;
			apply_cfg();
			queue_ev(EV_MODE, 0, p[0], 0);
		}
		r[0] = 0;
		return 1;
	}
	case T_CFG_GET: {
		if (n != 3) break;
		uint16_t off = rd16(p);
		uint8_t len = p[2];
		if (len < 1 || len > 128 || off + len > CFG_SIZE) break;
		wr16(r, off);
		memcpy(r + 2, app.cfg + off, len);
		return 2 + len;
	}
	case T_CFG_SET: {
		if (n < 3 || n > 130) break;
		uint16_t off = rd16(p);
		size_t len = n - 2;
		if (off + len > CFG_SIZE) break;
		memcpy(app.staging + off, p + 2, len);
		r[0] = 0;
		return 1;
	}
	case T_CFG_COMMIT: {
		if (n != 1 || p[0] > 2) break;
		uint8_t reason = CFG_OK;
		if (p[0] == 1) {
			memcpy(app.staging, app.cfg, CFG_SIZE);
		} else {
			uint8_t b[CFG_SIZE];
			if (p[0] == 2) cfg_defaults(b, MODE_AUTO); else memcpy(b, app.staging, CFG_SIZE);
			reason = (uint8_t)cfg_check(b);
			if (reason == CFG_OK && write_cfg(b) != FL_OK) reason = CFG_BAD_FLASH;
			if (reason == CFG_OK) {
				memcpy(app.cfg, b, CFG_SIZE);
				app.have_cfg = 1;
				apply_cfg();
			}
			memcpy(app.staging, app.cfg, CFG_SIZE);
			queue_ev(EV_CFG, 0, reason, 0);
		}
		r[0] = 0;
		r[1] = reason;
		return 2;
	}
	case T_LOG_READ: {
		if (n != 5 || p[4] > 7) break;
		struct ev_rec recs[7];
		int k = ev_read(rd32(p), p[4], recs);
		wr32(r, ev_head());
		wr32(r + 4, ev_oldest());
		r[8] = (uint8_t)k;
		for (int i = 0; i < k; i++) ev_wire(&recs[i], r + 9 + 16 * i);
		return 9 + 16 * k;
	}
	case T_BUS_HEALTH: {
		if (n) break;
		uint8_t rec, tec, lec;
		hw_can_errors(&rec, &tec, &lec);
		r[0] = app.cfg[CO_BITRATE];
		wr16(r + 1, app.can.fps);
		uint32_t age = app.can.frames ? ms_since(app.now, app.can.last_ms) : 0xFFFF;
		wr16(r + 3, (uint16_t)(age > 0xFFFF ? 0xFFFF : age));
		r[5] = rec; r[6] = tec; r[7] = lec;
		wr32(r + 8, app.can.overruns);
		wr32(r + 12, app.can.frames);
		r[16] = app.doors.n;
		for (int i = 0; i < app.doors.n; i++) {
			const struct door_state *s = &app.doors.st[i];
			uint8_t *e = r + 17 + 7 * i;
			uint32_t a = s->seen ? ms_since(app.now, s->last_ms) : 0xFFFF;
			wr16(e, (uint16_t)(a > 0xFFFF ? 0xFFFF : a));
			e[2] = doors_rule_val(&app.doors, app.now, i);
			wr16(e + 3, (uint16_t)(s->csum_fail > 0xFFFF ? 0xFFFF : s->csum_fail));
			wr16(e + 5, (uint16_t)(s->ctr_fail > 0xFFFF ? 0xFFFF : s->ctr_fail));
		}
		/* extension (2026-12-19): sleep/wake and bus-loss counters, stale episodes per rule */
		uint8_t *x = r + 17 + 7 * app.doors.n;
		uint32_t longest = app.longest_silent_ms;
		if (!app.can_alive && ms_since(app.now, app.silent_t0) > longest) longest = ms_since(app.now, app.silent_t0);
		wr32(x, app.wakes); wr32(x + 4, app.sleeps); wr32(x + 8, app.silent_eps); wr32(x + 12, longest);
		for (int i = 0; i < app.doors.n; i++) x[16 + i] = app.stale_eps[i];
		wr32(x + 16 + app.doors.n, app.listens);   /* extension 1.0.4 */
		return 17 + 7 * app.doors.n + 16 + app.doors.n + 4;
	}
	case T_CAN_CENSUS:
		if (n != 1) break;
		return canmon_census(&app.can, p[0], r);
	case T_CAN_SUBSCRIBE:
		if (canmon_subscribe(&app.can, p, n, app.now) < 0) break;
		r[0] = 0;
		return 1;
	case T_CAN_SNAPSHOT: {
		int k = canmon_snapshot(&app.can, p, n, r, app.now);
		if (k < 0) break;
		return k;
	}
	case T_CONFIRM: {
		if (n) break;
		if (app.confirmed) { r[0] = 0; return 1; }
		if (!app_flash_ok()) return sess_err(r, rt, t, E_BUSY);
		uint32_t a = slot_trailer(app.boot.running_slot) + TR_CONFIRM;
		fl_program16(a, 0x0000);
		if (rd16(hal_flash_ptr(a)) != 0x0000) { app.flash_errors++; return sess_err(r, rt, t, E_FLASH); }
		app.confirmed = 1;
		struct slot_info si;
		slot_read(app.boot.running_slot, &si);
		queue_ev(EV_OTA, app.boot.running_slot, 0, si.seq);
		r[0] = 0;
		return 1;
	}
	case T_ENTER_DFU:
	case T_REBOOT:
		if (n) break;
		app.action = t == T_ENTER_DFU ? ACT_DFU : ACT_REBOOT;
		app.action_at = app.now;
		{
			uint32_t k = hw_irq_save();
			app.min.inhibit = true;          /* relays off at the next tick */
			hw_irq_restore(k);
		}
		r[0] = 0;
		return 1;
	case T_WAKE_TIMELINE: {
		/* index, first [, section: 0 IDs, 1 door frames, 2 watched-ID changes (latest timeline only)] */
		uint8_t sec = n == 3 ? p[2] : 0;
		if ((n != 2 && n != 3) || p[0] > 1 || sec > 2 || p[1] >= (sec == 2 ? TL_MAX_CH : sec == 1 ? TL_MAX_DF : TL_MAX_IDS))
			break;
		uint32_t k = hw_irq_save();
		const struct timeline *tl = &app.tl.saved[p[0]];
		const struct tl_raw *raw = &app.tl.raw_saved;
		uint8_t cnt = sec == 0 ? tl->n : p[0] ? 0 : sec == 1 ? raw->ndf : raw->nch;
		r[0] = p[0]; r[1] = tl->valid; r[2] = tl->trigger; r[3] = cnt;
		wr32(r + 4, tl->valid ? ms_since(app.now, tl->t0) / 1000u : 0);
		wr16(r + 8, tl->door_acc_dt); wr16(r + 10, tl->door_valid_dt);
		r[12] = tl->door_raw; r[13] = tl->door_vals; r[14] = p[1];
		uint8_t m = 0;
		for (int i = p[1]; i < cnt && m < 9; i++, m++) {
			uint8_t *e = r + 16 + 13 * m;
			if (sec == 1) {   /* dt u16, flags u8, vals u8, dlc u8, data 8 */
				const struct tl_df *f = &raw->df[i];
				wr16(e, f->dt); e[2] = f->flags; e[3] = f->vals; e[4] = f->dlc; memcpy(e + 5, f->data, 8);
			} else {          /* id u16, dt u16, dlc u8, data 8 */
				const struct tl_ent *x = sec == 2 ? &raw->ch[i] : &tl->e[i];
				wr16(e, x->id); wr16(e + 2, x->dt); e[4] = x->dlc; memcpy(e + 5, x->data, 8);
			}
		}
		r[15] = m;
		hw_irq_restore(k);
		return 16 + 13 * m;
	}
	case T_SUBSCRIBE_STATUS:
		if (n != 1 || p[0] > 1) break;
		app.status_sub = p[0];
		app.t_status = app.now;
		r[0] = 0;
		return 1;
	default:
		return sess_err(r, rt, t, E_UNSUPPORTED);
	}
	return sess_err(r, rt, t, E_BAD_ARG);
}

static void send(const uint8_t *w, size_t n) { hw_send(w, n); }
static const struct sess_ops ops = { hello_info, entropy, handle, ended, on_auth, send };

/* ------------------------------------------------------------------ init */

void app_init(const struct app_boot *b, uint32_t now)
{
	memset(&app, 0, sizeof app);
	app.boot = *b;
	app.now = app.t_boot = app.sleep_timer_base = app.t_ticks_seen = now;
	app.supply_dv = 0;
	app.prov = prov_get();
	if (app.prov) { app.motor_reverse = app.prov->motor_reverse ? 1 : 0; app.swap_sides = app.prov->swap_sides ? 1 : 0; }
	ev_init();
	app.safe_mode = b->wdt_resets >= 3;
	if (app.safe_mode) cfg_defaults(app.cfg, MODE_OBSERVE);
	else if (cfgs_load(app.cfg)) app.have_cfg = 1;
	else cfg_defaults(app.cfg, MODE_OBSERVE);
	memcpy(app.staging, app.cfg, CFG_SIZE);
	struct motor_cfg mc;
	cfg_to_motor(app.cfg, &mc);
	motor_init(&app.motor, &mc);
	/* door memory across a reset (handoff block; zeroed by the bootloader after a power-on reset) */
	struct handoff *h = hw_handoff();
	if (h->magic == HOFF_MAGIC && b->reset_reason != RR_POWER) {
		motor_restore(&app.motor, 0, h->last_state_l, h->last_door_l);
		motor_restore(&app.motor, 1, h->last_state_r, h->last_door_r);
	}
	doors_default(&app.doors);
	canmon_init(&app.can);
	tl_init(&app.tl, now);
	apply_cfg();
	app.min.inhibit = true;            /* until the first poll computed the real inputs */
	for (int i = 0; i < DOOR_MAX_RULES; i++) app.prev_door[i] = DOOR_INVALID;
	app.prev_can_alive = 1;            /* the boot grace period counts as alive: no event for it */
	sess_init(&app.sess, &ops, app.prov ? app.prov->key : 0);
	frx_init(&app.rx);
	uint32_t flag = slot_trailer(b->running_slot) + TR_CONFIRM;
	fl_allow_flag(flag);
	app.confirmed = rd16(hal_flash_ptr(flag)) == 0x0000;
	queue_ev(EV_BOOT, b->running_slot, b->reset_reason, b->fw_version);
	app_wake_begin(now);
	app.wake_src = WAKE_RESET;
	app.wake_pending = 1;
	/* rollback: the other slot is newer, was tried and marked bad; log it once */
	struct slot_info me, other;
	slot_read(b->running_slot, &me);
	slot_read(!b->running_slot, &other);
	if (other.rec && other.bad && other.seq > me.seq) {
		struct ev_rec last;
		if (!ev_last(EV_OTA, &last) || last.a != 1 || last.b != other.seq)
			queue_ev(EV_OTA, (uint8_t)!b->running_slot, 1, other.seq);
	}
}

/* ------------------------------------------------------------------ interrupt context */

void app_tick(uint32_t now, const uint16_t adc[4])
{
	app.ticks++;
	memcpy(app.adc, adc, sizeof app.adc);
	if (adc[3] >= APP_ADC_TEMP_MIN && adc[3] <= APP_ADC_TEMP_MAX) {
		if (app.adc_good < 0xFFFF) app.adc_good++;
		app.adc_bad_n = 0;
	} else {
		app.adc_good = 0;
		app.supply_acc = 0;
		app.supply_n = 0;
		if (app.adc_bad_n < 0xFF && ++app.adc_bad_n == APP_ADC_BAD_RESTART) app.adc_restart_req = 1;
	}
	int valid = app.adc_good >= APP_ADC_GOOD_N;
	if (valid && !relays_on()) {
		app.supply_acc += adc[1];
		if (++app.supply_n == 64) {
			app.supply_dv = (uint16_t)(app.supply_acc / 64u / 20u);   /* V x 10 = counts / 20 (stock) */
			app.supply_acc = 0;
			app.supply_n = 0;
		}
	}
	struct motor_in in = app.min;
	in.now = now;
	in.current[0] = adc[0];
	in.current[1] = adc[2];
	in.supply_dv = motor_supply();
	in.cmd[0] = app.pend_cmd[0];
	in.cmd[1] = app.pend_cmd[1];
	in.adc_bad = !valid;
	app.pend_cmd[0] = app.pend_cmd[1] = CMD_NONE;
	motor_step(&app.motor, &in);
	hw_relays(relay_pins(app.motor.s[0].coil, app.motor.s[1].coil, app.motor_reverse));
}

void app_can_frame(uint32_t now, uint16_t id, uint8_t dlc, const uint8_t *d)
{
	canmon_frame(&app.can, now, id, dlc, d);
	struct door_dbg dd;
	int acc = doors_feed(&app.doors, now, id, d, dlc, &dd);
	if (acc) app.door_frames++;
	int valid = 0;
	uint8_t vals = 0;
	for (int i = 0; i < app.doors.n; i++) {
		uint8_t v = doors_rule_val(&app.doors, now, i);
		if (v != DOOR_INVALID) valid = 1;
		if (i < 4) vals = (uint8_t)(vals | v << (6 - 2 * i));
	}
	tl_frame(&app.tl, now, id, dlc, d, acc, valid, app.doors.n ? app.doors.st[0].raw : 0, vals, &dd);
	if (app.wake_armed) {
		if (app.wake_frame_dt == 0xFFFFFFFFu) app.wake_frame_dt = now - app.t_wake;
		for (int i = 0; i < app.doors.n; i++)
			if (doors_rule_val(&app.doors, now, i) != DOOR_INVALID) {
				app.wake_valid_dt = now - app.t_wake;
				app.wake_armed = 0;
				break;
			}
	}
	const struct speed_rule *s = &app.speed;
	if (s->enabled && id == s->id && dlc >= s->byte + s->len) {
		uint32_t raw = s->len == 2 ? (s->big_endian ? (uint32_t)(d[s->byte] << 8 | d[s->byte + 1])
							    : (uint32_t)(d[s->byte] | d[s->byte + 1] << 8))
					   : d[s->byte];
		uint32_t v = raw * s->scale_x100 / 100u;
		app.speed_kph_x100 = (uint16_t)(v > 0xFFFF ? 0xFFFF : v);
		app.speed_ms = now;
		app.speed_seen = 1;
	}
}

void app_can_overrun(void) { app.can.overruns++; }

/* ------------------------------------------------------------------ main loop */

void app_rx(const uint8_t *b, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		int r = frx_byte(&app.rx, b[i]);
		if (r == FR_FRAME) sess_rx(&app.sess, app.rx.raw, app.rx.rawlen, app.now);
		else if (r == FR_CONNECTED || r == FR_DISCONNECTED) sess_module_event(&app.sess);
	}
}

static void freeze(uint8_t reason)
{
	uint32_t k = hw_irq_save();
	int took = canmon_freeze(&app.can, reason, app.now);
	uint16_t before = app.can.snap_count;
	hw_irq_restore(k);
	if (took) queue_ev(EV_SNAPSHOT, 0, reason, before);
}

static int board_out(void)
{
	for (int s = 0; s < 2; s++) {
		uint8_t st = app.motor.s[s].st;
		if (st == M_DEPLOYED || st == M_DEPLOYING) return 1;
	}
	return 0;
}

/* last accepted raw door byte of rules 0..3, one per byte (CAN_SILENT b) */
static uint32_t raw_bytes(void)
{
	uint32_t v = 0;
	for (int i = 0; i < 4 && i < app.doors.n; i++) v |= (uint32_t)app.doors.st[i].raw << (8 * i);
	return v;
}

static uint32_t sat16(uint32_t v) { return v > 0xFFFF ? 0xFFFF : v; }

static void emit_wake(void)
{
	uint32_t f = app.wake_frame_dt, v = app.wake_armed ? 0xFFFFFFFFu : app.wake_valid_dt;
	app.wake_armed = 0;
	app.wake_pending = 0;
	if (app.wake_log_any && app.now - app.t_wake_log < APP_LOG_RATE_MS) {
		if (app.wakes_unlogged < 0xFFFF) app.wakes_unlogged++;
		return;
	}
	queue_ev(EV_WAKE, (uint8_t)(app.wakes_unlogged > 0xFF ? 0xFF : app.wakes_unlogged), app.wake_src,
		 sat16(v) << 16 | sat16(f));
	app.wakes_unlogged = 0;
	app.wake_log_any = 1;
	app.t_wake_log = app.now;
}

/* a finished wake timeline: header record, the first 8 IDs and the door-frame summary (PROTOCOL_V2 section 6,
 * types 14..16). The records are copied with the CAN interrupt masked and queued after (queue_ev notifies). */
static void timeline_poll(void)
{
	uint8_t ncs = 0, nctr = 0, ninv = 0, n, trig, vals, ndf;
	uint16_t acc_dt, valid_dt;
	uint32_t df0 = 0xFFFFu;
	struct tl_ent e[8];
	uint32_t k = hw_irq_save();
	tl_tick(&app.tl, app.now);
	if (!app.tl.new_saved) { hw_irq_restore(k); return; }
	app.tl.new_saved = 0;
	const struct timeline *tl = &app.tl.saved[0];
	const struct tl_raw *r = &app.tl.raw_saved;
	n = tl->n; trig = tl->trigger; vals = tl->door_vals; acc_dt = tl->door_acc_dt; valid_dt = tl->door_valid_dt;
	memcpy(e, tl->e, sizeof e);
	ndf = r->ndf;
	if (ndf) df0 = (uint32_t)r->df[0].dt | (uint32_t)r->df[0].flags << 16 | (uint32_t)r->df[0].data[2] << 24;
	/* door frames before the first valid reading, by the first check they failed */
	for (int i = 0; i < ndf && r->df[i].dt < valid_dt; i++) {
		uint8_t fl = r->df[i].flags;
		if (!(fl & DF_CSUM_OK)) ncs++;
		else if (!(fl & DF_CTR_OK)) nctr++;
		else {   /* checks passed: count it if a door field decoded as neither open nor closed */
			int bad = 0;
			for (int j = 0; j < 4 && j < app.doors.n; j++)
				if (((r->df[i].vals >> (6 - 2 * j)) & 3) == DOOR_INVALID) bad = 1;
			ninv = (uint8_t)(ninv + bad);
		}
	}
	hw_irq_restore(k);
	queue_ev(EV_TIMELINE, n, valid_dt, (uint32_t)trig | (uint32_t)vals << 8 | (uint32_t)acc_dt << 16);
	for (int i = 0; i < n && i < 8; i++)
		queue_ev(EV_TIMELINE_ID, (uint8_t)i, e[i].id,
			 (uint32_t)e[i].dt | (uint32_t)e[i].data[0] << 16 | (uint32_t)e[i].data[1] << 24);
	/* a: field-invalid (6 bits) | repeated counter << 6 (5 bits) | bad checksum << 11 (5 bits), saturated;
	 * b: first door frame dt | its flags << 16 | its byte 2 << 24 (0xFFFF: none) */
	queue_ev(EV_TIMELINE_DOOR, ndf, (uint16_t)((ninv > 63 ? 63 : ninv) | (nctr > 31 ? 31 : nctr) << 6 |
						   (ncs > 31 ? 31 : ncs) << 11), df0);
}

static void detect_events(void)
{
	uint32_t now = app.now;
	for (int i = 0; i < app.doors.n && i < DOOR_MAX_RULES; i++) {
		uint8_t v = doors_rule_val(&app.doors, now, i);
		uint8_t raw = app.doors.st[i].raw;
		if (v != app.prev_door[i]) {
			if (v != DOOR_INVALID) queue_ev(EV_DOOR, (uint8_t)i, v, 0);
			if (v == DOOR_INVALID && app.prev_door[i] != DOOR_INVALID) {
				app.stale_since[i] = now ? now : 1;
				if (board_out()) freeze(SNAP_R_STALE_DEPLOYED);
			}
			app.prev_door[i] = v;
		}
		if (v != DOOR_INVALID) {
			if (app.stale_logged[i]) queue_ev(EV_RULE_STALE, (uint8_t)i, 0, (uint32_t)v | (uint32_t)raw << 8);
			app.stale_logged[i] = 0;
			app.stale_since[i] = 0;
			app.last_val[i] = v;
		} else if (app.stale_since[i] && !app.stale_logged[i] &&
			   now - app.stale_since[i] >= (uint32_t)app.motor.cfg.silent_ms + 100u) {
			/* stale while the rest of the bus is alive; a whole-bus loss is CAN_SILENT instead */
			if (app.can_alive) {
				queue_ev(EV_RULE_STALE, (uint8_t)i, 1, (uint32_t)app.last_val[i] | (uint32_t)raw << 8);
				app.stale_logged[i] = 1;
				if (app.stale_eps[i] < 0xFF) app.stale_eps[i]++;
			} else {
				app.stale_since[i] = 0;
			}
		}
	}
	for (int s = 0; s < 2; s++) {
		const struct side_ctl *sc = &app.motor.s[s];
		uint8_t coil = sc->coil;
		if (coil != app.prev_coil[s]) {
			if (app.prev_coil[s] != COIL_OFF)
				queue_ev(EV_MOVE_END, (uint8_t)s, sc->last_end,
					 (uint32_t)sc->peak << 16 | ((now - app.move_t0[s]) & 0xFFFF));
			if (coil != COIL_OFF) {
				app.move_t0[s] = now;
				queue_ev(EV_MOVE_START, (uint8_t)s, coil, sc->cause);
				if (sc->cause == CAUSE_SILENT) freeze(SNAP_R_SILENT_MOVE);
				if (coil == COIL_RETRACT && app.wakes && now - app.t_wake < 10000) freeze(SNAP_R_WAKE_RETRACT);
			}
			app.prev_coil[s] = coil;
		}
		if (sc->fault != app.prev_fault[s]) {
			if (sc->fault) queue_ev(EV_FAULT, (uint8_t)s, sc->fault, 0);
			app.prev_fault[s] = sc->fault;
		}
	}
	if (app.can_alive != app.prev_can_alive) {
		queue_ev(EV_CAN_SILENT, 0, app.can_alive ? 0 : 1, raw_bytes());
		if (!app.can_alive) {
			app.silent_eps++;
			app.silent_t0 = app.can.frames ? app.can.last_ms : app.t_boot;
		} else if (ms_since(now, app.silent_t0) > app.longest_silent_ms) {
			app.longest_silent_ms = ms_since(now, app.silent_t0);
		}
		app.prev_can_alive = app.can_alive;
	}
	/* checksum / counter failure burst: 5 or more within a second */
	uint32_t fails = 0;
	for (int i = 0; i < app.doors.n; i++) fails += app.doors.st[i].csum_fail + app.doors.st[i].ctr_fail;
	if (now - app.fail_win_t >= 1000) { app.fail_win_t = now; app.fail_win_base = fails; }
	else if (fails - app.fail_win_base >= 5) { freeze(SNAP_R_CHECK_BURST); app.fail_win_base = fails; }
	/* WAKE record, once the latency to the first valid door frame is known (or saturated) */
	if (app.wake_pending && (!app.wake_armed || now - app.t_wake > 0xFFFF)) emit_wake();
}

/* Motor inputs for the 1 kHz tick: doors per side, CAN health, inhibit, speed rule. Called every 10 ms and
 * right after anything that changes them (mode, config), so a command never meets stale inputs. */
static void update_inputs(void)
{
	uint32_t now = app.now;
	uint8_t dl = doors_side(&app.doors, now, SIDE_LEFT), dr = doors_side(&app.doors, now, SIDE_RIGHT);
	int sv = speed_valid();
	struct motor_in in;
	memset(&in, 0, sizeof in);
	in.door[0] = app.swap_sides ? dr : dl;
	in.door[1] = app.swap_sides ? dl : dr;
	in.can_alive = app.can_alive;
	in.inhibit = app.mode >= MODE_OBSERVE || app.safe_mode || app.inhibit_pb0 || !app.prov || app.action != ACT_NONE;
	in.no_deploy = sv && app.speed_kph_x100 > app.speed.deploy_max;
	in.force_retract = sv && app.speed_kph_x100 > app.speed.retract_above;
	uint32_t k = hw_irq_save();
	app.min = in;
	hw_irq_restore(k);
}

static void poll10(void)
{
	uint32_t now = app.now;
	/* PB0 low for 600 ms = boards disabled */
	if (!hw_pb0()) {
		if (!app.pb0_low_since) app.pb0_low_since = now ? now : 1;
		if (now - app.pb0_low_since >= APP_PB0_INHIBIT_MS) app.inhibit_pb0 = 1;
	} else {
		app.pb0_low_since = 0;
		app.inhibit_pb0 = 0;
	}
	/* CAN alive; after boot the bus gets silent_ms of grace before the silent rule applies */
	app.can_alive = app.can.frames ? ms_since(now, app.can.last_ms) < app.motor.cfg.silent_ms
				       : now - app.t_boot < app.motor.cfg.silent_ms;
	update_inputs();
	uint8_t dl = doors_side(&app.doors, now, SIDE_LEFT), dr = doors_side(&app.doors, now, SIDE_RIGHT);
	detect_events();
	canmon_tick(&app.can, now);
	timeline_poll();
	/* die temperature (stock formula) */
	int32_t mv = (int32_t)app.adc[3] * 3300 / 4096;
	app.temp_c = (int8_t)((1430 - mv) * 10 / 43 + 14);
	/* LEDs: heartbeat 1 Hz with valid door signals, fast without them, slow with no traffic */
	uint32_t period = !app.can.frames || ms_since(now, app.can.last_ms) > 2000 ? 2000 : (dl == DOOR_INVALID ? 200 : 1000);
	hw_leds((now % period) < period / 2, dl == DOOR_OPEN, dr == DOOR_OPEN);
}

/* Time of the last door frame a rule accepted (or of the boot / last wake, whichever is newer). With no door
 * rule enabled, the last frame of any kind. */
static uint32_t last_door_ms(void)
{
	uint32_t last = app.sleep_timer_base;
	int rules = 0;
	for (int i = 0; i < app.doors.n; i++) {
		if (!app.doors.rule[i].enabled) continue;
		rules = 1;
		if (app.doors.st[i].seen && (int32_t)(app.doors.st[i].last_ms - last) > 0) last = app.doors.st[i].last_ms;
	}
	if (!rules && app.can.frames && (int32_t)(app.can.last_ms - last) > 0) last = app.can.last_ms;
	return last;
}

/* Sleep (ARCHITECTURE.md section 5): 30 s without a valid door frame (60 s after boot), no session, no relay,
 * confirmed image, nothing pending, and no board out while the automatic logic owns it (the CAN-silent retract
 * must run first). Other traffic does not keep the box awake: while the truck sleeps one node can repeat an
 * unacknowledged frame for ever (field 2026-12-19: 0x634 at ~3.5 kHz). options bit0 disables sleep; so does
 * no_12v (bench supply). */
int app_sleep_ok(void)
{
	if (app.options & CFG_OPT_NO_SLEEP) return 0;
	if (no_12v() && !(app.options & CFG_OPT_BENCH_SLEEP)) return 0;   /* bench (3.3 V debug supply): stay reachable */
	if (!app.confirmed || sess_authed(&app.sess) || relays_on() || app.pend_cmd[0] || app.pend_cmd[1]) return 0;
	if (app.evq_n || app.action != ACT_NONE || app.pulse_until) return 0;
	if (ms_since(app.now, last_door_ms()) < APP_SLEEP_IDLE_MS || ms_since(app.now, app.t_boot) < APP_SLEEP_BOOT_MS)
		return 0;
	int automatic = app.motor.cfg.auto_enabled && !app.min.inhibit;
	for (int s = 0; s < 2; s++) {
		uint8_t st = app.motor.s[s].st;
		if (automatic && st != M_RETRACTED && st != M_UNKNOWN && st != M_FAULT) return 0;
	}
	return 1;
}

void app_wake_begin(uint32_t now)
{
	app.t_wake = now;
	app.wake_frame_dt = app.wake_valid_dt = 0xFFFFFFFFu;
	app.wake_armed = 1;
}

int app_adc_valid(void) { return app.adc_good >= APP_ADC_GOOD_N; }

static void adc_restart(void)
{
	uint32_t k = hw_irq_save();
	app.adc_good = 0;
	app.adc_bad_n = 0;
	app.adc_restart_req = 0;
	app.supply_acc = 0;
	app.supply_n = 0;
	hw_irq_restore(k);
	app.t_adc_restart = app.now;
	hw_tick_stalled();
}

/* The sleep loop (field 2026-12-19). The CAN RX edge (and PA0, which follows the bus on this board) is a wake
 * source only while the bus is quiet; with traffic but no door frames (one node repeating an unacknowledged
 * frame while the truck sleeps) the edges never stop, so the RTC wakes every second instead. Every wake
 * listens for door frames; only a door frame a rule accepts ends the sleep, anything else goes back to STOP
 * without a record (counted in `listens`). Worst-case latency to a door frame: about 1.2 s. */
uint8_t app_sleep_run(const struct sleep_ops *o)
{
	uint32_t d0 = app.door_frames, f0 = app.can.frames;
	uint8_t busy = o->listen(SLEEP_PROBE_MS, d0);
	if (app.door_frames != d0) { app_wake_begin(o->ms()); return WAKE_CAN; }   /* a door frame right now */
	if (app.can.frames != f0) busy |= SL_PA0 | SL_CAN;
	for (;;) {
		uint8_t arm = (uint8_t)(~busy & (SL_PA0 | SL_CAN));
		app.sleep_busy = (busy & SL_CAN) != 0;
		uint8_t src = o->stop(arm & SL_CAN ? SLEEP_QUIET_PERIOD_MS : SLEEP_BUSY_PERIOD_MS, arm);
		if (src != WAKE_RTC) {
			uint32_t k = hw_irq_save();
			tl_edge(&app.tl, o->ms(), src == WAKE_PA0 ? TL_TRIG_PA0 : TL_TRIG_CAN_EDGE);
			hw_irq_restore(k);
		}
		d0 = app.door_frames;
		f0 = app.can.frames;
		uint8_t seen = o->listen(src == WAKE_RTC ? SLEEP_LISTEN_MS : SLEEP_EDGE_LISTEN_MS, d0);
		if (app.door_frames != d0) return src;
		app.listens++;
		busy = seen;
		/* frames heard: both lines count as busy even if the edge capture missed it (PA0 follows the bus) */
		if (app.can.frames != f0) busy |= SL_PA0 | SL_CAN;
	}
}

void app_woke(uint32_t now, uint8_t src)
{
	app.now = now;
	app.t_ticks_seen = now;
	{
		uint32_t k = hw_irq_save();
		app.adc_good = 0;            /* the ADC was restarted: data not known good yet */
		app.adc_bad_n = 0;
		app.supply_acc = 0;
		app.supply_n = 0;
		hw_irq_restore(k);
	}
	app.sleep_timer_base = now;
	app.wakes++;
	app.wake_src = src;
	app.wake_pending = 1;
	app.sleep_logged = 0;
	if (!app.can_alive) app.silent_t0 = now;    /* time asleep is not a silent episode */
}

void app_poll(uint32_t now)
{
	app.now = now;
	sess_poll(&app.sess, now);
	if (now - app.t_last_poll10 >= 10) { app.t_last_poll10 = now; poll10(); }
	/* event log: one record per pass, only when flash writes are allowed */
	if (app.evq_n && app_flash_ok()) {
		struct ev_rec r = app.evq[0];
		if (ev_append(&r) != FL_OK) app.flash_errors++;
		memmove(app.evq, app.evq + 1, (size_t)(app.evq_n - 1) * sizeof app.evq[0]);
		app.evq_n--;
	}
	if (sess_authed(&app.sess)) {
		if (app.status_sub && now - app.t_status >= 1000) {
			app.t_status = now;
			uint8_t st[64];
			app_status(st);
			sess_notify(&app.sess, T_N_STATUS, st, 64);
		}
		uint8_t rec[136];
		int k = canmon_records(&app.can, now, rec);
		if (k > 0) sess_notify(&app.sess, T_N_CAN_RECORDS, rec, (size_t)k);
	}
	/* watchdog: only if the 1 kHz tick (timer + ADC + motor) ran since the last feed */
	if (app.ticks != app.ticks_seen) { app.ticks_seen = app.ticks; app.t_ticks_seen = now; hw_feed_wdt(); }
	else if (ms_since(now, app.t_ticks_seen) >= 50) { app.t_ticks_seen = now; adc_restart(); }
	/* implausible ADC data (shifted scan): restart the chain, at most every 200 ms */
	if (app.adc_restart_req && ms_since(now, app.t_adc_restart) >= 200) adc_restart();
	struct handoff *h = hw_handoff();
	if (!app.healthy_done && now - app.t_boot >= APP_HEALTHY_MS) {
		app.healthy_done = 1;
		h->wdt_resets = 0;
	}
	h->last_state_l = app.motor.s[0].st;
	h->last_state_r = app.motor.s[1].st;
	h->last_door_l = app.motor.s[0].last_door;
	h->last_door_r = app.motor.s[1].last_door;
	if (!app.confirmed && now - app.t_boot >= APP_UNCONFIRMED_REBOOT_MS && app.action == ACT_NONE) {
		app.action = ACT_REBOOT;
		app.action_at = now;
	}
	if (app.pulse_until && (int32_t)(now - app.pulse_until) >= 0) { app.pulse_until = 0; hw_ble_power(1); }
	if (app.action != ACT_NONE && !relays_on() && hw_tx_idle() && now - app.action_at >= 300) {
		if (app.action == ACT_DFU) h->request = 1;
		hw_reset();
	}
	/* sleep: first log SLEEP (a = 1 no door frames, b = ms since the last door frame; side = sleeps not logged
	 * since the previous record, at most one record a minute), sleep once it is written */
	if (app_sleep_ok()) {
		if (!app.sleep_logged) {
			if (app.wake_pending) emit_wake();   /* no valid door frame since the wake: saturated */
			app.sleep_logged = 1;
			app.sleeps++;
			if (!app.sleep_log_any || now - app.t_sleep_log >= APP_LOG_RATE_MS) {
				queue_ev(EV_SLEEP, (uint8_t)(app.sleeps_unlogged > 0xFF ? 0xFF : app.sleeps_unlogged), 1,
					 ms_since(now, last_door_ms()));
				app.sleeps_unlogged = 0;
				app.sleep_log_any = 1;
				app.t_sleep_log = now;
			} else if (app.sleeps_unlogged < 0xFFFF) {
				app.sleeps_unlogged++;
			}
		} else {
			hw_sleep();   /* returns after a wake; the platform calls app_wake_begin() and app_woke() */
		}
	}
}
