# Write protection for the bootloader (documented, NOT applied yet)

The bootloader (pages 0-11) can be write-protected with the option bytes. On the GD32F103/STM32F103
(128 KB, medium density) each WRP bit covers 4 pages, so pages 0-11 are WRP bits 0-2 (WRP0 = 0xF8).
Do not apply until the bootloader is final: removing WRP needs an option-byte erase over SWD.

    openocd -f pi-swd.cfg -c "adapter speed 500" -c "reset_config srst_only srst_nogate connect_assert_srst" \
      -c init -c "reset halt" -c "stm32f1x options_write 0 SWWDG NORSTSTNDBY NORSTSTOP" \
      -c "flash protect 0 0 2 on" -c "reset run" -c shutdown

Check: `stm32f1x options_read 0` shows the write protection mask (bits 0-2 cleared). Undo:
`flash protect 0 0 2 off` (or `stm32f1x unlock 0`, which also erases the option bytes; RDP stays off).
RDP must stay level 0 so that SWD recovery remains possible.
