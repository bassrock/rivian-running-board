#pragma once
/* Wire framing, PROTOCOL_V2.md sections 1-2: raw = type|seq|payload|tag4|crc16, wire = COBS(raw)|0x00. */
#include <stddef.h>
#include <stdint.h>
#include "cobs.h"

static inline uint16_t rd16le(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

#define FR_MAX_PAYLOAD 136
#define FR_RAW_MIN     8
#define FR_RAW_MAX     144
#define FR_WIRE_MAX    146
#define FR_ENC_MAX     (FR_WIRE_MAX - 1)

enum fr_event { FR_NONE, FR_FRAME, FR_CONNECTED, FR_DISCONNECTED };

struct frx {
	uint8_t enc[FR_ENC_MAX];
	uint8_t raw[FR_RAW_MAX];
	uint16_t n;          /* bytes in enc */
	uint8_t rawlen;
	uint8_t at_start;    /* matching module text */
	uint8_t mlen;        /* bytes of module text matched so far */
	uint8_t alive;       /* bit0 "+CONNECTED", bit1 "+DISCONNECTED" still possible */
	uint8_t overflow;
	uint32_t bad, frames, events;
};

void frx_init(struct frx *f);
/* Feed one byte. Returns FR_FRAME when f->raw/f->rawlen hold a CRC-checked raw frame,
 * FR_CONNECTED / FR_DISCONNECTED for module lines, FR_NONE otherwise. */
int frx_byte(struct frx *f, uint8_t b);
/* Build a wire frame (with the trailing 0x00). Returns its length (<= FR_WIRE_MAX). */
size_t fr_encode(uint8_t type, uint8_t seq, const uint8_t *payload, size_t plen, const uint8_t tag[4], uint8_t *out);
