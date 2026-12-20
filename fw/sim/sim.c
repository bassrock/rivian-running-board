/*
 * Host simulator: the real app logic (app/core), the real bootloader DFU core (boot/bootcore.c), the real
 * flash driver over the NOR flash model, simulated motors and CAN. Protocol on TCP (default 7590) or a pty.
 * Control on TCP 7591 (line commands, see README.md). Documented in fw/sim/README.md.
 */
#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#include "flashsim.h"
#include "hwhost.h"
#include "../app/core/app.h"
#include "../app/core/crc8.h"
#include "../app/core/relay.h"
#include "../boot/bootcore.h"
#include "../common/crc.h"
#include "../common/flash.h"
#include "../common/hal.h"
#include "../common/layout.h"
#include "../common/prov.h"
#include "../common/sha256.h"
#include "../common/slots.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <util.h>
#else
#include <pty.h>
#endif

#define BOOT_VERSION_SIM 0x010000u

/* ------------------------------------------------------------------ state */
static uint32_t sim_ms;               /* device clock */
static int in_boot;                   /* 1 = bootloader DFU mode */
static int running_slot;
static int sleeping;
static uint32_t last_feed_ms, last_feeds;
static int dev_fd = -1, lsock = -1, ctl_l = -1, ctl_fd = -1, pty_fd = -1;
static const char *flash_path;
static int verbose;
static jmp_buf cut_jb;
static uint16_t supply_counts = 2520;  /* 12.6 V */

uint32_t hal_ms(void) { return sim_ms; }
void hal_wdt_feed(void) { hwh.feeds++; }
int hal_flash_guard(void) { return in_boot ? !hwh.pvd_low : app_flash_ok(); }

static void logf_(const char *fmt, ...)
{
	if (!verbose) return;
	va_list ap; va_start(ap, fmt);
	fprintf(stderr, "[%8u] ", sim_ms); vfprintf(stderr, fmt, ap); fputc('\n', stderr);
	va_end(ap);
}

static void dev_write(const uint8_t *p, size_t n)
{
	int fd = pty_fd >= 0 ? pty_fd : dev_fd;
	while (fd >= 0 && n) {
		ssize_t k = write(fd, p, n);
		if (k <= 0) { if (errno == EAGAIN || errno == EINTR) { usleep(1000); continue; } break; }
		p += k; n -= (size_t)k;
	}
}

/* ------------------------------------------------------------------ motors */
struct simmotor { double pos; int dir; };   /* pos 0 retracted .. 1 deployed */
static struct simmotor mot[2];
static double travel_ms = 1800;

static uint16_t motor_current(int s, uint16_t relays)
{
	const struct prov_page *pv = prov_get();
	int rev = pv && pv->motor_reverse;
	uint16_t dep = s ? RLY_PA6 : RLY_PA4, ret = s ? RLY_PA7 : RLY_PA5;
	if (rev) { uint16_t t = dep; dep = ret; ret = t; }
	int dir = (relays & dep) ? 1 : (relays & ret) ? -1 : 0;
	mot[s].dir = dir;
	if (!dir) return (uint16_t)(5 + rand() % 4);
	mot[s].pos += dir / travel_ms;
	int stalled = 0;
	if (mot[s].pos >= 1) { mot[s].pos = 1; stalled = dir > 0; }
	if (mot[s].pos <= 0) { mot[s].pos = 0; stalled = dir < 0; }
	return (uint16_t)(stalled ? 2600 + rand() % 50 : 900 + rand() % 80);
}

/* ------------------------------------------------------------------ CAN sources */
static int can_on = 1, synth_on = 0;
static uint8_t synth_doors[4] = { 2, 2, 2, 2 };
static uint32_t synth_next;
static uint8_t synth_ctr;
struct rframe { uint32_t t; uint16_t id; uint8_t len, d[8]; };
static struct rframe *rf;
static size_t nrf, rpos;
static uint32_t rbase;
static int rloop;

static void can_deliver(uint16_t id, uint8_t len, const uint8_t *d)
{
	if (sleeping) { logf_("CAN activity: wake"); sleeping = 0; hwh.sleep_req = 0; app_wake_begin(sim_ms); app_woke(sim_ms, WAKE_CAN); }
	if (!in_boot) app_can_frame(sim_ms, id, len, d);
}

