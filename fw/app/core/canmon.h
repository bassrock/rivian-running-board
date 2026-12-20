#pragma once
/* CAN bus monitor: census, subscriptions, snapshot ring, health counters (PROTOCOL_V2.md section 6).
 * canmon_frame() runs in the CAN receive interrupt; the readers run in the main loop. */
#include <stddef.h>
#include <stdint.h>

#define CENSUS_MAX 96
#define SUB_MAX 8
#define SNAP_N 256

struct census_ent { uint16_t id; uint8_t dlc; uint8_t data[8]; uint32_t count, last_ms, period_ms; };
struct sub_ent { uint16_t id; uint8_t mask[8]; uint16_t min_ms; uint8_t last[8]; uint8_t have; uint32_t last_sent; };
struct snap_ent { uint32_t t; uint16_t id; uint8_t dlc; uint8_t data[8]; };

struct canmon {
	struct census_ent census[CENSUS_MAX];
	uint8_t n_census;
	uint32_t census_full;
	struct sub_ent sub[SUB_MAX];
	uint8_t n_sub;
	/* subscription record queue (bytes of 0xC2 records) */
	uint8_t q[600];
	uint16_t qh, qt;
	uint32_t q_last_ms;
	uint16_t drops;
	/* snapshot */
	struct snap_ent snap[SNAP_N];
	uint16_t snap_w, snap_count, snap_post, snap_trig_pos;
	uint8_t snap_state;      /* 0 idle, 1 armed (waiting for trigger), 2 done, 3 capturing post-trigger,
	                          * 4 rolling (automatic black box, pre-trigger) */
	uint16_t snap_trigger;
	uint8_t snap_pre;
	uint8_t snap_auto, snap_reason;   /* capture started by canmon_freeze(), with this reason */
	uint16_t snap_post_n;             /* frames captured after the trigger */
	uint32_t snap_trig_t;
	/* health */
	uint32_t frames, last_ms, fps_frames, fps_t0;
	uint16_t fps;
	uint32_t overruns;
	/* token bucket for the subscription stream, bytes */
	uint32_t tokens, tok_ms;
};

void canmon_init(struct canmon *c);
void canmon_frame(struct canmon *c, uint32_t now, uint16_t id, uint8_t dlc, const uint8_t *data);
void canmon_tick(struct canmon *c, uint32_t now);                 /* fps */
int canmon_census(struct canmon *c, uint8_t start, uint8_t *out);  /* CAN_CENSUS response, returns length */
/* CAN_SUBSCRIBE request; returns 0 ok, -1 bad arg */
int canmon_subscribe(struct canmon *c, const uint8_t *p, size_t n, uint32_t now);
void canmon_unsubscribe(struct canmon *c);
/* Build one 0xC2 payload (<= 136 B) if records are queued and the token bucket allows. Returns length or 0. */
int canmon_records(struct canmon *c, uint32_t now, uint8_t *out);
/* Black box: freeze the rolling ring on an anomaly (keeps SNAP_AUTO_POST frames after it, or stops after
 * SNAP_AUTO_POST_MS). Only from the rolling state: a frozen or manual capture is never overwritten.
 * Returns 1 if the trigger took. Main loop; call with the CAN interrupt masked. */
#define SNAP_AUTO_POST 64
#define SNAP_AUTO_POST_MS 2000u
int canmon_freeze(struct canmon *c, uint8_t reason, uint32_t now);
/* CAN_SNAPSHOT; returns response length or -1 bad arg */
int canmon_snapshot(struct canmon *c, const uint8_t *p, size_t n, uint8_t *out, uint32_t now);
