#include "motor.h"
#include "doors.h"
#include <string.h>

#define MAX_RUN_HARD 3500

void motor_default_cfg(struct motor_cfg *c)
{
	*c = (struct motor_cfg){ .dwell_ms = 1000, .max_run_ms = 2600, .oc_counts = 2300, .oc_hold_ms = 80,
		.oc_blank_ms = 800, .dead_ms = 200, .weld_counts = 600, .min_supply_dv = 105,
		.silent_ms = 2000, .silent_open_retract_ms = 1800000, .max_moves_per_min = 20, .auto_enabled = 1 };
}

void motor_clamp_cfg(struct motor_cfg *c)
{
	/* compiled hard limits: configuration can only tighten them */
	if (c->max_run_ms > MAX_RUN_HARD) c->max_run_ms = MAX_RUN_HARD;
	if (c->max_moves_per_min > 24) c->max_moves_per_min = 24;
	if (c->oc_counts > 2300) c->oc_counts = 2300;
	if (c->oc_hold_ms > 80) c->oc_hold_ms = 80;
	if (c->oc_blank_ms > 800) c->oc_blank_ms = 800;
	if (c->dead_ms < 200) c->dead_ms = 200;
	if (c->dwell_ms > 10000) c->dwell_ms = 10000;
}

void motor_init(struct motor *m, const struct motor_cfg *c)
{
	memset(m, 0, sizeof(*m));
	m->cfg = *c;
	motor_clamp_cfg(&m->cfg);
	for (int i = 0; i < 2; i++) { m->s[i].st = M_UNKNOWN; m->s[i].t_stop = 0; }
}

void motor_set_cfg(struct motor *m, const struct motor_cfg *c)
{
	m->cfg = *c;
	motor_clamp_cfg(&m->cfg);
}

void motor_restore(struct motor *m, int side, uint8_t st, uint8_t last_door)
{
	struct side_ctl *s = &m->s[side];
	if ((st != M_DEPLOYED && st != M_RETRACTED) || (last_door != DOOR_OPEN && last_door != DOOR_CLOSED)) return;
	s->st = st;
	s->last_door = last_door;
}

const char *mstate_name(uint8_t st)
{
	static const char *n[] = { "UNKNOWN", "DEPLOYING", "DEPLOYED", "RETRACTING", "RETRACTED", "FAULT" };
	return st <= M_FAULT ? n[st] : "?";
}

static void stop(struct motor *m, struct side_ctl *s, uint32_t now, uint8_t why)
{
	uint8_t dir = s->coil;
	s->coil = COIL_OFF;
	s->t_stop = now;
	s->oc_since = 0;
	s->last_end = why;
	if (why == END_TIMER) s->timeouts++;
	if (why == END_OVERCURRENT) s->overcurrents++;
	if (why == END_TIMER || why == END_OVERCURRENT)
		s->st = dir == COIL_DEPLOY ? M_DEPLOYED : M_RETRACTED;
	else
		s->st = M_UNKNOWN; /* stopped mid-travel */
	(void)m;
}

bool motor_oc_isr(struct motor *m, int side, uint16_t counts, uint32_t now)
{
	struct side_ctl *s = &m->s[side];
	if (s->coil == COIL_OFF) return false;
	if (counts > s->peak) s->peak = counts;
	if (now - s->t_start < m->cfg.oc_blank_ms || counts <= m->cfg.oc_counts) { s->oc_since = 0; return false; }
	if (!s->oc_since) { s->oc_since = now ? now : 1; return false; }
	if (now - s->oc_since >= m->cfg.oc_hold_ms) { stop(m, s, now, END_OVERCURRENT); return true; }
	return false;
}

static bool rate_ok(const struct motor *m, const struct side_ctl *s, uint32_t now)
{
	int n = 0;
	for (int i = 0; i < 24; i++)
		if (s->moves[i] && now - s->moves[i] < 60000) n++;
	return n < m->cfg.max_moves_per_min;
}

static bool try_start(struct motor *m, struct side_ctl *s, const struct motor_in *in, uint8_t dir, uint8_t cause)
{
	if (in->inhibit) return false;
	if (in->now - s->t_stop < m->cfg.dead_ms && s->runs) { s->pending = dir; s->pending_cause = cause; return false; }
	if (in->supply_dv < m->cfg.min_supply_dv) return false;
	if (dir == COIL_DEPLOY && !rate_ok(m, s, in->now)) { s->fault = F_RATE; return false; }
	s->pending = COIL_OFF;
	s->cause = cause;
	s->coil = dir;
	s->t_start = in->now;
	s->oc_since = 0;
	s->peak = 0;
	s->runs++;
	if (dir == COIL_DEPLOY) { s->moves[s->mi] = in->now ? in->now : 1; s->mi = (uint8_t)((s->mi + 1) % 24); }
	s->st = dir == COIL_DEPLOY ? M_DEPLOYING : M_RETRACTING;
	if (dir == COIL_DEPLOY) s->t_deployed = in->now;
	if (s->fault == F_RATE) s->fault = F_NONE;
	return true;
}

