# Rivian running-board controller: open firmware

Reverse engineering and replacement firmware for an aftermarket Rivian R1S/R1T power running-board kit
(controller board "WT1075N", GD32F103 + BLE UART module + CAN).

- `re/PROTOCOL.md`: stock BLE protocol (from the WeChat MiniProgram)
- `re/can/DOORS.md`: door signals on the truck's 500k CAN bus
- `re/firmware/`: stock firmware analysis, SWD backup/restore scripts for a Raspberry Pi (`re/firmware/pi/`)
- `re/tools/`: BLE CLI, listen-only CAN logger/analysers
- `re/canable2-listen-only.patch`: CANable 2.0 firmware patch (bus-monitoring, TX disabled)
- `fw/`: new firmware (bootloader + app), WIP

The vendor's firmware binary and app code are intentionally not in this repo.
