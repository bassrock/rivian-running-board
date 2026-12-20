#include "flashsim.h"
#include "../common/hal.h"
#include "../common/layout.h"
#include <stdio.h>
#include <string.h>

struct flashsim fsim;

void fsim_reset(void)
{
	memset(&fsim, 0, sizeof fsim);
	memset(fsim.mem, 0xFF, sizeof fsim.mem);
	fsim.locked = 1;
	fsim.cr = FCR_LOCK;
	fsim.erase_busy_polls = 3;
	fsim.rng = 12345;
}

void fsim_load(const char *path)
{
	FILE *f = fopen(path, "rb");
	if (!f) return;
	size_t n = fread(fsim.mem, 1, sizeof fsim.mem, f);
	(void)n;
	fclose(f);
}

void fsim_save(const char *path)
{
	FILE *f = fopen(path, "wb");
	if (!f) return;
	fwrite(fsim.mem, 1, sizeof fsim.mem, f);
	fclose(f);
}

static unsigned rnd(void) { fsim.rng = fsim.rng * 1103515245u + 12345u; return fsim.rng >> 16; }

uint8_t *fsim_ptr(uint32_t addr)
{
	static uint8_t dummy[4];
	if (addr < FLASH_BASE_ADDR || addr >= FLASH_END_ADDR) return dummy;
	return &fsim.mem[addr - FLASH_BASE_ADDR];
}

const uint8_t *hal_flash_ptr(uint32_t addr) { return fsim_ptr(addr); }

static void power_cut(void)
{
	fsim.cut_happened = 1;
	fsim.cut_at = 0;
	fsim.cr = FCR_LOCK; fsim.locked = 1; fsim.sr = 0; fsim.busy_polls = 0; fsim.pending_erase = 0;
	if (fsim.cut_jmp) longjmp(*fsim.cut_jmp, 1);
}

static int op_begin(char kind)
{
	fsim.ops++;
	if (fsim.oplog && fsim.ops < fsim.oplog_cap) fsim.oplog[fsim.ops] = (uint8_t)kind;
	return fsim.cut_at && fsim.ops == fsim.cut_at;
}

static void do_erase(uint32_t addr, int cut)
{
	uint8_t *p = fsim_ptr(addr & ~(PAGE_SIZE - 1));
	fsim.erases++;
	fsim.ms += 30;
	if (cut) {
		/* unchanged, fully erased, or a random part of the bits set */
		unsigned mode = rnd() % 3;
		if (mode == 1) memset(p, 0xFF, PAGE_SIZE);
		else if (mode == 2) for (int i = 0; i < (int)PAGE_SIZE; i++) p[i] |= (uint8_t)rnd();
		power_cut();
	}
	if (fsim.fail_erases > 0) {
		fsim.fail_erases--;
		for (int i = 0; i < (int)PAGE_SIZE; i += 7) p[i] |= (uint8_t)rnd();   /* incomplete */
		return;
	}
	memset(p, 0xFF, PAGE_SIZE);
}

uint32_t hal_fpec_rd(uint32_t reg)
{
	switch (reg) {
	case FPEC_CR: return fsim.cr;
	case FPEC_AR: return fsim.ar;
	case FPEC_SR:
		if (fsim.pending_erase && !fsim.delayed) return fsim.sr;   /* latency: BSY not set yet */
		if (fsim.busy_polls > 0 && --fsim.busy_polls == 0) {
			if (fsim.pending_erase) { fsim.pending_erase = 0; do_erase(fsim.ar, 0); }
			fsim.sr |= FSR_EOP;
		}
		return fsim.sr | (fsim.busy_polls ? FSR_BSY : 0);
	}
	return 0;
}

void hal_fpec_wr(uint32_t reg, uint32_t v)
{
	switch (reg) {
	case FPEC_KEYR:
		if (fsim.key_state == 0 && v == FKEY1) fsim.key_state = 1;
		else if (fsim.key_state == 1 && v == FKEY2) { fsim.locked = 0; fsim.cr &= ~FCR_LOCK; fsim.key_state = 0; }
		else fsim.key_state = 0;
		break;
	case FPEC_SR:
		fsim.sr &= ~(v & (FSR_EOP | FSR_PGERR | FSR_WRPRTERR));
		break;
	case FPEC_AR:
		fsim.ar = v;
		break;
	case FPEC_CR:
		if (v & FCR_LOCK) { fsim.locked = 1; fsim.cr = FCR_LOCK; break; }
		if (fsim.locked) break;
		if ((v & FCR_STRT) && (v & FCR_PER) && !fsim.busy_polls) {
			int cut = op_begin('E');
			if (cut) do_erase(fsim.ar, 1);
			fsim.cr = v & ~FCR_STRT;
			fsim.busy_polls = fsim.erase_busy_polls;
			fsim.pending_erase = 1;
			fsim.delayed = 0;
			break;
		}
		fsim.cr = v;
		break;
	}
}

void hal_flash_wr16(uint32_t addr, uint16_t v)
{
	if (fsim.locked || !(fsim.cr & FCR_PG) || (addr & 1)) return;
	int cut = op_begin('P');
	uint8_t *p = fsim_ptr(addr);
	uint16_t cur = (uint16_t)(p[0] | p[1] << 8);
	fsim.programs++;
	if (cut) {
		uint16_t part = (uint16_t)(cur & (v | (uint16_t)rnd()));
		p[0] = (uint8_t)part; p[1] = (uint8_t)(part >> 8);
		power_cut();
	}
	if (cur != 0xFFFF && v != 0x0000) { fsim.sr |= FSR_PGERR; fsim.pgerr++; return; }
	cur &= v;
	p[0] = (uint8_t)cur; p[1] = (uint8_t)(cur >> 8);
	fsim.busy_polls = 1;
	fsim.delayed = 0;
}

void hal_delay_us(uint32_t us)
{
	fsim.delayed = 1;
	(void)us;
}
