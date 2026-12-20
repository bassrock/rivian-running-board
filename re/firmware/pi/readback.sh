#!/bin/sh
# Read the full 128 KB flash to $1 (default readback.bin)
cd "$(dirname "$0")"
# DBGMCU_CR IWDG_STOP|WWDG_STOP: freeze the watchdogs while the core is halted, so a long readback or
# flash does not let the open firmware's IWDG reset the chip repeatedly (it counts those as crashes).
OUT=${1:-readback.bin}
openocd -f pi-swd.cfg -c "adapter speed 500" -c "reset_config srst_only srst_nogate connect_assert_srst" -c init -c "reset halt" -c "mww 0xE0042004 0x300" -c "dump_image $OUT 0x08000000 0x20000" -c "reset run" -c shutdown >/dev/null 2>&1
sha256sum "$OUT"
