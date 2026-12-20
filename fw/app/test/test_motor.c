/* Unit tests for the motor state machine safety behaviour. */
#include "../core/motor.h"
#include "../core/doors.h"
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static struct motor m;
static struct motor_cfg cfg;
static struct motor_in in;

static void reset(void)
{
	motor_default_cfg(&cfg); motor_init(&m, &cfg);
	memset(&in, 0, sizeof in);
	in.now = 1000; in.can_alive = true; in.supply_dv = 130;
	in.door[0] = in.door[1] = DOOR_CLOSED;
}
static void run(uint32_t ms) { for (uint32_t i = 0; i < ms; i++) { motor_step(&m, &in); in.now++; } }
static void door(int s, uint8_t v) { in.door[s] = v; }
static void cmd(int s, uint8_t c) { in.cmd[s] = c; run(1); }

static void deploy_retract_cycle(void)
{
	reset(); run(10);
	CHECK(m.s[0].st == M_UNKNOWN && m.s[0].coil == COIL_OFF); /* no move at boot */
	door(0, DOOR_OPEN); run(5);
	CHECK(m.s[0].coil == COIL_DEPLOY);
	run(2600); CHECK(m.s[0].st == M_DEPLOYED && m.s[0].last_end == END_TIMER);
	door(0, DOOR_CLOSED); run(150); CHECK(m.s[0].coil == COIL_OFF); /* 200 ms dead time after every stop */
	run(60); CHECK(m.s[0].coil == COIL_RETRACT);
	run(2600); CHECK(m.s[0].st == M_RETRACTED);
	CHECK(m.s[1].runs == 0); /* other side untouched */
}

static void dwell(void)
{
	reset(); run(10);
	door(0, DOOR_OPEN); run(300); door(0, DOOR_CLOSED); run(10);
	CHECK(m.s[0].coil == COIL_DEPLOY);           /* finishes the deploy */
	run(2300); CHECK(m.s[0].st == M_DEPLOYED);
	run(205); CHECK(m.s[0].coil == COIL_RETRACT); /* dwell long passed; after dead time */
}

static void overcurrent(void)
{
	reset(); run(10);
	door(1, DOOR_OPEN); run(2);
	in.current[1] = 3000; run(500);              /* inrush inside 0.8 s blanking: ignored */
	CHECK(m.s[1].coil == COIL_DEPLOY);
	run(300); in.current[1] = 3000; run(100);    /* > threshold for > 80 ms after blanking */
	CHECK(m.s[1].coil == COIL_OFF && m.s[1].st == M_DEPLOYED && m.s[1].last_end == END_OVERCURRENT);
	in.current[1] = 0;
	/* ISR path */
	reset(); run(10); door(1, DOOR_OPEN); run(900);
	CHECK(!motor_oc_isr(&m, 1, 2500, in.now));
	CHECK(motor_oc_isr(&m, 1, 2500, in.now + 81));
	CHECK(m.s[1].coil == COIL_OFF);
}

static void reverse_dead_time(void)
{
	reset(); run(10);
	door(0, DOOR_OPEN); run(2700); door(0, DOOR_CLOSED); run(1100);
	CHECK(m.s[0].coil == COIL_RETRACT);
	door(0, DOOR_OPEN); run(1);
	CHECK(m.s[0].coil == COIL_OFF && m.s[0].last_end == END_REVERSE);
	run(150); CHECK(m.s[0].coil == COIL_OFF);    /* inside 200 ms dead time */
	run(100); CHECK(m.s[0].coil == COIL_DEPLOY);
}

static void inhibit_and_supply(void)
{
	reset(); run(10);
	door(0, DOOR_OPEN); run(100); CHECK(m.s[0].coil == COIL_DEPLOY);
	in.inhibit = true; run(1); CHECK(m.s[0].coil == COIL_OFF && m.s[0].last_end == END_INHIBIT);
	run(1000); CHECK(m.s[0].coil == COIL_OFF);
	in.inhibit = false;
	reset(); run(10); in.supply_dv = 100;
	door(0, DOOR_OPEN); run(100); CHECK(m.s[0].coil == COIL_OFF); /* undervoltage: no new move */
	in.supply_dv = 130; door(0, DOOR_CLOSED); run(3000); door(0, DOOR_OPEN); run(210);
	CHECK(m.s[0].coil == COIL_DEPLOY);
}

static void can_silent(void)
{
	/* Doors closed when the bus goes away: retract (once). */
	reset(); run(10);
	door(0, DOOR_OPEN); run(2700); CHECK(m.s[0].st == M_DEPLOYED);
	door(0, DOOR_CLOSED); run(1); door(0, DOOR_INVALID); /* last valid = closed... */
	/* (closing starts a normal retract; make the bus die mid-way instead) */
	reset(); run(10); door(0, DOOR_OPEN); run(2700);
	in.can_alive = false; door(0, DOOR_INVALID); run(10);
	CHECK(m.s[0].coil == COIL_OFF);              /* last seen open: stays out */
	run(299000); CHECK(m.s[0].coil == COIL_OFF);
	run(1100); CHECK(m.s[0].coil == COIL_RETRACT); /* after 5 min: retract once */
	run(2700); CHECK(m.s[0].st == M_RETRACTED);
	run(60000); CHECK(m.s[0].runs == 2);          /* no further moves */
	/* manual mode with bus silent */
	reset(); run(10); in.can_alive = false; door(1, DOOR_INVALID);
	m.s[1].st = M_DEPLOYED; m.s[1].last_door = DOOR_CLOSED; run(10);
	CHECK(m.s[1].coil == COIL_RETRACT);
}

static void rate_limit_never_blocks_retract(void)
{
	reset(); cfg.max_moves_per_min = 2; motor_init(&m, &cfg); run(10);
	for (int k = 0; k < 3; k++) { door(0, DOOR_OPEN); run(3000); door(0, DOOR_CLOSED); run(3000); }
	CHECK(m.s[0].st == M_RETRACTED);
	door(0, DOOR_OPEN); run(100); CHECK(m.s[0].coil == COIL_OFF && m.s[0].fault == F_RATE);
}

static void weld(void)
{
	reset(); run(1000);
	in.current[0] = 1500; run(10);
	CHECK(m.s[0].st == M_FAULT && m.s[0].fault == F_WELD);
	in.current[0] = 0; door(0, DOOR_OPEN); run(100);
	CHECK(m.s[0].coil == COIL_OFF);               /* door event does not clear a weld */
	door(0, DOOR_CLOSED); run(10); CHECK(m.s[0].st == M_FAULT); /* nor does closing */
	cmd(0, CMD_RETRACT); run(5); CHECK(m.s[0].coil == COIL_RETRACT); /* a command does */
}

static void manual(void)
{
	reset(); run(10);
	cmd(0, CMD_DEPLOY); CHECK(m.s[0].coil == COIL_DEPLOY);
	run(100); cmd(0, CMD_STOP); CHECK(m.s[0].coil == COIL_OFF && m.s[0].st == M_UNKNOWN);
	cmd(1, CMD_RETRACT); CHECK(m.s[1].coil == COIL_RETRACT);
	cfg.max_run_ms = 9999; motor_init(&m, &cfg); CHECK(m.cfg.max_run_ms == 3500);
}

int main(void)
{
	deploy_retract_cycle(); dwell(); overcurrent(); reverse_dead_time(); inhibit_and_supply();
	can_silent(); rate_limit_never_blocks_retract(); weld(); manual();
	printf(fails ? "%d FAILED\n" : "all motor tests passed\n", fails);
	return fails != 0;
}
