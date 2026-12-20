# WT1075N stock flash dump (2026-12-19)

- MCU: GD32F103 (DBGMCU_IDCODE 0x13030410), Cortex-M3 r2p1, 128 KB flash / 20 KB SRAM
- Read protection: OFF (option byte RDP = 0x5AA5, FLASH_OBR = 0x03FFFFFC)
- Dumped over SWD from a Raspberry Pi 4 (the Pi, <pi-address>) with OpenOCD bcm2835gpio; config in pi-swd.cfg
  - Wiring: P1 VCC->pin1 (3V3), GND->pin6, SWCLK->pin22 (GPIO25), SWDIO->pin18 (GPIO24), RST->pin12 (GPIO18)
  - Must connect under reset (`reset_config srst_only srst_nogate connect_assert_srst`); a normal attach times out on CDBGPWRUPACK
- 3 dumps identical: sha256 1061c67f84970496a704459291ce2cde29f68c9a534292aad56334c4c8027c9a
- Firmware version per BLE: V09.01.53. Serial stored in flash: WTTB01234567890

## Layout
| Range | Contents |
|---|---|
| 0x08000000–~0x08004000 | bootloader (vector table @0, SP 0x20001c58, reset 0x080019bd) |
| 0x08005000–~0x08016000 | application (vector table @0x5000, SP 0x200012e8, reset 0x0800dde5) |
| ~0x0801E400–0x0801FC84 | config/data pages (serial number, settings) |

Strings: AT+STARTEN / AT+SLEEP / AT+DEFAULT (talks to the BLE module over UART).
