#pragma once
/* The only mapping from logical coil requests to relay pins (ARCHITECTURE.md section 5 "Outputs").
 * motor_reverse = 0: deploy L = PA4, retract L = PA5, deploy R = PA6, retract R = PA7;
 * motor_reverse = 1 (this unit): deploy L = PA5, retract L = PA4, deploy R = PA7, retract R = PA6.
 * At most one coil per side by construction (one enum value per side); PB15 high while any coil is on. */
#include <stdint.h>

#define RLY_PA4  (1u << 4)
#define RLY_PA5  (1u << 5)
#define RLY_PA6  (1u << 6)
#define RLY_PA7  (1u << 7)
#define RLY_PB15 (1u << 15)

/* coil_l / coil_r: enum coil. Returns a mask of RLY_* bits. */
uint16_t relay_pins(uint8_t coil_l, uint8_t coil_r, uint8_t motor_reverse);
