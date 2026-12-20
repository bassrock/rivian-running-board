/*
 * App drivers for the GD32F103 (STM32F103 register compatible). Everything platform-specific lives here;
 * the logic is app/core/app.c (also run by the host tests and the simulator).
 *
 * Interrupts (lower number = higher priority):
 *   0  DMA1 ch1 (ADC scan done, 1 kHz from TIM3 TRGO): app_tick -> motor_step, over-current, relays
 *   1  CAN RX0 (door/speed rule IDs, list filters), CAN RX1 (everything else, census)
 *   2  SysTick (ms), EXTI0/EXTI11/RTC alarm (wake from STOP)
 * The watchdog is fed only from the main loop (app_poll), and only when the 1 kHz tick ran.
 * CAN is receive-only by construction: silent mode, PA12 a GPIO held high, and no transmit code linked
 * (the build fails if a symbol containing "transmit" appears in the ELF).
 */
#include "../core/app.h"
#include "../core/hw.h"
#include "../core/relay.h"
#include "../../common/flash.h"
#include "../../common/hal.h"
#include "../../common/layout.h"
#include "../../common/plat_stm32.h"
#include <libopencm3/stm32/rcc.h>
#include <libopencm3/stm32/gpio.h>
#include <libopencm3/stm32/adc.h>
#include <libopencm3/stm32/dma.h>
#include <libopencm3/stm32/timer.h>
#include <libopencm3/stm32/can.h>
#include <libopencm3/stm32/exti.h>
#include <libopencm3/stm32/pwr.h>
#include <libopencm3/stm32/rtc.h>
#include <libopencm3/stm32/flash.h>
#include <libopencm3/cm3/nvic.h>
#include <libopencm3/cm3/scb.h>
#include <libopencm3/cm3/systick.h>
#include <libopencm3/cm3/cortex.h>
#include <libopencm3/cm3/vector.h>

#ifndef FW_VERSION
#define FW_VERSION 0x010000
#endif
#ifndef GIT_HASH
#define GIT_HASH 0
#endif
#ifndef SLOT
#error "SLOT must be 0 (A) or 1 (B)"
#endif

/* Image descriptor at image offset 0x200 (PROTOCOL_V2.md section 7). size is filled by app/mkdesc.py. */
__attribute__((section(".image_desc"), used))
const struct image_desc image_desc = { DESC_MAGIC, HW_ID, SLOT, 0, FW_VERSION, GIT_HASH, 0, { 0 } };

static volatile uint16_t adc_buf[4];
static uint8_t hse_failed;

/* ------------------------------------------------------------------ clocks */

/* 24 MHz from the 8 MHz crystal (HSE/2 x 6, as stock), or from HSI/2 x 6 if the crystal does not start.
 * Never waits forever. */
