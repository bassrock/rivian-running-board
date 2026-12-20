#include "flash.h"
#include "hal.h"
#include "layout.h"
#include <string.h>

#ifdef HOST
uint32_t fl_floor = APP_FLASH_FLOOR;
uint32_t fl_flag_addr;
#define FLOOR fl_floor
#define FLAG_ADDR fl_flag_addr
#else
#ifndef FL_FLOOR
#error "define FL_FLOOR (lowest writable address) for this image"
#endif
#define FLOOR FL_FLOOR
static uint32_t fl_flag_addr;
#define FLAG_ADDR fl_flag_addr
#endif

uint32_t fl_stat_erase_retries, fl_stat_prog_retries;

void fl_allow_flag(uint32_t addr) { fl_flag_addr = addr; }

static int range_ok(uint32_t addr, size_t n)
{
	if (addr >= FLOOR && addr < FLASH_END_ADDR && n <= FLASH_END_ADDR - addr) return 1;
	/* exactly the confirm flag half-word, nothing else */
	return FLAG_ADDR && addr == FLAG_ADDR && n == 2;
}

int fl_is_blank(uint32_t addr, size_t n)
{
	const uint8_t *p = hal_flash_ptr(addr);
	for (size_t i = 0; i < n; i++)
		if (p[i] != 0xFF) return 0;
	return 1;
}

static void unlock(void)
{
	if (hal_fpec_rd(FPEC_CR) & FCR_LOCK) {
		hal_fpec_wr(FPEC_KEYR, FKEY1);
		hal_fpec_wr(FPEC_KEYR, FKEY2);
	}
}

static void lock(void) { hal_fpec_wr(FPEC_CR, FCR_LOCK); }

/* Wait for BSY to clear; timeout in ms. Returns the error bits of SR (0 = ok), or -1 on timeout. */
static int wait_done(uint32_t timeout_ms)
{
	hal_delay_us(2);   /* GD32: BSY may not be set yet right after STRT / the PG write */
	uint32_t t0 = hal_ms(), spins = 0;
	while (hal_fpec_rd(FPEC_SR) & FSR_BSY) {
		/* hal_ms may stand still while the CPU stalls on flash; bound by spins as well */
		if (hal_ms() - t0 > timeout_ms || ++spins > timeout_ms * 4000u) return -1;
	}
	uint32_t sr = hal_fpec_rd(FPEC_SR);
	hal_fpec_wr(FPEC_SR, FSR_EOP | FSR_PGERR | FSR_WRPRTERR);   /* write 1 to clear */
	return (int)(sr & (FSR_PGERR | FSR_WRPRTERR));
}

int fl_erase_page(uint32_t addr)
{
	if ((addr - FLASH_BASE_ADDR) % PAGE_SIZE) return FL_ERR_ALIGN;
	if (addr < FLOOR || addr >= FLASH_END_ADDR) return FL_ERR_RANGE;
	if (fl_is_blank(addr, PAGE_SIZE)) return FL_OK;
	if (!hal_flash_guard()) return FL_ERR_GUARD;
	int rc = FL_ERR_ERASE;
	unlock();
	for (int attempt = 0; attempt < 3; attempt++) {
		if (attempt) fl_stat_erase_retries++;
		hal_wdt_feed();
		if (wait_done(500) < 0) continue;            /* controller still busy from before */
		hal_fpec_wr(FPEC_CR, FCR_PER);
		hal_fpec_wr(FPEC_AR, addr);
		hal_fpec_wr(FPEC_CR, FCR_PER | FCR_STRT);
		int e = wait_done(500);
		hal_fpec_wr(FPEC_CR, 0);
		if (e == 0 && fl_is_blank(addr, PAGE_SIZE)) { rc = FL_OK; break; }
	}
	lock();
	hal_wdt_feed();
	return rc;
}

static int prog16(uint32_t addr, uint16_t v)
{
	for (int attempt = 0; attempt < 3; attempt++) {
		uint16_t cur = rd16(hal_flash_ptr(addr));
		if (cur == v) return FL_OK;
		if ((cur & v) != v) return FL_ERR_PROG;       /* would need a 0 -> 1 transition */
		if (cur != 0xFFFF && v != 0x0000) return FL_ERR_PROG;  /* FPEC only re-programs to 0x0000 */
		if (attempt) fl_stat_prog_retries++;
		hal_fpec_wr(FPEC_CR, FCR_PG);
		hal_flash_wr16(addr, v);
		wait_done(10);
		hal_fpec_wr(FPEC_CR, 0);
		if (rd16(hal_flash_ptr(addr)) == v) return FL_OK;
		/* loop: retried if it did not take at all, or if the target is 0x0000 (a partly
		 * programmed half-word can only be finished that way); otherwise an error */
	}
	return FL_ERR_PROG;
}

int fl_program(uint32_t addr, const void *src, size_t n)
{
	if ((addr | n) & 1) return FL_ERR_ALIGN;
	if (!range_ok(addr, n)) return FL_ERR_RANGE;
	if (!hal_flash_guard()) return FL_ERR_GUARD;
	const uint8_t *s = src;
	int rc = FL_OK;
	unlock();
	for (size_t i = 0; i < n && rc == FL_OK; i += 2) {
		rc = prog16(addr + (uint32_t)i, rd16(s + i));
		if ((i & 0x3FF) == 0) hal_wdt_feed();
	}
	lock();
	return rc;
}

int fl_program16(uint32_t addr, uint16_t v)
{
	uint8_t b[2];
	wr16(b, v);
	return fl_program(addr, b, 2);
}
