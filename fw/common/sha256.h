#pragma once
/* Small SHA-256 and HMAC-SHA256 (FIPS 180-4, RFC 2104). */
#include <stddef.h>
#include <stdint.h>

struct sha256 {
	uint32_t h[8];
	uint64_t len;
	uint8_t buf[64];
	uint32_t n;
};
void sha256_init(struct sha256 *s);
void sha256_update(struct sha256 *s, const void *p, size_t n);
void sha256_final(struct sha256 *s, uint8_t out[32]);

/* Both pad blocks are absorbed at init, so a context can be copied and reused for many messages. */
struct hmac {
	struct sha256 in, out;
};
void hmac_init(struct hmac *h, const uint8_t *key, size_t keylen);   /* keys > 64 B are hashed (RFC 2104) */
void hmac_update(struct hmac *h, const void *p, size_t n);
void hmac_final(struct hmac *h, uint8_t out[32]);
void hmac_sha256(const uint8_t *key, size_t keylen, const void *p, size_t n, uint8_t out[32]);
/* Constant-time compare. Returns 1 if equal. */
int ct_equal(const uint8_t *a, const uint8_t *b, size_t n);
