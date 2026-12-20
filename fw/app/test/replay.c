/*
 * Replay the real truck capture (re/can/captures/cap3-live-doors.log, slcan text) through door decoding
 * and the motor state machine, and check the result (ARCHITECTURE.md section 8):
 * FL open for the whole capture, FR six open/close pairs at the DOORS.md times within 300 ms (plus the
 * final open at the end of the capture), RL/RR closed, no checksum or counter failures; then mutations:
 * dropped frames, stuck counter, flipped bits, field values 0 and 3, bus silence.
 * usage: replay capture.log [-v]
 */
#include "../core/doors.h"
#include "../core/motor.h"
#include "../core/crc8.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct fr { uint32_t t; uint16_t id; uint8_t len, d[8]; };
static struct fr *frs;
static size_t nfr;
static int verbose, fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static int hex(char c) { return c <= '9' ? c - '0' : (c | 32) - 'a' + 10; }

static void load(const char *path)
{
	FILE *f = fopen(path, "r");
	if (!f) { perror(path); exit(2); }
	size_t cap = 1 << 19;
	frs = malloc(cap * sizeof *frs);
	char line[256]; double t0 = -1;
	while (fgets(line, sizeof line, f)) {
		double ts; char s[64];
		if (sscanf(line, "%lf %63s", &ts, s) != 2 || s[0] != 't') continue;
		if (t0 < 0) t0 = ts;
		struct fr r = { .t = (uint32_t)((ts - t0) * 1000.0) + 1 };
		for (int i = 1; i <= 3; i++) r.id = (uint16_t)(r.id * 16 + hex(s[i]));
		r.len = (uint8_t)hex(s[4]);
		if (r.len > 8 || strlen(s) < (size_t)(5 + 2 * r.len)) continue;
		for (int i = 0; i < r.len; i++) r.d[i] = (uint8_t)(hex(s[5 + 2 * i]) * 16 + hex(s[6 + 2 * i]));
		if (nfr == cap) { cap *= 2; frs = realloc(frs, cap * sizeof *frs); }
		frs[nfr++] = r;
	}
	fclose(f);
}

enum mut { M_NONE, M_DROP_HALF, M_STUCK_CTR, M_FLIP, M_FR_ZERO, M_FR_THREE, M_SILENCE_20S };
struct trans { uint32_t t; uint8_t v; };
struct result {
	struct trans door[2][64]; int nd[2];
	uint32_t runs[2], csum_fail, ctr_fail;
	uint8_t final_st[2];
};

static void run(int mut, struct result *res)
{
	struct doors d; doors_default(&d);
	struct motor m; struct motor_cfg c; motor_default_cfg(&c); motor_init(&m, &c);
	memset(res, 0, sizeof *res);
	uint8_t prev[2] = { DOOR_INVALID, DOOR_INVALID };
	uint32_t now = 0, last_frame = 0, end = frs[nfr - 1].t + (mut == M_SILENCE_20S ? 1000 : 0);
	size_t i = 0;
	int k245 = 0;
	for (; now < end; now++) {
		while (i < nfr && frs[i].t <= now) {
			struct fr r = frs[i++];
			if (mut == M_SILENCE_20S && r.t > 20000) continue;
			if (r.id == 0x245) {
				k245++;
				if (mut == M_DROP_HALF && (k245 & 1)) continue;
				if (mut == M_STUCK_CTR) r.d[1] = (uint8_t)((r.d[1] & 0xF0) | 3);
				if (mut == M_FLIP && (k245 % 3) == 0) r.d[2] ^= 0x10;
				if (mut == M_FR_ZERO) r.d[2] &= 0xCF;
				if (mut == M_FR_THREE) r.d[2] |= 0x30;
				if (mut == M_STUCK_CTR || mut == M_FR_ZERO || mut == M_FR_THREE) {   /* keep the CRC valid */
					uint8_t b[9] = { 0x45, 0x02 };
					memcpy(b + 2, r.d + 1, (size_t)r.len - 1);
					r.d[0] = crc8(0x1D, 0, b, (size_t)r.len + 1);
				}
			}
			doors_feed(&d, now, r.id, r.d, r.len, NULL);
			last_frame = now;
		}
		struct motor_in in = { .now = now, .can_alive = now - last_frame < c.silent_ms, .supply_dv = 130 };
		for (int s = 0; s < 2; s++) in.door[s] = doors_side(&d, now, (uint8_t)s);
		motor_step(&m, &in);
		for (int s = 0; s < 2; s++) {
			if (in.door[s] != prev[s] && res->nd[s] < 64) {
				res->door[s][res->nd[s]++] = (struct trans){ now, in.door[s] };
				if (verbose) printf("%8.3f %s door %d\n", now / 1000.0, s ? "R" : "L", in.door[s]);
				prev[s] = in.door[s];
			}
		}
	}
	for (int s = 0; s < 2; s++) { res->runs[s] = m.s[s].runs; res->final_st[s] = m.s[s].st; }
	for (int r = 0; r < d.n; r++) { res->csum_fail += d.st[r].csum_fail; res->ctr_fail += d.st[r].ctr_fail; }
}

