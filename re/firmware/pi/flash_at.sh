#!/bin/sh
# Flash an image at a page-aligned address over SWD, erasing only the pages it covers (verified).
# usage: ./flash_at.sh image.bin 0x08003000
# Pages: 0-11 bootloader 0x08000000, 12 provisioning 0x08003000, slot A 0x08003400 (trailer 0x0800FC00),
#        slot B 0x08010000 (trailer 0x0801C800), config 0x0801CC00, event log 0x0801DC00.
IMG=$1; ADDR=$2
[ -n "$IMG" ] && [ -n "$ADDR" ] || { echo "usage: $0 image.bin 0xADDR"; exit 2; }
cd "$(dirname "$0")"
# DBGMCU_CR IWDG_STOP|WWDG_STOP: freeze the watchdogs while the core is halted, so a long readback or
# flash does not let the open firmware's IWDG reset the chip repeatedly (it counts those as crashes).
echo "image $IMG sha256 $(sha256sum "$IMG" | cut -c1-16) @ $ADDR"
openocd -f pi-swd.cfg -f flash.tcl -c "adapter speed 500" \
  -c "reset_config srst_only srst_nogate connect_assert_srst" \
  -c init -c "reset halt" -c "mww 0xE0042004 0x300" -c "wt_flash_at $IMG $ADDR" -c "reset run" -c shutdown > flash_at.log 2>&1
grep -E "retry|WT_FLASH_OK|verified|Error" flash_at.log
grep -q WT_FLASH_OK flash_at.log || { echo "FAILED - see flash_at.log"; exit 1; }
