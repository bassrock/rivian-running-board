#include "plat_stm32.h"
#include "hal.h"
#include <libopencm3/stm32/rcc.h>
#include <libopencm3/stm32/gpio.h>
#include <libopencm3/stm32/usart.h>
#include <libopencm3/stm32/dma.h>
#include <libopencm3/stm32/iwdg.h>
#include <libopencm3/stm32/pwr.h>
#include <libopencm3/cm3/scb.h>
#include <libopencm3/cm3/systick.h>
#include <libopencm3/cm3/cortex.h>

uint32_t plat_cpu_mhz = 8;
volatile uint32_t plat_ms;

void plat_relays_off(void)
{
	RCC_APB2ENR |= RCC_APB2ENR_IOPAEN | RCC_APB2ENR_IOPBEN | RCC_APB2ENR_AFIOEN;
	GPIOA_BRR = GPIO4 | GPIO5 | GPIO6 | GPIO7;
	GPIOB_BRR = GPIO15;
	gpio_set_mode(GPIOA, GPIO_MODE_OUTPUT_2_MHZ, GPIO_CNF_OUTPUT_PUSHPULL, GPIO4 | GPIO5 | GPIO6 | GPIO7);
	gpio_set_mode(GPIOB, GPIO_MODE_OUTPUT_2_MHZ, GPIO_CNF_OUTPUT_PUSHPULL, GPIO15);
}

void plat_swd_only(void)
{
	AFIO_MAPR = (AFIO_MAPR & ~AFIO_MAPR_SWJ_MASK) | AFIO_MAPR_SWJ_CFG_JTAG_OFF_SW_ON;
}

uint8_t plat_reset_reason(void)
{
	uint32_t c = RCC_CSR;
	RCC_CSR |= RCC_CSR_RMVF;
	if (c & RCC_CSR_LPWRRSTF) return RR_LOWPOWER;
	if (c & RCC_CSR_WWDGRSTF) return RR_WWDG;
	if (c & RCC_CSR_IWDGRSTF) return RR_IWDG;
	if (c & RCC_CSR_SFTRSTF) return RR_SOFT;
	if (c & RCC_CSR_PORRSTF) return RR_POWER;
	if (c & RCC_CSR_PINRSTF) return RR_PIN;
	return RR_UNKNOWN;
}

void plat_systick_1ms(void)
{
	STK_CSR = 0;
	STK_RVR = plat_cpu_mhz * 1000u - 1;
	STK_CVR = 0;
	STK_CSR = STK_CSR_CLKSOURCE_AHB | STK_CSR_TICKINT | STK_CSR_ENABLE;
}

uint32_t hal_ms(void) { return plat_ms; }

void hal_delay_us(uint32_t us)
{
	/* about 4 cycles per iteration on the M3 at 0 wait states */
	for (volatile uint32_t i = us * plat_cpu_mhz / 4 + 1; i; i--) {}
}

static void iwdg_cfg(uint32_t pr, uint32_t rlr)
{
	IWDG_KR = IWDG_KR_UNLOCK;
	for (uint32_t n = 0; (IWDG_SR & (IWDG_SR_PVU | IWDG_SR_RVU)) && n < 1000000; n++) {}
	IWDG_PR = pr;
	IWDG_RLR = rlr;
	for (uint32_t n = 0; (IWDG_SR & (IWDG_SR_PVU | IWDG_SR_RVU)) && n < 1000000; n++) {}
	IWDG_KR = IWDG_KR_RESET;
}

void plat_iwdg_start(void)
{
	IWDG_KR = IWDG_KR_START;
	plat_iwdg_timeout(0);
}

/* LSI about 40 kHz: /32 and 1250 = 1.0 s; /256 and 2000 = 12.8 s (the stock sleep setting) */
void plat_iwdg_timeout(int long_s) { if (long_s) iwdg_cfg(6, 2000); else iwdg_cfg(3, 1250); }

