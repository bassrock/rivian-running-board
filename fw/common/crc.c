#include "crc.h"

uint16_t crc16_ccitt(uint16_t crc, const void *p, size_t n)
{
	const uint8_t *b = p;
	while (n--) {
		crc ^= (uint16_t)(*b++ << 8);
		for (int i = 0; i < 8; i++)
			crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
	}
	return crc;
}

/* Nibble table: 64 bytes of flash, two lookups per byte (small enough for the bootloader). */
static const uint32_t crc32_nib[16] = {
	0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC, 0x76DC4190, 0x6B6B51F4, 0x4DB26158, 0x5005713C,
	0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C, 0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C,
};

uint32_t crc32_update(uint32_t crc, const void *p, size_t n)
{
	const uint8_t *b = p;
	crc = ~crc;
	while (n--) {
		crc ^= *b++;
		crc = (crc >> 4) ^ crc32_nib[crc & 15];
		crc = (crc >> 4) ^ crc32_nib[crc & 15];
	}
	return ~crc;
}
