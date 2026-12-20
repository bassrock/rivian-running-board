#pragma once
/* Consistent Overhead Byte Stuffing (Cheshire/Baker). No 0x00 in the output; the caller appends the delimiter. */
#include <stddef.h>
#include <stdint.h>

#define COBS_MAX_ENC(n) ((n) + (n) / 254 + 1)
size_t cobs_encode(const uint8_t *in, size_t n, uint8_t *out);
/* Returns the decoded length, or 0 on a malformed block (a 0x00 inside, a code running past the end,
 * or output longer than cap). in must not contain the trailing delimiter. */
size_t cobs_decode(const uint8_t *in, size_t n, uint8_t *out, size_t cap);
