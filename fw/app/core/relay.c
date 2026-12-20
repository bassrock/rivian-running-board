#include "relay.h"
#include "motor.h"

static uint16_t side_pins(uint8_t coil, uint16_t a, uint16_t b, uint8_t rev)
{
	if (coil == COIL_DEPLOY) return rev ? b : a;
	if (coil == COIL_RETRACT) return rev ? a : b;
	return 0;   /* off, or any invalid value */
}

uint16_t relay_pins(uint8_t coil_l, uint8_t coil_r, uint8_t motor_reverse)
{
	uint8_t rev = motor_reverse ? 1 : 0;
	uint16_t m = (uint16_t)(side_pins(coil_l, RLY_PA4, RLY_PA5, rev) | side_pins(coil_r, RLY_PA6, RLY_PA7, rev));
	if (m) m |= RLY_PB15;
	return m;
}
