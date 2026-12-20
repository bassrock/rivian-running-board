#pragma once
/* Flash layout and persistent structures, PROTOCOL_V2.md section 7. Little-endian, packed. */
#include <stdint.h>

#define FLASH_BASE_ADDR   0x08000000u
#define FLASH_TOTAL       (128u * 1024u)
#define FLASH_END_ADDR    (FLASH_BASE_ADDR + FLASH_TOTAL)
#define PAGE_SIZE         1024u
#define PAGE_OF(a)        (((a) - FLASH_BASE_ADDR) / PAGE_SIZE)

#define BOOT_BASE         0x08000000u
#define BOOT_SIZE         (12u * 1024u)
#define PROV_ADDR         0x08003000u
#define SLOT_A_BASE       0x08003400u
#define SLOT_B_BASE       0x08010000u
#define SLOT_IMAGE_MAX    51200u            /* 50 pages */
#define SLOT_PAGES        50u
#define SLOT_TRAILER_OFF  SLOT_IMAGE_MAX    /* trailer = page after the image area */
#define CFG_BASE          0x0801CC00u       /* 4 pages: bank 0 = pages 115-116, bank 1 = 117-118 */
#define CFG_BANK_SIZE     2048u
#define LOG_BASE          0x0801DC00u       /* 9 pages */
#define LOG_PAGES         9u
#define APP_FLASH_FLOOR   CFG_BASE          /* the app writes nothing below this except its confirm flag */

#define SRAM_BASE         0x20000000u
#define SRAM_SIZE         (20u * 1024u)
#define HANDOFF_ADDR      0x20004FF0u
#define SP_MAX            HANDOFF_ADDR

#define HW_ID             0x0D75u
#define DESC_OFFSET       0x200u
#define IMAGE_MIN_SIZE    0x220u

#define PRV_MAGIC         0x31565250u       /* 'PRV1' */
#define DESC_MAGIC        0x4D495457u       /* 'WTIM' */
#define INST_MAGIC        0x54534E49u       /* 'INST' */
#define HOFF_MAGIC        0x46464F48u       /* 'HOFF' */

static inline uint32_t slot_base(int slot) { return slot ? SLOT_B_BASE : SLOT_A_BASE; }
static inline uint32_t slot_trailer(int slot) { return slot_base(slot) + SLOT_TRAILER_OFF; }

struct __attribute__((packed)) prov_page {
	uint32_t magic;
	uint16_t version, hw_id;
	uint8_t key[16];
	char serial[16];
	uint8_t motor_reverse, swap_sides;
	uint8_t legacy_pin[6];
	uint32_t stock_runs_l, stock_runs_r, stock_timeouts_l, stock_timeouts_r;
	uint8_t reserved[1020 - 64];
	uint32_t crc32;
};
_Static_assert(sizeof(struct prov_page) == 1024, "prov page");

struct __attribute__((packed)) image_desc {
	uint32_t magic;
	uint16_t hw_id;
	uint8_t slot, reserved0;
	uint32_t version, git, size;
	uint8_t reserved[12];
};
_Static_assert(sizeof(struct image_desc) == 32, "descriptor");

struct __attribute__((packed)) install_rec {
	uint32_t magic, seq, size, crc32;
	uint8_t tag[32];
};
#define TR_TRY      0x040u   /* 3 half-words */
#define TR_CONFIRM  0x046u
#define TR_BAD      0x048u

struct __attribute__((packed)) handoff {
	uint32_t magic;
	uint8_t request, wdt_resets, flags, reset_reason;
	uint8_t last_state_l, last_state_r;   /* motor state per side (app), restored after a reset */
	uint8_t last_door_l, last_door_r;     /* last valid door value per side the state goes with */
	uint8_t reserved[4];
};
_Static_assert(sizeof(struct handoff) == 16, "handoff");

enum reset_reason { RR_UNKNOWN, RR_POWER, RR_PIN, RR_SOFT, RR_IWDG, RR_WWDG, RR_LOWPOWER };

static inline uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static inline uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static inline void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static inline void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