static void clock_24mhz(void)
{
	RCC_CR |= RCC_CR_HSION;
	for (uint32_t n = 0; !(RCC_CR & RCC_CR_HSIRDY) && n < 100000; n++) {}
	RCC_CFGR &= ~RCC_CFGR_SW;                       /* SYSCLK = HSI while switching */
	for (uint32_t n = 0; (RCC_CFGR & RCC_CFGR_SWS) && n < 100000; n++) {}
	RCC_CR &= ~RCC_CR_PLLON;
	for (uint32_t n = 0; (RCC_CR & RCC_CR_PLLRDY) && n < 100000; n++) {}
	int hse = 0;
	if (!hse_failed) {
		RCC_CR |= RCC_CR_HSEON;
		for (uint32_t n = 0; n < 200000; n++) if (RCC_CR & RCC_CR_HSERDY) { hse = 1; break; }
		if (!hse) { RCC_CR &= ~RCC_CR_HSEON; hse_failed = 1; }
	}
	FLASH_ACR = FLASH_ACR_PRFTBE | FLASH_ACR_LATENCY_0WS;
	uint32_t cfgr = RCC_CFGR & ~(RCC_CFGR_PLLMUL | RCC_CFGR_PLLSRC | RCC_CFGR_PLLXTPRE | RCC_CFGR_HPRE |
				     RCC_CFGR_PPRE1 | RCC_CFGR_PPRE2 | RCC_CFGR_ADCPRE);
	cfgr |= (RCC_CFGR_PLLMUL_PLL_CLK_MUL6 << RCC_CFGR_PLLMUL_SHIFT) | (RCC_CFGR_ADCPRE_DIV2 << RCC_CFGR_ADCPRE_SHIFT);
	if (hse) cfgr |= RCC_CFGR_PLLSRC | RCC_CFGR_PLLXTPRE;   /* HSE/2 */
	RCC_CFGR = cfgr;                                        /* else HSI/2 */
	RCC_CR |= RCC_CR_PLLON;
	for (uint32_t n = 0; !(RCC_CR & RCC_CR_PLLRDY) && n < 200000; n++) {}
	if (RCC_CR & RCC_CR_PLLRDY) {
		RCC_CFGR = (RCC_CFGR & ~RCC_CFGR_SW) | RCC_CFGR_SW_SYSCLKSEL_PLLCLK;
		for (uint32_t n = 0; (RCC_CFGR & RCC_CFGR_SWS) != (RCC_CFGR_SWS_SYSCLKSEL_PLLCLK << 2) && n < 100000; n++) {}
		plat_cpu_mhz = 24;
	} else {
		plat_cpu_mhz = 8;                                /* stay on HSI; timing derives from plat_cpu_mhz */
	}
	if (hse) RCC_CR |= RCC_CR_CSSON;                     /* clock security system: NMI if HSE fails */
}

/* HSE failure: the hardware already switched to HSI 8 MHz. Rebuild 24 MHz from HSI so timing stays right. */
void nmi_handler(void)
{
	if (RCC_CIR & RCC_CIR_CSSF) {
		RCC_CIR |= RCC_CIR_CSSC;
		hse_failed = 1;
		clock_24mhz();
		plat_systick_1ms();
	}
}

/* ------------------------------------------------------------------ GPIO */

static void gpio_init(void)
{
	RCC_APB2ENR |= RCC_APB2ENR_IOPAEN | RCC_APB2ENR_IOPBEN | RCC_APB2ENR_IOPCEN | RCC_APB2ENR_AFIOEN;
	plat_swd_only();
	/* LEDs PB3 heartbeat, PB4 right door, PB5 left door; low = on */
	GPIOB_BSRR = GPIO3 | GPIO4 | GPIO5;
	gpio_set_mode(GPIOB, GPIO_MODE_OUTPUT_2_MHZ, GPIO_CNF_OUTPUT_PUSHPULL, GPIO3 | GPIO4 | GPIO5);
	/* parked: light-bar power PB8/PB9, RS-485 DE PB12, PB2, PC13, PC14 low */
	GPIOB_BRR = GPIO2 | GPIO8 | GPIO9 | GPIO12;
	gpio_set_mode(GPIOB, GPIO_MODE_OUTPUT_2_MHZ, GPIO_CNF_OUTPUT_PUSHPULL, GPIO2 | GPIO8 | GPIO9 | GPIO12);
	GPIOC_BRR = GPIO13 | GPIO14;
	gpio_set_mode(GPIOC, GPIO_MODE_OUTPUT_2_MHZ, GPIO_CNF_OUTPUT_PUSHPULL, GPIO13 | GPIO14);
	/* inputs: PB0 enable (pull-up), PB14 (pull-down), PA0 wake (floating, as stock) */
	GPIOB_BSRR = GPIO0;
	gpio_set_mode(GPIOB, GPIO_MODE_INPUT, GPIO_CNF_INPUT_PULL_UPDOWN, GPIO0);
	GPIOB_BRR = GPIO14;
	gpio_set_mode(GPIOB, GPIO_MODE_INPUT, GPIO_CNF_INPUT_PULL_UPDOWN, GPIO14);
	gpio_set_mode(GPIOA, GPIO_MODE_INPUT, GPIO_CNF_INPUT_FLOAT, GPIO0);
	/* CAN transceiver standby/silent pin PA8: pull-up, never driven low */
	GPIOA_BSRR = GPIO8;
	gpio_set_mode(GPIOA, GPIO_MODE_INPUT, GPIO_CNF_INPUT_PULL_UPDOWN, GPIO8);
	/* CAN TX PA12: plain GPIO high (recessive), never the alternate function; CAN RX PA11 input */
	GPIOA_BSRR = GPIO12;
	gpio_set_mode(GPIOA, GPIO_MODE_OUTPUT_2_MHZ, GPIO_CNF_OUTPUT_PUSHPULL, GPIO12);
	gpio_set_mode(GPIOA, GPIO_MODE_INPUT, GPIO_CNF_INPUT_FLOAT, GPIO11);
	/* analog inputs PA1 (I left), PA2 (supply), PA3 (I right) */
	gpio_set_mode(GPIOA, GPIO_MODE_INPUT, GPIO_CNF_INPUT_ANALOG, GPIO1 | GPIO2 | GPIO3);
}

