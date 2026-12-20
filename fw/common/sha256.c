#include "sha256.h"
#include <string.h>

static const uint32_t K[64] = {
	0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
	0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
	0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
	0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
	0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
	0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
	0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
	0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void block(struct sha256 *s, const uint8_t *p)
{
	uint32_t w[16], v[8];
	for (int i = 0; i < 16; i++)
		w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
	memcpy(v, s->h, sizeof v);
	for (int i = 0; i < 64; i++) {
		if (i >= 16) {
			uint32_t a = w[(i + 1) & 15], b = w[(i + 14) & 15];
			w[i & 15] += (ROR(a, 7) ^ ROR(a, 18) ^ (a >> 3)) + w[(i + 9) & 15] +
				     (ROR(b, 17) ^ ROR(b, 19) ^ (b >> 10));
		}
		uint32_t e = v[4], a = v[0];
		uint32_t t1 = v[7] + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & v[5]) ^ (~e & v[6])) + K[i] + w[i & 15];
		uint32_t t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & v[1]) ^ (a & v[2]) ^ (v[1] & v[2]));
		memmove(v + 1, v, 7 * sizeof(uint32_t));
		v[4] += t1;
		v[0] = t1 + t2;
	}
	for (int i = 0; i < 8; i++) s->h[i] += v[i];
}

void sha256_init(struct sha256 *s)
{
	static const uint32_t iv[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
					0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
	memcpy(s->h, iv, sizeof iv);
	s->len = 0;
	s->n = 0;
}

void sha256_update(struct sha256 *s, const void *data, size_t n)
{
	const uint8_t *p = data;
	s->len += n;
	while (n) {
		uint32_t k = 64 - s->n;
		if (k > n) k = (uint32_t)n;
		memcpy(s->buf + s->n, p, k);
		s->n += k; p += k; n -= k;
		if (s->n == 64) { block(s, s->buf); s->n = 0; }
	}
}

void sha256_final(struct sha256 *s, uint8_t out[32])
{
	uint64_t bits = s->len * 8;
	uint8_t pad = 0x80;
	sha256_update(s, &pad, 1);
	pad = 0;
	while (s->n != 56) sha256_update(s, &pad, 1);
	uint8_t l[8];
	for (int i = 0; i < 8; i++) l[i] = (uint8_t)(bits >> (56 - 8 * i));
	sha256_update(s, l, 8);
	for (int i = 0; i < 8; i++) {
		out[4 * i] = (uint8_t)(s->h[i] >> 24); out[4 * i + 1] = (uint8_t)(s->h[i] >> 16);
		out[4 * i + 2] = (uint8_t)(s->h[i] >> 8); out[4 * i + 3] = (uint8_t)s->h[i];
	}
}

void hmac_init(struct hmac *h, const uint8_t *key, size_t keylen)
{
	uint8_t k[64];
	memset(k, 0, sizeof k);
	if (keylen > 64) {
		sha256_init(&h->in);
		sha256_update(&h->in, key, keylen);
		sha256_final(&h->in, k);
	} else {
		memcpy(k, key, keylen);
	}
	for (int i = 0; i < 64; i++) k[i] ^= 0x36;
	sha256_init(&h->in);
	sha256_update(&h->in, k, 64);
	for (int i = 0; i < 64; i++) k[i] ^= 0x36 ^ 0x5c;
	sha256_init(&h->out);
	sha256_update(&h->out, k, 64);
}

void hmac_update(struct hmac *h, const void *p, size_t n) { sha256_update(&h->in, p, n); }

void hmac_final(struct hmac *h, uint8_t out[32])
{
	uint8_t inner[32];
	sha256_final(&h->in, inner);
	sha256_update(&h->out, inner, 32);
	sha256_final(&h->out, out);
}

void hmac_sha256(const uint8_t *key, size_t keylen, const void *p, size_t n, uint8_t out[32])
{
	struct hmac h;
	hmac_init(&h, key, keylen);
	hmac_update(&h, p, n);
	hmac_final(&h, out);
}

int ct_equal(const uint8_t *a, const uint8_t *b, size_t n)
{
	uint8_t d = 0;
	for (size_t i = 0; i < n; i++) d |= a[i] ^ b[i];
	return d == 0;
}
