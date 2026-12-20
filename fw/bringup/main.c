/*
 * WT1075N bring-up image (milestone M1).
 * Proves clocks, LEDs, BLE-module UART echo and silent CAN receive.
 * Never drives relays (PA4-PA7 low), never writes flash, no watchdog, CAN never transmits.
 * Status is published in RAM at 0x20004C00 for reading over SWD.
 */
#include <libopencm3/stm32/rcc.h>
#include <libopencm3/stm32/gpio.h>
#include <libopencm3/stm32/usart.h>
#include <libopencm3/stm32/can.h>
#include <libopencm3/cm3/systick.h>
#include <libopencm3/cm3/nvic.h>

#define STATUS_MAGIC 0x57544231u /* "WTB1" */

struct status {
	uint32_t magic;
	uint32_t version;
	uint32_t rcc_cr, rcc_cfgr;
	uint32_t uptime_ms;
	uint32_t uart_rx, uart_tx, uart_err;
	uint32_t can_rx, can_fifo_ovr, can_esr;
	uint32_t can_last_id, can_last_dlc;
	uint8_t  can_last_data[8];
	uint32_t can_245_count;
	uint8_t  can_245_data[8];
	uint32_t can_ids_seen;          /* number of distinct IDs below */
	uint16_t can_id[32];
	uint32_t can_id_count[32];
	uint32_t pins;                  /* bit0 PB0, bit1 PB14, bit2 PA0, bit3 PA8 */
	uint8_t  rx_log[128];           /* first 128 bytes received from the BLE module */
};
#define ST ((volatile struct status *)0x20004C00)

static volatile uint32_t ms;
void sys_tick_handler(void) { ms++; }

/* UART echo ring */
static volatile uint8_t ring[256];
static volatile uint8_t rh, rt;

void usart1_isr(void)
{
	uint32_t sr = USART_SR(USART1);
	if (sr & (USART_SR_ORE | USART_SR_FE | USART_SR_NE))
		ST->uart_err++;
	if (sr & USART_SR_RXNE) {
		uint8_t b = usart_recv(USART1);
		if (ST->uart_rx < 128) ST->rx_log[ST->uart_rx] = b;
		ring[rh++] = b;
		ST->uart_rx++;
	}
}

static void relays_safe(void)
{
	/* First thing: relay coils and PB15 off. */
	rcc_periph_clock_enable(RCC_GPIOA);
	rcc_periph_clock_enable(RCC_GPIOB);
	gpio_clear(GPIOA, GPIO4 | GPIO5 | GPIO6 | GPIO7);
	gpio_set_mode(GPIOA, GPIO_MODE_OUTPUT_2_MHZ, GPIO_CNF_OUTPUT_PUSHPULL,
		      GPIO4 | GPIO5 | GPIO6 | GPIO7);
	gpio_clear(GPIOB, GPIO15);
	gpio_set_mode(GPIOB, GPIO_MODE_OUTPUT_2_MHZ, GPIO_CNF_OUTPUT_PUSHPULL, GPIO15);
}

static void gpio_setup(void)
{
	rcc_periph_clock_enable(RCC_AFIO);
	/* JTAG off, SWD on (frees PB3/PB4 for LEDs) */
	gpio_primary_remap(AFIO_MAPR_SWJ_CFG_JTAG_OFF_SW_ON, 0);
	/* LEDs PB3 heartbeat, PB4/PB5 door LEDs (low = on) */
	gpio_set(GPIOB, GPIO3 | GPIO4 | GPIO5);
	gpio_set_mode(GPIOB, GPIO_MODE_OUTPUT_2_MHZ, GPIO_CNF_OUTPUT_PUSHPULL, GPIO3 | GPIO4 | GPIO5);
	/* Parked outputs: light-bar power PB8/PB9, RS-485 DE PB12, PB2, PC13, PC14 */
	gpio_clear(GPIOB, GPIO2 | GPIO8 | GPIO9 | GPIO12);
	gpio_set_mode(GPIOB, GPIO_MODE_OUTPUT_2_MHZ, GPIO_CNF_OUTPUT_PUSHPULL,
		      GPIO2 | GPIO8 | GPIO9 | GPIO12);
	rcc_periph_clock_enable(RCC_GPIOC);
	gpio_clear(GPIOC, GPIO13 | GPIO14);
	gpio_set_mode(GPIOC, GPIO_MODE_OUTPUT_2_MHZ, GPIO_CNF_OUTPUT_PUSHPULL, GPIO13 | GPIO14);
	/* Inputs: PB0 inhibit (pull-up), PB14 (pull-down), PA0 wake (floating as stock) */
	gpio_set(GPIOB, GPIO0);
	gpio_set_mode(GPIOB, GPIO_MODE_INPUT, GPIO_CNF_INPUT_PULL_UPDOWN, GPIO0);
	gpio_clear(GPIOB, GPIO14);
	gpio_set_mode(GPIOB, GPIO_MODE_INPUT, GPIO_CNF_INPUT_PULL_UPDOWN, GPIO14);
	gpio_set_mode(GPIOA, GPIO_MODE_INPUT, GPIO_CNF_INPUT_FLOAT, GPIO0);
	/* CAN transceiver silent pin PA8: input pull-up (ODR=1), never driven low */
	gpio_set(GPIOA, GPIO8);
	gpio_set_mode(GPIOA, GPIO_MODE_INPUT, GPIO_CNF_INPUT_PULL_UPDOWN, GPIO8);
	/* BLE module power PB13: 0 = on */
	gpio_clear(GPIOB, GPIO13);
	gpio_set_mode(GPIOB, GPIO_MODE_OUTPUT_2_MHZ, GPIO_CNF_OUTPUT_PUSHPULL, GPIO13);
}

