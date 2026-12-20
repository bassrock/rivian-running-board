#pragma once
/* CRC-16/CCITT-FALSE (frame check) and CRC-32/ISO-HDLC (zlib crc32), PROTOCOL_V2.md section 2. */
#include <stddef.h>
#include <stdint.h>

uint16_t crc16_ccitt(uint16_t crc, const void *p, size_t n);   /* start with 0xFFFF */
/* zlib-compatible: crc32_update(0, p, n) == zlib.crc32(p); chain by passing the previous result. */
uint32_t crc32_update(uint32_t crc, const void *p, size_t n);
