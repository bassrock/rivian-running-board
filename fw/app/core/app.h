#pragma once
/* Application logic, platform independent (MCU: app/hw/main.c; host: fw/sim). */
#include <stddef.h>
#include <stdint.h>
#include "config.h"
#include "doors.h"
#include "motor.h"
#include "canmon.h"
#include "evlog.h"
#include "../../common/session.h"

#define APP_UNCONFIRMED_REBOOT_MS (5u * 60u * 1000u)
#define APP_HEALTHY_MS            30000u
#define APP_SLEEP_IDLE_MS         30000u
#define APP_SLEEP_BOOT_MS         60000u
#define APP_PB0_INHIBIT_MS        600u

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
	/* main loop state */
	uint32_t now, t_boot, t_last_poll10, t_status, pb0_low_since, sleep_timer_base;
	uint8_t inhibit_pb0, can_alive, prev_can_alive, status_sub, confirmed, healthy_done;
	uint8_t prev_door[DOOR_MAX_RULES], prev_coil[2], prev_fault[2];
	uint32_t move_t0[2];
	uint8_t action;
	uint32_t action_at;
	uint32_t pulse_until;
	/* event queue */
	struct ev_rec evq[24];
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
};
extern struct app app;

void app_init(const struct app_boot *b, uint32_t now);
void app_tick(uint32_t now, const uint16_t adc[4]);          /* 1 kHz, interrupt context */
void app_can_frame(uint32_t now, uint16_t id, uint8_t dlc, const uint8_t *data);  /* interrupt context */
void app_can_overrun(void);
void app_rx(const uint8_t *b, size_t n);
void app_poll(uint32_t now);                                 /* main loop */
int app_sleep_ok(void);                                      /* all sleep conditions hold */
void app_wake_begin(uint32_t now);                           /* out of STOP (also for an RTC listen) */
void app_woke(uint32_t now, uint8_t src);                    /* staying awake; src = enum wake_src */
int app_flash_ok(void);                                      /* the flash write guard */
void app_status(uint8_t out[64]);
/* critical section around the shared motor inputs (platform) */
uint32_t hw_irq_save(void);
void hw_irq_restore(uint32_t s);