/* The single writer of PA4-PA7 and PB15 (mask from relay_pins()). Clear first, then set. */
void hw_relays(uint16_t m)
{
	uint16_t a = m & (RLY_PA4 | RLY_PA5 | RLY_PA6 | RLY_PA7);
	if (((a & RLY_PA4) && (a & RLY_PA5)) || ((a & RLY_PA6) && (a & RLY_PA7))) a = 0;   /* belt and braces */
	GPIOA_BSRR = ((uint32_t)(~a & 0xF0u) << 16) | a;
	if (a && (m & RLY_PB15)) GPIOB_BSRR = GPIO15; else GPIOB_BRR = GPIO15;
}

void hw_leds(int hb, int l, int r)
{
	GPIOB_BSRR = (hb ? (uint32_t)GPIO3 << 16 : GPIO3) | (r ? (uint32_t)GPIO4 << 16 : GPIO4) |
		     (l ? (uint32_t)GPIO5 << 16 : GPIO5);
}

void hw_ble_power(int on) { plat_ble_power(on); plat_uart_tx_pin(on); }
void hw_send(const uint8_t *p, size_t n) { plat_tx_queue(p, n); }
int hw_tx_idle(void) { return plat_tx_idle(); }
int hw_pb0(void) { return (GPIOB_IDR & GPIO0) != 0; }
int hw_pb14(void) { return (GPIOB_IDR & GPIO14) != 0; }
int hw_pvd_low(void) { return plat_pvd_low(); }
void hw_reset(void) { plat_reset(); }
void hw_feed_wdt(void) { plat_iwdg_feed(); }
struct handoff *hw_handoff(void) { return plat_handoff(); }
uint32_t hw_entropy(void) { return STK_CVR ^ (TIM3_CNT << 16) ^ adc_buf[0] ^ ((uint32_t)adc_buf[3] << 8); }
uint32_t hw_irq_save(void) { uint32_t p; __asm__ volatile("mrs %0, primask\n\tcpsid i" : "=r"(p) :: "memory"); return p; }
void hw_irq_restore(uint32_t p) { __asm__ volatile("msr primask, %0" :: "r"(p) : "memory"); }

/* the main loop context may feed during long flash operations (never an ISR) */
void hal_wdt_feed(void) { plat_iwdg_feed(); }
int hal_flash_guard(void) { return app_flash_ok(); }

void sys_tick_handler(void) { plat_ms++; }

/* ------------------------------------------------------------------ ADC: TIM3 TRGO 1 kHz -> scan -> DMA */

/* Field 2026-12-19: after STOP wakes the scan landed one DMA position off (a stale conversion result was
 * moved as soon as DMA was enabled), so every channel read its neighbour. Each start therefore resets the
 * ADC and TIM3 through RCC, clears the DMA flags, and drains DR before DMA is enabled; app_tick() checks the
 * temperature slot and asks for a restart if the order is wrong. */
