#include "session.h"
#include <string.h>

static const uint8_t zero_tag[4];

void sess_tag(const struct hmac *ks, uint8_t dir, uint32_t ctr, uint8_t type, uint8_t seq,
	      const uint8_t *p, size_t n, uint8_t tag[4])
{
	struct hmac h = *ks;
	uint8_t hdr[7] = { dir, (uint8_t)ctr, (uint8_t)(ctr >> 8), (uint8_t)(ctr >> 16), (uint8_t)(ctr >> 24), type, seq };
	uint8_t out[32];
	hmac_update(&h, hdr, sizeof hdr);
	hmac_update(&h, p, n);
	hmac_final(&h, out);
	memcpy(tag, out, 4);
}

void sess_derive(const uint8_t key[16], const uint8_t cn[8], const uint8_t dn[8], struct hmac *ks)
{
	uint8_t m[17], k[32];
	m[0] = 's';
	memcpy(m + 1, cn, 8);
	memcpy(m + 9, dn, 8);
	hmac_sha256(key, 16, m, sizeof m, k);
	hmac_init(ks, k, 32);
}

void sess_init(struct session *s, const struct sess_ops *ops, const uint8_t key[16])
{
	memset(s, 0, sizeof *s);
	s->ops = ops;
	if (key) memcpy(s->key, key, 16);
	else s->nokey = 1;
}

int sess_authed(const struct session *s) { return s->state == S_AUTH; }

static void end_session(struct session *s, int idle)
{
	int had = s->state != S_NONE;
	s->state = S_NONE;
	s->c_valid = 0;
	if (had || idle) s->ops->ended(idle);
}

static void send_frame(struct session *s, uint8_t type, uint8_t seq, const uint8_t *p, size_t n, int tagged)
{
	uint8_t tag[4], wire[FR_WIRE_MAX];
	if (tagged) sess_tag(&s->ks, 'D', ++s->tx_ctr, type, seq, p, n, tag);
	else memcpy(tag, zero_tag, 4);
	s->ops->send(wire, fr_encode(type, seq, p, n, tag, wire));
}

static void send_err0(struct session *s, uint8_t req, uint8_t seq, uint8_t code)
{
	uint8_t p[2] = { req, code };
	send_frame(s, T_ERR, seq, p, 2, 0);
}

void sess_module_event(struct session *s) { end_session(s, 0); }

void sess_poll(struct session *s, uint32_t now)
{
	if (s->locked && (int32_t)(now - s->lock_until) >= 0) s->locked = 0;
	if (s->state != S_NONE && now - s->last_valid >= SESS_IDLE_MS) end_session(s, 1);
}

int sess_notify(struct session *s, uint8_t type, const uint8_t *p, size_t n)
{
	if (s->state != S_AUTH) return -1;
	send_frame(s, type, s->notif_seq++, p, n, 1);
	return 0;
}

static void do_hello(struct session *s, uint8_t seq, const uint8_t *cn, uint32_t now)
{
	uint8_t m[1 + 8 + 4 + 16], dn[32], resp[41];
	end_session(s, 0);
	m[0] = 'n';
	memcpy(m + 1, cn, 8);
	s->hello_n++;
	m[9] = (uint8_t)s->hello_n; m[10] = (uint8_t)(s->hello_n >> 8);
	m[11] = (uint8_t)(s->hello_n >> 16); m[12] = (uint8_t)(s->hello_n >> 24);
	size_t e = s->ops->entropy(m + 13);
	if (e > 16) e = 16;
	hmac_sha256(s->key, 16, m, 13 + e, dn);
	sess_derive(s->key, cn, dn, &s->ks);
	s->tx_ctr = 0;
	s->last_rx = 0;
	s->notif_seq = 0;
	s->state = S_HELLO;
	s->last_valid = now;
	memcpy(resp, dn, 8);
	s->ops->hello_info(resp + 8);
	send_frame(s, T_HELLO | 0x80, seq, resp, sizeof resp, 0);
}

void sess_rx(struct session *s, const uint8_t *raw, size_t n, uint32_t now)
{
	uint8_t type = raw[0], seq = raw[1];
	const uint8_t *p = raw + 2, *tag = raw + n - 6;
	size_t plen = n - 8;
	s->st_frames++;
	sess_poll(s, now);
	if (s->locked) { send_err0(s, type, seq, E_LOCKED); return; }
	if (type == T_HELLO) {
		if (plen != 8) { send_err0(s, type, seq, E_BAD_ARG); return; }
		do_hello(s, seq, p, now);
		return;
	}
	/* authenticate: try every counter in the window */
	uint32_t ctr = 0;
	if (s->state != S_NONE && !s->nokey) {
		uint8_t t[4];
		for (uint32_t c = s->last_rx + 1; c <= s->last_rx + SESS_WINDOW; c++) {
			sess_tag(&s->ks, 'C', c, type, seq, p, plen, t);
			if (ct_equal(t, tag, 4)) { ctr = c; break; }
		}
	}
	if (!ctr) {
		s->st_bad_tag++;
		if (++s->bad >= SESS_MAX_BAD) {
			s->bad = 0;
			s->locked = 1;
			s->lock_until = now + SESS_LOCK_MS;
			end_session(s, 0);
			send_err0(s, type, seq, E_LOCKED);
		} else {
			send_err0(s, type, seq, E_AUTH);
		}
		return;
	}
	s->last_rx = ctr;
	s->bad = 0;
	s->last_valid = now;

	uint8_t resp[FR_MAX_PAYLOAD], rtype = (uint8_t)(type | 0x80);
	int rlen;
	if (s->state == S_HELLO && type != T_AUTH) {
		rlen = sess_err(resp, &rtype, type, E_AUTH);
		send_frame(s, rtype, seq, resp, (size_t)rlen, 1);
		return;
	}
	if (type != T_DATA && s->c_valid && s->c_type == type && s->c_seq == seq) {
		send_frame(s, s->c_rtype, seq, s->c_buf, s->c_len, 1);
		return;
	}
	if (type == T_AUTH) {
		if (plen) {
			rlen = sess_err(resp, &rtype, type, E_BAD_ARG);
		} else {
			s->state = S_AUTH;
			if (s->ops->on_auth) s->ops->on_auth();
			resp[0] = 0;
			rlen = 1;
		}
	} else {
		rlen = s->ops->handle(type, p, plen, resp, &rtype);
		if (rlen < 0) return;          /* DATA: never answered */
	}
	if (type != T_DATA) {
		s->c_valid = 1; s->c_type = type; s->c_seq = seq; s->c_rtype = rtype; s->c_len = (uint8_t)rlen;
		memcpy(s->c_buf, resp, (size_t)rlen);
	}
	send_frame(s, rtype, seq, resp, (size_t)rlen, 1);
}