static void uart_setup(void)
{
	rcc_periph_clock_enable(RCC_USART1);
	gpio_set_mode(GPIOA, GPIO_MODE_OUTPUT_50_MHZ, GPIO_CNF_OUTPUT_ALTFN_PUSHPULL, GPIO9);
	gpio_set_mode(GPIOA, GPIO_MODE_INPUT, GPIO_CNF_INPUT_FLOAT, GPIO10);
	usart_set_baudrate(USART1, 115200);
	usart_set_databits(USART1, 8);
	usart_set_stopbits(USART1, USART_STOPBITS_1);
	usart_set_parity(USART1, USART_PARITY_NONE);
	usart_set_flow_control(USART1, USART_FLOWCONTROL_NONE);
	usart_set_mode(USART1, USART_MODE_TX_RX);
	usart_enable_rx_interrupt(USART1);
	nvic_enable_irq(NVIC_USART1_IRQ);
	usart_enable(USART1);
}

static void can_setup(void)
{
#ifdef BENCH_ACK
	/* BENCH ONLY: CAN TX as alternate function so the board ACKs (needed with a 2-node bench bus). */
	gpio_set_mode(GPIOA, GPIO_MODE_OUTPUT_50_MHZ, GPIO_CNF_OUTPUT_ALTFN_PUSHPULL, GPIO12);
#else
	/* PA12 (CAN TX) stays a GPIO driven high = recessive; never the alternate function. */
	gpio_set(GPIOA, GPIO12);
	gpio_set_mode(GPIOA, GPIO_MODE_OUTPUT_2_MHZ, GPIO_CNF_OUTPUT_PUSHPULL, GPIO12);
#endif
	gpio_set_mode(GPIOA, GPIO_MODE_INPUT, GPIO_CNF_INPUT_FLOAT, GPIO11); /* CAN RX */
	rcc_periph_clock_enable(RCC_CAN1);
	can_reset(CAN1);
	/* 24 MHz / 6 = 4 MHz, 1+4+3 = 8 tq -> 500 kbit/s. Silent mode: no ACK, no TX. */
	can_init(CAN1, false, true, false, true, false, false,
		 CAN_BTR_SJW_1TQ, CAN_BTR_TS1_4TQ, CAN_BTR_TS2_3TQ, 6, false, false);
#ifndef BENCH_ACK
	CAN_BTR(CAN1) |= CAN_BTR_SILM;
#endif
	can_filter_id_mask_32bit_init(0, 0, 0, 0, true); /* accept all */
}

static void can_poll(void)
{
	while (CAN_RF0R(CAN1) & CAN_RF0R_FMP0_MASK) {
		uint32_t id; bool ext, rtr; uint8_t fmi, len, d[8]; uint16_t ts;
		can_receive(CAN1, 0, true, &id, &ext, &rtr, &fmi, &len, d, &ts);
		ST->can_rx++;
		ST->can_last_id = id | (ext ? 0x80000000u : 0);
		ST->can_last_dlc = len;
		for (int i = 0; i < 8; i++) ST->can_last_data[i] = i < len ? d[i] : 0;
		if (!ext && id == 0x245) {
			ST->can_245_count++;
			for (int i = 0; i < 8; i++) ST->can_245_data[i] = i < len ? d[i] : 0;
		}
		if (!ext) {
			uint32_t n = ST->can_ids_seen, k;
			for (k = 0; k < n; k++) if (ST->can_id[k] == id) break;
			if (k == n && n < 32) { ST->can_id[n] = id; ST->can_ids_seen = n + 1; }
			if (k < 32) ST->can_id_count[k]++;
		}
	}
	if (CAN_RF0R(CAN1) & CAN_RF0R_FOVR0) {
		ST->can_fifo_ovr++;
		CAN_RF0R(CAN1) = CAN_RF0R_FOVR0;
	}
	ST->can_esr = CAN_ESR(CAN1);
}

int main(void)
{
	relays_safe();
	rcc_clock_setup_pll(&rcc_hse_configs[RCC_CLOCK_HSE8_24MHZ]);
	gpio_setup();

	volatile uint8_t *p = (volatile uint8_t *)ST;
	for (unsigned i = 0; i < sizeof(struct status); i++) p[i] = 0;
	ST->version = 2;
	ST->rcc_cr = RCC_CR;
	ST->rcc_cfgr = RCC_CFGR;
	ST->magic = STATUS_MAGIC;

	systick_set_clocksource(STK_CSR_CLKSOURCE_AHB);
	systick_set_reload(24000 - 1);
	systick_interrupt_enable();
	systick_counter_enable();

	uart_setup();
	can_setup();

	uint32_t last = 0;
	bool phase = false;
	for (;;) {
		while (rt != rh) {
			usart_send_blocking(USART1, ring[rt++]);
			ST->uart_tx++;
		}
		can_poll();
		ST->uptime_ms = ms;
		ST->pins = (gpio_get(GPIOB, GPIO0) ? 1 : 0) | (gpio_get(GPIOB, GPIO14) ? 2 : 0) |
			   (gpio_get(GPIOA, GPIO0) ? 4 : 0) | (gpio_get(GPIOA, GPIO8) ? 8 : 0);
		if (ms - last >= 500) {
			last = ms;
			phase = !phase;
			if (phase) { gpio_clear(GPIOB, GPIO3 | GPIO4); gpio_set(GPIOB, GPIO5); }
			else       { gpio_set(GPIOB, GPIO3 | GPIO4); gpio_clear(GPIOB, GPIO5); }
		}
	}
}
