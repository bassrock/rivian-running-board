#include "hwhost.h"
#include "../app/core/hw.h"
#include "../app/core/relay.h"
#include <stdlib.h>
#include <string.h>

struct hwhost hwh;

void hwh_reset(void)
{
	void (*send)(const uint8_t *, size_t) = hwh.send;
	struct handoff h = hwh.handoff;
	memset(&hwh, 0, sizeof hwh);
	hwh.send = send;
	hwh.handoff = h;          /* survives resets like no-init RAM */
	hwh.pb0 = 1;
	hwh.pb14 = 1;
	hwh.ble_on = 1;
}

void hw_relays(uint16_t m)
{
	if (((m & RLY_PA4) && (m & RLY_PA5)) || ((m & RLY_PA6) && (m & RLY_PA7))) hwh.both_coils_seen = 1;
	hwh.relays = m;
	hwh.relay_hist |= m;
}
void hw_leds(int hb, int l, int r) { hwh.leds[0] = hb; hwh.leds[1] = l; hwh.leds[2] = r; }
void hw_ble_power(int on) { if (!on && hwh.ble_on) hwh.ble_pulses++; hwh.ble_on = on; }
void hw_send(const uint8_t *p, size_t n) { if (hwh.send) hwh.send(p, n); }
int hw_tx_idle(void) { return !hwh.tx_busy; }
int hw_pb0(void) { return hwh.pb0; }
int hw_pb14(void) { return hwh.pb14; }
int hw_pvd_low(void) { return hwh.pvd_low; }
void hw_reset(void) { hw_relays(0); hwh.reset_req = 1; }
void hw_can_config(uint8_t br, const uint16_t *ids, int n)
{
	hwh.can_bitrate = br;
	hwh.can_nids = n > 16 ? 16 : n;
	memcpy(hwh.can_ids, ids, (size_t)hwh.can_nids * 2);
	hwh.can_configs++;
}
void hw_can_errors(uint8_t *rec, uint8_t *tec, uint8_t *lec) { *rec = hwh.rec; *tec = hwh.tec; *lec = hwh.lec; }
uint32_t hw_entropy(void) { return (uint32_t)rand(); }
void hw_feed_wdt(void) { hwh.feeds++; }
void hw_sleep(void)
{
	if (!hwh.sleep_ops) { hwh.sleep_req = 1; return; }
	hwh.sleeps_run++;
	uint8_t src = app_sleep_run(hwh.sleep_ops);
	app_woke(hwh.sleep_ops->ms(), src);
}
uint8_t adc_restarts;
void hw_tick_stalled(void) { adc_restarts++; }
struct handoff *hw_handoff(void) { return &hwh.handoff; }
uint32_t hw_irq_save(void) { return 0; }
void hw_irq_restore(uint32_t s) { (void)s; }
