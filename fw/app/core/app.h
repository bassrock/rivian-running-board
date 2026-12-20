#pragma once
/* Application logic, platform independent (MCU: app/hw/main.c; host: fw/sim). */
#include <stddef.h>
#include <stdint.h>
#include "config.h"
#include "doors.h"
#include "motor.h"
#include "canmon.h"
#include "evlog.h"
#include "timeline.h"
#include "../../common/session.h"

#define APP_UNCONFIRMED_REBOOT_MS (5u * 60u * 1000u)
#define APP_HEALTHY_MS            30000u
#define APP_SLEEP_IDLE_MS         30000u
#define APP_SLEEP_BOOT_MS         60000u
#define APP_PB0_INHIBIT_MS        600u
#define APP_LOG_RATE_MS           60000u   /* at most one SLEEP and one WAKE record per minute (counts in side) */
/* ADC data are "known good" after this many consecutive scans whose temperature slot is plausible; a scan
 * shifted by one DMA position (field 2026-12-19: currents 1686/2770 with the coils off, supply 0.0 V,
 * 90 C) puts a current there instead. */
#define APP_ADC_GOOD_N            64u
#define APP_ADC_TEMP_MIN          1000u    /* raw counts: about +165 C */
#define APP_ADC_TEMP_MAX          2400u    /* about -110 C */
#define APP_ADC_BAD_RESTART       20u      /* consecutive implausible scans before the chain is restarted */
/* Sleep loop (app_sleep_run) */
#define SLEEP_PROBE_MS            20u      /* edge activity check before the first STOP */
#define SLEEP_QUIET_PERIOD_MS     8000u    /* RTC period while the bus is quiet (edge wake armed) */
#define SLEEP_BUSY_PERIOD_MS      1000u    /* RTC period while the bus carries traffic without door frames */
#define SLEEP_LISTEN_MS           150u     /* listen after an RTC wake (a 10 Hz door frame shows up) */
#define SLEEP_EDGE_LISTEN_MS      300u     /* listen after an edge wake (the truck network starting up) */
enum { SL_PA0 = 1, SL_CAN = 2 };         /* wake lines */

/* What the sleep loop needs from the platform (MCU: app/hw/main.c; host tests: fw/test). */
struct sleep_ops {
	/* STOP until the RTC alarm (period_ms) or an edge on an armed line (SL_* bits); returns with clocks, the
	 * ms tick and CAN restored, after app_wake_begin(); result: enum wake_src (RTC, PA0 or CAN) */
	uint8_t (*stop)(uint32_t period_ms, uint8_t arm);
	/* awake with CAN reception for up to ms, ending early once app.door_frames != door0;
	 * returns the lines (SL_*) that saw edges meanwhile */
	uint8_t (*listen)(uint32_t ms, uint32_t door0);
	uint32_t (*ms)(void);
};

struct app_boot {
	uint8_t running_slot;    /* 0 A, 1 B */
	uint8_t reset_reason;
	uint8_t wdt_resets;
	uint32_t fw_version, git;
	uint32_t boot_version;
};

/* Pending platform action requested by the protocol (after the response has been sent). */
enum app_action { ACT_NONE, ACT_REBOOT, ACT_DFU };

struct app {
	struct app_boot boot;
	const struct prov_page *prov;
	uint8_t motor_reverse, swap_sides;
	uint8_t cfg[CFG_SIZE], staging[CFG_SIZE];
	uint8_t have_cfg, safe_mode, mode, options;
	struct doors doors;
	struct motor motor;
	struct speed_rule speed;
	uint16_t speed_kph_x100;
	uint32_t speed_ms;
	uint8_t speed_seen;
	struct canmon can;
	struct session sess;
	struct frx rx;
	/* shared with the 1 kHz tick (written under hw irq lock) */
	struct motor_in min;
	uint8_t pend_cmd[2];
	uint16_t adc[4];         /* I_L, supply, I_R, temp: raw */
	uint32_t supply_acc, supply_n;
	uint16_t supply_dv;
	int8_t temp_c;
	uint32_t ticks, ticks_seen, t_ticks_seen;
	uint16_t adc_good;        /* consecutive plausible scans (tick) */
	uint8_t adc_bad_n, adc_restart_req;
	uint32_t t_adc_restart;
	volatile uint32_t door_frames;   /* door frames accepted by a rule (checksum and counter good), CAN irq */
	/* main loop state */
	uint32_t now, t_boot, t_last_poll10, t_status, pb0_low_since, sleep_timer_base;
	uint8_t inhibit_pb0, can_alive, prev_can_alive, status_sub, confirmed, healthy_done;
	uint8_t prev_door[DOOR_MAX_RULES], prev_coil[2], prev_fault[2];
	uint32_t move_t0[2];
	uint8_t action;
	uint32_t action_at;
	uint32_t pulse_until;
	/* event queue */
	struct ev_rec evq[32];
	uint8_t evq_n;
	uint32_t ev_dropped;
	uint32_t flash_errors;
	/* diagnostics (black box): BUS_HEALTH extension, PROTOCOL_V2.md section 6 */
	uint32_t sleeps, wakes, silent_eps, longest_silent_ms, silent_t0;
	uint8_t stale_eps[DOOR_MAX_RULES], stale_logged[DOOR_MAX_RULES], last_val[DOOR_MAX_RULES];
	uint32_t stale_since[DOOR_MAX_RULES];
	uint32_t fail_win_t, fail_win_base;
	uint8_t sleep_logged;
	/* wake latency: set at every wake from STOP (app_wake_begin), filled by the CAN interrupt */
	volatile uint8_t wake_armed;
	volatile uint32_t wake_frame_dt, wake_valid_dt;
	uint32_t t_wake;
	uint8_t wake_src, wake_pending;
	/* SLEEP/WAKE log rate limit, sleep loop diagnostics */
	uint32_t t_sleep_log, t_wake_log;
	uint16_t sleeps_unlogged, wakes_unlogged;
	uint8_t sleep_log_any, wake_log_any, sleep_busy;
	uint32_t listens;         /* sleep-loop wakes that went back to STOP (no door frame heard) */
	struct tlrec tl;          /* wake timeline recorder (CAN irq) */
};
extern struct app app;

void app_init(const struct app_boot *b, uint32_t now);
void app_tick(uint32_t now, const uint16_t adc[4]);          /* 1 kHz, interrupt context */
void app_can_frame(uint32_t now, uint16_t id, uint8_t dlc, const uint8_t *data);  /* interrupt context */
void app_can_overrun(void);
void app_rx(const uint8_t *b, size_t n);
void app_poll(uint32_t now);                                 /* main loop */
int app_sleep_ok(void);                                      /* all sleep conditions hold */
uint8_t app_sleep_run(const struct sleep_ops *o);           /* the sleep loop; returns the wake source */
int app_adc_valid(void);
void app_wake_begin(uint32_t now);                           /* out of STOP (also for an RTC listen) */
void app_woke(uint32_t now, uint8_t src);                    /* staying awake; src = enum wake_src */
int app_flash_ok(void);                                      /* the flash write guard */
void app_status(uint8_t out[64]);
/* critical section around the shared motor inputs (platform) */
uint32_t hw_irq_save(void);
void hw_irq_restore(uint32_t s);