static void adc_init_once(void)
{
	nvic_disable_irq(NVIC_DMA1_CHANNEL1_IRQ);
	RCC_APB2ENR |= RCC_APB2ENR_ADC1EN;
	RCC_APB1ENR |= RCC_APB1ENR_TIM3EN;
	RCC_AHBENR |= RCC_AHBENR_DMA1EN;
	TIM3_CR1 = 0;
	DMA1_CCR1 = 0;
	DMA1_IFCR = DMA_IFCR_CGIF1 | DMA_IFCR_CTCIF1 | DMA_IFCR_CHTIF1 | DMA_IFCR_CTEIF1;
	RCC_APB2RSTR |= RCC_APB2RSTR_ADC1RST;
	RCC_APB2RSTR &= ~RCC_APB2RSTR_ADC1RST;
	RCC_APB1RSTR |= RCC_APB1RSTR_TIM3RST;
	RCC_APB1RSTR &= ~RCC_APB1RSTR_TIM3RST;
	ADC1_CR2 = 0;
	ADC1_CR1 = ADC_CR1_SCAN;
	/* sample times: 55.5 cycles for the pins, 239.5 for the temperature sensor (needs >= 17 us) */
	ADC1_SMPR2 = (5u << 3) | (5u << 6) | (5u << 9);
	ADC1_SMPR1 = 7u << 18;
	ADC1_SQR1 = (4u - 1) << 20;
	ADC1_SQR3 = 1u | (2u << 5) | (3u << 10) | (16u << 15);
	ADC1_CR2 = ADC_CR2_ADON | ADC_CR2_TSVREFE;
	for (volatile int i = 0; i < 1000; i++) {}
	ADC1_CR2 |= ADC_CR2_RSTCAL;
	for (uint32_t n = 0; (ADC1_CR2 & ADC_CR2_RSTCAL) && n < 100000; n++) {}
	ADC1_CR2 |= ADC_CR2_CAL;
	for (uint32_t n = 0; (ADC1_CR2 & ADC_CR2_CAL) && n < 100000; n++) {}
	(void)ADC1_DR;                                   /* no stale result for the DMA to pick up first */
	ADC1_SR = 0;
	/* DMA1 channel 1, circular, 4 half-words, TC interrupt */
	DMA1_CCR1 = 0;
	DMA1_CPAR1 = (uint32_t)&ADC1_DR;
	DMA1_CMAR1 = (uint32_t)adc_buf;
	DMA1_CNDTR1 = 4;
	DMA1_CCR1 = DMA_CCR_MINC | DMA_CCR_CIRC | DMA_CCR_PSIZE_16BIT | DMA_CCR_MSIZE_16BIT | DMA_CCR_PL_VERY_HIGH |
		    DMA_CCR_TCIE | DMA_CCR_EN;
	ADC1_CR2 |= ADC_CR2_DMA | ADC_CR2_EXTTRIG | ADC_CR2_EXTSEL_TIM3_TRGO;
	/* TIM3: 24 MHz / 24 = 1 MHz, period 1000 -> 1 kHz update -> TRGO */
	TIM3_CR1 = 0;
	TIM3_PSC = plat_cpu_mhz - 1;
	TIM3_ARR = 1000 - 1;
	TIM3_CR2 = TIM_CR2_MMS_UPDATE;
	TIM3_EGR = TIM_EGR_UG;
	TIM3_CR1 = TIM_CR1_CEN;
	nvic_set_priority(NVIC_DMA1_CHANNEL1_IRQ, 0x00);
	nvic_enable_irq(NVIC_DMA1_CHANNEL1_IRQ);
}

static void adc_stop(void)
{
	TIM3_CR1 = 0;
	nvic_disable_irq(NVIC_DMA1_CHANNEL1_IRQ);
	DMA1_CCR1 = 0;
	ADC1_CR2 = 0;
}

/* Bench finding: on this GD32 the TIM3-triggered scan sometimes never starts after a reset (ADC_SR.STRT stays
 * 0 with TIM3 running and the ADC configured), so the 1 kHz tick never runs, the watchdog is never fed and
 * the IWDG resets the chip ~1 s after boot (and an unconfirmed image loses a try). So: start, check that a
 * regular conversion started within ~3 timer periods, else stop and start again. */
uint8_t adc_restarts;
static void adc_init(void)
{
	for (int attempt = 0; attempt < 8; attempt++) {
		adc_init_once();
		uint16_t prev = (uint16_t)TIM3_CNT;
		int wraps = 0;
		for (uint32_t n = 0; n < 2000000 && wraps < 3; n++) {
			uint16_t c = (uint16_t)TIM3_CNT;
			if (c < prev) wraps++;
			prev = c;
		}
		if (ADC1_SR & ADC_SR_STRT) return;
		adc_stop();
		if (adc_restarts < 0xFF) adc_restarts++;
	}
}

