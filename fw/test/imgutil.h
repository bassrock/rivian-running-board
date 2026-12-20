#pragma once
/* Test helpers: fake slot images, provisioning page, direct installs. */
#include <stdint.h>
#include <string.h>
#include "../common/layout.h"
#include "../common/crc.h"
#include "../common/sha256.h"
#include "../sim/flashsim.h"

static const uint8_t TKEY[16] = { 0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF };

static inline void make_prov(const uint8_t key[16], uint8_t reverse)
{
	struct prov_page p;
	memset(&p, 0xFF, sizeof p);
	p.magic = PRV_MAGIC; p.version = 1; p.hw_id = HW_ID;
	memcpy(p.key, key, 16);
	memset(p.serial, 0, 16); memcpy(p.serial, "WTTB01234567890", 15);
	p.motor_reverse = reverse; p.swap_sides = 0;
	memcpy(p.legacy_pin, "\1\2\3\4\5\6", 6);
	p.stock_runs_l = 4117; p.stock_runs_r = 3059; p.stock_timeouts_l = 988; p.stock_timeouts_r = 2433;
	p.crc32 = crc32_update(0, &p, 1020);
	memcpy(fsim_ptr(PROV_ADDR), &p, sizeof p);
}

/* A synthetic image for slot s: vectors, descriptor, pseudo-random body. */
static inline uint32_t make_image(uint8_t *img, int slot, uint32_t size, uint32_t version, uint32_t salt)
{
	uint32_t base = slot ? SLOT_B_BASE : SLOT_A_BASE, r = salt * 2654435761u + 1;
	for (uint32_t i = 0; i < size; i++) { r = r * 1103515245u + 12345u; img[i] = (uint8_t)(r >> 16); }
	wr32(img, SP_MAX);
	wr32(img + 4, (base + 0x301) | 1);
	struct image_desc d = { DESC_MAGIC, HW_ID, (uint8_t)slot, 0, version, 0xC0FFEE00u | (salt & 0xFF), size, { 0 } };
	memcpy(img + DESC_OFFSET, &d, sizeof d);
	return size;
}

static inline void image_tag(const uint8_t *img, uint32_t size, uint8_t tag[32])
{
	hmac_sha256(TKEY, 16, img, size, tag);
}

/* Write image + install record directly (as a completed FINISH would). */
static inline void install_direct(int slot, const uint8_t *img, uint32_t size, uint32_t seq, int confirmed)
{
	uint32_t base = slot ? SLOT_B_BASE : SLOT_A_BASE, t = base + SLOT_IMAGE_MAX;
	memset(fsim_ptr(base), 0xFF, SLOT_IMAGE_MAX + PAGE_SIZE);
	memcpy(fsim_ptr(base), img, size);
	struct install_rec r = { INST_MAGIC, seq, size, crc32_update(0, img, size), { 0 } };
	image_tag(img, size, r.tag);
	memcpy(fsim_ptr(t), &r, sizeof r);
	if (confirmed) wr16(fsim_ptr(t + TR_CONFIRM), 0);
}
