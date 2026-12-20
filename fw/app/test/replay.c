/* Replay a canlog.py capture through door decoding + motor logic and print events. */
#include "../core/doors.h"
#include "../core/motor.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int hex(char c) { return c <= '9' ? c - '0' : (c | 32) - 'a' + 10; }

int main(int argc, char **argv)
{
	if (argc < 2) { fprintf(stderr, "usage: replay capture.log\n"); return 2; }
	FILE *f = fopen(argv[1], "r");
	if (!f) { perror(argv[1]); return 2; }
	struct doors d; doors_default(&d);
	struct motor m; struct motor_cfg c; motor_default_cfg(&c); motor_init(&m, &c);
	char line[256]; double t0 = -1; uint32_t now = 0, last_frame = 0;
	uint8_t prev_side[2] = { 9, 9 }, prev_st[2] = { 9, 9 }, prev_coil[2] = { 9, 9 };
	unsigned long frames = 0;
	while (fgets(line, sizeof line, f)) {
		double ts; char fr[64];
		if (sscanf(line, "%lf %63s", &ts, fr) != 2 || fr[0] != 't') continue;
		if (t0 < 0) t0 = ts;
		uint32_t t = (uint32_t)((ts - t0) * 1000.0) + 1;
		/* advance the 1 ms motor clock up to this frame */
		for (; now < t; now++) {
			struct motor_in in = { .now = now, .can_alive = now - last_frame < c.silent_ms, .supply_dv = 130 };
			for (int s = 0; s < 2; s++) in.door[s] = doors_side(&d, now, s);
			motor_step(&m, &in);
			for (int s = 0; s < 2; s++) {
				const char *nm = s ? "RIGHT" : "LEFT ";
				if (in.door[s] != prev_side[s]) {
					printf("%8.3f %s door %s\n", now / 1000.0, nm,
					       in.door[s] == DOOR_OPEN ? "OPEN" : in.door[s] == DOOR_CLOSED ? "CLOSED" : "invalid");
					prev_side[s] = in.door[s];
				}
				if (m.s[s].st != prev_st[s] || m.s[s].coil != prev_coil[s]) {
					printf("%8.3f %s motor %-10s coil=%d end=%d\n", now / 1000.0, nm,
					       mstate_name(m.s[s].st), m.s[s].coil, m.s[s].last_end);
					prev_st[s] = m.s[s].st; prev_coil[s] = m.s[s].coil;
				}
			}
		}
		unsigned id = 0; for (int i = 1; i <= 3; i++) id = id * 16 + hex(fr[i]);
		uint8_t len = (uint8_t)hex(fr[4]), data[8] = { 0 };
		if (strlen(fr) < (size_t)(5 + 2 * len)) continue;
		for (int i = 0; i < len && i < 8; i++) data[i] = (uint8_t)(hex(fr[5 + 2 * i]) * 16 + hex(fr[6 + 2 * i]));
		doors_feed(&d, now, (uint16_t)id, data, len);
		last_frame = now; frames++;
	}
	printf("frames=%lu\n", frames);
	for (int i = 0; i < d.n; i++)
		printf("rule %d: frames=%u csum_fail=%u ctr_fail=%u\n", i, d.st[i].frames, d.st[i].csum_fail, d.st[i].ctr_fail);
	for (int s = 0; s < 2; s++)
		printf("side %d: runs=%u timeouts=%u\n", s, m.s[s].runs, m.s[s].timeouts);
	return 0;
}
