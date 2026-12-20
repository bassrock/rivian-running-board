#pragma once
/* Config blob v1 (PROTOCOL_V2.md section 7): defaults, validation, mapping onto motor/doors/speed. */
#include <stdint.h>
#include "doors.h"
#include "motor.h"

#define CFG_SIZE     256
#define CFG_MAGIC    0x4643
#define CFG_VERSION  1
#define CFG_OPT_NO_SLEEP 0x01
#define CFG_OPT_BENCH_SLEEP 0x02   /* sleep even without 12 V (bench test of the sleep/wake path) */

enum cfg_reason { CFG_OK = 0, CFG_BAD_CRC = 1, CFG_BAD_RANGE = 2, CFG_BAD_FLASH = 3 };
enum app_mode { MODE_AUTO = 0, MODE_MANUAL = 1, MODE_OBSERVE = 2, MODE_DISABLED = 3 };

/* offsets */
#define CO_MODE 6
#define CO_BITRATE 7
#define CO_NRULES 29
#define CO_RULES 32
#define CO_SPEED 224
#define CO_OPTIONS 240
#define CO_CRC 252

struct speed_rule {
	uint16_t id;
	uint8_t byte, len, big_endian, enabled;
	uint16_t scale_x100, deploy_max, retract_above;
};

void cfg_defaults(uint8_t b[CFG_SIZE], uint8_t mode);
void cfg_seal(uint8_t b[CFG_SIZE]);                       /* recompute the CRC (device-built blobs only) */
int cfg_check(const uint8_t b[CFG_SIZE]);                 /* enum cfg_reason */
/* Apply a checked blob. Motor fields are clamped to the compiled hard limits again. */
void cfg_to_motor(const uint8_t b[CFG_SIZE], struct motor_cfg *m);
void cfg_to_doors(const uint8_t b[CFG_SIZE], struct doors *d);   /* keeps decoder state of unchanged rules */
void cfg_to_speed(const uint8_t b[CFG_SIZE], struct speed_rule *s);