static void synth_frame(void)
{
	uint8_t d[8] = { 0, (uint8_t)(synth_ctr++ & 0x0F),
			 (uint8_t)(synth_doors[0] << 6 | synth_doors[1] << 4 | synth_doors[2] << 2 | synth_doors[3]), 0, 0, 0, 0, 0 };
	uint8_t buf[9] = { 0x45, 0x02 };
	memcpy(buf + 2, d + 1, 7);
	d[0] = crc8(0x1D, 0, buf, 9);
	can_deliver(0x245, 8, d);
	uint8_t s[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };          /* 0x208 speed 0 */
	can_deliver(0x208, 8, s);
}

static int hexv(char c) { return c <= '9' ? c - '0' : (c | 32) - 'a' + 10; }

static int replay_load(const char *path, int loop)
{
	FILE *f = fopen(path, "r");
	if (!f) return -1;
	free(rf); rf = NULL; nrf = 0;
	size_t cap = 0;
	char line[256]; double t0 = -1;
	while (fgets(line, sizeof line, f)) {
		double ts; char s[64];
		if (sscanf(line, "%lf %63s", &ts, s) != 2 || s[0] != 't') continue;
		if (t0 < 0) t0 = ts;
		struct rframe r = { (uint32_t)((ts - t0) * 1000.0), 0, 0, { 0 } };
		for (int i = 1; i <= 3; i++) r.id = (uint16_t)(r.id * 16 + hexv(s[i]));
		r.len = (uint8_t)hexv(s[4]);
		if (r.len > 8 || strlen(s) < (size_t)(5 + 2 * r.len)) continue;
		for (int i = 0; i < r.len; i++) r.d[i] = (uint8_t)(hexv(s[5 + 2 * i]) * 16 + hexv(s[6 + 2 * i]));
		if (nrf == cap) { cap = cap ? cap * 2 : 65536; rf = realloc(rf, cap * sizeof *rf); }
		rf[nrf++] = r;
	}
	fclose(f);
	rpos = 0; rbase = sim_ms; rloop = loop;
	return (int)nrf;
}

static void can_step(void)
{
	if (!can_on) return;
	if (synth_on && (int32_t)(sim_ms - synth_next) >= 0) { synth_next = sim_ms + 50; synth_frame(); }
	while (rf && rpos < nrf && rbase + rf[rpos].t <= sim_ms) {
		can_deliver(rf[rpos].id, rf[rpos].len, rf[rpos].d);
		if (++rpos == nrf && rloop) { rpos = 0; rbase = sim_ms + 1; }
	}
}

/* ------------------------------------------------------------------ bootloader + reset */
static void b_send(const uint8_t *w, size_t n) { dev_write(w, n); }
static size_t b_entropy(uint8_t o[16]) { wr32(o, (uint32_t)rand()); wr32(o + 4, sim_ms); wr32(o + 8, (uint32_t)rand()); return 12; }
static void b_pulse(void) { hwh.ble_pulses++; logf_("bootloader: BLE pulse (session idle)"); }
static const struct bootcore_plat bplat = { b_send, b_entropy, b_pulse };

