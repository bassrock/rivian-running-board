# Rivian running-board controller: open firmware

Open replacement firmware, tools and clients for an aftermarket power running-board kit for the Rivian
R1T / R1S (Gen 1). The kit's controller box is a **WT1075N** board (GD32F103 MCU, BLE UART module, CAN
transceiver) that advertises over Bluetooth as `WTTB…` (its serial number).

The project started because the stock box stopped deploying the steps. The cause turned out to be a
rodent-chewed CAN wire in the kit harness, but along the way the stock firmware, its BLE protocol and the
truck's door signals were reverse engineered, and a new firmware was written that is easier to diagnose
and update.

## Status

Firmware **1.0.6** runs in a 2023 Gen 1 Rivian and has been validated there:

- automatic deploy / retract from the truck's CAN door signals (frame 0x245), listen-only;
- control and configuration over Bluetooth (CLI, iOS app, Home Assistant);
- A/B over-the-air updates over Bluetooth with automatic rollback;
- black-box diagnostics: persistent event log, CAN snapshot ring, wake timeline, bus-health counters.

Not supported (yet): the boards' LED light bars (RS-485), hall-sensor motor types, Bluetooth while the
truck is asleep.

## Safety: read this first

- **This moves heavy hardware next to people.** A step that deploys or retracts at the wrong moment can
  pinch or trip someone, especially children. Test with nobody near the boards, and keep `wtctl mode
  observe` (decode and log, never move) or `disabled` in mind while you test.
- **The firmware never transmits on the vehicle CAN bus.** The CAN controller runs in silent mode (no ACK,
  no error frames), the transceiver's silent pin is held high, the TX pin is a GPIO held recessive, and no
  transmit code exists; the build fails if any is linked (`fw/app/Makefile`).
- **Never connect the debug probe's 3.3 V and the vehicle's 12 V at the same time.** Do all SWD work with
  the box unplugged from the truck harness, powered from the probe. Disconnect the probe before the box
  goes back into the truck.
- **Keep your stock flash backup.** The stock firmware is not in this repo and cannot be downloaded from
  here. Your SWD readback is the only way back to stock. Make several readbacks, check they match, and
  keep copies off the Raspberry Pi.
- **Use at your own risk.** This is an independent hobby project. It is not affiliated with, endorsed by or
  supported by Rivian or the running-board kit's manufacturer or seller. Installing it may void any
  warranty on the kit.

## Hardware compatibility

| Item | Known-good value | Notes |
|---|---|---|
| Controller | WT1075N board, GD32F103 (128 KB flash, 20 KB RAM) | `DBGMCU_IDCODE` 0x13030410 |
| Stock firmware | V09.01.53 | other versions: unknown, `tools/migrate_stock.py` will refuse what it does not recognise |
| Read protection | off (RDP level 0) | required for the SWD backup |
| BLE name | `WTTB…` (serial), service FFE0 | example in this repo: `WTTB01234567890` |
| Stock CAN profile | Rivian entry: ID 0x245, 500 kbit/s, door bits in byte 2 | |
| Motor type | 0 (current sensing only, no hall sensors) | |
| Vehicle | Rivian R1T / R1S Gen 1 | validated in a 2023 Gen 1 vehicle |

If your box differs in any of these, stop after the backup and open an issue with what you found.

## Quick start

The full walk-through is [docs/GETTING_STARTED.md](docs/GETTING_STARTED.md). In short:

1. Wire a Raspberry Pi (or other SWD probe) to the board's P1 header, box out of the truck.
2. Back up the stock flash (`re/firmware/pi/readback.sh`), twice, and compare.
3. `tools/provision.py --stock stock.bin`: per-device key, migrated stock settings.
4. Build (`make -C fw`), make the slot-A install trailer (`tools/mkinstall.py`), flash the combined image
   (`re/firmware/pi/restore.sh`).
5. Disconnect the probe, put the box back in the truck, check `wtctl status`, `wtctl health`, `wtctl log`.
6. Later updates go over Bluetooth: `wtctl ota wt-fw-<version>.zip`.

Back to stock at any time: `restore.sh stock.bin` over SWD.

## Documentation

| Document | For |
|---|---|
| [docs/GETTING_STARTED.md](docs/GETTING_STARTED.md) | backup, provisioning, install, first tests, restore, updates |
| [docs/USAGE.md](docs/USAGE.md) | `wtctl`, iOS app, Home Assistant, modes, settings, reading the black box |
| [docs/VEHICLE_NOTES.md](docs/VEHICLE_NOTES.md) | what we know about the Rivian Gen 1 CAN signals, sleep and wake timing |
| [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md) | toolchain, build, tests, simulator, releases, conventions |
| [docs/TESTFLIGHT.md](docs/TESTFLIGHT.md) | weekly automatic TestFlight builds of the iOS app (GitHub Actions) |
| [fw/INSTALL.md](fw/INSTALL.md) | short in-vehicle install checklist |
| [fw/PROTOCOL_V2.md](fw/PROTOCOL_V2.md) | the BLE protocol, flash layout and config format (normative) |
| [fw/ARCHITECTURE.md](fw/ARCHITECTURE.md) | design decisions: flash map, OTA, motor safety, CAN, sleep |
| [re/README.md](re/README.md) | reverse-engineering notes on the stock hardware, firmware and protocol |

## Repository map

```
fw/              firmware
  boot/          bootloader (12 KB, BLE DFU, A/B slot selection)
  app/           application (core/ = hardware-independent logic, hw/ = MCU drivers)
  common/        framing, session crypto, flash driver, slot rules (shared by boot and app)
  sim/           host simulator (wtsim) running the real firmware logic
  test/          host tests;  bench/ bench scripts;  bringup/ first bring-up image
  libopencm3/    git submodule
tools/
  wtctl/         Python CLI and reference protocol client
  provision.py   per-device key + provisioning page + migrated config
  migrate_stock.py, mkinstall.py, mkrelease.py, wtimage.py, sync_ha_protocol.sh
ha/              Home Assistant custom integration
ios/             iOS app (SwiftUI) and the WTProtocol Swift package
re/              reverse engineering: stock BLE protocol, CAN notes, stock firmware analysis, SWD scripts
docs/            user and developer guides
```

Vendor firmware binaries, the vendor's app code and personal captures (BLE snoops, truck CAN logs) are
intentionally not in this repository.

## Third-party material

- `fw/libopencm3`: [libopencm3](https://github.com/libopencm3/libopencm3), LGPL-3.0, as a git submodule.
- `re/can/rivian_primary_actuator.dbc`: from comma.ai's opendbc, MIT license; see
  [re/can/README.md](re/can/README.md).

## License

MIT; see [LICENSE](LICENSE). Third-party files keep their own licenses (above): libopencm3 is LGPL-3.0
(linked statically into the firmware; the firmware source is all here, so it can be relinked),
opendbc's DBC is MIT.
