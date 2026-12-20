/* Host tests for the application: config blob, config store, event log (with power-cut sweeps), relay
 * mapping, and the app protocol end to end through the C client. */
#include "t.h"
#include "client.h"
#include "imgutil.h"
#include "../app/core/app.h"
#include "../app/core/hw.h"
#include "../app/core/cfgstore.h"
#include "../app/core/config.h"
#include "../app/core/crc8.h"
#include "../app/core/evlog.h"
#include "../app/core/relay.h"
#include "../common/flash.h"
#include "../common/hal.h"
#include "../common/slots.h"
#include "../sim/hwhost.h"
#include <stdlib.h>

uint32_t hal_ms(void) { return fsim.ms; }
void hal_wdt_feed(void) { fsim.wdt_feeds++; }
int hal_flash_guard(void) { return 1; }

static void fresh_flash(void)
{
	fsim_reset();
	fl_floor = APP_FLASH_FLOOR;
	fl_flag_addr = 0;
}

/* ------------------------------------------------------------------ config blob */

static void test_config(const char *tools_cfg)
{
	uint8_t b[256];
	cfg_defaults(b, MODE_AUTO);
	CHECK_EQ(cfg_check(b), CFG_OK);
	CHECK_EQ(rd16(b + 10), 2600);
	CHECK_EQ(b[29], 4);
	b[100] ^= 1;
	CHECK_EQ(cfg_check(b), CFG_BAD_CRC);
	cfg_defaults(b, MODE_AUTO);
	wr16(b + 10, 3600); cfg_seal(b);
	CHECK_EQ(cfg_check(b), CFG_BAD_RANGE);
	cfg_defaults(b, MODE_AUTO);
	b[CO_OPTIONS] = 4; cfg_seal(b);
	CHECK_EQ(cfg_check(b), CFG_BAD_RANGE);
	b[CO_OPTIONS] = 3; cfg_seal(b);
	CHECK_EQ(cfg_check(b), CFG_OK);
	cfg_defaults(b, MODE_AUTO);
	b[CO_OPTIONS] = 1; cfg_seal(b);
	CHECK_EQ(cfg_check(b), CFG_OK);
	cfg_defaults(b, MODE_AUTO);
	b[32 + 16 * 5 + 6] = 9; cfg_seal(b);              /* inactive rule: not checked */
	CHECK_EQ(cfg_check(b), CFG_OK);
	b[29] = 6; cfg_seal(b);
	CHECK_EQ(cfg_check(b), CFG_BAD_RANGE);
	/* mapping onto the motor and decoder */
	cfg_defaults(b, MODE_MANUAL);
	wr16(b + 30, 700); cfg_seal(b);
	struct motor_cfg mc;
	cfg_to_motor(b, &mc);
	CHECK_EQ(mc.auto_enabled, 0);
	CHECK_EQ(mc.retract_delay_ms, 700);
	CHECK_EQ(mc.silent_open_retract_ms, 1800000);
	cfg_defaults(b, MODE_AUTO);
	wr16(b + 26, 0); cfg_seal(b); CHECK_EQ(cfg_check(b), CFG_OK);            /* 0 = never */
	wr16(b + 26, 299); cfg_seal(b); CHECK_EQ(cfg_check(b), CFG_BAD_RANGE);
	wr16(b + 26, 7200); cfg_seal(b); CHECK_EQ(cfg_check(b), CFG_OK);
	wr16(b + 26, 7201); cfg_seal(b); CHECK_EQ(cfg_check(b), CFG_BAD_RANGE);
	cfg_defaults(b, MODE_MANUAL); wr16(b + 30, 700); cfg_seal(b);
	struct doors d, dd;
	memset(&d, 0, sizeof d);
	cfg_to_doors(b, &d);
	doors_default(&dd);
	CHECK_EQ(d.n, 4);
	for (int i = 0; i < 4; i++) {
		CHECK_EQ(d.rule[i].id, dd.rule[i].id); CHECK_EQ(d.rule[i].mask, dd.rule[i].mask);
		CHECK_EQ(d.rule[i].v_open, dd.rule[i].v_open); CHECK_EQ(d.rule[i].side, dd.rule[i].side);
		CHECK_EQ(d.rule[i].timeout_ms, dd.rule[i].timeout_ms); CHECK_EQ(d.rule[i].debounce, dd.rule[i].debounce);
	}
	/* the blob the provisioning tool builds is accepted unchanged */
	if (tools_cfg) {
		FILE *f = fopen(tools_cfg, "rb");
		CHECK(f != NULL);
		if (f) {
			uint8_t t[256];
			CHECK_EQ(fread(t, 1, 256, f), 256);
			fclose(f);
			CHECK_EQ(cfg_check(t), CFG_OK);
			cfg_defaults(b, MODE_AUTO);
			CHECK(!memcmp(t, b, 256));               /* tools default == firmware default, byte for byte */
		}
	}
}

/* ------------------------------------------------------------------ relays */

static void test_relays(void)
{
	CHECK_EQ(relay_pins(COIL_OFF, COIL_OFF, 0), 0);
	CHECK_EQ(relay_pins(COIL_DEPLOY, COIL_OFF, 0), RLY_PA4 | RLY_PB15);
	CHECK_EQ(relay_pins(COIL_RETRACT, COIL_OFF, 0), RLY_PA5 | RLY_PB15);
	CHECK_EQ(relay_pins(COIL_OFF, COIL_DEPLOY, 0), RLY_PA6 | RLY_PB15);
	CHECK_EQ(relay_pins(COIL_OFF, COIL_RETRACT, 0), RLY_PA7 | RLY_PB15);
	CHECK_EQ(relay_pins(COIL_DEPLOY, COIL_OFF, 1), RLY_PA5 | RLY_PB15);
	CHECK_EQ(relay_pins(COIL_RETRACT, COIL_RETRACT, 1), RLY_PA4 | RLY_PA6 | RLY_PB15);
	for (int l = 0; l < 256; l++)
		for (int r = 0; r < 4; r++)
			for (int v = 0; v < 2; v++) {
				uint16_t m = relay_pins((uint8_t)l, (uint8_t)r, (uint8_t)v);
				CHECK(!((m & RLY_PA4) && (m & RLY_PA5)) && !((m & RLY_PA6) && (m & RLY_PA7)));
				CHECK(!(m & 0xF0) == !(m & RLY_PB15));
			}
}

/* ------------------------------------------------------------------ config store */

static void blob_n(uint8_t b[256], int n)
{
	cfg_defaults(b, MODE_AUTO);
	wr16(b + 8, (uint16_t)(n % 10000));
	cfg_seal(b);
}
static int loaded_n(void)
{
	uint8_t b[256];
	if (!cfgs_load(b)) return -1;
	CHECK_EQ(cfg_check(b), CFG_OK);
	return rd16(b + 8);
}

static void test_cfgstore(void)
{
	fresh_flash();
	uint8_t b[256];
	CHECK_EQ(loaded_n(), -1);
	for (int n = 1; n <= 40; n++) {
		blob_n(b, n);
		CHECK_EQ(cfgs_write(b), FL_OK);
		CHECK_EQ(loaded_n(), n);
	}
	/* 40 writes = 5 bank switches; exactly one bank holds data now */
	CHECK_EQ(cfgs_active_slot(), (39 / 8 % 2) * 8 + 39 % 8);
	/* garbage in the newest slot (torn copy) is skipped */
	fresh_flash();
	blob_n(b, 7); cfgs_write(b);
	blob_n(b, 8); cfgs_write(b);
	wr16(fsim_ptr(CFG_BASE + 256 + 100), 0x1234);
	CHECK_EQ(loaded_n(), 7);
	blob_n(b, 9); CHECK_EQ(cfgs_write(b), FL_OK);
	CHECK_EQ(loaded_n(), 9);
}

/* Cut power at every flash operation of a config write, at every point of the bank cycle.
 * After each cut: a valid config loads and it is the old or the new one; the next write succeeds. */
static void test_cfgstore_sweep(void)
{
	static jmp_buf jb;
	int cuts = 0, bad = 0;
	for (int pre = 1; pre <= 17; pre++) {
		long total = 0;
		for (long k = 0;; k++) {
			if (k && k > total) break;
			fresh_flash();
			uint8_t b[256];
			for (int n = 1; n <= pre; n++) { blob_n(b, n); cfgs_write(b); }
			long base = fsim.ops;
			fsim.cut_jmp = &jb;
			fsim.cut_at = k ? base + k : 0;
			if (!setjmp(jb)) { blob_n(b, 100); cfgs_write(b); }
			fsim.cut_jmp = NULL;
			fsim.cut_at = 0;
			if (!k) { total = fsim.ops - base; CHECK_EQ(loaded_n(), 100); continue; }
			cuts++;
			int got = loaded_n();
			if (got != pre && got != 100) { bad++; printf("cfg cut pre=%d k=%ld: loaded %d\n", pre, k, got); }
			/* recovery: two more writes work */
			blob_n(b, 101); CHECK_EQ(cfgs_write(b), FL_OK); CHECK_EQ(loaded_n(), 101);
			blob_n(b, 102); CHECK_EQ(cfgs_write(b), FL_OK); CHECK_EQ(loaded_n(), 102);
			/* and a second cut during the recovery write's cleanup never loses it either */
		}
	}
	CHECK_EQ(bad, 0);
	printf("config power-cut sweep: %d cuts over a full bank cycle, %d lost or wrong configs\n", cuts, bad);
}