static void sim_reset(uint8_t rr)
{
	struct handoff *h = &hwh.handoff;
	if (rr == RR_POWER) memset(h, 0, sizeof *h);
	hwh_reset();
	hwh.send = dev_write;
	sleeping = 0;
	memset(mot, 0, sizeof mot);   /* position is not tracked across resets (it is not on the MCU either) */
	/* bootloader: handoff and crash-loop rules, as boot/main.c */
	if (h->magic != HOFF_MAGIC) { memset(h, 0, sizeof *h); h->magic = HOFF_MAGIC; }
	if (rr == RR_IWDG && h->wdt_resets < 255) h->wdt_resets++;
	h->reset_reason = rr;
	fl_floor = SLOT_A_BASE;
	fl_flag_addr = 0;
	int s = -1;
	if (h->request != 1 && h->wdt_resets < 8) s = boot_decide(h->wdt_resets >= 5);
	if (s < 0) {
		in_boot = 1;
		bc_init(&bplat, sim_ms, rr, BOOT_VERSION_SIM, 0xB0071234u);
		logf_("reset (%u): bootloader DFU mode", rr);
		fprintf(stderr, "sim: bootloader DFU mode (reset reason %u)\n", rr);
		return;
	}
	in_boot = 0;
	running_slot = s;
	struct slot_info si;
	slot_read(s, &si);
	struct app_boot b = { (uint8_t)s, rr, h->wdt_resets, si.version, si.git, BOOT_VERSION_SIM };
	fl_floor = APP_FLASH_FLOOR;
	app_init(&b, sim_ms);
	last_feeds = hwh.feeds; last_feed_ms = sim_ms;
	fprintf(stderr, "sim: app running from slot %c, version %u.%u.%u, %s (reset reason %u)\n", "AB"[s],
		si.version >> 16, (si.version >> 8) & 0xFF, si.version & 0xFF, si.confirmed ? "confirmed" : "unconfirmed", rr);
}

static void dev_rx(const uint8_t *b, size_t n)
{
	if (sleeping) return;    /* BLE module is off while asleep */
	if (in_boot) bc_rx(b, n, sim_ms); else app_rx(b, n);
}

static void tick(void)
{
	sim_ms++;
	can_step();
	if (in_boot) {
		int r = bc_poll(sim_ms);
		if (r == BC_BOOT || r == BC_TIMEOUT) {
			hwh.handoff.request = 0;
			hwh.handoff.wdt_resets = 0;
			sim_reset(RR_SOFT);
		}
		return;
	}
	if (sleeping) return;
	uint16_t adc[4];
	adc[0] = motor_current(0, hwh.relays);
	adc[2] = motor_current(1, hwh.relays);
	adc[1] = supply_counts;
	adc[3] = 1720;
	app_tick(sim_ms, adc);
	app_poll(sim_ms);
	if (hwh.feeds != last_feeds) { last_feeds = hwh.feeds; last_feed_ms = sim_ms; }
	if (sim_ms - last_feed_ms > 1000) { fprintf(stderr, "sim: watchdog reset\n"); sim_reset(RR_IWDG); return; }
	if (hwh.reset_req) { hwh.reset_req = 0; sim_reset(RR_SOFT); return; }
	if (hwh.sleep_req) { sleeping = 1; fprintf(stderr, "sim: STOP mode (sleep); 'wake' or CAN activity wakes\n"); }
}

/* ------------------------------------------------------------------ provisioning (--init) */
static void sim_init_flash(const uint8_t key[16], const char *serial, int reverse, const char *image)
{
	fsim_reset();
	struct prov_page p;
	memset(&p, 0xFF, sizeof p);
	p.magic = PRV_MAGIC; p.version = 1; p.hw_id = HW_ID;
	memcpy(p.key, key, 16);
	memset(p.serial, 0, 16);
	strncpy(p.serial, serial, 16);
	p.motor_reverse = (uint8_t)reverse; p.swap_sides = 0;
	p.stock_runs_l = p.stock_runs_r = p.stock_timeouts_l = p.stock_timeouts_r = 0;
	p.crc32 = crc32_update(0, &p, 1020);
	memcpy(fsim_ptr(PROV_ADDR), &p, sizeof p);
	static uint8_t img[SLOT_IMAGE_MAX];
	uint32_t size = 0;
	if (image) {
		FILE *f = fopen(image, "rb");
		if (!f) { perror(image); exit(2); }
		size = (uint32_t)fread(img, 1, sizeof img, f);
		fclose(f);
	} else {
		/* synthetic image: vectors + descriptor (version 1.0.0), slot A */
		size = 4096;
		memset(img, 0xA5, size);
		wr32(img, SP_MAX); wr32(img + 4, (SLOT_A_BASE + 0x301) | 1);
		struct image_desc d = { DESC_MAGIC, HW_ID, 0, 0, 0x010000, 0x51A0000, size, { 0 } };
		memcpy(img + DESC_OFFSET, &d, sizeof d);
	}
	memcpy(fsim_ptr(SLOT_A_BASE), img, size);
	struct install_rec r = { INST_MAGIC, 1, size, crc32_update(0, img, size), { 0 } };
	hmac_sha256(key, 16, img, size, r.tag);
	memcpy(fsim_ptr(SLOT_A_BASE + SLOT_TRAILER_OFF), &r, sizeof r);
	wr16(fsim_ptr(SLOT_A_BASE + SLOT_TRAILER_OFF + TR_CONFIRM), 0);
	if (!slot_vectors_ok(0, size) || !slot_desc_ok(0, size)) { fprintf(stderr, "sim: image is not a valid slot A image\n"); exit(2); }
}