/* main loop: the tick stalled for 50 ms although the ADC chain should run: restart it */
void hw_tick_stalled(void)
{
	adc_stop();
	if (adc_restarts < 0xFF) adc_restarts++;
	adc_init();
}

void dma1_channel1_isr(void)
{
	DMA1_IFCR = DMA_IFCR_CGIF1;
	uint16_t a[4] = { adc_buf[0], adc_buf[1], adc_buf[2], adc_buf[3] };
	app_tick(plat_ms, a);
}

/* ------------------------------------------------------------------ CAN: silent receive only */

static const uint16_t can_presc[3] = { 6, 12, 24 };   /* 500k, 250k, 125k at 24 MHz with 8 tq */

static uint8_t can_br, can_n;
static uint16_t can_ids[12];

void hw_can_config(uint8_t br, const uint16_t *ids, int n)
{
	if (br > 2) br = 0;
	if (n > 12) n = 12;
	if (ids != can_ids) { can_br = br; can_n = (uint8_t)n; for (int i = 0; i < n; i++) can_ids[i] = ids[i]; }
	RCC_APB1ENR |= RCC_APB1ENR_CAN1EN;
	nvic_disable_irq(NVIC_USB_LP_CAN_RX0_IRQ);
	nvic_disable_irq(NVIC_CAN_RX1_IRQ);
	CAN_MCR(CAN1) = CAN_MCR_INRQ;                    /* leave sleep, request init */
	for (uint32_t k = 0; !(CAN_MSR(CAN1) & CAN_MSR_INAK) && k < 100000; k++) {}
	/* silent mode: never drives the bus (no ACK, no error frames, no TX). sjw 1, ts1 4, ts2 3. */
	uint32_t presc = can_presc[br] * plat_cpu_mhz / 24u;
	CAN_BTR(CAN1) = CAN_BTR_SILM | (0u << 24) | ((3u - 1) << 20) | ((4u - 1) << 16) | (presc - 1);
	CAN_MCR(CAN1) = CAN_MCR_INRQ | CAN_MCR_ABOM | CAN_MCR_NART;
	/* filters: banks 0..6 32-bit ID list (two IDs each) -> FIFO0; bank 13 mask all -> FIFO1 */
	CAN_FMR(CAN1) |= CAN_FMR_FINIT;
	CAN_FA1R(CAN1) = 0;
	CAN_FS1R(CAN1) = 0x3FFF;
	CAN_FM1R(CAN1) = 0;
	CAN_FFA1R(CAN1) = 1u << 13;
	uint32_t active = 1u << 13;
	if (n > 12) n = 12;
	for (int i = 0; i < n; i += 2) {
		int bank = i / 2;
		uint32_t a = (uint32_t)ids[i] << 21, b = i + 1 < n ? (uint32_t)ids[i + 1] << 21 : a;
		CAN_FiR1(CAN1, bank) = a;
		CAN_FiR2(CAN1, bank) = b;
		CAN_FM1R(CAN1) |= 1u << bank;
		active |= 1u << bank;
	}
	CAN_FiR1(CAN1, 13) = 0;
	CAN_FiR2(CAN1, 13) = 0;
	CAN_FA1R(CAN1) = active;
	CAN_FMR(CAN1) &= ~CAN_FMR_FINIT;
	CAN_IER(CAN1) = CAN_IER_FMPIE0 | CAN_IER_FOVIE0 | CAN_IER_FMPIE1 | CAN_IER_FOVIE1;
	CAN_MCR(CAN1) &= ~CAN_MCR_INRQ;                  /* joins the bus after 11 recessive bits */
	nvic_set_priority(NVIC_USB_LP_CAN_RX0_IRQ, 0x40);
	nvic_set_priority(NVIC_CAN_RX1_IRQ, 0x50);
	nvic_enable_irq(NVIC_USB_LP_CAN_RX0_IRQ);
	nvic_enable_irq(NVIC_CAN_RX1_IRQ);
}

