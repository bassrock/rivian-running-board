#include "cobs.h"

size_t cobs_encode(const uint8_t *in, size_t n, uint8_t *out)
{
	size_t o = 1, code_at = 0;
	uint8_t code = 1;
	for (size_t i = 0; i < n; i++) {
		if (in[i] == 0) {
			out[code_at] = code; code_at = o++; code = 1;
		} else {
			out[o++] = in[i];
			if (++code == 0xFF) { out[code_at] = code; code_at = o++; code = 1; }
		}
	}
	out[code_at] = code;
	return o;
}

size_t cobs_decode(const uint8_t *in, size_t n, uint8_t *out, size_t cap)
{
	size_t i = 0, o = 0;
	while (i < n) {
		uint8_t code = in[i++];
		if (code == 0) return 0;
		for (uint8_t k = 1; k < code; k++) {
			if (i >= n || in[i] == 0 || o >= cap) return 0;
			out[o++] = in[i++];
		}
		if (code != 0xFF && i < n) {
			if (o >= cap) return 0;
			out[o++] = 0;
		}
	}
	return o;
}