static int near(uint32_t t, double want_s, uint32_t tol) { long dt = (long)t - (long)(want_s * 1000); return labs(dt) <= (long)tol; }

int main(int argc, char **argv)
{
	if (argc < 2) { fprintf(stderr, "usage: replay capture.log [-v]\n"); return 2; }
	verbose = argc > 2;
	load(argv[1]);
	printf("replay: %zu frames, %.1f s\n", nfr, frs[nfr - 1].t / 1000.0);
	struct result r;
	/* unmodified */
	run(M_NONE, &r);
	CHECK(r.csum_fail == 0 && r.ctr_fail == 0);
	CHECK(r.nd[0] == 1 && r.door[0][0].v == DOOR_OPEN && r.door[0][0].t < 300);   /* FL open throughout */
	/* FR (right side; RR stays closed): DOORS.md open->close times */
	static const double fr_times[][2] = { { 1.0, 4.0 }, { 14.1, 17.3 }, { 24.1, 26.6 }, { 29.0, 31.4 }, { 32.8, 41.1 }, { 41.9, 44.1 } };
	CHECK(r.nd[1] == 14);
	CHECK(r.door[1][0].v == DOOR_CLOSED && r.door[1][0].t < 300);
	for (int k = 0; k < 6 && 1 + 2 * k + 1 < r.nd[1]; k++) {
		struct trans o = r.door[1][1 + 2 * k], c = r.door[1][2 + 2 * k];
		CHECK(o.v == DOOR_OPEN && c.v == DOOR_CLOSED);
		CHECK(near(o.t, fr_times[k][0], 300) && near(c.t, fr_times[k][1], 300));
	}
	CHECK(r.door[1][13].v == DOOR_OPEN && near(r.door[1][13].t, 136.2, 300));  /* opened again at the end */
	CHECK(r.runs[0] == 1);           /* left door already open at boot: the first reading deploys (stock) */
	CHECK(r.final_st[0] == M_DEPLOYED);
	CHECK(r.runs[1] == 14);          /* right: boot retract (first reading closed) + 13 door moves */
	CHECK(r.final_st[1] == M_DEPLOYED);
	/* every other 0x245 frame lost: same decisions (5 Hz is inside the 500 ms timeout) */
	struct result r2;
	run(M_DROP_HALF, &r2);
	CHECK(r2.nd[1] == 14 && r2.runs[1] == 14);
	for (int k = 0; k < r2.nd[1] && k < r.nd[1]; k++) CHECK(near(r2.door[1][k].t, r.door[1][k].t / 1000.0, 300));
	/* stuck counter: frames rejected, doors invalid, nothing moves */
	run(M_STUCK_CTR, &r2);
	if (verbose) printf("stuck: ctr_fail=%u runs=%u/%u\n", r2.ctr_fail, r2.runs[0], r2.runs[1]);
	CHECK(r2.ctr_fail > 4000 && r2.csum_fail == 0 && r2.runs[0] == 0 && r2.runs[1] == 0);
	/* a flipped bit fails the CRC-8 and is ignored */
	run(M_FLIP, &r2);
	CHECK(r2.csum_fail > 300 && r2.runs[1] == 14);
	/* FR field 0 or 3 is invalid: the right side is never "open", never "closed" */
	run(M_FR_ZERO, &r2);
	CHECK(r2.csum_fail == 0 && r2.runs[1] == 0 && r2.nd[1] == 0);
	run(M_FR_THREE, &r2);
	CHECK(r2.csum_fail == 0 && r2.runs[1] == 0 && r2.nd[1] == 0);
	/* silence after 20 s: doors invalid within 500 ms; left (last open) waits 5 min; right was retracted */
	run(M_SILENCE_20S, &r2);
	CHECK(r2.door[0][r2.nd[0] - 1].v == DOOR_INVALID && near(r2.door[0][r2.nd[0] - 1].t, 20.5, 150));
	CHECK(r2.runs[1] == 5);
	CHECK(r2.runs[0] == 1);          /* deployed at boot; last seen open: stays out (30 min fallback) */
	printf(fails ? "replay: %d FAILED\n" : "replay: all checks passed\n", fails);
	free(frs);
	return fails != 0;
}
