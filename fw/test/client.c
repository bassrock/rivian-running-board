#include "client.h"
#include <string.h>

void cl_init(struct client *c, const uint8_t key[16], void (*to_dev)(const uint8_t *, size_t))
{
	memset(c, 0, sizeof *c);
	memcpy(c->key, key, 16);
	c->to_dev = to_dev;
	frx_init(&c->rx);
}

void cl_send_ctr(struct client *c, uint8_t type, uint8_t seq, const uint8_t *p, size_t n, uint32_t ctr)
{
	uint8_t tag[4] = { 0 }, w[FR_WIRE_MAX];
	if (ctr) sess_tag(&c->ks, 'C', ctr, type, seq, p, n, tag);
	c->to_dev(w, fr_encode(type, seq, p, n, tag, w));
}

void cl_send(struct client *c, uint8_t type, uint8_t seq, const uint8_t *p, size_t n, int tagged)
{
	cl_send_ctr(c, type, seq, p, n, tagged ? ++c->tx_ctr : 0);
}

void cl_hello_sent(struct client *c, const uint8_t cn[8])
{
	memcpy(c->hello, c->r_payload, 41);
	sess_derive(c->key, cn, c->hello, &c->ks);
	c->tx_ctr = 0;
	c->rx_last = 0;
}

int cl_from_dev(struct client *c, const uint8_t *b, size_t n)
{
	int got = 0;
	for (size_t i = 0; i < n; i++) {
		if (frx_byte(&c->rx, b[i]) != FR_FRAME) continue;
		const uint8_t *raw = c->rx.raw;
		size_t len = c->rx.rawlen;
		c->r_type = raw[0];
		c->r_seq = raw[1];
		c->r_len = (uint8_t)(len - 8);
		memcpy(c->r_payload, raw + 2, c->r_len);
		const uint8_t *tag = raw + len - 6;
		c->r_zero_tag = !tag[0] && !tag[1] && !tag[2] && !tag[3];
		c->r_tag_ok = 0;
		for (uint32_t k = c->rx_last + 1; k <= c->rx_last + 16; k++) {
			uint8_t t[4];
			sess_tag(&c->ks, 'D', k, c->r_type, c->r_seq, c->r_payload, c->r_len, t);
			if (!memcmp(t, tag, 4)) { c->r_tag_ok = 1; c->rx_last = k; break; }
		}
		got = 1;
	}
	return got;
}
