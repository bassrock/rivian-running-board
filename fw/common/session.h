#pragma once
/*
 * Authenticated session, PROTOCOL_V2.md sections 3-4: HELLO/AUTH, HMAC tags over per-direction counters,
 * replay window, bad-tag lockout, one-entry response cache, idle timeout. Shared by bootloader and app.
 */
#include <stddef.h>
#include <stdint.h>
#include "sha256.h"
#include "frame.h"

enum msg_type {
	T_HELLO = 0x01, T_AUTH = 0x02, T_STATUS = 0x03, T_MOVE = 0x04, T_STOP = 0x05, T_SET_MODE = 0x06,
	T_CFG_GET = 0x07, T_CFG_SET = 0x08, T_CFG_COMMIT = 0x09, T_LOG_READ = 0x0B, T_BUS_HEALTH = 0x0C,
	T_CAN_CENSUS = 0x0D, T_CAN_SUBSCRIBE = 0x0E, T_CAN_SNAPSHOT = 0x0F, T_FW_INFO = 0x10, T_CONFIRM = 0x11,
	T_ENTER_DFU = 0x12, T_REBOOT = 0x13, T_SUBSCRIBE_STATUS = 0x14, T_WAKE_TIMELINE = 0x15,
	T_DFU_INFO = 0x20, T_PAGE_CRCS = 0x21, T_DATA = 0x22, T_PAGE_END = 0x23, T_FINISH = 0x24, T_BOOT = 0x25,
	T_N_EVENT = 0xC0, T_N_STATUS = 0xC1, T_N_CAN_RECORDS = 0xC2, T_ERR = 0xFF,
};
enum err_code { E_UNSUPPORTED = 1, E_AUTH = 2, E_BAD_ARG = 3, E_BUSY = 4, E_STATE = 5, E_FLASH = 6, E_LOCKED = 7, E_TOO_BIG = 8 };

#define SESS_IDLE_MS     60000u
#define SESS_LOCK_MS     30000u
#define SESS_MAX_BAD     5
#define SESS_WINDOW      16

enum sess_state { S_NONE, S_HELLO, S_AUTH };

struct session;
struct sess_ops {
	/* Fill HELLO_R after dn (33 B: proto, mode, caps, hw_id, fw_version, git, serial). */
	void (*hello_info)(uint8_t out[33]);
	/* Up to 16 bytes of entropy for dn (timer, ADC noise, boot count). Returns length. */
	size_t (*entropy)(uint8_t out[16]);
	/* Execute an authenticated request. Return the response length and set *rtype (type|0x80 or T_ERR),
	 * or return -1 for no response (DATA). resp holds up to FR_MAX_PAYLOAD bytes. */
	int (*handle)(uint8_t type, const uint8_t *p, size_t n, uint8_t *resp, uint8_t *rtype);
	/* Session ended (new HELLO, module event, idle, lockout): drop subscriptions and staging.
	 * idle != 0 when it ended by the 60 s idle rule (the app/bootloader pulses BLE power). */
	void (*ended)(int idle);
	void (*on_auth)(void);                       /* AUTH accepted: reset CFG staging */
	void (*send)(const uint8_t *wire, size_t n); /* queue bytes for the paced UART output */
};

struct session {
	const struct sess_ops *ops;
	uint8_t key[16];
	struct hmac ks;          /* HMAC context keyed with Ks */
	uint8_t state;
	uint32_t tx_ctr, last_rx;
	uint8_t bad, notif_seq;
	uint32_t lock_until, last_valid, hello_n;
	uint8_t locked;
	uint8_t nokey;           /* no valid provisioning page: nothing authenticates */
	/* response cache */
	uint8_t c_valid, c_type, c_seq, c_rtype, c_len;
	uint8_t c_buf[FR_MAX_PAYLOAD];
	uint32_t st_bad_crc, st_bad_tag, st_frames;
};

void sess_init(struct session *s, const struct sess_ops *ops, const uint8_t key[16]);  /* key NULL: no key */
void sess_rx(struct session *s, const uint8_t *raw, size_t n, uint32_t now);  /* CRC-checked raw frame */
void sess_module_event(struct session *s);                                   /* +CONNECTED / +DISCONNECTED */
void sess_poll(struct session *s, uint32_t now);                             /* idle timeout */
int sess_authed(const struct session *s);
/* Send a notification (only on an authenticated session). Returns 0 if sent. */
int sess_notify(struct session *s, uint8_t type, const uint8_t *p, size_t n);
/* Helpers for handlers */
static inline int sess_err(uint8_t *resp, uint8_t *rtype, uint8_t req, uint8_t code)
{
	resp[0] = req; resp[1] = code; *rtype = T_ERR; return 2;
}
/* tag = HMAC(ctx, dir|ctr|type|seq|payload)[0:4] (exported for tests and the simulator's client) */
void sess_tag(const struct hmac *ks, uint8_t dir, uint32_t ctr, uint8_t type, uint8_t seq,
	      const uint8_t *p, size_t n, uint8_t tag[4]);
void sess_derive(const uint8_t key[16], const uint8_t cn[8], const uint8_t dn[8], struct hmac *ks);
