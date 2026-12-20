#include "frame.h"
#include "crc.h"
#include <string.h>

static const char *const mline[2] = { "+CONNECTED\r\n", "+DISCONNECTED\r\n" };
static const uint8_t mline_len[2] = { 12, 15 };

static void restart(struct frx *f)
{
	f->n = 0; f->overflow = 0; f->mlen = 0; f->at_start = 1; f->alive = 3;
}

void frx_init(struct frx *f)
{
	memset(f, 0, sizeof *f);
	restart(f);
}

static void put(struct frx *f, uint8_t b)
{
	if (f->n < sizeof f->enc) f->enc[f->n++] = b;
	else f->overflow = 1;
}

/* Bytes held as a possible module line turn out to be frame data. */
static void flush_match(struct frx *f, uint8_t alive)
{
	const char *s = mline[(alive & 1) ? 0 : 1];
	for (uint8_t i = 0; i < f->mlen; i++) put(f, (uint8_t)s[i]);
	f->mlen = 0;
	f->at_start = 0;
}

int frx_byte(struct frx *f, uint8_t b)
{
	if (b == 0) {
		int r = FR_NONE;
		if (f->mlen) flush_match(f, f->alive);
		if (f->overflow) {
			f->bad++;
		} else if (f->n) {
			size_t n = cobs_decode(f->enc, f->n, f->raw, sizeof f->raw);
			if (n >= FR_RAW_MIN && n <= FR_RAW_MAX &&
			    crc16_ccitt(0xFFFF, f->raw, n - 2) == rd16le(f->raw + n - 2)) {
				f->rawlen = (uint8_t)n;
				f->frames++;
				r = FR_FRAME;
			} else {
				f->bad++;
			}
		}
		restart(f);
		return r;
	}
	if (f->at_start) {
		uint8_t before = f->alive;
		for (int k = 0; k < 2; k++)
			if (f->mlen >= mline_len[k] || (uint8_t)mline[k][f->mlen] != b) f->alive &= (uint8_t)~(1u << k);
		if (!f->alive) {
			flush_match(f, before);
			put(f, b);
			return FR_NONE;
		}
		f->mlen++;
		for (int k = 0; k < 2; k++) {
			if ((f->alive & (1u << k)) && f->mlen == mline_len[k]) {
				restart(f);
				f->events++;
				return k ? FR_DISCONNECTED : FR_CONNECTED;
			}
		}
		return FR_NONE;
	}
	put(f, b);
	return FR_NONE;
}

size_t fr_encode(uint8_t type, uint8_t seq, const uint8_t *payload, size_t plen, const uint8_t tag[4], uint8_t *out)
{
	uint8_t raw[FR_RAW_MAX];
	if (plen > FR_MAX_PAYLOAD) plen = FR_MAX_PAYLOAD;
	raw[0] = type; raw[1] = seq;
	if (plen) memcpy(raw + 2, payload, plen);
	memcpy(raw + 2 + plen, tag, 4);
	size_t n = plen + 6;
	uint16_t c = crc16_ccitt(0xFFFF, raw, n);
	raw[n++] = (uint8_t)c; raw[n++] = (uint8_t)(c >> 8);
	size_t e = cobs_encode(raw, n, out);
	out[e++] = 0;
	return e;
}
