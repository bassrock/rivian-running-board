#pragma once
/* Host implementation of app/core/hw.h: observable state for tests and the simulator. */
#include <stddef.h>
#include <stdint.h>
#include "../common/layout.h"
#include "../app/core/app.h"

struct hwhost {
	uint16_t relays;              /* current RLY_* mask */
	uint16_t relay_hist;          /* OR of every mask seen */
	int both_coils_seen;          /* a side ever had deploy and retract together */
	int leds[3];
	int ble_on;
	int ble_pulses;
	int pb0, pb14, pvd_low;
	int reset_req, sleep_req;
	int tx_busy;
	uint8_t can_bitrate; uint16_t can_ids[16]; int can_nids; int can_configs;
	uint8_t rec, tec, lec;
	uint32_t feeds;
	struct handoff handoff;
	void (*send)(const uint8_t *p, size_t n);
	const struct sleep_ops *sleep_ops;   /* set: hw_sleep() runs app_sleep_run() with these (tests) */
	uint32_t sleeps_run;
};
extern struct hwhost hwh;
void hwh_reset(void);
