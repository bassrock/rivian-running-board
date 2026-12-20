#include "bootcore.h"
#include "../common/layout.h"
#include "../common/prov.h"
#include "../common/slots.h"
#include <string.h>

struct bootcore bc;

static void hello_info(uint8_t o[33])
{
	o[0] = 2; o[1] = 0; o[2] = 1;          /* proto 2.0, mode bootloader */
	wr32(o + 3, 1u << 1);                  /* caps: DFU */
	wr16(o + 7, HW_ID);
	wr32(o + 9, bc.version);
	wr32(o + 13, bc.git);
	memcpy(o + 17, bc.serial, 16);
}

static int handle(uint8_t type, const uint8_t *p, size_t n, uint8_t *r, uint8_t *rt)
{
	return dfu_handle(&bc.d, type, p, n, r, rt, bc.reset_reason);
}

static void ended(int idle) { if (idle && bc.plat->ble_pulse) bc.plat->ble_pulse(); }
static void send(const uint8_t *w, size_t n) { bc.plat->send(w, n); }
static size_t entropy(uint8_t o[16]) { return bc.plat->entropy(o); }

static const struct sess_ops ops = { hello_info, entropy, handle, ended, 0, send };

void bc_init(const struct bootcore_plat *plat, uint32_t now, uint8_t reset_reason, uint32_t version, uint32_t git)
{
	memset(&bc, 0, sizeof bc);
	bc.plat = plat;
	bc.reset_reason = reset_reason;
	bc.version = version;
	bc.git = git;
	const struct prov_page *pv = prov_get();
	if (pv) memcpy(bc.serial, pv->serial, 16);
	sess_init(&bc.s, &ops, pv ? pv->key : 0);
	dfu_init(&bc.d, pv ? pv->key : 0);
	bc.d.boot_ver = version;
	frx_init(&bc.rx);
	bc.last_activity = now;
}

void bc_rx(const uint8_t *b, size_t n, uint32_t now)
{
	for (size_t i = 0; i < n; i++) {
		int r = frx_byte(&bc.rx, b[i]);
		if (r == FR_FRAME) {
			uint32_t v0 = bc.s.last_valid;
			sess_rx(&bc.s, bc.rx.raw, bc.rx.rawlen, now);
			if (bc.s.last_valid != v0 || bc.rx.raw[0] == T_HELLO) bc.last_activity = now;
		} else if (r == FR_CONNECTED || r == FR_DISCONNECTED) {
			sess_module_event(&bc.s);
		}
	}
}

int bc_poll(uint32_t now)
{
	sess_poll(&bc.s, now);
	if (bc.d.boot_req) return BC_BOOT;
	if (now - bc.last_activity >= DFU_IDLE_MS) return BC_TIMEOUT;
	return BC_NONE;
}