static void can_fifo(int f)
{
	volatile uint32_t *rf = f ? &CAN_RF1R(CAN1) : &CAN_RF0R(CAN1);
	uint32_t mb = f ? CAN_FIFO1 : CAN_FIFO0;
	for (int k = 0; k < 3 && (*rf & 3u); k++) {
		uint32_t ri = CAN_RIxR(CAN1, mb), dt = CAN_RDTxR(CAN1, mb);
		uint32_t lo = CAN_RDLxR(CAN1, mb), hi = CAN_RDHxR(CAN1, mb);
		*rf = CAN_RF0R_RFOM0;                           /* release (same bit in RF1R) */
		if (ri & (CAN_RIxR_IDE | CAN_RIxR_RTR)) continue;   /* standard data frames only */
		uint8_t d[8] = { (uint8_t)lo, (uint8_t)(lo >> 8), (uint8_t)(lo >> 16), (uint8_t)(lo >> 24),
				 (uint8_t)hi, (uint8_t)(hi >> 8), (uint8_t)(hi >> 16), (uint8_t)(hi >> 24) };
		uint8_t dlc = (uint8_t)(dt & 0xF);
		app_can_frame(plat_ms, (uint16_t)(ri >> 21), dlc > 8 ? 8 : dlc, d);
	}
	if (*rf & CAN_RF0R_FOVR0) { *rf = CAN_RF0R_FOVR0; app_can_overrun(); }
	if (*rf & CAN_RF0R_FULL0) *rf = CAN_RF0R_FULL0;
}

void usb_lp_can_rx0_isr(void) { can_fifo(0); }
void can_rx1_isr(void) { can_fifo(1); }

void hw_can_errors(uint8_t *rec, uint8_t *tec, uint8_t *lec)
{
	uint32_t esr = CAN_ESR(CAN1);
	*rec = (uint8_t)(esr >> 24);
	*tec = (uint8_t)(esr >> 16);
	*lec = (uint8_t)((esr >> 4) & 7);
}

/* ------------------------------------------------------------------ sleep (STOP), as stock */

static volatile uint8_t woke_pin, woke_src;

void exti0_isr(void) { EXTI_PR = EXTI0; woke_pin = 1; woke_src = WAKE_PA0; }
void exti15_10_isr(void) { EXTI_PR = EXTI11; woke_pin = 1; woke_src = WAKE_CAN; }
void rtc_alarm_isr(void) { EXTI_PR = EXTI17; RTC_CRL &= ~RTC_CRL_ALRF; }

static void rtc_wait(void) { for (uint32_t n = 0; !(RTC_CRL & RTC_CRL_RTOFF) && n < 100000; n++) {} }

/* RTC on LSI (~40 kHz) with a ~10 Hz tick: alarm every ~8 s to feed the IWDG (12.8 s while asleep). */
static void rtc_init(void)
{
	RCC_APB1ENR |= RCC_APB1ENR_PWREN | RCC_APB1ENR_BKPEN;
	PWR_CR |= PWR_CR_DBP;
	RCC_CSR |= RCC_CSR_LSION;
	for (uint32_t n = 0; !(RCC_CSR & RCC_CSR_LSIRDY) && n < 200000; n++) {}
	if ((RCC_BDCR & (RCC_BDCR_RTCEN | (3u << 8))) != (RCC_BDCR_RTCEN | (2u << 8))) {
		RCC_BDCR |= RCC_BDCR_BDRST;
		RCC_BDCR &= ~RCC_BDCR_BDRST;
		RCC_BDCR = (2u << 8) | RCC_BDCR_RTCEN;           /* LSI */
	}
	RTC_CRL &= ~RTC_CRL_RSF;
	for (uint32_t n = 0; !(RTC_CRL & RTC_CRL_RSF) && n < 200000; n++) {}
	rtc_wait();
	RTC_CRL |= RTC_CRL_CNF;
	RTC_PRLH = 0;
	RTC_PRLL = 4000 - 1;
	RTC_CRL &= ~RTC_CRL_CNF;
	rtc_wait();
}

