#pragma once
#include <stdint.h>
#include <stddef.h>
/* Generic CRC-8 (MSB first, no reflection). Rivian body frames: poly 0x1D, init 0, xorout 0. */
uint8_t crc8(uint8_t poly, uint8_t init, const uint8_t *p, size_t n);