/* ------------------------------------------------------------------ event log */

static void ev_put(uint8_t type, uint8_t side, uint16_t a, uint32_t b)
{
	struct ev_rec r = { 1, 0, type, side, a, b };
	CHECK_EQ(ev_append(&r), FL_OK);
}

static void test_evlog(void)
{
	fresh_flash();
	ev_init();
	CHECK_EQ(ev_head(), 1);
	CHECK_EQ(ev_oldest(), 1);
	struct ev_rec r[7];
	CHECK_EQ(ev_read(0, 7, r), 0);
	ev_put(EV_BOOT, 0, 1, 0x10000);
	ev_put(EV_MOVE_START, 1, 1, 0);
	ev_put(EV_MOVE_END, 1, END_TIMER, 0);
	CHECK_EQ(ev_head(), 4);
	CHECK_EQ(ev_read(1, 7, r), 3);
	CHECK_EQ(r[0].seq, 1); CHECK_EQ(r[2].seq, 3); CHECK_EQ(r[1].side, 1);
	CHECK_EQ(ev_counts()->boots, 1); CHECK_EQ(ev_counts()->runs[1], 1); CHECK_EQ(ev_counts()->timeouts[1], 1);
	ev_init();
	CHECK_EQ(ev_head(), 4);
	CHECK_EQ(ev_counts()->runs[1], 1);
	/* wrap the ring several times */
	uint32_t runs = 1, boots = 1;
	for (int i = 0; i < 2000; i++) {
		if (i % 3 == 0) { ev_put(EV_MOVE_START, 1, 1, 0); runs++; }
		else if (i % 3 == 1) { ev_put(EV_BOOT, 0, 0, 0); boots++; }
		else ev_put(EV_DOOR, 2, 1, (uint32_t)i);
	}
	CHECK_EQ(ev_head(), 2004);
	CHECK_EQ(ev_counts()->runs[1], runs);
	CHECK_EQ(ev_counts()->boots, boots);
	uint32_t old = ev_oldest();
	CHECK(ev_head() - old >= 8 * EV_PER_PAGE);
	CHECK(ev_head() - old <= 9 * EV_PER_PAGE);
	CHECK_EQ(ev_read(0, 7, r), 7);
	CHECK_EQ(r[0].seq, old);
	for (int i = 1; i < 7; i++) CHECK_EQ(r[i].seq, r[i - 1].seq + 1);
	ev_init();
	CHECK_EQ(ev_head(), 2004);
	CHECK_EQ(ev_oldest(), old);
	CHECK_EQ(ev_counts()->runs[1], runs);
	CHECK_EQ(ev_counts()->boots, boots);
	/* read everything forward */
	uint32_t from = 0, n = 0, last = 0;
	for (;;) {
		int k = ev_read(from, 7, r);
		if (!k) break;
		for (int i = 0; i < k; i++) { if (n) CHECK_EQ(r[i].seq, last + 1); last = r[i].seq; n++; }
		from = last + 1;
	}
	CHECK_EQ(n, ev_head() - old);
	struct ev_rec e;
	CHECK(ev_last(EV_BOOT, &e));
	CHECK_EQ(e.type, EV_BOOT);
}

/* Power cuts during log appends across a page change and a ring wrap: no valid record is lost or changed,
 * counters never go backwards, the head never repeats a seq. */
static void test_evlog_sweep(void)
{
	static jmp_buf jb;
	int cuts = 0, bad = 0;
	int pres[] = { 60, 61, 62, 9 * 62 - 2, 9 * 62 };
	for (unsigned pi = 0; pi < sizeof pres / sizeof pres[0]; pi++) {
		long total = 0;
		for (long k = 0;; k++) {
			if (k && k > total) break;
			fresh_flash();
			ev_init();
			for (int i = 0; i < pres[pi]; i++) ev_put(EV_MOVE_START, 0, 1, (uint32_t)i);
			uint32_t head0 = ev_head(), runs0 = ev_counts()->runs[0];
			long base = fsim.ops;
			fsim.cut_jmp = &jb;
			fsim.cut_at = k ? base + k : 0;
			if (!setjmp(jb)) { for (int i = 0; i < 4; i++) ev_put(EV_MOVE_START, 0, 1, 1000u + (uint32_t)i); }
			fsim.cut_jmp = NULL;
			fsim.cut_at = 0;
			if (!k) { total = fsim.ops - base; continue; }
			cuts++;
			ev_init();
			int ok = ev_head() >= head0 && ev_counts()->runs[0] >= runs0 && ev_counts()->runs[0] <= runs0 + 4;
			/* records: every readable one has the payload it was written with */
			struct ev_rec r[7];
			uint32_t from = 0;
			for (;;) {
				int n = ev_read(from, 7, r);
				if (!n) break;
				for (int i = 0; i < n; i++) {
					uint32_t want = r[i].seq < head0 ? r[i].seq - 1 : 1000u + (r[i].seq - head0);
					if (r[i].b != want || r[i].type != EV_MOVE_START) ok = 0;
					from = r[i].seq + 1;
				}
			}
			/* appends keep working and use new seqs */
			uint32_t h = ev_head();
			ev_put(EV_BOOT, 0, 0, 0);
			ok = ok && ev_head() == h + 1;
			struct ev_rec e;
			ok = ok && ev_last(EV_BOOT, &e) && e.seq == h;
			if (!ok) { bad++; printf("log cut pre=%d k=%ld failed\n", pres[pi], k); }
		}
	}
	CHECK_EQ(bad, 0);
	printf("event log power-cut sweep: %d cuts (page change + wrap), %d failures\n", cuts, bad);
}

/* ------------------------------------------------------------------ app protocol */

static uint8_t out[16384];
static size_t out_n;
static uint32_t now;
static struct client cl;
static uint8_t seq;
static uint16_t adc[4] = { 10, 5, 10, 1700 };   /* supply 5 counts: bench, no 12 V */

static void d_send(const uint8_t *w, size_t n) { if (out_n + n <= sizeof out) { memcpy(out + out_n, w, n); out_n += n; } }
static void to_dev(const uint8_t *b, size_t n) { app_rx(b, n); }

/* Advance time with the 1 kHz tick and a main-loop pass every ms. */
static void run(uint32_t ms)
{
	for (uint32_t i = 0; i < ms; i++) {
		now++;
		app_tick(now, adc);
		app_poll(now);
	}
}

static int pump(void) { int g = cl_from_dev(&cl, out, out_n); out_n = 0; return g; }

/* find the response to our request among queued frames (notifications may precede it) */
static int req(uint8_t type, const uint8_t *p, size_t n)
{
	cl_send(&cl, type, ++seq, p, n, 1);
	app_poll(now);
	size_t pos = 0;
	while (pos < out_n) {
		size_t e = pos;
		while (e < out_n && out[e]) e++;
		if (e >= out_n) break;
		int g = cl_from_dev(&cl, out + pos, e - pos + 1);
		pos = e + 1;
		if (g && cl.r_seq == seq && cl.r_type != T_N_EVENT && cl.r_type != T_N_STATUS && cl.r_type != T_N_CAN_RECORDS) {
			out_n = 0;
			return cl.r_tag_ok;
		}
	}
	out_n = 0;
	return 0;
}

static void app_boot(int slot, uint8_t rr, uint8_t wdt)
{
	struct app_boot b = { (uint8_t)slot, rr, wdt, 0x000100, 0xABCD1234, 0x000100 };
	hwh_reset();
	hwh.send = d_send;
	fl_floor = APP_FLASH_FLOOR;
	fl_flag_addr = 0;
	app_init(&b, now);
	out_n = 0;
}

static void login(void)
{
	cl_init(&cl, TKEY, to_dev);
	uint8_t cn[8] = { 9, 8, 7, 6, 5, 4, 3, (uint8_t)rand() };
	cl_send(&cl, T_HELLO, ++seq, cn, 8, 0);
	CHECK(pump());
	CHECK_EQ(cl.r_type, 0x81);
	CHECK_EQ(cl.r_payload[10], 0);      /* mode app */
	CHECK(!memcmp(cl.r_payload + 25, "WTTB01234567890", 15));
	cl_hello_sent(&cl, cn);
	CHECK(req(T_AUTH, NULL, 0));
}

static void door_frame(uint8_t fl, uint8_t fr, uint8_t rl, uint8_t rr)
{
	static uint8_t ctr;
	uint8_t d[8] = { 0, (uint8_t)(ctr++ & 0x0F), (uint8_t)(fl << 6 | fr << 4 | rl << 2 | rr), 0, 0, 0, 0, 0 };
	uint8_t buf[9] = { 0x45, 0x02 };
	memcpy(buf + 2, d + 1, 7);
	d[0] = crc8(0x1D, 0, buf, 9);
	app_can_frame(now, 0x245, 8, d);
}

/* doors as rules: 1 open, 2 closed; frames every 50 ms for ms */
static void doors_for(uint32_t ms, uint8_t fl, uint8_t fr)
{
	for (uint32_t t = 0; t < ms; t += 50) { door_frame(fl, fr, 2, 2); run(50); }
}

