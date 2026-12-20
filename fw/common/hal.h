#pragma once
/*
 * The tiny HAL shared by bootloader, app, simulator and host tests.
 * On the MCU these are register accesses (inline); on the host (-DHOST) they are provided by
 * fw/sim/flashsim.c, a model of the STM32F1/GD32 flash controller (FPEC) with NOR semantics.
 */
#include <stdint.h>

/* FPEC register offsets from 0x40022000 */
#define FPEC_KEYR 0x04
#define FPEC_SR   0x0C
#define FPEC_CR   0x10
#define FPEC_AR   0x14
#define FSR_BSY      (1u << 0)
#define FSR_PGERR    (1u << 2)
#define FSR_WRPRTERR (1u << 4)
#define FSR_EOP      (1u << 5)
#define FCR_PG    (1u << 0)
#define FCR_PER   (1u << 1)
#define FCR_STRT  (1u << 6)
#define FCR_LOCK  (1u << 7)
#define FKEY1 0x45670123u
#define FKEY2 0xCDEF89ABu

#ifdef HOST
const uint8_t *hal_flash_ptr(uint32_t addr);
uint32_t hal_fpec_rd(uint32_t reg);
void hal_fpec_wr(uint32_t reg, uint32_t v);
void hal_flash_wr16(uint32_t addr, uint16_t v);
void hal_delay_us(uint32_t us);
#else
static inline const uint8_t *hal_flash_ptr(uint32_t addr) { return (const uint8_t *)addr; }
static inline uint32_t hal_fpec_rd(uint32_t reg) { return *(volatile uint32_t *)(0x40022000u + reg); }
static inline void hal_fpec_wr(uint32_t reg, uint32_t v) { *(volatile uint32_t *)(0x40022000u + reg) = v; }
static inline void hal_flash_wr16(uint32_t addr, uint16_t v) { *(volatile uint16_t *)addr = v; }
void hal_delay_us(uint32_t us);
#endif
/* Provided by each image: monotonic milliseconds, watchdog feed, and the write guard
 * (non-zero = flash writes allowed now: no relay on, supply OK, PVD clear). */
uint32_t hal_ms(void);
void hal_wdt_feed(void);
int hal_flash_guard(void);
