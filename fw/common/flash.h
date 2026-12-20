#pragma once
/*
 * Flash driver, both images (ARCHITECTURE.md section 2 "Flash rules"): one page per erase, 500 ms
 * timeout, blank check after erase, read-back after program, 3 attempts, a short delay after STRT
 * before polling BSY, never mass erase, and an address floor below which nothing is written.
 */
#include <stddef.h>
#include <stdint.h>

enum { FL_OK = 0, FL_ERR_RANGE = -1, FL_ERR_GUARD = -2, FL_ERR_ERASE = -3, FL_ERR_PROG = -4, FL_ERR_ALIGN = -5 };

#ifdef HOST
extern uint32_t fl_floor;          /* the simulator switches it between bootloader and app */
extern uint32_t fl_flag_addr;
#endif
/* App only: the one half-word below the floor it may program (to 0x0000): its own confirm flag. */
void fl_allow_flag(uint32_t addr);

int fl_is_blank(uint32_t addr, size_t n);
int fl_erase_page(uint32_t addr);                 /* page aligned; no-op if already blank */
int fl_program(uint32_t addr, const void *src, size_t n);  /* n even, addr even; bits may only clear */
int fl_program16(uint32_t addr, uint16_t v);
extern uint32_t fl_stat_erase_retries, fl_stat_prog_retries;