static uint32_t rtc_cnt(void) { return (uint32_t)RTC_CNTH << 16 | RTC_CNTL; }

static void rtc_alarm_in(uint32_t ticks)
{
	uint32_t a = rtc_cnt() + ticks;
	rtc_wait();
	RTC_CRL |= RTC_CRL_CNF;
	RTC_ALRH = (uint16_t)(a >> 16);
	RTC_ALRL = (uint16_t)a;
	RTC_CRL &= ~(RTC_CRL_CNF | RTC_CRL_ALRF);
	rtc_wait();
}

/* Clocks, tick and CAN back after STOP (STOP leaves HSI as SYSCLK), with a check: SYSCLK must be the PLL
 * again (retried); if the CPU clock changed (crystal lost, PLL failed) everything whose timing derives from
 * it (CAN bit timing, UART baud) is set up again. The CAN cell needs 11 recessive bits to resync, so it
 * receives within a few ms of this; the frame whose first edge woke us is normally lost. */
static void wake_clocks(uint32_t t0)
{
	uint8_t mhz0 = plat_cpu_mhz;
	for (int k = 0; k < 3; k++) {
		clock_24mhz();
		if ((RCC_CFGR & RCC_CFGR_SWS) == (RCC_CFGR_SWS_SYSCLKSEL_PLLCLK << 2)) break;
	}
	plat_ms += (rtc_cnt() - t0) * 100u;
	plat_systick_1ms();
	CAN_MCR(CAN1) &= ~CAN_MCR_SLEEP;
	if (plat_cpu_mhz != mhz0) {
		hw_can_config(can_br, can_ids, can_n);
		plat_uart_init();
	}
}

static void stop_clocks(void)
{
	CAN_MCR(CAN1) |= CAN_MCR_SLEEP;
	STK_CSR &= ~STK_CSR_ENABLE;
}

/* Sleep loop primitives for app_sleep_run() (policy in app.c; ARCHITECTURE.md section 5). PA0 and PA11 (CAN
 * RX) are EXTI lines 0 and 11: armed (IMR + NVIC) as wake sources only when app_sleep_run() asks for them; while
 * listening they are edge detectors only (IMR set, NVIC off, pending bits read afterwards). */
static uint8_t sl_stop(uint32_t period_ms, uint8_t arm)
{
	nvic_disable_irq(NVIC_EXTI0_IRQ);
	nvic_disable_irq(NVIC_EXTI15_10_IRQ);
	stop_clocks();
	woke_pin = 0;
	uint32_t imr = EXTI17 | ((arm & SL_PA0) ? EXTI0 : 0) | ((arm & SL_CAN) ? EXTI11 : 0);
	EXTI_IMR = (EXTI_IMR & ~(EXTI0 | EXTI11 | EXTI17)) | imr;
	EXTI_PR = EXTI0 | EXTI11 | EXTI17;
	nvic_clear_pending_irq(NVIC_EXTI0_IRQ);
	nvic_clear_pending_irq(NVIC_EXTI15_10_IRQ);
	if (arm & SL_PA0) nvic_enable_irq(NVIC_EXTI0_IRQ);
	if (arm & SL_CAN) nvic_enable_irq(NVIC_EXTI15_10_IRQ);
	uint32_t t0 = rtc_cnt();
	uint32_t ticks = period_ms / 100u;
	rtc_alarm_in(ticks ? ticks : 1);
	PWR_CR = (PWR_CR & ~PWR_CR_PDDS) | PWR_CR_LPDS | PWR_CR_CWUF;
	SCB_SCR |= SCB_SCR_SLEEPDEEP;
	__asm__ volatile("wfi");
	SCB_SCR &= ~SCB_SCR_SLEEPDEEP;
	plat_iwdg_feed();
	wake_clocks(t0);
	nvic_disable_irq(NVIC_EXTI0_IRQ);
	nvic_disable_irq(NVIC_EXTI15_10_IRQ);
	app_wake_begin(plat_ms);
	return woke_pin ? woke_src : WAKE_RTC;
}