static void test_app(void)
{
	fresh_flash();
	now = 1000;
	make_prov(TKEY, 1);                  /* motor_reverse = 1 like the real unit */
	uint8_t img[30000];
	uint32_t sz = make_image(img, 0, 20000, 0x000100, 1);
	install_direct(0, img, sz, 1, 0);    /* unconfirmed */
	app_boot(0, RR_SOFT, 0);
	CHECK(!app.have_cfg);
	CHECK_EQ(app.mode, MODE_OBSERVE);    /* no config at all: observe */
	run(20);
	login();

	/* STATUS */
	CHECK(req(T_STATUS, NULL, 0));
	CHECK_EQ(cl.r_type, 0x83);
	CHECK_EQ(cl.r_len, 64);
	uint8_t *st = cl.r_payload;
	CHECK_EQ(st[4], MODE_OBSERVE);
	CHECK(st[5] & 16);                   /* unconfirmed */
	CHECK(st[5] & 64);                   /* session */
	CHECK(st[5] & 128);                  /* no_12v */
	CHECK_EQ(rd32(st + 26), 4117);       /* migrated stock counters */
	CHECK_EQ(rd32(st + 38), 2433);
	CHECK_EQ(rd32(st + 50), 0x000100);
	/* FW_INFO */
	CHECK(req(T_FW_INFO, NULL, 0));
	CHECK_EQ(cl.r_len, 50);
	CHECK_EQ(cl.r_payload[0], 0);
	CHECK_EQ(cl.r_payload[5], 1);        /* A valid */
	CHECK_EQ(cl.r_payload[6], 0);        /* not confirmed */
	CHECK_EQ(cl.r_payload[45], RR_SOFT);
	CHECK_EQ(rd32(cl.r_payload + 46), 1);  /* this boot */
	/* MOVE refused in observe */
	uint8_t mv[3] = { 1, 1, 0 };
	CHECK(req(T_MOVE, mv, 3));
	CHECK_EQ(cl.r_type, T_ERR); CHECK_EQ(cl.r_payload[1], E_STATE);
	uint8_t bad[3] = { 4, 1, 0 };
	CHECK(req(T_MOVE, bad, 3));
	CHECK_EQ(cl.r_payload[1], E_BAD_ARG);
	/* SET_MODE manual, persisted */
	uint8_t m = MODE_MANUAL;
	CHECK(req(T_SET_MODE, &m, 1));
	CHECK_EQ(cl.r_type, 0x86);
	CHECK(app.have_cfg);
	CHECK_EQ(app.mode, MODE_MANUAL);
	run(50);
	/* MOVE deploy left: reverse=1, so deploy L = PA5 */
	CHECK(req(T_MOVE, mv, 3));
	CHECK_EQ(cl.r_type, 0x84);
	run(5);
	CHECK_EQ(hwh.relays, RLY_PA5 | RLY_PB15);
	CHECK_EQ(app.motor.s[0].st, M_DEPLOYING);
	/* a flash write is refused while the relay is on */
	CHECK(req(T_SET_MODE, (uint8_t[]){ MODE_AUTO }, 1));
	CHECK_EQ(cl.r_type, T_ERR); CHECK_EQ(cl.r_payload[1], E_BUSY);
	CHECK(req(T_CONFIRM, NULL, 0));
	CHECK_EQ(cl.r_type, T_ERR); CHECK_EQ(cl.r_payload[1], E_BUSY);
	/* STOP */
	uint8_t sm = 1;
	CHECK(req(T_STOP, &sm, 1));
	run(5);
	CHECK_EQ(hwh.relays, 0);
	CHECK_EQ(app.motor.s[0].last_end, END_STOP);
	/* full run ends on the timer */
	run(300);
	CHECK(req(T_MOVE, mv, 3));
	run(1000);
	CHECK_EQ(hwh.relays, RLY_PA5 | RLY_PB15);
	run(1700);
	CHECK_EQ(hwh.relays, 0);
	CHECK_EQ(app.motor.s[0].st, M_DEPLOYED);
	CHECK(!hwh.both_coils_seen);
	run(50);
	/* events were logged: BOOT, MODE, MOVE_START/END x2 */
	uint8_t lr[5] = { 0, 0, 0, 0, 7 };
	CHECK(req(T_LOG_READ, lr, 5));
	CHECK_EQ(cl.r_type, 0x8B);
	CHECK(cl.r_payload[8] >= 5);
	CHECK_EQ(cl.r_payload[9 + 8], EV_BOOT);
	CHECK_EQ(cl.r_len, 9 + 16 * cl.r_payload[8]);
	CHECK_EQ(rd32(cl.r_payload + 4), 1);
	/* STATUS reflects runs: stock 4117 + 2 */
	CHECK(req(T_STATUS, NULL, 0));
	CHECK_EQ(rd32(cl.r_payload + 26), 4119);
	CHECK_EQ(rd32(cl.r_payload + 34), 988 + 1);   /* one timer end */

	/* CFG_GET / CFG_SET / CFG_COMMIT */
	uint8_t g[3] = { 0, 0, 128 };
	CHECK(req(T_CFG_GET, g, 3));
	CHECK_EQ(cl.r_len, 130);
	CHECK_EQ(rd16(cl.r_payload + 2), CFG_MAGIC);
	uint8_t blob[256];
	memcpy(blob, app.cfg, 256);
	wr16(blob + 8, 1500);                /* dwell, without fixing the CRC */
	uint8_t set[130];
	wr16(set, 8); memcpy(set + 2, blob + 8, 2);
	CHECK(req(T_CFG_SET, set, 4));
	CHECK(req(T_CFG_COMMIT, (uint8_t[]){ 0 }, 1));
	CHECK_EQ(cl.r_type, 0x89); CHECK_EQ(cl.r_payload[1], CFG_BAD_CRC);
	CHECK_EQ(rd16(app.cfg + 8), 1000);
	cfg_seal(blob);
	for (int off = 0; off < 256; off += 128) {
		wr16(set, (uint16_t)off); memcpy(set + 2, blob + off, 128);
		CHECK(req(T_CFG_SET, set, 130));
	}
	CHECK(req(T_CFG_COMMIT, (uint8_t[]){ 0 }, 1));
	CHECK_EQ(cl.r_payload[1], CFG_OK);
	CHECK_EQ(rd16(app.cfg + 8), 1500);
	CHECK_EQ(app.motor.cfg.dwell_ms, 1500);
	/* range error */
	memcpy(blob, app.cfg, 256); wr16(blob + 12, 2400); cfg_seal(blob);
	for (int off = 0; off < 256; off += 128) {
		wr16(set, (uint16_t)off); memcpy(set + 2, blob + off, 128);
		CHECK(req(T_CFG_SET, set, 130));
	}
	CHECK(req(T_CFG_COMMIT, (uint8_t[]){ 0 }, 1));
	CHECK_EQ(cl.r_payload[1], CFG_BAD_RANGE);
	CHECK(req(T_CFG_GET, (uint8_t[]){ 12, 0, 2 }, 3));
	CHECK_EQ(rd16(cl.r_payload + 2), 2300);
	CHECK(req(T_CFG_GET, (uint8_t[]){ 200, 0, 60 }, 3));
	CHECK_EQ(cl.r_type, T_ERR);          /* past 256 */

	/* CAN: census, bus health, door-driven auto mode */
	CHECK(req(T_SET_MODE, (uint8_t[]){ MODE_AUTO }, 1));
	CHECK_EQ(cl.r_type, 0x86);
	CHECK_EQ(hwh.can_nids, 1);
	CHECK_EQ(hwh.can_ids[0], 0x245);
	/* left board is DEPLOYED from the manual move; doors closed -> retract after dwell */
	doors_for(400, 2, 2);
	CHECK_EQ(app.motor.s[0].st, M_RETRACTING);
	CHECK_EQ(hwh.relays & (RLY_PA4 | RLY_PA5), RLY_PA4);    /* reverse: retract L = PA4 */
	doors_for(3000, 2, 2);
	CHECK_EQ(app.motor.s[0].st, M_RETRACTED);
	/* front right opens -> right deploys (reverse: deploy R = PA7) */
	doors_for(200, 2, 1);
	CHECK_EQ(app.motor.s[1].st, M_DEPLOYING);
	CHECK_EQ(hwh.relays, RLY_PA7 | RLY_PB15);
	doors_for(3000, 2, 1);
	CHECK_EQ(app.motor.s[1].st, M_DEPLOYED);
	CHECK(req(T_STATUS, NULL, 0));
	CHECK_EQ(cl.r_payload[6], (2 << 6) | (1 << 4) | (2 << 2) | 2);
	CHECK(cl.r_payload[5] & 1);
	CHECK(rd16(cl.r_payload + 42) >= 15);    /* ~20 fps */
	CHECK(req(T_BUS_HEALTH, NULL, 0));
	CHECK_EQ(cl.r_len, 17 + 7 * 4 + 16 + 4 + 4);
	CHECK_EQ(cl.r_payload[16], 4);
	CHECK_EQ(cl.r_payload[17 + 7 + 2], DOOR_OPEN);   /* FR */
	CHECK(req(T_CAN_CENSUS, (uint8_t[]){ 0 }, 1));
	CHECK_EQ(cl.r_payload[0], 1);
	CHECK_EQ(rd16(cl.r_payload + 3), 0x245);
	CHECK(rd16(cl.r_payload + 3 + 6) >= 45 && rd16(cl.r_payload + 3 + 6) <= 55);
	/* PB0 low for 600 ms inhibits */
	hwh.pb0 = 0;
	doors_for(700, 2, 1);
	CHECK(app.inhibit_pb0);
	CHECK(req(T_MOVE, (uint8_t[]){ 2, 2, 0 }, 3));
	CHECK_EQ(cl.r_type, T_ERR);
	hwh.pb0 = 1;
	doors_for(100, 2, 1);
	/* subscribe to 0x245 byte 2 changes -> CAN_RECORDS notification */
	uint8_t sub[13] = { 1, 0x45, 0x02, 0, 0, 0xFF, 0, 0, 0, 0, 0, 0, 0 };
	CHECK(req(T_CAN_SUBSCRIBE, sub, 13));
	door_frame(2, 2, 2, 2);
	run(1000);
	int got_rec = 0;
	{
		size_t pos = 0;
		while (pos < out_n) {
			size_t e = pos;
			while (e < out_n && out[e]) e++;
			if (cl_from_dev(&cl, out + pos, e - pos + 1) && cl.r_type == T_N_CAN_RECORDS && cl.r_tag_ok) {
				got_rec = 1;
				CHECK_EQ(rd16(cl.r_payload + 4), 0x245);
			}
			pos = e + 1;
		}
		out_n = 0;
	}
	CHECK(got_rec);
	CHECK(req(T_CAN_SUBSCRIBE, (uint8_t[]){ 0 }, 1));
	/* snapshot: arm on 0x245 with 3 pre frames */
	CHECK(req(T_CAN_SNAPSHOT, (uint8_t[]){ 0, 0x45, 0x02, 3 }, 4));
	CHECK_EQ(cl.r_payload[0], 1);
	for (int i = 0; i < 300; i++) { app_can_frame(now, 0x100, 2, (uint8_t[]){ 1, 2 }); now++; }
	door_frame(2, 2, 2, 2);
	for (int i = 0; i < 300; i++) { app_can_frame(now, 0x101, 1, (uint8_t[]){ 3 }); now++; }
	CHECK(req(T_CAN_SNAPSHOT, (uint8_t[]){ 1 }, 1));
	CHECK_EQ(cl.r_payload[0], 2);
	CHECK_EQ(rd16(cl.r_payload + 1), 256);
	CHECK(req(T_CAN_SNAPSHOT, (uint8_t[]){ 2, 0, 0, 8 }, 4));
	CHECK_EQ(cl.r_payload[2], 8);
	CHECK_EQ(rd16(cl.r_payload + 3 + 4), 0x100);
	CHECK_EQ(rd16(cl.r_payload + 3 + 15 * 3 + 4), 0x245);   /* trigger is the 4th frame */
	CHECK_EQ(rd16(cl.r_payload + 3 + 15 * 4 + 4), 0x101);

	/* CONFIRM */
	doors_for(100, 2, 2);
	run(3000);
	CHECK(req(T_CONFIRM, NULL, 0));
	CHECK_EQ(cl.r_type, 0x91);
	CHECK_EQ(rd16(fsim_ptr(SLOT_A_BASE + SLOT_TRAILER_OFF + TR_CONFIRM)), 0);
	CHECK(app.confirmed);
	CHECK(req(T_CONFIRM, NULL, 0));
	CHECK_EQ(cl.r_type, 0x91);
	struct slot_info si;
	slot_read(0, &si);
	CHECK(si.confirmed);

	/* ENTER_DFU: ok, then relays off, handoff request, reset */
	CHECK(req(T_ENTER_DFU, NULL, 0));
	CHECK_EQ(cl.r_type, 0x92);
	run(400);
	CHECK(hwh.reset_req);
	CHECK_EQ(hwh.handoff.request, 1);
	CHECK_EQ(hwh.relays, 0);

	/* reboot: config persisted (auto, dwell 1500), log continues */
	hwh.handoff.request = 0;
	uint32_t head = ev_head();
	app_boot(0, RR_SOFT, 0);
	CHECK(app.have_cfg);
	CHECK_EQ(app.mode, MODE_AUTO);
	CHECK_EQ(app.motor.cfg.dwell_ms, 1500);
	CHECK(app.confirmed);
	run(50);
	CHECK_EQ(ev_head(), head + 1);
	CHECK_EQ(ev_counts()->boots, 2);

	/* sleep: 30 s without CAN (and 60 s after boot), confirmed, no session, 12 V present */
	run(59000);
	CHECK(!hwh.sleep_req);              /* bench supply: never */
	adc[1] = 2520;                      /* 12.6 V */
	run(500);
	CHECK(!hwh.sleep_req);
	run(700);
	CHECK(hwh.sleep_req);
	hwh.sleep_req = 0;
	app_wake_begin(now);
	app_woke(now, WAKE_PA0);
	run(1000);
	CHECK(!hwh.sleep_req);
	/* options bit0 = no sleep */
	login();
	memcpy(blob, app.cfg, 256); blob[CO_OPTIONS] = 1; cfg_seal(blob);
	for (int off = 0; off < 256; off += 128) {
		wr16(set, (uint16_t)off); memcpy(set + 2, blob + off, 128);
		CHECK(req(T_CFG_SET, set, 130));
	}
	CHECK(req(T_CFG_COMMIT, (uint8_t[]){ 0 }, 1));
	CHECK_EQ(cl.r_payload[1], CFG_OK);
	run(130000);                          /* session idles out after 60 s, then still no sleep */
	CHECK(!sess_authed(&app.sess));
	CHECK(hwh.ble_pulses >= 1);
	CHECK(!hwh.sleep_req);

	/* safe mode after 3 watchdog resets: defaults in observe, nothing moves */
	app_boot(0, RR_IWDG, 3);
	CHECK(app.safe_mode);
	CHECK_EQ(app.mode, MODE_OBSERVE);
	run(10);
	login();
	CHECK(req(T_MOVE, mv, 3));
	CHECK_EQ(cl.r_type, T_ERR);
	CHECK(req(T_SET_MODE, (uint8_t[]){ MODE_AUTO }, 1));
	CHECK_EQ(cl.r_type, T_ERR);
	run(31000);
	CHECK_EQ(hwh.handoff.wdt_resets, 0);   /* healthy for 30 s clears the count */

	/* unconfirmed image reboots itself after 5 minutes */
	uint32_t szb = make_image(img, 1, 22000, 0x000200, 2);
	install_direct(1, img, szb, 2, 0);
	app_boot(1, RR_SOFT, 0);
	CHECK(!app.confirmed);
	run(299000);
	CHECK(!hwh.reset_req);
	run(2000);
	CHECK(hwh.reset_req);
	CHECK_EQ(hwh.handoff.request, 0);

	/* no key: nothing authenticates, relays stay off */
	memset(fsim_ptr(PROV_ADDR), 0xFF, 1024);
	app_boot(0, RR_POWER, 0);
	CHECK(app.prov == NULL);
	doors_for(500, 1, 1);
	CHECK_EQ(hwh.relay_hist, 0);
}

