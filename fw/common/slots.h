#pragma once
/* Slot trailers, bootability, boot decision and DFU target slot (PROTOCOL_V2.md sections 7-8). */
#include <stdint.h>
#include "layout.h"

struct slot_info {
	uint8_t rec;          /* install record magic present and fields plausible */
	uint8_t valid;        /* rec and image CRC32 matches */
	uint8_t vectors;      /* vector table and descriptor sane */
	uint8_t confirmed, tries_left, bad;
	uint32_t seq, size, crc32;
	uint32_t version, git;
};

void slot_read(int slot, struct slot_info *si);              /* computes the image CRC32 when rec */
int slot_bootable(const struct slot_info *si);
int slot_vectors_ok(int slot, uint32_t size);                /* SP <= SP_MAX in RAM, reset inside image */
int slot_desc_ok(int slot, uint32_t size);                   /* magic, hw_id, slot id, size */
uint32_t flash_crc32(uint32_t addr, uint32_t n);

/* Boot decision: returns 0/1 = slot to boot, -1 = stay in DFU. skip_best: crash loop, boot the next
 * bootable slot. Burns a try flag of an unconfirmed slot first and marks slots bad that are unconfirmed
 * with no tries left (both are half-word programs, never an erase). */
int boot_decide(int skip_best);
/* Best bootable slot (highest seq) without side effects, or -1. */
int slot_best(void);
/* DFU target per section 8: the other slot than "keep". */
int dfu_target(void);
/* FW_INFO info record (20 B). */
void slot_info_put(const struct slot_info *si, uint8_t out[20]);
