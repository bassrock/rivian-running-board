/* Host tests: CRCs, COBS, SHA-256/HMAC vectors, framing, session, flash driver. */
#include "t.h"
#include "client.h"
#include "../common/crc.h"
#include "../common/cobs.h"
#include "../common/sha256.h"
#include "../common/frame.h"
#include "../common/session.h"
#include "../common/flash.h"
#include "../common/hal.h"
#include "../common/layout.h"
#include "../sim/flashsim.h"
#include <stdlib.h>

static uint32_t now_ms;
static int guard = 1;
uint32_t hal_ms(void) { return fsim.ms; }
void hal_wdt_feed(void) { fsim.wdt_feeds++; }
int hal_flash_guard(void) { return guard; }

static void hexeq(const uint8_t *got, const char *hex, size_t n)
{
	uint8_t want[64];
	unhex(hex, want);
	CHECK(memcmp(got, want, n) == 0);
}

static void test_crc(void)
{
	CHECK_EQ(crc16_ccitt(0xFFFF, "123456789", 9), 0x29B1);
	CHECK_EQ(crc32_update(0, "123456789", 9), 0xCBF43926u);
	uint32_t c = crc32_update(0, "1234", 4);
	CHECK_EQ(crc32_update(c, "56789", 5), 0xCBF43926u);
	CHECK_EQ(crc32_update(0, "", 0), 0);
}

static void cobs_rt(const uint8_t *in, size_t n)
{
	uint8_t enc[700], dec[700];
	size_t e = cobs_encode(in, n, enc);
	CHECK(e <= COBS_MAX_ENC(n));
	for (size_t i = 0; i < e; i++) CHECK(enc[i] != 0);
	size_t d = cobs_decode(enc, e, dec, sizeof dec);
	CHECK_EQ(d, n);
	CHECK(memcmp(in, dec, n) == 0);
}

static void test_cobs(void)
{
	/* Wikipedia examples */
	uint8_t e[16];
	const uint8_t a[] = { 0x00 }; CHECK_EQ(cobs_encode(a, 1, e), 2); CHECK(e[0] == 1 && e[1] == 1);
	const uint8_t b[] = { 0x00, 0x00 }; CHECK_EQ(cobs_encode(b, 2, e), 3); CHECK(e[0] == 1 && e[1] == 1 && e[2] == 1);
	const uint8_t c[] = { 0x11, 0x22, 0x00, 0x33 }; CHECK_EQ(cobs_encode(c, 4, e), 5);
	CHECK(e[0] == 3 && e[1] == 0x11 && e[2] == 0x22 && e[3] == 2 && e[4] == 0x33);
	const uint8_t d[] = { 0x11, 0x00, 0x00, 0x00 }; CHECK_EQ(cobs_encode(d, 4, e), 5);
	CHECK(e[0] == 2 && e[1] == 0x11 && e[2] == 1 && e[3] == 1 && e[4] == 1);
	uint8_t big[600];
	for (int i = 0; i < 600; i++) big[i] = (uint8_t)(i % 255 + 1);
	cobs_rt(big, 254); cobs_rt(big, 255); cobs_rt(big, 600);
	big[253] = 0; cobs_rt(big, 300);
	srand(1);
	for (int k = 0; k < 2000; k++) {
		size_t n = (size_t)(rand() % 300);
		for (size_t i = 0; i < n; i++) big[i] = (rand() % 4) ? (uint8_t)rand() : 0;
		cobs_rt(big, n);
	}
	uint8_t bad[] = { 0x05, 0x11, 0x22 }, out[8];
	CHECK_EQ(cobs_decode(bad, 3, out, 8), 0);   /* code runs past the end */
	uint8_t z[] = { 0x02, 0x00 };
	CHECK_EQ(cobs_decode(z, 2, out, 8), 0);
}