static void step_side(struct motor *m, struct motor_in *in, int i)
{
	struct side_ctl *s = &m->s[i];
	const struct motor_cfg *c = &m->cfg;
	uint32_t now = in->now;
	uint8_t door = in->door[i];
	uint8_t cmd = in->cmd[i];
	in->cmd[i] = CMD_NONE;
	bool autoable = c->auto_enabled && in->can_alive;
	/* An event is a change between two valid readings. While the side is UNKNOWN (fresh boot or reset, no
	 * remembered end stop), the first valid reading is an event too, as stock: open deploys, closed retracts. */
	bool first = door != DOOR_INVALID && s->last_door == DOOR_INVALID && s->st == M_UNKNOWN;
	bool event = first || (door != DOOR_INVALID && s->last_door != DOOR_INVALID && door != s->last_door);

	/* Commands and door events clear a latched fault (except a weld, which needs a command). */
	if (s->st == M_FAULT) {
		if (cmd == CMD_DEPLOY || cmd == CMD_RETRACT || (event && s->fault != F_WELD)) {
			s->st = M_UNKNOWN; s->fault = F_NONE;
		}
	}

	if (s->coil != COIL_OFF) {
		uint32_t el = now - s->t_start;
		if (in->inhibit) stop(m, s, now, END_INHIBIT);
		else if (cmd == CMD_STOP) stop(m, s, now, END_STOP);
		else if (el >= c->max_run_ms) stop(m, s, now, END_TIMER);
		else if (!in->adc_bad && motor_oc_isr(m, i, in->current[i], now)) { /* stopped */ }
		else if ((cmd == CMD_DEPLOY && s->coil == COIL_RETRACT) ||
			 (autoable && door == DOOR_OPEN && s->coil == COIL_RETRACT)) {
			stop(m, s, now, END_REVERSE); s->pending = COIL_DEPLOY; s->pending_cause = CAUSE_REVERSE;
		} else if (cmd == CMD_RETRACT && s->coil == COIL_DEPLOY) {
			stop(m, s, now, END_REVERSE); s->pending = COIL_RETRACT; s->pending_cause = CAUSE_REVERSE;
		}
	} else if (s->st != M_FAULT) {
		/* Weld check: current with both coils off, after the motor had time to coast. */
		bool over = !in->adc_bad && now - s->t_stop > 500 && in->current[i] > c->weld_counts;
		if (!over) s->weld_since = 0;
		else if (!s->weld_since) s->weld_since = now ? now : 1;
		if (over && now - s->weld_since >= MOTOR_WELD_HOLD_MS) {
			s->st = M_FAULT; s->fault = F_WELD; s->pending = COIL_OFF; s->weld_since = 0;
		} else if (over) {
			/* a weld candidate: no new move until it clears or latches */
		} else {
			uint8_t want = COIL_OFF, cause = CAUSE_DOOR;
			uint8_t dcause = first ? CAUSE_BOOT : CAUSE_DOOR;
			if (cmd == CMD_DEPLOY) { want = COIL_DEPLOY; cause = CAUSE_CMD; }
			else if (cmd == CMD_RETRACT) { want = COIL_RETRACT; cause = CAUSE_CMD; }
			else if (cmd == CMD_STOP) s->pending = COIL_OFF;
			else if (s->pending) { want = s->pending; cause = s->pending_cause; }
			else if (autoable) {
				if (door == DOOR_OPEN && !in->no_deploy &&
				    (s->st == M_RETRACTED || (event && s->st != M_DEPLOYED))) {
					want = COIL_DEPLOY; cause = dcause;
				} else if (in->force_retract && s->st == M_DEPLOYED) {
					want = COIL_RETRACT; cause = CAUSE_SPEED;
				} else if (door == DOOR_CLOSED && s->st == M_DEPLOYED && now - s->t_deployed >= c->dwell_ms &&
					 now - s->t_notclosed >= c->retract_delay_ms) {
					want = COIL_RETRACT;
				} else if (door == DOOR_CLOSED && event && s->st == M_UNKNOWN) {
					want = COIL_RETRACT; cause = dcause;
				}
			} else if (c->auto_enabled && !in->can_alive && !s->silent_handled) {
				/* CAN silent. Doors last seen closed (or none seen): fail stowed now. A door last seen open
				 * (someone may be getting in): stay out until valid frames show it closed, or retract after the
				 * long fallback (silent_open_retract_ms, 0 = never). */
				if (!s->silent_since) s->silent_since = now ? now : 1;
				cause = CAUSE_SILENT;
				if (s->last_door == DOOR_OPEN) {
					if (c->silent_open_retract_ms && now - s->silent_since >= c->silent_open_retract_ms)
						want = COIL_RETRACT;
				} else if (s->st != M_RETRACTED) {
					want = COIL_RETRACT;
				} else {
					s->silent_handled = 1;
				}
			}
			if (want != COIL_OFF && try_start(m, s, in, want, cause) && !in->can_alive && cmd == CMD_NONE)
				s->silent_handled = 1;
		}
	}
	if (in->can_alive) { s->silent_handled = 0; s->silent_since = 0; }
	if (door != DOOR_INVALID) s->last_door = door;
	if (door != DOOR_CLOSED) s->t_notclosed = now;
}

void motor_step(struct motor *m, struct motor_in *in)
{
	step_side(m, in, 0);
	step_side(m, in, 1);
}
