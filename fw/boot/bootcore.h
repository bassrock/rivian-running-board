#pragma once
/* Bootloader DFU mode, platform independent: session + DFU handler + idle timeout.
 * Used by the MCU bootloader (boot/main.c), the simulator and the host tests. */
#include <stddef.h>
#include <stdint.h>
#include "../common/session.h"
#include "../common/frame.h"
#include "dfu.h"

#define DFU_IDLE_MS (5u * 60u * 1000u)

struct bootcore_plat {
	void (*send)(const uint8_t *wire, size_t n);
	size_t (*entropy)(uint8_t out[16]);
	void (*ble_pulse)(void);            /* session idle: PB13 high for 1 s */
};

enum { BC_NONE, BC_BOOT, BC_TIMEOUT };

struct bootcore {
	struct session s;
	struct dfu d;
	struct frx rx;
	const struct bootcore_plat *plat;
	uint32_t last_activity;
	uint8_t reset_reason;
	uint32_t version, git;
	char serial[16];
};
extern struct bootcore bc;

void bc_init(const struct bootcore_plat *plat, uint32_t now, uint8_t reset_reason, uint32_t version, uint32_t git);
void bc_rx(const uint8_t *b, size_t n, uint32_t now);
/* BC_BOOT after an accepted BOOT/REBOOT (caller flushes output, then resets), BC_TIMEOUT after 5 idle minutes. */
int bc_poll(uint32_t now);
