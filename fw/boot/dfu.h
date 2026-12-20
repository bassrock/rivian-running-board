#pragma once
/* Bootloader DFU message handling (PROTOCOL_V2.md section 8), platform independent. */
#include <stddef.h>
#include <stdint.h>

struct dfu {
	const uint8_t *key;     /* device key (provisioning page) */
	int target;             /* target slot, fixed at entry */
	uint16_t page;          /* page held in buf, 0xFFFF = none */
	uint8_t have;           /* received fragment bitmap */
	uint8_t buf[1024];
	uint8_t boot_req;       /* BOOT/REBOOT accepted: reset after the response is sent */
	uint32_t boot_ver, boot_git;
	uint32_t st_pages_written, st_pages_skipped, st_data;
};

void dfu_init(struct dfu *d, const uint8_t *key);
/* Session handler for mode 1 (see struct sess_ops.handle). reset_reason is reported in FW_INFO. */
int dfu_handle(struct dfu *d, uint8_t type, const uint8_t *p, size_t n, uint8_t *resp, uint8_t *rtype,
	       uint8_t reset_reason);
