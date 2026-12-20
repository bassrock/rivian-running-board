#pragma once
/* What the app logic (app.c) needs from the platform: the MCU drivers (app/hw/main.c) or the simulator. */
#include <stddef.h>
#include <stdint.h>
#include "../../common/layout.h"

void hw_relays(uint16_t mask);           /* RLY_* bits (relay.h); called from the motor tick */
void hw_leds(int heartbeat, int left_door_open, int right_door_open);
void hw_ble_power(int on);               /* PB13 (and PA9 mode) */
void hw_send(const uint8_t *p, size_t n);/* paced UART output */
int  hw_tx_idle(void);
int  hw_pb0(void);                       /* inhibit input level (1 = high = enabled) */
int  hw_pb14(void);
int  hw_pvd_low(void);
void hw_reset(void);                     /* relays off, system reset */
void hw_can_config(uint8_t bitrate_idx, const uint16_t *ids, int n);   /* FIFO0 list filters + accept-all FIFO1 */
void hw_can_errors(uint8_t *rec, uint8_t *tec, uint8_t *lec);
uint32_t hw_entropy(void);               /* timer + ADC noise */
void hw_feed_wdt(void);
void hw_tick_stalled(void);              /* the 1 kHz tick did not run for 50 ms: restart the ADC chain */
extern uint8_t adc_restarts;             /* times the ADC/timer/DMA chain had to be restarted */
/* Enter STOP until a wake source (PA0, CAN RX edge); the platform feeds the watchdog from RTC alarms.
 * Returns after wake with clocks and peripherals restored. */
void hw_sleep(void);
struct handoff *hw_handoff(void);         /* no-init RAM block shared with the bootloader */
