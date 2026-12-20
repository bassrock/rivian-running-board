#!/bin/sh
# Flash an image to the WT1075N GD32F103 over SWD (robust, verified).
# usage: ./restore.sh [image.bin]   (default: stock.bin = verified stock dump)
IMG=${1:-stock.bin}
cd "$(dirname "$0")"
# DBGMCU_CR IWDG_STOP|WWDG_STOP: freeze the watchdogs while the core is halted, so a long readback or
# flash does not let the open firmware's IWDG reset the chip repeatedly (it counts those as crashes).
echo "image $IMG sha256 $(sha256sum "$IMG" | cut -c1-16)"
openocd -f pi-swd.cfg -f flash.tcl -c "adapter speed 500" \
  -c "reset_config srst_only srst_nogate connect_assert_srst" \
  -c init -c "reset halt" -c "mww 0xE0042004 0x300" -c "wt_flash $IMG" -c "reset run" -c shutdown > restore.log 2>&1
grep -E "retry|WT_FLASH_OK|verified|Error" restore.log
grep -q WT_FLASH_OK restore.log || { echo "FAILED - see restore.log; rerun ./restore.sh stock.bin"; exit 1; }
./readback.sh rb_after.bin