/* ------------------------------------------------------------------ control port */
static void ctl_reply(const char *fmt, ...)
{
	char b[1024];
	va_list ap; va_start(ap, fmt);
	int n = vsnprintf(b, sizeof b, fmt, ap);
	va_end(ap);
	if (ctl_fd >= 0 && n > 0) { if (write(ctl_fd, b, (size_t)n) < 0) {} }
}

static void ctl_cmd(char *line)
{
	char a[64] = "", b[256] = "";
	int n = sscanf(line, "%63s %255[^\n]", a, b);
	if (n < 1) return;
	if (!strcmp(a, "status")) {
		ctl_reply("ok mode=%s slot=%c sleeping=%d relays=0x%04x pos=%.2f,%.2f state=%u,%u ops=%ld wdt=%u req=%u\n",
			  in_boot ? "boot" : "app", "AB"[running_slot], sleeping, hwh.relays, mot[0].pos, mot[1].pos,
			  in_boot ? 0 : app.motor.s[0].st, in_boot ? 0 : app.motor.s[1].st, fsim.ops,
			  hwh.handoff.wdt_resets, hwh.handoff.request);
	} else if (!strcmp(a, "door")) {
		char v[4][8];
		if (sscanf(b, "%7s %7s %7s %7s", v[0], v[1], v[2], v[3]) != 4) { ctl_reply("err door FL FR RL RR (open|closed)\n"); return; }
		for (int i = 0; i < 4; i++) synth_doors[i] = v[i][0] == 'o' ? 1 : 2;
		synth_on = 1; can_on = 1;
		ctl_reply("ok\n");
	} else if (!strcmp(a, "can")) {
		can_on = strcmp(b, "off") != 0;
		if (!can_on) synth_on = 0;
		ctl_reply("ok can %s\n", can_on ? "on" : "off");
	} else if (!strcmp(a, "replay")) {
		char path[240]; int loop = 0;
		if (sscanf(b, "%239s", path) != 1) { ctl_reply("err replay PATH [loop]\n"); return; }
		loop = strstr(b, " loop") != NULL;
		int k = replay_load(path, loop);
		can_on = 1;
		if (k < 0) ctl_reply("err cannot read %s\n", path); else ctl_reply("ok %d frames\n", k);
	} else if (!strcmp(a, "supply")) {
		supply_counts = (uint16_t)(atoi(b) * 20);
		ctl_reply("ok supply %d dV\n", atoi(b));
	} else if (!strcmp(a, "pb0")) { hwh.pb0 = atoi(b) != 0; ctl_reply("ok\n"); }
	else if (!strcmp(a, "pvd")) { hwh.pvd_low = atoi(b) != 0; ctl_reply("ok\n"); }
	else if (!strcmp(a, "wake")) {
		if (sleeping) { sleeping = 0; hwh.sleep_req = 0; app_wake_begin(sim_ms); app_woke(sim_ms, WAKE_PA0); }
		ctl_reply("ok\n");
	} else if (!strcmp(a, "reset")) { sim_reset(RR_PIN); ctl_reply("ok\n"); }
	else if (!strcmp(a, "powercut")) { sim_reset(RR_POWER); ctl_reply("ok\n"); }
	else if (!strcmp(a, "cut")) {           /* power cut at the Nth next flash operation */
		fsim.cut_at = fsim.ops + (atol(b) > 0 ? atol(b) : 1);
		ctl_reply("ok cut at op %ld\n", fsim.cut_at);
	} else if (!strcmp(a, "save")) { if (flash_path) fsim_save(flash_path); ctl_reply("ok\n"); }
	else if (!strcmp(a, "quit")) { if (flash_path) fsim_save(flash_path); ctl_reply("ok bye\n"); exit(0); }
	else ctl_reply("err unknown command (status door can replay supply pb0 pvd wake reset powercut cut save quit)\n");
}

