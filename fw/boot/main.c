/*
 * WT1075N bootloader (PROTOCOL_V2.md sections 7-8, ARCHITECTURE.md section 2).
 * HSI 8 MHz only. Relays off first. Boot decision without erasing anything; DFU mode over the BLE UART
 * when no slot is bootable, on request (handoff), or in a crash loop; IWDG started before the jump.
 */
#include "bootcore.h"
#include "../common/flash.h"
#include "../common/hal.h"
#include "../common/layout.h"
#include "../common/plat_stm32.h"
#include "../common/slots.h"
#include <libopencm3/stm32/rcc.h>
#include <libopencm3/stm32/gpio.h>
#include <libopencm3/stm32/adc.h>
#include <libopencm3/stm32/pwr.h>
#include <libopencm3/cm3/scb.h>
#include <libopencm3/cm3/systick.h>
#include <libopencm3/cm3/cortex.h>

#ifndef BOOT_VERSION
#define BOOT_VERSION 0x010000
#endif
#ifndef GIT_HASH
#define GIT_HASH 0
#endif

/* Bootloader info block at 0x08000200 (read by the app for FW_INFO boot_ver): magic 'WTBL', version, git. */
__attribute__((section(".image_desc"), used))
const uint32_t boot_info[8] = { 0x4C425457u, BOOT_VERSION, GIT_HASH, 0, 0, 0, 0, 0 };

void sys_tick_handler(void) { plat_ms++; }
void hal_wdt_feed(void) { plat_iwdg_feed(); }
int hal_flash_guard(void) { return !plat_pvd_low(); }   /* relays are always off in the bootloader */

static void handoff_update(uint8_t rr)
{
	struct handoff *h = plat_handoff();
	if (h->magic != HOFF_MAGIC || rr == RR_POWER) {
		for (int i = 0; i < 16; i++) ((volatile uint8_t *)h)[i] = 0;
		h->magic = HOFF_MAGIC;
	}
	if (rr == RR_IWDG && h->wdt_resets < 255) h->wdt_resets++;
	h->reset_reason = rr;
}

static void __attribute__((noreturn)) jump(int slot)
{
	uint32_t base = slot_base(slot);
	uint32_t sp = *(volatile uint32_t *)base, pc = *(volatile uint32_t *)(base + 4);
	cm_disable_interrupts();
	STK_CSR = 0;
	SCB_ICSR = SCB_ICSR_PENDSTCLR;
	SCB_VTOR = base;
	__asm__ volatile("msr msp, %0\n\tbx %1" : : "r"(sp), "r"(pc) : "memory");
	__builtin_unreachable();
}

/* ---- DFU mode ---- */
static uint32_t pulse_until;

static void send(const uint8_t *w, size_t n) { plat_tx_queue(w, n); }

static size_t entropy(uint8_t o[16])
{
	wr32(o, STK_CVR);
	wr32(o + 4, plat_ms);
	for (int i = 0; i < 4; i++) {
		ADC1_CR2 |= ADC_CR2_SWSTART;
		for (uint32_t n = 0; !(ADC1_SR & ADC_SR_EOC) && n < 10000; n++) {}
		wr16(o + 8 + 2 * i, (uint16_t)ADC1_DR);
	}
	return 16;
}

static void ble_pulse(void)
{
	plat_ble_power(0);
	plat_uart_tx_pin(0);
	pulse_until = plat_ms + 1000;
}

static const struct bootcore_plat plat = { send, entropy, ble_pulse };

static void __attribute__((noreturn)) dfu_mode(uint8_t rr)
{
	struct handoff *h = plat_handoff();
	plat_ble_power(1);
	plat_uart_init();
	/* temperature sensor and PA1/PA3 as noise source for dn */
	RCC_APB2ENR |= RCC_APB2ENR_ADC1EN;
	ADC1_SMPR1 = 0;
	ADC1_SQR3 = 16;
	ADC1_CR2 = ADC_CR2_ADON | ADC_CR2_TSVREFE | ADC_CR2_EXTTRIG | ADC_CR2_EXTSEL_SWSTART;
	/* PB3 heartbeat LED blinks fast in DFU mode */
	gpio_set_mode(GPIOB, GPIO_MODE_OUTPUT_2_MHZ, GPIO_CNF_OUTPUT_PUSHPULL, GPIO3);
	bc_init(&plat, plat_ms, rr, BOOT_VERSION, GIT_HASH);
	uint8_t buf[64];
	uint32_t done_at = 0;
	for (;;) {
		plat_iwdg_feed();
		size_t n = plat_uart_read(buf, sizeof buf);
		if (n) bc_rx(buf, n, plat_ms);
		plat_tx_pump();
		if (pulse_until && (int32_t)(plat_ms - pulse_until) >= 0) {
			pulse_until = 0;
			plat_uart_tx_pin(1);
			plat_ble_power(1);
		}
		if ((plat_ms & 0x7F) < 0x40) GPIOB_BSRR = GPIO3; else GPIOB_BRR = GPIO3;
		int r = bc_poll(plat_ms);
		if (r == BC_TIMEOUT) {
			h->request = 0;
			h->wdt_resets = 0;
			plat_reset();
		}
		if (r == BC_BOOT) {
			/* let the response leave the UART and the module */
			if (!done_at && plat_tx_idle()) done_at = plat_ms;
			if (done_at && plat_ms - done_at > 300) {
				h->request = 0;
				h->wdt_resets = 0;
				plat_reset();
			}
		}
	}
}

int main(void)
{
	plat_relays_off();
	plat_cpu_mhz = 8;
	plat_swd_only();
	uint8_t rr = plat_reset_reason();
	plat_iwdg_start();
	plat_systick_1ms();
	cm_enable_interrupts();
	/* PVD at 2.9 V for the flash guard */
	RCC_APB1ENR |= RCC_APB1ENR_PWREN;
	PWR_CR = (PWR_CR & ~PWR_CR_PLS_MASK) | PWR_CR_PLS_2V9 | PWR_CR_PVDE;
	handoff_update(rr);
	struct handoff *h = plat_handoff();
	if (h->request == 1 || h->wdt_resets >= 8) dfu_mode(rr);
	int s = boot_decide(h->wdt_resets >= 5);
	if (s < 0) dfu_mode(rr);
	plat_iwdg_feed();
	jump(s);
}
