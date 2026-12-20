#pragma once
/* Minimal protocol client (C) for host tests: drives a device-side session through bytes. */
#include <stddef.h>
#include <stdint.h>
#include "../common/frame.h"
#include "../common/session.h"

struct client {
	uint8_t key[16];
	struct hmac ks;
	uint32_t tx_ctr, rx_last;
	uint8_t seq;
	struct frx rx;
	/* last received frame */
	uint8_t r_type, r_seq, r_len, r_zero_tag, r_tag_ok;
	uint8_t r_payload[FR_MAX_PAYLOAD];
	uint8_t hello[41];
	/* device input hook: feeds wire bytes to the device under test */
	void (*to_dev)(const uint8_t *b, size_t n);
};
void cl_init(struct client *c, const uint8_t key[16], void (*to_dev)(const uint8_t *, size_t));
/* Called with device output bytes; returns 1 when a full frame was decoded into r_*. */
int cl_from_dev(struct client *c, const uint8_t *b, size_t n);
void cl_send(struct client *c, uint8_t type, uint8_t seq, const uint8_t *p, size_t n, int tagged);
/* Build a request with an explicit counter (tests replay/out-of-window). */
void cl_send_ctr(struct client *c, uint8_t type, uint8_t seq, const uint8_t *p, size_t n, uint32_t ctr);
void cl_hello_sent(struct client *c, const uint8_t cn[8]);   /* derive Ks from c->hello after HELLO_R */