/* ------------------------------------------------------------------ main loop */
static int listen_on(int port)
{
	int s = socket(AF_INET, SOCK_STREAM, 0), one = 1;
	setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
	struct sockaddr_in a = { 0 };
	a.sin_family = AF_INET; a.sin_port = htons((uint16_t)port); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if (bind(s, (struct sockaddr *)&a, sizeof a) < 0 || listen(s, 1) < 0) { perror("bind"); exit(2); }
	return s;
}

static uint64_t mono_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void on_exit_sig(int sig) { (void)sig; if (flash_path) fsim_save(flash_path); _exit(0); }

static void usage(void)
{
	fprintf(stderr,
		"usage: wtsim [--port 7590] [--ctl 7591] [--pty] [--flash FILE] [--speed N] [-v]\n"
		"             [--init --key HEX32 [--serial S] [--reverse 0|1] [--image app_slotA.bin]]\n"
		"             [--replay CAPTURE.log [--loop]] [--doors]\n");
	exit(2);
}

int main(int argc, char **argv)
{
	int port = 7590, ctl = 7591, use_pty = 0, init = 0, reverse = 1, loop = 0, doors = 0;
	double speed = 1;
	const char *keyhex = NULL, *serial = "WTSIM0000000001", *image = NULL, *replay = NULL;
	for (int i = 1; i < argc; i++) {
		const char *o = argv[i];
#define ARG (i + 1 < argc ? argv[++i] : (usage(), ""))
		if (!strcmp(o, "--port")) port = atoi(ARG);
		else if (!strcmp(o, "--ctl")) ctl = atoi(ARG);
		else if (!strcmp(o, "--pty")) use_pty = 1;
		else if (!strcmp(o, "--flash")) flash_path = ARG;
		else if (!strcmp(o, "--speed")) speed = atof(ARG);
		else if (!strcmp(o, "--init")) init = 1;
		else if (!strcmp(o, "--key")) keyhex = ARG;
		else if (!strcmp(o, "--serial")) serial = ARG;
		else if (!strcmp(o, "--reverse")) reverse = atoi(ARG);
		else if (!strcmp(o, "--image")) image = ARG;
		else if (!strcmp(o, "--replay")) replay = ARG;
		else if (!strcmp(o, "--loop")) loop = 1;
		else if (!strcmp(o, "--doors")) doors = 1;
		else if (!strcmp(o, "-v")) verbose = 1;
		else usage();
	}
	signal(SIGPIPE, SIG_IGN);
	signal(SIGINT, on_exit_sig);
	signal(SIGTERM, on_exit_sig);
	srand((unsigned)time(NULL));
	fsim_reset();
	if (init) {
		uint8_t key[16];
		if (!keyhex || strlen(keyhex) != 32) { fprintf(stderr, "--init needs --key HEX32\n"); return 2; }
		for (int i = 0; i < 16; i++) key[i] = (uint8_t)(hexv(keyhex[2 * i]) * 16 + hexv(keyhex[2 * i + 1]));
		sim_init_flash(key, serial, reverse, image);
		if (flash_path) fsim_save(flash_path);
	} else if (flash_path) {
		fsim_load(flash_path);
	} else {
		fprintf(stderr, "need --flash FILE or --init\n");
		return 2;
	}
	if (use_pty) {
		int slave;
		char name[128];
		if (openpty(&pty_fd, &slave, name, NULL, NULL) < 0) { perror("openpty"); return 2; }
		fcntl(pty_fd, F_SETFL, O_NONBLOCK);
		printf("pty %s\n", name);
	} else {
		lsock = listen_on(port);
	}
	ctl_l = listen_on(ctl);
	printf("wtsim: protocol on %s%d, control on 127.0.0.1:%d\n", use_pty ? "pty (no TCP) " : "127.0.0.1:", use_pty ? 0 : port, ctl);
	fflush(stdout);
	sim_reset(RR_POWER);
	if (replay) replay_load(replay, loop);
	if (doors) { synth_on = 1; }

	uint64_t t0 = mono_ms();
	char cbuf[512]; size_t cn = 0;
	for (;;) {
		struct pollfd pf[4]; int np = 0;
		int i_l = -1, i_d = -1, i_cl = -1, i_c = -1;
		if (lsock >= 0) { i_l = np; pf[np++] = (struct pollfd){ lsock, POLLIN, 0 }; }
		if (dev_fd >= 0 || pty_fd >= 0) { i_d = np; pf[np++] = (struct pollfd){ pty_fd >= 0 ? pty_fd : dev_fd, POLLIN, 0 }; }
		i_cl = np; pf[np++] = (struct pollfd){ ctl_l, POLLIN, 0 };
		if (ctl_fd >= 0) { i_c = np; pf[np++] = (struct pollfd){ ctl_fd, POLLIN, 0 }; }
		poll(pf, (nfds_t)np, 1);
		if (!setjmp(cut_jb)) {
			fsim.cut_jmp = &cut_jb;
			if (i_l >= 0 && (pf[i_l].revents & POLLIN)) {
				int c = accept(lsock, NULL, NULL);
				if (c >= 0) {
					if (dev_fd >= 0) { close(dev_fd); dev_rx((const uint8_t *)"+DISCONNECTED\r\n", 15); }
					int one = 1;
					setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
					dev_fd = c;
					if (sleeping) { close(dev_fd); dev_fd = -1; }       /* module off: no connection */
					else dev_rx((const uint8_t *)"+CONNECTED\r\n", 12);
				}
			}
			if (i_d >= 0 && (pf[i_d].revents & (POLLIN | POLLHUP))) {
				uint8_t b[512];
				ssize_t k = read(pf[i_d].fd, b, sizeof b);
				if (k > 0) dev_rx(b, (size_t)k);
				else if (pty_fd < 0 && (k == 0 || (k < 0 && errno != EAGAIN))) {
					close(dev_fd); dev_fd = -1;
					dev_rx((const uint8_t *)"+DISCONNECTED\r\n", 15);
				}
			}
			if (pf[i_cl].revents & POLLIN) {
				int c = accept(ctl_l, NULL, NULL);
				if (c >= 0) { if (ctl_fd >= 0) close(ctl_fd); ctl_fd = c; cn = 0; }
			}
			if (i_c >= 0 && (pf[i_c].revents & (POLLIN | POLLHUP))) {
				ssize_t k = read(ctl_fd, cbuf + cn, sizeof cbuf - 1 - cn);
				if (k <= 0) { close(ctl_fd); ctl_fd = -1; }
				else {
					cn += (size_t)k;
					char *nl;
					while ((nl = memchr(cbuf, '\n', cn))) {
						*nl = 0;
						ctl_cmd(cbuf);
						size_t used = (size_t)(nl - cbuf) + 1;
						memmove(cbuf, nl + 1, cn - used);
						cn -= used;
					}
					if (cn == sizeof cbuf - 1) cn = 0;
				}
			}
			uint64_t target = (uint64_t)((double)(mono_ms() - t0) * speed);
			int steps = 0;
			while (sim_ms < target && steps++ < 20000) {
				int was_pulse = hwh.ble_on;
				tick();
				/* BLE power pulse or sleep drops the central */
				if ((was_pulse && !hwh.ble_on) || sleeping) {
					if (dev_fd >= 0) { close(dev_fd); dev_fd = -1; }
				}
			}
			if (sim_ms < target && sleeping) sim_ms = (uint32_t)target;   /* asleep: skip time */
		} else {
			fsim.cut_jmp = NULL;
			fsim.cut_at = 0;
			fprintf(stderr, "sim: power cut during a flash operation\n");
			if (dev_fd >= 0) { close(dev_fd); dev_fd = -1; }
			sim_reset(RR_POWER);
		}
	}
}
