#!/bin/sh
# Read the full 128 KB flash to $1 (default readback.bin)
cd "$(dirname "$0")"
OUT=${1:-readback.bin}
openocd -f pi-swd.cfg -c "adapter speed 500" -c "reset_config srst_only srst_nogate connect_assert_srst" -c init -c "reset halt" -c "dump_image $OUT 0x08000000 0x20000" -c "reset run" -c shutdown >/dev/null 2>&1
sha256sum "$OUT"
