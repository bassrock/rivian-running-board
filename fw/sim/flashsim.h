#pragma once
/*
 * Host model of the GD32F103 flash and its controller (FPEC), used by the host tests and the simulator.
 * NOR rules: erase sets a whole 1 KB page to 0xFF; programming a half-word can only clear bits and the
 * controller refuses (PGERR) to program a half-word that is not 0xFFFF unless the value is 0x0000.
 * Fault injection: power cut at the Nth erase/program (partial effect, then longjmp), erase failures,
 * BSY latency (BSY not yet set when polled without the post-STRT delay).
 */
#include <setjmp.h>
#include <stdint.h>
#include <stddef.h>

struct flashsim {
	uint8_t mem[128 * 1024];
	uint32_t cr, sr, ar;
	int locked, key_state;
	int busy_polls;           /* SR reads that still show BSY */
	int pending_erase;        /* erase executes when BSY clears */
	int delayed;              /* hal_delay_us since STRT/PG */
	long ops;                 /* erase + program operations so far */
	long cut_at;              /* power cut at this op index (0 = never) */
	int cut_happened;
	jmp_buf *cut_jmp;
	int fail_erases;          /* next N erases leave the page partly programmed */
	int erase_busy_polls;     /* BSY duration of an erase, in SR reads */
	long erases, programs, pgerr;
	uint32_t ms;              /* model clock for hal_ms (advanced by delays and ops) */
	unsigned rng;
	int wdt_feeds;
	uint8_t *oplog;          /* optional: 'E' or 'P' per op index */
	long oplog_cap;
};
extern struct flashsim fsim;
void fsim_reset(void);                      /* all 0xFF, locked, no faults */
void fsim_load(const char *path);           /* optional backing file */
void fsim_save(const char *path);
uint8_t *fsim_ptr(uint32_t addr);