static uint8_t sl_listen(uint32_t ms, uint32_t door0)
{
	nvic_disable_irq(NVIC_EXTI0_IRQ);
	nvic_disable_irq(NVIC_EXTI15_10_IRQ);
	EXTI_IMR |= EXTI0 | EXTI11;
	EXTI_PR = EXTI0 | EXTI11;
	uint32_t t = plat_ms;
	while (plat_ms - t < ms && app.door_frames == door0) __asm__ volatile("wfi");
	uint32_t pr = EXTI_PR;
	EXTI_PR = EXTI0 | EXTI11;
	EXTI_IMR &= ~(EXTI0 | EXTI11);
	return (uint8_t)(((pr & EXTI0) ? SL_PA0 : 0) | ((pr & EXTI11) ? SL_CAN : 0));
}

static uint32_t sl_ms(void) { return plat_ms; }

static const struct sleep_ops sl_ops = { sl_stop, sl_listen, sl_ms };

/* Sleep: outputs off, ADC stopped, IWDG 12.8 s (fed at every wake), RTC alarm, then the loop in app.c. */
void hw_sleep(void)
{
	hw_relays(0);
	GPIOB_BSRR = ((uint32_t)GPIO3 << 16) | GPIO4 | GPIO5;   /* heartbeat off, door LEDs off */
	hw_ble_power(0);
	adc_stop();
	plat_iwdg_feed();
	plat_iwdg_timeout(1);
	rtc_init();
	AFIO_EXTICR1 &= ~0xFu;                 /* EXTI0 = PA0 */
	AFIO_EXTICR3 &= ~(0xFu << 12);         /* EXTI11 = PA11 */
	EXTI_RTSR = (EXTI_RTSR | EXTI0 | EXTI17) & ~EXTI11;
	EXTI_FTSR = (EXTI_FTSR | EXTI11) & ~(EXTI0 | EXTI17);
	EXTI_PR = EXTI0 | EXTI11 | EXTI17;
	RTC_CRH |= RTC_CRH_ALRIE;
	nvic_enable_irq(NVIC_RTC_ALARM_IRQ);
	uint8_t src = app_sleep_run(&sl_ops);
	/* awake: IWDG 1 s, ADC (full restart; app_tick() checks it), BLE */
	EXTI_IMR &= ~(EXTI0 | EXTI11 | EXTI17);
	nvic_disable_irq(NVIC_EXTI0_IRQ);
	nvic_disable_irq(NVIC_EXTI15_10_IRQ);
	RTC_CRH &= ~RTC_CRH_ALRIE;
	plat_iwdg_feed();
	plat_iwdg_timeout(0);
	adc_init();
	hw_ble_power(1);
	app_woke(plat_ms, src);
}

/* ------------------------------------------------------------------ main */

int main(void)
{
	plat_relays_off();
	SCB_VTOR = (uint32_t)&vector_table;
	clock_24mhz();
	gpio_init();
	plat_systick_1ms();
	nvic_set_priority(NVIC_SYSTICK_IRQ, 0x80);
	/* PVD at 2.9 V: flash writes refused below it */
	RCC_APB1ENR |= RCC_APB1ENR_PWREN;
	PWR_CR = (PWR_CR & ~PWR_CR_PLS_MASK) | PWR_CR_PLS_2V9 | PWR_CR_PVDE;
	plat_iwdg_feed();

	struct handoff *h = plat_handoff();
	struct app_boot b = { SLOT, RR_UNKNOWN, 0, FW_VERSION, GIT_HASH, 0 };
	if (h->magic == HOFF_MAGIC) { b.reset_reason = h->reset_reason; b.wdt_resets = h->wdt_resets; }
	const volatile uint32_t *bi = (const volatile uint32_t *)(BOOT_BASE + DESC_OFFSET);
	if (bi[0] == 0x4C425457u) b.boot_version = bi[1];
	plat_ble_power(1);
	plat_uart_init();
	app_init(&b, plat_ms);
	adc_init();
	cm_enable_interrupts();

	uint8_t buf[64];
	for (;;) {
		size_t n = plat_uart_read(buf, sizeof buf);
		if (n) app_rx(buf, n);
		plat_tx_pump();
		app_poll(plat_ms);
	}
}
