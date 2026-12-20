#pragma once
/* MCU support shared by bootloader and app (GD32F103 / STM32F103 registers). */
#include <stddef.h>
#include <stdint.h>
#include "layout.h"

extern uint32_t plat_cpu_mhz;          /* 8 in the bootloader, 24 in the app */
extern volatile uint32_t plat_ms;      /* incremented by the image's SysTick handler */

void plat_relays_off(void);            /* PA4-PA7, PB15 low as push-pull outputs: first thing on reset */
void plat_swd_only(void);              /* JTAG off, SWD on (frees PB3/PB4) */
uint8_t plat_reset_reason(void);       /* enum reset_reason from RCC_CSR, then clears the flags */
void plat_systick_1ms(void);
void plat_iwdg_start(void);            /* about 1 s */
void plat_iwdg_timeout(int long_s);    /* 0: about 1 s, 1: about 12.8 s (sleep) */
void plat_iwdg_feed(void);
void plat_uart_init(void);             /* USART1 115200 8N1 on PA9/PA10, RX by circular DMA */
void plat_uart_tx_pin(int on);         /* 0: PA9 input pull-down (module off), 1: alternate function */
size_t plat_uart_read(uint8_t *buf, size_t max);
uint32_t plat_uart_overruns(void);
void plat_tx_queue(const uint8_t *p, size_t n);
void plat_tx_pump(void);               /* at most 20 bytes per 30 ms (PROTOCOL_V2 section 1) */
int plat_tx_idle(void);
void plat_ble_power(int on);           /* PB13: 0 = on */
void plat_reset(void) __attribute__((noreturn));   /* relays off, system reset */
static inline struct handoff *plat_handoff(void) { return (struct handoff *)HANDOFF_ADDR; }
int plat_pvd_low(void);                /* PVD output: VDD below 2.9 V */
