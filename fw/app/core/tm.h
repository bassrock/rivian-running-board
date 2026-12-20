#pragma once
#include <stdint.h>
/* Elapsed ms from t to now, 0 if t is in the future. The interrupts stamp frames with the live clock while
 * the main loop works with app.now taken at the start of its pass, so a frame can be "newer" than now; the
 * plain unsigned difference then wraps to ~49.7 days (field 2026-12-19: "last CAN frame 4294967.3 s before"
 * and a sleep decision taken on it). */
static inline uint32_t ms_since(uint32_t now, uint32_t t)
{
	int32_t d = (int32_t)(now - t);
	return d > 0 ? (uint32_t)d : 0;
}
