#pragma once
/*
 * Running-board motor control, one state machine per side (ARCHITECTURE.md section 5).
 * Pure logic: inputs are door state, CAN health, ADC current, supply, inhibit, commands and time;
 * output is the requested coil state per side. The pin driver (separate) applies motor-reverse and
 * refuses both coils on.
 */
#include <stdbool.h>
#include <stdint.h>

enum mstate { M_UNKNOWN, M_DEPLOYING, M_DEPLOYED, M_RETRACTING, M_RETRACTED, M_FAULT };
enum coil { COIL_OFF = 0, COIL_DEPLOY = 1, COIL_RETRACT = 2 };
enum mcmd { CMD_NONE, CMD_DEPLOY, CMD_RETRACT, CMD_STOP };
enum mend { END_NONE, END_TIMER, END_OVERCURRENT, END_STOP, END_INHIBIT, END_REVERSE };
enum mfault { F_NONE, F_WELD, F_RATE };
/* Why a move started (event MOVE_START b, PROTOCOL_V2.md section 6). */
enum mcause { CAUSE_DOOR = 0, CAUSE_CMD = 1, CAUSE_SILENT = 2, CAUSE_REVERSE = 3, CAUSE_BOOT = 4, CAUSE_SPEED = 5 };

struct motor_cfg {
	uint16_t dwell_ms;        /* minimum time out before auto retract, default 1000 */
	uint16_t max_run_ms;      /* default 2600, hard limit 3500 */
	uint16_t oc_counts;       /* default 2300 */
	uint16_t oc_hold_ms;      /* default 80 */
	uint16_t oc_blank_ms;     /* default 800 */
	uint16_t dead_ms;         /* default 200 */
	uint16_t weld_counts;     /* current with coils off that means a welded relay, default 600 */
	uint16_t min_supply_dv;   /* no new move below this (decivolts), default 105 */
	uint16_t silent_ms;       /* CAN silent threshold, default 2000 */
	uint32_t silent_open_retract_ms; /* door last seen open when the bus went silent: retract after this
	                                  * long anyway, default 1800000 (30 min); 0 = never */
	uint8_t  max_moves_per_min; /* deploys per minute per side, default 20, max 24; retract is never limited */
	uint8_t  auto_enabled;    /* door-driven moves on (0 = observe only) */
	uint16_t retract_delay_ms; /* auto retract not before this long after the doors closed, default 0 */
};

struct side_ctl {
	uint8_t st, coil, fault, last_end;
	uint8_t pending;          /* queued direction after dead time (enum coil) */
	uint8_t pending_cause, cause; /* enum mcause of the queued move / of the current or last move */
	uint32_t t_start;         /* motor start time */
	uint32_t t_stop;          /* last motor stop time (dead time) */
	uint32_t t_deployed;      /* when the deploy started (for dwell) */
	uint32_t oc_since;        /* first time over threshold, 0 = not over */
	uint32_t weld_since;      /* first time over the weld threshold with the coils off, 0 = not over */
	uint32_t moves[24];       /* recent deploy start times for rate limit */
	uint8_t  mi;
	uint8_t  last_door;       /* last valid door value seen (enum door_val), 0 = none since boot */
	uint8_t  silent_handled;  /* CAN-silent action already done for this outage */
	uint32_t silent_since;
	uint32_t t_notclosed;     /* last time the door input was not CLOSED (retract delay) */
	uint16_t peak;            /* peak current of the current/last run */
	uint32_t runs, timeouts, overcurrents;
};

#define MOTOR_WELD_HOLD_MS 300   /* a weld must show for this long; never latched from a few samples */

struct motor_in {
	uint32_t now;
	uint8_t door[2];          /* enum door_val per side */
	bool can_alive;           /* a frame within silent_ms */
	uint16_t current[2];      /* ADC counts */
	uint16_t supply_dv;
	bool inhibit;             /* PB0 low, observe mode, DFU pending ... */
	uint8_t cmd[2];           /* enum mcmd, consumed */
	bool no_deploy;           /* speed rule: no automatic deploy */
	bool force_retract;       /* speed rule: retract a deployed board */
	bool adc_bad;             /* ADC data not known good (after a start or restart): no current-based decisions */
};

struct motor {
	struct motor_cfg cfg;
	struct side_ctl s[2];
};

void motor_default_cfg(struct motor_cfg *c);
void motor_init(struct motor *m, const struct motor_cfg *c);
void motor_clamp_cfg(struct motor_cfg *c);                 /* apply the compiled hard limits */
void motor_set_cfg(struct motor *m, const struct motor_cfg *c);  /* new config, state kept */
void motor_step(struct motor *m, struct motor_in *in);   /* call every 1 ms (or faster) */
/* Fast over-current check for the 1 kHz ISR; returns true if the side was stopped. */
/* Restore a side after a reset (handoff block): only an end-stop state, with the door value it was reached with. */
void motor_restore(struct motor *m, int side, uint8_t st, uint8_t last_door);
bool motor_oc_isr(struct motor *m, int side, uint16_t counts, uint32_t now);
const char *mstate_name(uint8_t st);
