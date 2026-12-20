# Reverse-engineering material

How the stock WT1075N controller, its BLE protocol and the truck's door signals were worked out. None of
this is needed to install the open firmware; it is here so others can check the findings and extend them.

| Path | Contents |
|---|---|
| `PROTOCOL.md` | the stock BLE protocol (from the vendor's WeChat MiniProgram, confirmed against a BLE capture) |
| `can/` | CAN notes (`DOORS.md`), the opendbc reference DBC and its attribution ([can/README.md](can/README.md)) |
| `firmware/HARDWARE.md` | board and pin map: relays, current sense, CAN, BLE module, RS-485, clocks, watchdog |
| `firmware/STOCK_LOGIC.md` | stock application behaviour: door logic, motor state machine, sleep, config format |
| `firmware/BOOTLOADER.md` | stock bootloader and its OTA mechanism |
| `firmware/dump/` | notes, OpenOCD config and logs of the stock flash dump (the dump itself is not included) |
| `firmware/pi/` | Raspberry Pi SWD scripts: `readback.sh`, `restore.sh`, `flash_at.sh`, `flash.tcl`, `pi-swd.cfg`; `WRP.md` (bootloader write protection, not applied); BLE test scripts |
| `firmware/found/` | notes on firmware and documents found online (notes only, no files) |
| `tools/` | stock-protocol BLE client (`rb.py`), BLE snoop decoder, MiniProgram unpacker, listen-only CAN logger and analysers |
| `canable2-listen-only.patch` | CANable 2.0 firmware patch that disables transmit, for safe captures |

Claims in these notes are tagged **[C]** confirmed in code or the dump (with the address), **[V]** verified
from a capture, **[I]** inferred.

## Intentionally not in this repository

- **Vendor binaries**: the stock firmware dump (`firmware/dump/*.bin`) and any firmware found online.
- **Vendor app code**: the unpacked and prettified MiniProgram (`raw/`, `unpacked/`, `pretty/`, `src/`).
  `PROTOCOL.md` describes the protocol; it does not reproduce the code.
- **Personal captures**: BLE snoop logs (`capture/`) and truck CAN logs (`can/captures/`), which can contain
  device identifiers and the VIN.
- Third-party clones such as the CANable firmware (only the patch is kept).

These paths are in `.gitignore`. Some notes still refer to these files by name (for example
`can/captures/cap3-live-doors.log`); record your own with `tools/canlog.py`, and make your own stock dump
with `firmware/pi/readback.sh` ([docs/GETTING_STARTED.md](../docs/GETTING_STARTED.md#3-back-up-the-stock-flash)).
