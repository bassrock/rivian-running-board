#include "crc8.h"
uint8_t crc8(uint8_t poly, uint8_t init, const uint8_t *p, size_t n)
{
	uint8_t c = init;
	while (n--) {
		c ^= *p++;
		for (int i = 0; i < 8; i++)
			c = (c & 0x80) ? (uint8_t)((c << 1) ^ poly) : (uint8_t)(c << 1);
	}
	return c;
}