void plat_iwdg_feed(void) { IWDG_KR = IWDG_KR_RESET; }

/* ---- UART ---- */
#define RXBUF 256
static uint8_t rxbuf[RXBUF];
static uint16_t rx_tail;
static uint8_t txring[1024];
static uint16_t tx_head, tx_tail;
static uint32_t tx_slot;

void plat_uart_tx_pin(int on)
{
	if (on) {
		gpio_set_mode(GPIOA, GPIO_MODE_OUTPUT_50_MHZ, GPIO_CNF_OUTPUT_ALTFN_PUSHPULL, GPIO9);
	} else {
		GPIOA_BRR = GPIO9;
		gpio_set_mode(GPIOA, GPIO_MODE_INPUT, GPIO_CNF_INPUT_PULL_UPDOWN, GPIO9);
	}
}

void plat_uart_init(void)
{
	RCC_APB2ENR |= RCC_APB2ENR_USART1EN;
	RCC_AHBENR |= RCC_AHBENR_DMA1EN;
	plat_uart_tx_pin(1);
	gpio_set_mode(GPIOA, GPIO_MODE_INPUT, GPIO_CNF_INPUT_FLOAT, GPIO10);
	USART1_CR1 = 0;
	USART1_BRR = (plat_cpu_mhz * 1000000u + 57600u) / 115200u;
	USART1_CR3 = USART_CR3_DMAR;
	/* DMA1 channel 5 = USART1_RX, circular */
	DMA1_CCR5 = 0;
	DMA1_CPAR5 = (uint32_t)&USART1_DR;
	DMA1_CMAR5 = (uint32_t)rxbuf;
	DMA1_CNDTR5 = RXBUF;
	DMA1_CCR5 = DMA_CCR_MINC | DMA_CCR_CIRC | DMA_CCR_PL_HIGH | DMA_CCR_EN;
	rx_tail = 0;
	USART1_CR1 = USART_CR1_UE | USART_CR1_TE | USART_CR1_RE;
}

size_t plat_uart_read(uint8_t *buf, size_t max)
{
	uint16_t head = (uint16_t)(RXBUF - DMA1_CNDTR5);
	if (head >= RXBUF) head = 0;
	size_t n = 0;
	while (rx_tail != head && n < max) {
		buf[n++] = rxbuf[rx_tail];
		rx_tail = (uint16_t)((rx_tail + 1) % RXBUF);
	}
	return n;
}

uint32_t plat_uart_overruns(void)
{
	static uint32_t ore;
	if (USART1_SR & USART_SR_ORE) { (void)USART1_DR; ore++; }
	return ore;
}

void plat_tx_queue(const uint8_t *p, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		uint16_t next = (uint16_t)((tx_head + 1) % sizeof txring);
		if (next == tx_tail) return;          /* full: drop the rest (the client retries) */
		txring[tx_head] = p[i];
		tx_head = next;
	}
}

void plat_tx_pump(void)
{
	if (tx_head == tx_tail || plat_ms - tx_slot < 30) return;
	tx_slot = plat_ms;
	for (int k = 0; k < 20 && tx_head != tx_tail; k++) {
		while (!(USART1_SR & USART_SR_TXE)) {}
		USART1_DR = txring[tx_tail];
		tx_tail = (uint16_t)((tx_tail + 1) % sizeof txring);
	}
}

int plat_tx_idle(void) { return tx_head == tx_tail && (USART1_SR & USART_SR_TC); }

void plat_ble_power(int on)
{
	if (on) GPIOB_BRR = GPIO13; else GPIOB_BSRR = GPIO13;
	gpio_set_mode(GPIOB, GPIO_MODE_OUTPUT_2_MHZ, GPIO_CNF_OUTPUT_PUSHPULL, GPIO13);
}

void plat_reset(void)
{
	plat_relays_off();
	scb_reset_system();
}

int plat_pvd_low(void)
{
	return (PWR_CSR & PWR_CSR_PVDO) != 0;
}