/* find the newest log record of a type with seq >= from; 1 if found */
static int find_ev(uint32_t from, uint8_t type, struct ev_rec *out)
{
	struct ev_rec r[7];
	int found = 0;
	for (uint32_t s = from;;) {
		int n = ev_read(s, 7, r);
		if (n <= 0) break;
		for (int i = 0; i < n; i++) if (r[i].type == type) { *out = r[i]; found = 1; }
		s = r[n - 1].seq + 1;
	}
	return found;
}

static void other_frame(void)
{
	uint8_t d[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
	app_can_frame(now, 0x123, 8, d);
}

/* Sleep -> door opens -> CAN edge wake -> deploy within 300 ms of the first valid frame; the black box
 * (WAKE/SLEEP/RULE_STALE/SNAPSHOT records, BUS_HEALTH counters, frozen snapshot) and door memory across a reset. */
static void test_wake_blackbox(void)
{
	fresh_flash();
	now = 1000;
	make_prov(TKEY, 1);
	uint8_t img[30000];
	uint32_t sz = make_image(img, 0, 20000, 0x000100, 1);
	install_direct(0, img, sz, 1, 1);
	app_boot(0, RR_POWER, 0);
	uint8_t b[256];
	cfg_defaults(b, MODE_AUTO);
	CHECK_EQ(cfgs_write(b), FL_OK);
	app_boot(0, RR_POWER, 0);
	CHECK_EQ(app.mode, MODE_AUTO);
	adc[1] = 2520;                                   /* 12.6 V: sleep allowed */
	uint32_t head0 = ev_head();
	struct ev_rec e;
	/* boot: both doors closed -> first reading retracts both (boot recovery) */
	doors_for(3200, 2, 2);
	CHECK_EQ(app.motor.s[0].st, M_RETRACTED);
	CHECK_EQ(app.motor.s[1].st, M_RETRACTED);
	CHECK(find_ev(head0, EV_MOVE_START, &e) && e.b == CAUSE_BOOT);
	CHECK(find_ev(head0, EV_WAKE, &e) && e.a == WAKE_RESET && (e.b >> 16) <= 60 && (e.b & 0xFFFF) == 0);
	/* black box rolling from boot */
	login();
	CHECK(req(T_CAN_SNAPSHOT, (uint8_t[]){ 1 }, 1));
	CHECK_EQ(cl.r_len, 10);
	CHECK_EQ(cl.r_payload[0], 3);                    /* rolling */
	CHECK(rd16(cl.r_payload + 1) >= 60);
	/* a rule stale while the bus is alive: RULE_STALE after silent_ms, not CAN_SILENT */
	uint32_t h1 = ev_head();
	for (int t = 0; t < 3000; t += 50) { other_frame(); run(50); }
	CHECK(app.can_alive);
	CHECK(find_ev(h1, EV_RULE_STALE, &e) && e.a == 1 && (e.b & 0xFF) == DOOR_CLOSED && (e.b >> 8) == 0xAA);
	CHECK_EQ(app.stale_eps[0], 1);
	doors_for(300, 2, 2);
	CHECK(find_ev(h1, EV_RULE_STALE, &e) && e.a == 0);
	CHECK(!find_ev(h1, EV_CAN_SILENT, &e));
	CHECK(!find_ev(h1, EV_SNAPSHOT, &e));           /* boards in: no freeze */
	/* bus quiet, session gone -> SLEEP record, then STOP */
	uint32_t h2 = ev_head();
	uint32_t t_last = now;
	for (int k = 0; k < 120000 && !hwh.sleep_req; k++) run(1);
	CHECK(hwh.sleep_req);
	CHECK(now - t_last >= APP_SLEEP_IDLE_MS && !sess_authed(&app.sess));
	CHECK(find_ev(h2, EV_CAN_SILENT, &e) && e.a == 1 && (e.b & 0xFF) == 0xAA);
	CHECK(find_ev(h2, EV_SLEEP, &e) && e.a == 1);
	CHECK_EQ(app.evq_n, 0);                           /* SLEEP written before STOP */
	/* asleep 10 min; the driver opens the door; the first edge wakes the MCU (that frame is lost) */
	now += 600000;
	hwh.sleep_req = 0;
	app_wake_begin(now);
	app_woke(now, WAKE_CAN);
	run(8);                                          /* CAN resync, first full frame 8 ms after the edge */
	uint32_t t_first = now;
	int deployed_at = -1;
	for (int t = 0; t < 1000 && deployed_at < 0; t += 1) {
		if (t % 100 == 0) door_frame(1, 2, 2, 2);  /* 10 Hz */
		run(1);
		if (app.motor.s[0].coil == COIL_DEPLOY) deployed_at = (int)(now - t_first);
	}
	CHECK(deployed_at >= 0 && deployed_at <= 300);
	printf("wake: deploy %d ms after the first valid frame\n", deployed_at);
	/* deployed; the door frames stop (rat-chewed wire): freeze the black box, stay out (door last open) */
	for (int t = 0; t < 3000; t += 100) { door_frame(1, 2, 2, 2); run(100); }
	CHECK_EQ(app.motor.s[0].st, M_DEPLOYED);
	/* (records are written once the relays are off) */
	if (getenv("EVDUMP")) { struct ev_rec rr[7]; for (uint32_t q = h2; ; ) { int n = ev_read(q, 7, rr); if (n <= 0) break;
		for (int i = 0; i < n; i++) printf("ev %u t%u type %u side %u a %u b %08x\n", rr[i].seq, rr[i].time_s, rr[i].type, rr[i].side, rr[i].a, rr[i].b);
		q = rr[n - 1].seq + 1; } }
	CHECK(find_ev(h2, EV_WAKE, &e) && e.a == WAKE_CAN && (e.b & 0xFFFF) == 8 && (e.b >> 16) >= 100 && (e.b >> 16) <= 120);
	CHECK(find_ev(h2, EV_MOVE_START, &e) && e.side == 0 && e.a == COIL_DEPLOY && e.b == CAUSE_DOOR);
	uint32_t h3 = ev_head();
	run(400000);
	CHECK_EQ(app.motor.s[0].st, M_DEPLOYED);          /* past the stock 5 min: still out */
	CHECK_EQ(app.motor.s[0].runs, 2);
	CHECK(find_ev(h3, EV_SNAPSHOT, &e) && e.a == SNAP_R_STALE_DEPLOYED);
	login();
	CHECK(req(T_CAN_SNAPSHOT, (uint8_t[]){ 1 }, 1));
	CHECK_EQ(cl.r_payload[0], 2);                    /* frozen */
	CHECK_EQ(cl.r_payload[3], SNAP_R_STALE_DEPLOYED);
	uint16_t cnt = rd16(cl.r_payload + 1), ti = rd16(cl.r_payload + 4);
	CHECK(cnt > 0 && ti == cnt);                     /* bus dead after the trigger: no post frames */
	CHECK(req(T_CAN_SNAPSHOT, (uint8_t[]){ 2, (uint8_t)(cnt - 1), (uint8_t)((cnt - 1) >> 8), 1 }, 4));
	CHECK_EQ(cl.r_payload[2], 1);
	CHECK_EQ(rd16(cl.r_payload + 3 + 4), 0x245);
	CHECK(req(T_BUS_HEALTH, NULL, 0));
	const uint8_t *x = cl.r_payload + 17 + 7 * 4;
	CHECK_EQ(rd32(x), 1);                            /* wakes */
	CHECK_EQ(rd32(x + 4), 1);                        /* sleeps */
	CHECK(rd32(x + 8) >= 2);                         /* silent episodes */
	CHECK(rd32(x + 12) >= 400000);                   /* the current one */
	CHECK_EQ(x[16], 1);                              /* rule 0 stale episodes */
	/* reset while deployed: the side is restored, the same door reading is no event */
	hwh.handoff.magic = HOFF_MAGIC;                  /* the bootloader's part */
	app_boot(0, RR_PIN, 0);
	CHECK_EQ(app.motor.s[0].st, M_DEPLOYED);
	CHECK_EQ(app.motor.s[0].last_door, DOOR_OPEN);
	doors_for(3000, 1, 2);
	CHECK_EQ(app.motor.s[0].runs, 0);
	CHECK_EQ(app.motor.s[0].coil, COIL_OFF);
	doors_for(3000, 2, 2);                           /* closes: normal retract */
	CHECK_EQ(app.motor.s[0].runs, 1);
	/* a power-on reset forgets: first reading acts */
	app_boot(0, RR_POWER, 0);
	CHECK_EQ(app.motor.s[0].st, M_UNKNOWN);
	adc[1] = 5;
}

/* ------------------------------------------------------------------ field 2026-12-19: 0x634 flood */

/* A model of the truck's bus for the sleep loop: while the truck sleeps one node repeats 0x634 every ms
 * (un-ACKed); door frames 0x245 at 10 Hz from t_doors on. PA0 follows the bus like PA11 (as in the field). */
static struct {
	int flood;
	uint32_t t_flood, t_doors, t_doors_end;
	uint32_t burst_base, burst_n;     /* burst mode: 500 ms of door frames every 36 s, burst_n times */
	uint8_t fl, fr;
	int no_edges;                     /* the platform's edge capture sees nothing (EXTI pending not latched) */
	uint32_t x_t[4]; uint16_t x_id[4]; /* single extra frames (wake-up of other nodes) */
	uint32_t stops, edge_wakes, rtc_wakes;
} W;

static int w_doors_due(uint32_t t)
{
	if (W.burst_n && t >= W.burst_base) {
		uint32_t k = (t - W.burst_base) / 36000u, o = (t - W.burst_base) % 36000u;
		if (k >= W.burst_n) return (t - W.burst_base) % 100 == 0;   /* then continuous */
		return o >= 2000 && o < 2500 && o % 100 == 0;
	}
	return t >= W.t_doors && t < W.t_doors_end && (t - W.t_doors) % 100 == 0;
}
static int w_flood_due(uint32_t t) { return W.flood && t >= W.t_flood; }

/* frames at the current ms; returns 1 if the bus carried anything */
static int w_frames(void)
{
	int any = 0;
	if (w_flood_due(now)) {
		uint8_t d[8] = { 0, 0, 0, 0, 0, 0, 0, 1 };
		app_can_frame(now, 0x634, 8, d);
		any = 1;
	}
	if (w_doors_due(now)) { door_frame(W.fl, W.fr, 2, 2); any = 1; }
	for (int i = 0; i < 4; i++)
		if (W.x_id[i] && now >= W.x_t[i] && (now - W.x_t[i]) % 50 == 0) {   /* from x_t on, 20 Hz */
			uint8_t d[8] = { (uint8_t)i, 0xA5, 3, 4, 5, 6, 7, 8 };
			app_can_frame(now, W.x_id[i], 8, d);
			any = 1;
		}
	return any;
}

static uint8_t w_stop(uint32_t period_ms, uint8_t arm)
{
	W.stops++;
	uint8_t src = WAKE_RTC;
	uint32_t end = now + period_ms;
	while (now < end) {
		now++;
		int x = 0;
		for (int i = 0; i < 4; i++) x |= W.x_id[i] && now >= W.x_t[i] && (now - W.x_t[i]) % 50 == 0;
		if ((arm & (SL_PA0 | SL_CAN)) && (w_flood_due(now) || w_doors_due(now) || x)) {
			src = (arm & SL_PA0) ? WAKE_PA0 : WAKE_CAN;   /* the frame whose edge woke us is lost */
			break;
		}
	}
	if (src == WAKE_RTC) W.rtc_wakes++; else W.edge_wakes++;
	app_wake_begin(now);
	return src;
}

static uint8_t w_listen(uint32_t ms, uint32_t door0)
{
	uint8_t edges = 0;
	for (uint32_t i = 0; i < ms && app.door_frames == door0; i++) {
		now++;
		if (w_frames() && !W.no_edges) edges |= SL_PA0 | SL_CAN;
	}
	return edges;
}

static uint32_t w_ms(void) { return now; }
static const struct sleep_ops w_ops = { w_stop, w_listen, w_ms };

/* run with the bus model; app_poll may sleep (and move `now` on) */
static void wrun(uint32_t ms)
{
	uint32_t target = now + ms;
	while ((int32_t)(now - target) < 0) {
		now++;
		w_frames();
		app_tick(now, adc);
		app_poll(now);
	}
}

static int count_ev(uint32_t from, uint8_t type, uint32_t *side_sum)
{
	struct ev_rec r[7];
	int k = 0;
	for (uint32_t s = from;;) {
		int n = ev_read(s, 7, r);
		if (n <= 0) break;
		for (int i = 0; i < n; i++) if (r[i].type == type) { k++; if (side_sum) *side_sum += r[i].side; }
		s = r[n - 1].seq + 1;
	}
	return k;
}

static void test_field_flood(void)
{
	fresh_flash();
	now = 1000;
	make_prov(TKEY, 1);
	uint8_t img[30000];
	uint32_t sz = make_image(img, 0, 20000, 0x000100, 1);
	install_direct(0, img, sz, 1, 1);
	uint8_t b[256];
	cfg_defaults(b, MODE_AUTO);
	CHECK_EQ(cfgs_write(b), FL_OK);
	app_boot(0, RR_POWER, 0);
	hwh.sleep_ops = &w_ops;
	adc[1] = 2520;
	memset(&W, 0, sizeof W);
	struct ev_rec e;
	/* truck awake: doors closed for 5 s (boot recovery retracts), then it goes to sleep: door frames stop,
	 * one node floods 0x634 at 1 kHz */
	W.fl = W.fr = 2; W.t_doors = now + 1; W.t_doors_end = now + 5000;
	W.flood = 1; W.t_flood = now + 5000;
	wrun(5000);
	CHECK_EQ(app.motor.s[0].st, M_RETRACTED);
	uint32_t h0 = ev_head();
	/* the truck sleeps 10 min; then the driver opens the door: door frames resume, flood goes on */
	uint32_t t_open = now + 600000;
	W.fl = 1; W.t_doors = t_open; W.t_doors_end = 0xFFFFFFFFu;
	uint32_t deployed_at = 0, woke_at = 0;
	while (now < t_open + 5000 && !deployed_at) {
		wrun(1);
		if (!woke_at && app.wakes) woke_at = now;
		if (app.motor.s[0].coil == COIL_DEPLOY) deployed_at = now;
	}
	CHECK_EQ(hwh.sleeps_run, 1);                     /* one sleep, no thrash */
	CHECK_EQ(app.sleeps, 1);
	CHECK_EQ(app.wakes, 1);
	CHECK_EQ(W.edge_wakes, 0);                       /* the busy bus disarmed the edge wakes */
	CHECK(W.stops >= 450 && W.stops <= 600);         /* ~1 s RTC polls with a 150 ms listen */
	CHECK_EQ(app.listens, W.stops - 1);
	CHECK(woke_at >= t_open && woke_at - t_open <= 1200);
	CHECK(deployed_at && deployed_at - t_open <= 1500);
	printf("field flood: %u STOP cycles in 10 min, awake %u ms and deploy %u ms after the first door frame\n",
	       W.stops, woke_at - t_open, deployed_at - t_open);
	wrun(4000);                                       /* records are written once the relays are off */
	CHECK_EQ(app.motor.s[0].st, M_DEPLOYED);
	CHECK_EQ(count_ev(h0, EV_SLEEP, NULL), 1);
	CHECK(find_ev(h0, EV_SLEEP, &e) && e.a == 1 && e.b >= APP_SLEEP_IDLE_MS);
	CHECK(find_ev(h0, EV_WAKE, &e) && e.a == WAKE_RTC && (e.b >> 16) <= 300);
	CHECK_EQ(count_ev(h0, EV_WAKE, NULL), 1);
	CHECK_EQ(app.motor.s[0].fault, F_NONE);
	CHECK_EQ(app.motor.s[1].fault, F_NONE);
	CHECK(app_adc_valid());
	/* doors close: retract; the truck sleeps again with a quiet bus (edge wake armed) */
	W.fl = 2;
	wrun(10000);
	CHECK_EQ(app.motor.s[0].st, M_RETRACTED);
	W.flood = 0; W.t_doors_end = now;
	uint32_t e0 = W.edge_wakes, s0 = W.stops;
	/* 2 min quiet, then the flood starts (no doors): one edge wake, then RTC polling; 2 min later a door */
	W.flood = 1; W.t_flood = now + 30000 + 60000 + 120000;
	t_open = W.t_flood + 120000;
	W.fl = 1; W.t_doors = t_open; W.t_doors_end = 0xFFFFFFFFu;
	deployed_at = 0;
	while (now < t_open + 5000 && !deployed_at) {
		wrun(1);
		if (app.motor.s[0].coil == COIL_DEPLOY) deployed_at = now;
	}
	CHECK_EQ(hwh.sleeps_run, 2);
	CHECK_EQ(W.edge_wakes - e0, 1);                  /* the flood's first edge, then edges disarmed */
	CHECK(W.stops - s0 < 160);                       /* ~15 quiet 8 s periods + ~105 busy 1 s polls */
	CHECK(deployed_at && deployed_at - t_open <= 1500);
	printf("quiet then flood: %u STOP cycles, %u edge wake(s), deploy %u ms after the first door frame\n",
	       W.stops - s0, W.edge_wakes - e0, deployed_at - t_open);
	/* SLEEP/WAKE rate limit: door bursts every ~35 s (sleep after 30 s of no door frames each time) */
	W.fl = 2;
	wrun(10000);
	uint32_t h1 = ev_head(), sl0 = app.sleeps, wk0 = app.wakes;
	W.flood = 0;
	W.t_doors_end = now;
	W.burst_base = now; W.burst_n = 10;
	wrun(10 * 36000 + 1000);
	uint32_t ssum = 0, wsum = 0;
	int ns = count_ev(h1, EV_SLEEP, &ssum), nw = count_ev(h1, EV_WAKE, &wsum);
	uint32_t ds = app.sleeps - sl0, dw = app.wakes - wk0;
	CHECK(ds >= 9);
	CHECK(ns <= 7 && nw <= 7);                       /* one per minute: 6 min */
	CHECK(ns + ssum <= ds && ns + ssum + 1 >= ds);   /* counts carried in side (the last ones still pending) */
	CHECK(nw + wsum <= dw && nw + wsum + 1 >= dw);
	printf("rate limit: %u sleeps / %u wakes -> %d SLEEP and %d WAKE records\n", ds, dw, ns, nw);
	/* the same flood with an edge capture that never reports edges: received frames alone disarm the lines */
	W.burst_n = 0; W.no_edges = 1;
	W.t_doors_end = now + 1;
	W.flood = 1; W.t_flood = now + 1;
	uint32_t e1 = W.edge_wakes, sr1 = hwh.sleeps_run;
	t_open = now + 200000;
	W.fl = 2; W.t_doors = t_open; W.t_doors_end = 0xFFFFFFFFu;
	wrun(201000);
	CHECK_EQ(hwh.sleeps_run - sr1, 1);
	CHECK(W.edge_wakes - e1 <= 1);
	W.no_edges = 0;
	/* a frame stamped after app.now (interrupt between the main loop's clock read and its use) */
	wrun(1000);                                       /* doors continuous again (closed) */
	uint32_t k0 = app.now;
	door_frame(2, 2, 2, 2);
	app.doors.st[0].last_ms = k0 + 3;
	app.can.last_ms = k0 + 3;
	CHECK_EQ(doors_rule_val(&app.doors, k0, 0), DOOR_CLOSED);
	CHECK(!app_sleep_ok());
	hwh.sleep_ops = NULL;
	adc[1] = 5;
}

/* Wake timeline: flood while the truck sleeps, then other nodes wake (0x100, 0x200), then 0x245 */
static void test_timeline(void)
{
	fresh_flash();
	now = 1000;
	make_prov(TKEY, 1);
	uint8_t img[30000];
	uint32_t sz = make_image(img, 0, 20000, 0x000100, 1);
	install_direct(0, img, sz, 1, 1);
	uint8_t b[256];
	cfg_defaults(b, MODE_AUTO);
	b[CO_OPTIONS] = CFG_OPT_NO_SLEEP;
	cfg_seal(b);
	CHECK_EQ(cfgs_write(b), FL_OK);
	app_boot(0, RR_POWER, 0);
	adc[1] = 2520;
	memset(&W, 0, sizeof W);
	W.fl = W.fr = 2; W.t_doors = now + 1; W.t_doors_end = now + 5000;
	W.flood = 1; W.t_flood = now + 5000;
	wrun(5000);
	wrun(60000);                                     /* truck asleep: flood only */
	CHECK(!app.tl.saved[0].valid);                   /* the flood's start is no timeline (no door frame) */
	uint32_t h0 = ev_head(), T = now + 1000;
	W.x_id[0] = 0x100; W.x_t[0] = T;
	W.x_id[1] = 0x200; W.x_t[1] = T + 300;
	W.fl = 1; W.t_doors = T + 800; W.t_doors_end = 0xFFFFFFFFu;
	wrun(5000);
	const struct timeline *tl = &app.tl.saved[0];
	CHECK(tl->valid);
	CHECK_EQ(tl->trigger, TL_TRIG_FRAME);
	CHECK(tl->n >= 3);
	CHECK_EQ(tl->e[0].id, 0x100); CHECK_EQ(tl->e[0].dt, 0); CHECK_EQ(tl->e[0].data[1], 0xA5);
	CHECK_EQ(tl->e[1].id, 0x200); CHECK_EQ(tl->e[1].dt, 300);
	CHECK_EQ(tl->e[2].id, 0x245); CHECK_EQ(tl->e[2].dt, 800);
	int flood_seen = 0;
	for (int i = 0; i < tl->n; i++) flood_seen |= tl->e[i].id == 0x634;
	CHECK(!flood_seen);
	CHECK_EQ(tl->door_acc_dt, 800);
	CHECK_EQ(tl->door_valid_dt, 900);                /* first frame after a gap: debounced (second frame) */
	CHECK_EQ(tl->door_vals >> 6, DOOR_OPEN);
	struct ev_rec e;
	wrun(4000);
	CHECK(find_ev(h0, EV_TIMELINE, &e) && e.side == tl->n && e.a == 900 && (e.b & 0xFF) == TL_TRIG_FRAME &&
	      (e.b >> 16) == 800);
	CHECK(find_ev(h0, EV_TIMELINE_ID, &e));
	CHECK_EQ(count_ev(h0, EV_TIMELINE_ID, NULL), tl->n < 8 ? tl->n : 8);
	login();
	CHECK(req(T_WAKE_TIMELINE, (uint8_t[]){ 0, 0 }, 2));
	CHECK_EQ(cl.r_payload[1], 1);
	CHECK_EQ(cl.r_payload[3], tl->n);
	CHECK_EQ(rd16(cl.r_payload + 10), 900);
	CHECK_EQ(cl.r_payload[15], tl->n < 9 ? tl->n : 9);
	CHECK_EQ(cl.r_len, 16 + 13 * cl.r_payload[15]);
	CHECK_EQ(rd16(cl.r_payload + 16 + 13), 0x200);
	CHECK_EQ(rd16(cl.r_payload + 16 + 13 + 2), 300);
	CHECK(req(T_WAKE_TIMELINE, (uint8_t[]){ 1, 0 }, 2));
	CHECK_EQ(cl.r_payload[1], 0);                    /* no older one yet */
	CHECK(!req(T_WAKE_TIMELINE, (uint8_t[]){ 2, 0 }, 2) || cl.r_type != (T_WAKE_TIMELINE | 0x80));
	/* the truck sleeps again (doors and the other nodes stop) and the box too; a node wakes with an edge */
	W.fl = 2;
	wrun(10000);                                     /* door closed: board in */
	CHECK_EQ(app.motor.s[0].st, M_RETRACTED);
	app.cfg[CO_OPTIONS] = 0;
	app.options = 0;
	hwh.sleep_ops = &w_ops;
	W.x_id[0] = W.x_id[1] = 0;
	W.t_doors_end = now;
	W.flood = 0;
	T = now + 120000;
	W.x_id[2] = 0x300; W.x_t[2] = T;
	W.fl = 1; W.t_doors = T + 500; W.t_doors_end = 0xFFFFFFFFu;
	wrun(130000);
	tl = &app.tl.saved[0];
	if (getenv("TLDBG")) printf("sleeps_run %u trig %u t0-T %d edge %u stops %u\n", hwh.sleeps_run, tl->trigger, (int)(tl->t0 - T), W.edge_wakes, W.stops);
	CHECK(app.tl.saved[1].valid);
	CHECK(tl->trigger == TL_TRIG_PA0 || tl->trigger == TL_TRIG_CAN_EDGE);
	CHECK(tl->t0 == T);
	CHECK(tl->door_acc_dt >= 500 && tl->door_acc_dt <= 1700);
	printf("timeline: awake box 0x100@0 0x200@300 0x245@800; asleep box edge start, door frame at %u ms\n",
	       tl->door_acc_dt);
	hwh.sleep_ops = NULL;
	adc[1] = 5;
}

/* 0x245 frame with an explicit counter; bad_csum corrupts the checksum */
static void door_frame_raw(uint8_t ctr, uint8_t field, int bad_csum)
{
	uint8_t d[8] = { 0, (uint8_t)(ctr & 0x0F), field, 0, 0, 0, 0, 0 };
	uint8_t buf[9] = { 0x45, 0x02 };
	memcpy(buf + 2, d + 1, 7);
	d[0] = (uint8_t)(crc8(0x1D, 0, buf, 9) ^ (bad_csum ? 0x5A : 0));
	app_can_frame(now, 0x245, 8, d);
}

/* Field wake 1.0.5 (truck): 0x245 arrives 298 ms after the wake but with every door field 0 until 1698 ms.
 * 1.0.6: the raw door frames with the decoder's verdict, the changes on the watched IDs, the event summary,
 * the readout, and the decoder taking the first valid value at once (deploy at 1698 ms, not 1798). */
static void test_timeline_raw(void)
{
	fresh_flash();
	now = 1000;
	make_prov(TKEY, 1);
	uint8_t img[30000];
	uint32_t sz = make_image(img, 0, 20000, 0x000100, 1);
	install_direct(0, img, sz, 1, 1);
	uint8_t b[256];
	cfg_defaults(b, MODE_AUTO);
	b[CO_OPTIONS] = CFG_OPT_NO_SLEEP;
	cfg_seal(b);
	CHECK_EQ(cfgs_write(b), FL_OK);
	app_boot(0, RR_POWER, 0);
	adc[1] = 2520;
	doors_for(3000, 2, 2);
	run(20000);                                      /* truck asleep, bus silent */
	CHECK_EQ(app.motor.s[1].st, M_RETRACTED);
	uint32_t h0 = ev_head(), T = now;
	uint8_t ctr = 3;
	int k = 0, deployed_at = -1;
	uint8_t d54f[8] = { 1, 2, 3, 4, 5, 6, 7, 8 }, d140[8] = { 0x40 };
	for (uint32_t t = 0; t < 4000; t++) {
		if (t == 0) app_can_frame(now, 0x54F, 8, d54f);
		if (t == 28) app_can_frame(now, 0x541, 2, (uint8_t[]){ 0xAA, 0xBB });
		if (t >= 262 && t % 10 == 2) { uint8_t c[8] = { (uint8_t)t, 0x13 }; app_can_frame(now, 0x130, 8, c); }
		if (t >= 270 && t % 20 == 0) app_can_frame(now, 0x140, 8, d140);
		if (t >= 298 && (t - 298) % 100 == 0) {
			if (k == 3) door_frame_raw(ctr++, 0x00, 1);           /* bad checksum */
			else if (k == 5) door_frame_raw((uint8_t)(ctr - 1), 0x00, 0);   /* repeated counter */
			else door_frame_raw(ctr++, k < 14 ? 0x00 : 0x9A, 0);  /* fields 0, then FR open (raw 9a) */
			k++;
		}
		run(1);
		if (deployed_at < 0 && app.motor.s[1].coil == COIL_DEPLOY) deployed_at = (int)(now - T);
	}
	CHECK(deployed_at >= 1698 && deployed_at <= 1710);   /* counter already in step: no debounce wait */
	printf("field wake: door frames from 298 ms, fields 0 until 1698 ms, deploy at %d ms\n", deployed_at);
	const struct timeline *tl = &app.tl.saved[0];
	const struct tl_raw *r = &app.tl.raw_saved;
	CHECK(tl->valid);
	CHECK_EQ(tl->t0, T);
	CHECK_EQ(tl->door_acc_dt, 298);
	CHECK_EQ(tl->door_valid_dt, 1698);
	CHECK_EQ(tl->door_raw, 0x9A);
	CHECK(r->ndf >= 28 && r->ndf <= 30);             /* every door frame until the 3 s window closed */
	CHECK_EQ(r->df[0].dt, 298);
	CHECK_EQ(r->df[0].flags, DF_MATCH | DF_CSUM_OK | DF_CTR_OK | DF_ACCEPTED | DF_GAP_RESET);
	CHECK_EQ(r->df[0].vals, 0);
	CHECK_EQ(r->df[0].data[2], 0);
	CHECK_EQ(r->df[1].flags, DF_MATCH | DF_CSUM_OK | DF_CTR_OK | DF_ACCEPTED);   /* no resync after the gap */
	CHECK_EQ(r->df[3].flags, DF_MATCH);              /* bad checksum */
	CHECK_EQ(r->df[5].flags, DF_MATCH | DF_CSUM_OK); /* repeated counter */
	CHECK_EQ(r->df[14].dt, 1698);
	CHECK_EQ(r->df[14].data[2], 0x9A);
	CHECK_EQ(r->df[14].vals, DOOR_CLOSED << 6 | DOOR_OPEN << 4 | DOOR_CLOSED << 2 | DOOR_CLOSED);
	/* watched IDs: first sighting and each change, at most 8 per ID, first 3 s */
	int n54f = 0, n541 = 0, n130 = 0, n140 = 0;
	for (int i = 0; i < r->nch; i++) {
		n54f += r->ch[i].id == 0x54F; n541 += r->ch[i].id == 0x541;
		n130 += r->ch[i].id == 0x130; n140 += r->ch[i].id == 0x140;
		CHECK(r->ch[i].dt < TL_CH_MS);
	}
	CHECK_EQ(n54f, 1); CHECK_EQ(n541, 1); CHECK_EQ(n130, TL_CH_PER_ID); CHECK_EQ(n140, 1);
	CHECK_EQ(r->nch, 3 + TL_CH_PER_ID);
	CHECK_EQ(r->ch[0].id, 0x54F); CHECK_EQ(r->ch[0].dt, 0); CHECK_EQ(r->ch[0].data[7], 8);
	CHECK_EQ(r->ch[1].id, 0x541); CHECK_EQ(r->ch[1].dt, 28); CHECK_EQ(r->ch[1].dlc, 2);
	/* event summary: 14 frames before the valid one: 1 bad checksum, 1 repeated counter, 12 with fields 0 */
	run(4000);
	struct ev_rec e;
	CHECK(find_ev(h0, EV_TIMELINE_DOOR, &e));
	CHECK_EQ(e.side, r->ndf);
	CHECK_EQ(e.a, 12u | 1u << 6 | 1u << 11);
	CHECK_EQ(e.b & 0xFFFF, 298);
	CHECK_EQ((e.b >> 16) & 0xFF, DF_MATCH | DF_CSUM_OK | DF_CTR_OK | DF_ACCEPTED | DF_GAP_RESET);
	CHECK(find_ev(h0, EV_TIMELINE, &e) && e.a == 1698 && (e.b >> 16) == 298);
	/* readout: section 1 door frames, section 2 changes */
	login();
	CHECK(req(T_WAKE_TIMELINE, (uint8_t[]){ 0, 0, 1 }, 3));
	CHECK_EQ(cl.r_payload[3], r->ndf);
	CHECK_EQ(cl.r_payload[15], 9);
	CHECK_EQ(cl.r_len, 16 + 13 * 9);
	CHECK_EQ(rd16(cl.r_payload + 16), 298);
	CHECK_EQ(cl.r_payload[16 + 2], r->df[0].flags);
	CHECK_EQ(cl.r_payload[16 + 13 * 3 + 2], DF_MATCH);
	CHECK(req(T_WAKE_TIMELINE, (uint8_t[]){ 0, 9, 1 }, 3));
	CHECK_EQ(cl.r_payload[14], 9);
	CHECK_EQ(rd16(cl.r_payload + 16 + 13 * 5), 1698);   /* frame 14 */
	CHECK_EQ(cl.r_payload[16 + 13 * 5 + 5 + 2], 0x9A);
	CHECK(req(T_WAKE_TIMELINE, (uint8_t[]){ 0, 0, 2 }, 3));
	CHECK_EQ(cl.r_payload[3], r->nch);
	CHECK_EQ(rd16(cl.r_payload + 16), 0x54F);
	CHECK_EQ(rd16(cl.r_payload + 16 + 13), 0x541);
	CHECK_EQ(rd16(cl.r_payload + 16 + 13 + 2), 28);
	CHECK(req(T_WAKE_TIMELINE, (uint8_t[]){ 1, 0, 1 }, 3));
	CHECK_EQ(cl.r_payload[3], 0);                    /* raw data only for the latest timeline */
	CHECK_EQ(cl.r_len, 16);
	CHECK(!req(T_WAKE_TIMELINE, (uint8_t[]){ 0, 0, 3 }, 3) || cl.r_type != (T_WAKE_TIMELINE | 0x80));
	CHECK(!req(T_WAKE_TIMELINE, (uint8_t[]){ 0, TL_MAX_DF, 1 }, 3) || cl.r_type != (T_WAKE_TIMELINE | 0x80));
	/* a wake whose door fields never become valid is kept (the frames show why) */
	run(20000);
	uint32_t T2 = now;
	app_can_frame(now, 0x54F, 8, d54f);
	for (uint32_t t = 0; t < 12000; t++) {
		if (t >= 300 && t % 100 == 0) door_frame_raw(ctr++, 0x00, 0);
		run(1);
	}
	CHECK_EQ(app.tl.saved[0].t0, T2);
	CHECK_EQ(app.tl.saved[0].door_valid_dt, 0xFFFF);
	CHECK_EQ(app.tl.raw_saved.ndf, TL_MAX_DF);
	CHECK_EQ(app.tl.saved[1].t0, T);
}

/* Shifted ADC scan (field): implausible temperature slot -> data not known good, no weld, chain restarted;
 * after a wake the weld check waits for known-good data and a weld must persist. */
static void test_adc_shift(void)
{
	fresh_flash();
	now = 1000;
	make_prov(TKEY, 1);
	uint8_t img[30000];
	uint32_t sz = make_image(img, 0, 20000, 0x000100, 1);
	install_direct(0, img, sz, 1, 1);
	uint8_t b[256];
	cfg_defaults(b, MODE_AUTO);
	CHECK_EQ(cfgs_write(b), FL_OK);
	app_boot(0, RR_POWER, 0);
	adc[0] = 10; adc[1] = 2760; adc[2] = 10; adc[3] = 1700;
	run(2000);
	CHECK(app_adc_valid());
	CHECK_EQ(app.supply_dv, 138);
	uint8_t r0 = adc_restarts;
	/* the field pattern: every channel reads its neighbour */
	adc[0] = 1686; adc[1] = 2; adc[2] = 2770; adc[3] = 2;
	run(3000);
	CHECK(!app_adc_valid());
	CHECK_EQ(app.motor.s[0].fault, F_NONE);
	CHECK_EQ(app.motor.s[1].fault, F_NONE);
	CHECK_EQ(app.supply_dv, 138);                    /* the last good supply reading is kept */
	CHECK((uint8_t)(adc_restarts - r0) >= 10);        /* restarted, at most every 200 ms */
	CHECK((uint8_t)(adc_restarts - r0) <= 16);
	login();
	CHECK(req(T_STATUS, NULL, 0));
	CHECK_EQ(cl.r_payload[17] & 1, 0);
	/* the restart worked */
	adc[0] = 10; adc[1] = 2760; adc[2] = 10; adc[3] = 1700;
	run(100);
	CHECK(app_adc_valid());
	CHECK(req(T_STATUS, NULL, 0));
	CHECK_EQ(cl.r_payload[17] & 1, 1);
	/* wake: the first samples are not trusted; a short spike is no weld, a lasting one is */
	app_wake_begin(now);
	app_woke(now, WAKE_RTC);
	adc[0] = 1500;
	run(50);
	CHECK(!app_adc_valid());
	run(MOTOR_WELD_HOLD_MS);
	CHECK_EQ(app.motor.s[0].fault, F_NONE);          /* 64 ms to known-good + less than the hold time */
	run(100);
	CHECK_EQ(app.motor.s[0].fault, F_WELD);
	adc[0] = 10;
	adc[1] = 5;
}

/* Rollback is logged once: B newer but bad, running A. */
static void test_rollback_event(void)
{
	fresh_flash();
	now = 5000;
	make_prov(TKEY, 1);
	uint8_t img[30000];
	uint32_t sa = make_image(img, 0, 20000, 0x000100, 1);
	install_direct(0, img, sa, 1, 1);
	uint32_t sb = make_image(img, 1, 20000, 0x000200, 2);
	install_direct(1, img, sb, 2, 0);
	wr16(fsim_ptr(SLOT_B_BASE + SLOT_TRAILER_OFF + TR_BAD), 0);
	for (int boot = 0; boot < 3; boot++) {
		app_boot(0, RR_SOFT, 0);
		run(20);
	}
	struct ev_rec r[7];
	int n = ev_read(0, 7, r), ota = 0;
	for (int i = 0; i < n; i++)
		if (r[i].type == EV_OTA) { ota++; CHECK_EQ(r[i].a, 1); CHECK_EQ(r[i].b, 2); }
	CHECK_EQ(ota, 1);
}

/* A power cut while CONFIRM programs the flag: the flag is either still unconfirmed (and the image keeps
 * its tries) or confirmed; a repeated CONFIRM completes it. */
static void test_confirm_cut(void)
{
	static jmp_buf jb;
	int done = 0;
	for (int rep = 0; rep < 20; rep++) {
		fresh_flash();
		now = 1000;
		make_prov(TKEY, 0);
		uint8_t img[30000];
		uint32_t sa = make_image(img, 0, 20000, 0x000100, 1);
		install_direct(0, img, sa, 1, 0);
		app_boot(0, RR_SOFT, 0);
		run(50);
		login();
		fsim.rng = (unsigned)rep * 77u + 1;
		fsim.cut_jmp = &jb;
		fsim.cut_at = fsim.ops + 1;
		if (!setjmp(jb)) req(T_CONFIRM, NULL, 0);
		fsim.cut_jmp = NULL;
		fsim.cut_at = 0;
		CHECK(fsim.cut_happened);
		uint16_t v = rd16(fsim_ptr(SLOT_A_BASE + SLOT_TRAILER_OFF + TR_CONFIRM));
		struct slot_info si;
		slot_read(0, &si);
		CHECK_EQ(si.confirmed, v == 0);
		CHECK(slot_bootable(&si));
		app_boot(0, RR_POWER, 0);
		run(50);
		login();
		CHECK(req(T_CONFIRM, NULL, 0));
		CHECK_EQ(cl.r_type, 0x91);
		CHECK_EQ(rd16(fsim_ptr(SLOT_A_BASE + SLOT_TRAILER_OFF + TR_CONFIRM)), 0);
		done++;
	}
	printf("CONFIRM power-cut: %d cuts, flag completed by a repeated CONFIRM every time\n", done);
}

int main(int argc, char **argv)
{
	srand(7);
	test_config(argc > 1 ? argv[1] : NULL);
	test_relays();
	test_cfgstore();
	test_cfgstore_sweep();
	test_evlog();
	test_evlog_sweep();
	test_app();
	test_wake_blackbox();
	test_field_flood();
	test_adc_shift();
	test_timeline();
	test_timeline_raw();
	test_rollback_event();
	test_confirm_cut();
	T_END("test_app");
}