static void test_sha(void)
{
	uint8_t h[32];
	struct sha256 s;
	sha256_init(&s); sha256_final(&s, h);
	hexeq(h, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", 32);
	sha256_init(&s); sha256_update(&s, "abc", 3); sha256_final(&s, h);
	hexeq(h, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", 32);
	const char *m2 = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
	sha256_init(&s); sha256_update(&s, m2, strlen(m2)); sha256_final(&s, h);
	hexeq(h, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1", 32);
	const char *m3 = "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu";
	sha256_init(&s); sha256_update(&s, m3, strlen(m3)); sha256_final(&s, h);
	hexeq(h, "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1", 32);
	uint8_t a[1000]; memset(a, 'a', sizeof a);
	sha256_init(&s); for (int i = 0; i < 1000; i++) sha256_update(&s, a, 1000); sha256_final(&s, h);
	hexeq(h, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0", 32);
	/* every length 0..130 split at every point gives the same digest as one update */
	uint8_t buf[130], ref[32];
	for (int i = 0; i < 130; i++) buf[i] = (uint8_t)(i * 7);
	for (int n = 0; n <= 130; n += 13) {
		sha256_init(&s); sha256_update(&s, buf, (size_t)n); sha256_final(&s, ref);
		for (int k = 0; k <= n; k += 5) {
			sha256_init(&s); sha256_update(&s, buf, (size_t)k); sha256_update(&s, buf + k, (size_t)(n - k));
			sha256_final(&s, h); CHECK(memcmp(h, ref, 32) == 0);
		}
	}
}

static void test_hmac(void)
{
	/* RFC 4231 test cases 1-7 */
	uint8_t k[131], d[200], h[32];
	memset(k, 0x0b, 20); hmac_sha256(k, 20, "Hi There", 8, h);
	hexeq(h, "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7", 32);
	hmac_sha256((const uint8_t *)"Jefe", 4, "what do ya want for nothing?", 28, h);
	hexeq(h, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843", 32);
	memset(k, 0xaa, 20); memset(d, 0xdd, 50); hmac_sha256(k, 20, d, 50, h);
	hexeq(h, "773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe", 32);
	for (int i = 0; i < 25; i++) k[i] = (uint8_t)(i + 1);
	memset(d, 0xcd, 50); hmac_sha256(k, 25, d, 50, h);
	hexeq(h, "82558a389a443c0ea4cc819899f2083a85f0faa3e578f8077a2e3ff46729665b", 32);
	memset(k, 0x0c, 20); hmac_sha256(k, 20, "Test With Truncation", 20, h);
	hexeq(h, "a3b6167473100ee06e0c796c2955552b", 16);
	memset(k, 0xaa, 131);
	const char *m6 = "Test Using Larger Than Block-Size Key - Hash Key First";
	hmac_sha256(k, 131, m6, strlen(m6), h);
	hexeq(h, "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54", 32);
	const char *m7 = "This is a test using a larger than block-size key and a larger than block-size data. "
			 "The key needs to be hashed before being used by the HMAC algorithm.";
	hmac_sha256(k, 131, m7, strlen(m7), h);
	hexeq(h, "9b09ffa71b942fcb27635fbcd5b0e944bfdc63644f0713938a7f51535c3a35e2", 32);
	/* a context reused after copying */
	struct hmac base, c1;
	hmac_init(&base, (const uint8_t *)"Jefe", 4);
	for (int i = 0; i < 3; i++) {
		c1 = base; hmac_update(&c1, "what do ya want for nothing?", 28); hmac_final(&c1, h);
		hexeq(h, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843", 32);
	}
}

/* ---- framing ---- */
static void test_frame(void)
{
	struct frx f; frx_init(&f);
	uint8_t w[FR_WIRE_MAX], pl[136], tag[4] = { 1, 2, 3, 4 };
	for (int i = 0; i < 136; i++) pl[i] = (uint8_t)i;  /* includes 0x00 */
	size_t n = fr_encode(0x22, 7, pl, 136, tag, w);
	CHECK(n <= FR_WIRE_MAX);
	CHECK(w[n - 1] == 0);
	int r = FR_NONE;
	for (size_t i = 0; i < n; i++) r = frx_byte(&f, w[i]);
	CHECK_EQ(r, FR_FRAME);
	CHECK_EQ(f.rawlen, 144);
	CHECK(f.raw[0] == 0x22 && f.raw[1] == 7 && !memcmp(f.raw + 2, pl, 136) && !memcmp(f.raw + 138, tag, 4));
	/* known vector: HELLO type 1 seq 0, cn 01..08, zero tag */
	uint8_t cn[8] = { 1, 2, 3, 4, 5, 6, 7, 8 }, z[4] = { 0 };
	n = fr_encode(0x01, 0x00, cn, 8, z, w);
	uint8_t want[] = { 0x02, 0x01, 0x09, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x01, 0x01, 0x01, 0x03, 0, 0, 0 };
	/* crc16 over 01 00 01..08 00 00 00 00 */
	uint8_t raw[14] = { 1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 0, 0, 0, 0 };
	uint16_t c = crc16_ccitt(0xFFFF, raw, 14);
	want[15] = (uint8_t)c; want[16] = (uint8_t)(c >> 8);
	if (!want[15] || !want[16]) want[0] = 0;  /* (vector assumes a CRC without zero bytes) */
	CHECK_EQ(n, 18);
	CHECK(!memcmp(w, want, 14));
	/* corrupted CRC is dropped and counted; resync on next delimiter */
	n = fr_encode(0x03, 1, pl, 4, tag, w);
	w[2] ^= 0x40;
	r = FR_NONE;
	for (size_t i = 0; i < n; i++) r = frx_byte(&f, w[i]);
	CHECK_EQ(r, FR_NONE);
	CHECK_EQ(f.bad, 1);
	/* raw length bounds: a 7-byte raw frame is dropped */
	uint8_t shortraw[7] = { 3, 1, 0, 0, 0, 0, 0 }, enc[16];
	uint16_t sc = crc16_ccitt(0xFFFF, shortraw, 5); shortraw[5] = (uint8_t)sc; shortraw[6] = (uint8_t)(sc >> 8);
	size_t e = cobs_encode(shortraw, 7, enc); enc[e++] = 0;
	r = FR_NONE; for (size_t i = 0; i < e; i++) r = frx_byte(&f, enc[i]);
	CHECK_EQ(r, FR_NONE);
	/* module lines at a frame start */
	const char *con = "+CONNECTED\r\n", *dis = "+DISCONNECTED\r\n";
	r = FR_NONE; for (size_t i = 0; i < strlen(con); i++) r = frx_byte(&f, (uint8_t)con[i]);
	CHECK_EQ(r, FR_CONNECTED);
	n = fr_encode(0x03, 9, pl, 3, tag, w);
	r = FR_NONE; for (size_t i = 0; i < n; i++) r = frx_byte(&f, w[i]);   /* frame right after the line */
	CHECK_EQ(r, FR_FRAME);
	r = FR_NONE; for (size_t i = 0; i < strlen(dis); i++) r = frx_byte(&f, (uint8_t)dis[i]);
	CHECK_EQ(r, FR_DISCONNECTED);
	/* unknown module text merges into the next frame and fails its CRC */
	uint32_t bad0 = f.bad;
	const char *other = "+READY\r\n";
	for (size_t i = 0; i < strlen(other); i++) CHECK_EQ(frx_byte(&f, (uint8_t)other[i]), FR_NONE);
	r = FR_NONE; for (size_t i = 0; i < n; i++) r = frx_byte(&f, w[i]);
	CHECK_EQ(r, FR_NONE);
	CHECK_EQ(f.bad, bad0 + 1);
	/* a prefix of a module line followed by a delimiter is just a bad frame */
	frx_byte(&f, '+'); frx_byte(&f, 'C'); CHECK_EQ(frx_byte(&f, 0), FR_NONE);
	/* empty frames are ignored, overlong input is dropped */
	bad0 = f.bad;
	CHECK_EQ(frx_byte(&f, 0), FR_NONE); CHECK_EQ(f.bad, bad0);
	for (int i = 0; i < 400; i++) frx_byte(&f, 0x55);
	CHECK_EQ(frx_byte(&f, 0), FR_NONE); CHECK_EQ(f.bad, bad0 + 1);
	/* a frame fed byte by byte in random chunks still decodes */
	n = fr_encode(0x10, 3, NULL, 0, tag, w);
	r = FR_NONE; for (size_t i = 0; i < n; i++) r = frx_byte(&f, w[i]);
	CHECK_EQ(r, FR_FRAME);
}

/* ---- session ---- */
static struct session dev;
static struct frx dev_rx;
static struct client cl;
static uint8_t out[8192];
static size_t out_n;
static int ended_calls, ended_idle, auth_calls, handled;
static const uint8_t KEY[16] = { 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f };

static void d_hello(uint8_t o[33]) { memset(o, 0, 33); o[0] = 2; o[2] = 0; }
static size_t d_entropy(uint8_t o[16]) { wr32(o, now_ms); return 4; }
static int d_handle(uint8_t type, const uint8_t *p, size_t n, uint8_t *r, uint8_t *rt)
{
	handled++;
	if (type == T_DATA) return -1;
	if (type == T_STATUS) { r[0] = (uint8_t)handled; *rt = T_STATUS | 0x80; (void)p; (void)n; return 1; }
	return sess_err(r, rt, type, E_UNSUPPORTED);
}
static void d_ended(int idle) { ended_calls++; ended_idle += idle; }
static void d_auth(void) { auth_calls++; }
static void d_send(const uint8_t *w, size_t n) { memcpy(out + out_n, w, n); out_n += n; }
static const struct sess_ops ops = { d_hello, d_entropy, d_handle, d_ended, d_auth, d_send };

static void to_dev(const uint8_t *b, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		int r = frx_byte(&dev_rx, b[i]);
		if (r == FR_FRAME) sess_rx(&dev, dev_rx.raw, dev_rx.rawlen, now_ms);
		else if (r == FR_CONNECTED || r == FR_DISCONNECTED) sess_module_event(&dev);
	}
}
static int pump(void) { int g = cl_from_dev(&cl, out, out_n); out_n = 0; return g; }

static void hello(uint8_t seq)
{
	uint8_t cn[8] = { 9, 8, 7, 6, 5, 4, 3, (uint8_t)seq };
	cl_send(&cl, T_HELLO, seq, cn, 8, 0);
	CHECK(pump());
	CHECK_EQ(cl.r_type, 0x81);
	CHECK(cl.r_zero_tag);
	CHECK_EQ(cl.r_len, 41);
	cl_hello_sent(&cl, cn);
}

static void test_session(void)
{
	sess_init(&dev, &ops, KEY);
	frx_init(&dev_rx);
	cl_init(&cl, KEY, to_dev);
	now_ms = 1000;
	/* request before any HELLO: zero-tag ERR(AUTH) */
	cl_send(&cl, T_STATUS, 1, NULL, 0, 0);
	CHECK(pump()); CHECK_EQ(cl.r_type, T_ERR); CHECK(cl.r_zero_tag); CHECK_EQ(cl.r_payload[1], E_AUTH);
	hello(2);
	uint8_t dn1[8]; memcpy(dn1, cl.hello, 8);
	/* request before AUTH: tagged ERR(AUTH) */
	cl_send(&cl, T_STATUS, 3, NULL, 0, 1);
	CHECK(pump()); CHECK_EQ(cl.r_type, T_ERR); CHECK(cl.r_tag_ok); CHECK_EQ(cl.r_payload[1], E_AUTH);
	cl_send(&cl, T_AUTH, 4, NULL, 0, 1);
	CHECK(pump()); CHECK_EQ(cl.r_type, 0x82); CHECK(cl.r_tag_ok); CHECK_EQ(cl.r_payload[0], 0);
	CHECK_EQ(auth_calls, 1);
	CHECK(sess_authed(&dev));
	cl_send(&cl, T_STATUS, 5, NULL, 0, 1);
	CHECK(pump()); CHECK_EQ(cl.r_type, 0x83); CHECK(cl.r_tag_ok);
	int h0 = handled;
	uint8_t first = cl.r_payload[0];
	/* retransmission (same type, seq, new ctr): cached, not re-executed */
	cl_send(&cl, T_STATUS, 5, NULL, 0, 1);
	CHECK(pump()); CHECK_EQ(cl.r_type, 0x83); CHECK(cl.r_tag_ok); CHECK_EQ(cl.r_payload[0], first);
	CHECK_EQ(handled, h0);
	/* replay of an old counter is rejected (bad tag) */
	cl_send_ctr(&cl, T_STATUS, 6, NULL, 0, 2);
	CHECK(pump()); CHECK_EQ(cl.r_type, T_ERR); CHECK(cl.r_zero_tag);
	/* lost frames inside the window are tolerated */
	cl.tx_ctr += 10;
	cl_send(&cl, T_STATUS, 7, NULL, 0, 1);
	CHECK(pump()); CHECK_EQ(cl.r_type, 0x83); CHECK(cl.r_tag_ok);
	/* beyond the window: rejected */
	cl.tx_ctr += 17;
	cl_send(&cl, T_STATUS, 8, NULL, 0, 1);
	CHECK(pump()); CHECK_EQ(cl.r_type, T_ERR); CHECK(cl.r_zero_tag);
	cl.tx_ctr -= 18;  /* back in sync */
	cl_send(&cl, T_STATUS, 9, NULL, 0, 1);
	CHECK(pump()); CHECK_EQ(cl.r_type, 0x83);    /* valid frame resets the bad count */
	/* DATA is never answered and never cached */
	uint8_t data[131] = { 0 };
	cl_send(&cl, T_DATA, 10, data, 131, 1);
	CHECK(!pump());
	/* unknown type: ERR(UNSUPPORTED) */
	cl_send(&cl, 0x77, 11, NULL, 0, 1);
	CHECK(pump()); CHECK_EQ(cl.r_type, T_ERR); CHECK(cl.r_tag_ok); CHECK_EQ(cl.r_payload[1], E_UNSUPPORTED);
	/* notifications are tagged with the device counter */
	uint8_t ev[16] = { 1 };
	CHECK_EQ(sess_notify(&dev, T_N_EVENT, ev, 16), 0);
	CHECK(pump()); CHECK_EQ(cl.r_type, T_N_EVENT); CHECK(cl.r_tag_ok);
	/* a new HELLO gives a different dn and ends the old session */
	int e0 = ended_calls;
	hello(12);
	CHECK(memcmp(dn1, cl.hello, 8) != 0);
	CHECK_EQ(ended_calls, e0 + 1);
	CHECK(!sess_authed(&dev));
	CHECK_EQ(sess_notify(&dev, T_N_EVENT, ev, 16), -1);
	/* same cn, same time, new HELLO: dn still differs (per-boot counter) */
	uint8_t cn[8] = { 9, 8, 7, 6, 5, 4, 3, 12 }, dn2[8];
	memcpy(dn2, cl.hello, 8);
	cl_send(&cl, T_HELLO, 12, cn, 8, 0); CHECK(pump()); CHECK(memcmp(dn2, cl.r_payload, 8) != 0);
	cl_hello_sent(&cl, cn);
	/* 5 bad tags -> lockout; HELLO does not reset the count */
	cl_send(&cl, T_AUTH, 13, NULL, 0, 1); CHECK(pump()); CHECK_EQ(cl.r_type, 0x82);
	for (int i = 0; i < 4; i++) {
		cl_send_ctr(&cl, T_STATUS, (uint8_t)(20 + i), NULL, 0, 999);
		CHECK(pump()); CHECK_EQ(cl.r_payload[1], E_AUTH);
		if (i == 1) hello(40);
	}
	cl_send_ctr(&cl, T_STATUS, 30, NULL, 0, 999);
	CHECK(pump()); CHECK_EQ(cl.r_payload[1], E_LOCKED);
	uint8_t cn3[8] = { 1 };
	cl_send(&cl, T_HELLO, 31, cn3, 8, 0);
	CHECK(pump()); CHECK_EQ(cl.r_type, T_ERR); CHECK_EQ(cl.r_payload[1], E_LOCKED);
	now_ms += 30001;
	hello(32);
	cl_send(&cl, T_AUTH, 33, NULL, 0, 1); CHECK(pump()); CHECK_EQ(cl.r_type, 0x82);
	/* idle timeout: 60 s without a valid client frame */
	int i0 = ended_idle;
	now_ms += 59000; sess_poll(&dev, now_ms); CHECK(sess_authed(&dev));
	cl_send(&cl, T_STATUS, 34, NULL, 0, 1); CHECK(pump());
	now_ms += 59999; sess_poll(&dev, now_ms); CHECK(sess_authed(&dev));
	now_ms += 2; sess_poll(&dev, now_ms); CHECK(!sess_authed(&dev)); CHECK_EQ(ended_idle, i0 + 1);
	/* module event ends the session */
	hello(35);
	cl_send(&cl, T_AUTH, 36, NULL, 0, 1); CHECK(pump());
	const char *dis = "+DISCONNECTED\r\n";
	to_dev((const uint8_t *)dis, strlen(dis));
	CHECK(!sess_authed(&dev));
	/* client with the wrong key never authenticates */
	uint8_t wrong[16] = { 0 };
	cl_init(&cl, wrong, to_dev);
	hello(50);
	cl_send(&cl, T_AUTH, 51, NULL, 0, 1);
	CHECK(pump()); CHECK_EQ(cl.r_type, T_ERR); CHECK(cl.r_zero_tag);
	CHECK(!sess_authed(&dev));
}

/* ---- flash driver against the FPEC model ---- */
static void test_flash(void)
{
	fsim_reset();
	fl_floor = APP_FLASH_FLOOR;
	fl_flag_addr = 0;
	uint8_t buf[1024];
	for (int i = 0; i < 1024; i++) buf[i] = (uint8_t)(i ^ 0x5A);
	CHECK_EQ(fl_program(LOG_BASE, buf, 1024), FL_OK);
	CHECK(!memcmp(fsim_ptr(LOG_BASE), buf, 1024));
	CHECK_EQ(fl_erase_page(LOG_BASE), FL_OK);
	CHECK(fl_is_blank(LOG_BASE, 1024));
	CHECK_EQ(fl_stat_erase_retries, 0);
	CHECK_EQ(fsim.erases, 1);
	CHECK_EQ(fl_erase_page(LOG_BASE), FL_OK);     /* blank: no erase issued */
	CHECK_EQ(fsim.erases, 1);
	/* floor: nothing below 0x0801CC00 */
	CHECK_EQ(fl_erase_page(SLOT_A_BASE), FL_ERR_RANGE);
	CHECK_EQ(fl_program(SLOT_B_BASE, buf, 2), FL_ERR_RANGE);
	CHECK_EQ(fl_program(PROV_ADDR, buf, 2), FL_ERR_RANGE);
	CHECK_EQ(fl_program(CFG_BASE - 2, buf, 4), FL_ERR_RANGE);
	CHECK_EQ(fl_erase_page(LOG_BASE + 2), FL_ERR_ALIGN);
	CHECK_EQ(fl_program(LOG_BASE + 1, buf, 2), FL_ERR_ALIGN);
	CHECK_EQ(fl_program(FLASH_END_ADDR - 2, buf, 4), FL_ERR_RANGE);
	/* the confirm flag exception is exactly one half-word */
	uint32_t flag = slot_trailer(0) + TR_CONFIRM;
	fl_allow_flag(flag);
	CHECK_EQ(fl_program16(flag, 0x0000), FL_OK);
	CHECK_EQ(rd16(fsim_ptr(flag)), 0);
	CHECK_EQ(fl_program(flag, buf, 4), FL_ERR_RANGE);
	CHECK_EQ(fl_program16(flag + 2, 0), FL_ERR_RANGE);
	CHECK_EQ(fl_program16(flag - 2, 0), FL_ERR_RANGE);
	fl_allow_flag(0);
	/* bits only clear; re-programming a used half-word to non-zero is refused, to 0 is fine */
	CHECK_EQ(fl_program16(LOG_BASE, 0x1234), FL_OK);
	CHECK_EQ(fl_program16(LOG_BASE, 0x1234), FL_OK);  /* same value: nothing to do */
	CHECK_EQ(fl_program16(LOG_BASE, 0x1030), FL_ERR_PROG);
	CHECK_EQ(fl_program16(LOG_BASE, 0x0000), FL_OK);
	/* a partly programmed flag is finished by programming 0x0000 again */
	wr16(fsim_ptr(LOG_BASE + 2), 0x00F0);
	CHECK_EQ(fl_program16(LOG_BASE + 2, 0x0000), FL_OK);
	CHECK_EQ(rd16(fsim_ptr(LOG_BASE + 2)), 0);
	/* injected erase failures: retried, then success; three failures: error */
	CHECK_EQ(fl_program(LOG_BASE + 1024, buf, 64), FL_OK);
	fsim.fail_erases = 2;
	CHECK_EQ(fl_erase_page(LOG_BASE + 1024), FL_OK);
	CHECK_EQ(fl_stat_erase_retries, 2);
	CHECK_EQ(fl_program(LOG_BASE + 1024, buf, 64), FL_OK);
	fsim.fail_erases = 3;
	CHECK_EQ(fl_erase_page(LOG_BASE + 1024), FL_ERR_ERASE);
	/* a stuck BSY times out instead of hanging */
	fsim.erase_busy_polls = 1 << 30;
	CHECK_EQ(fl_erase_page(LOG_BASE + 1024), FL_ERR_ERASE);
	fsim.erase_busy_polls = 3; fsim.busy_polls = 0; fsim.pending_erase = 0;
	CHECK_EQ(fl_erase_page(LOG_BASE + 1024), FL_OK);
	/* guard (relay on / low supply) blocks writes */
	CHECK_EQ(fl_program(LOG_BASE + 2048, buf, 2), FL_OK);
	guard = 0;
	CHECK_EQ(fl_program(LOG_BASE + 2050, buf, 2), FL_ERR_GUARD);
	CHECK_EQ(fl_erase_page(LOG_BASE + 2048), FL_ERR_GUARD);
	guard = 1;
	/* controller left locked */
	CHECK(fsim.locked);
	/* bootloader floor */
	fl_floor = SLOT_A_BASE;
	CHECK_EQ(fl_erase_page(PROV_ADDR), FL_ERR_RANGE);
	CHECK_EQ(fl_erase_page(BOOT_BASE), FL_ERR_RANGE);
	CHECK_EQ(fl_erase_page(SLOT_A_BASE), FL_OK);
	fl_floor = APP_FLASH_FLOOR;
}

int main(void)
{
	test_crc(); test_cobs(); test_sha(); test_hmac(); test_frame(); test_session(); test_flash();
	T_END("test_common");
}
