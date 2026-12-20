# Development

How the pieces fit, how to build and test them, and the conventions the code follows.

## Layout and ownership

| Part | Language | Notes |
|---|---|---|
| `fw/boot` | C11, libopencm3 | bootloader: HSI clock, slot selection, crash-loop handling, BLE DFU. ≤ 12 KB (the build fails above) |
| `fw/app/core` | C11, no hardware access | protocol, session, config store, event log, CAN decoder, motor state machines, wake timeline |
| `fw/app/hw` | C11, libopencm3 | MCU drivers and the slot A / slot B linker scripts |
| `fw/common` | C11 | COBS, CRC16/32, SHA-256/HMAC, framing, session, flash driver, slot rules, provisioning page |
| `fw/sim` | C11 | host simulator `wtsim`: the real core, DFU and flash driver on a NOR flash model |
| `tools/wtctl` | Python 3.11+ | CLI and the **reference client** (`protocol.py` is stdlib-only) |
| `tools/*.py` | Python 3 | provisioning, stock migration, install trailer, release bundle, shared image code (`wtimage.py`) |
| `ha/` | Python | Home Assistant integration; `protocol.py` / `client.py` are vendored copies of wtctl's |
| `ios/` | Swift 6 | app plus the `WTProtocol` package (codec and client) |

**[fw/PROTOCOL_V2.md](../fw/PROTOCOL_V2.md) is normative** for the wire protocol, flash layout, config blob
and key store; where it differs from `ARCHITECTURE.md`, the spec wins. Any change to messages, records or
config fields goes into the spec (with a changelog line) and into every client: wtctl first, then
`tools/sync_ha_protocol.sh` for the HA copies, then the Swift package. Clients must accept longer responses
than they know and show unknown log types raw, so the device can extend structures append-only.
Client-side readings of ambiguous spec points: `tools/wtctl/SPEC_NOTES.md`, `ios/SPEC_NOTES.md`.

Design rationale: [fw/ARCHITECTURE.md](../fw/ARCHITECTURE.md). Stock hardware and behaviour:
[re/README.md](../re/README.md).

## Toolchain

- **Arm GNU Toolchain** (`arm-none-eabi-gcc`, built here with 14.2.Rel1). The Makefiles default to
  `~/.local/arm-gnu-toolchain/bin/arm-none-eabi-`; override with `PREFIX`, e.g.
  `make -C fw PREFIX=arm-none-eabi-` if the toolchain is on your `PATH`.
- **libopencm3** as a git submodule, built once for the STM32F1 family (the GD32F103 is compatible):

  ```sh
  git submodule update --init
  make -C fw/libopencm3 TARGETS=stm32/f1 PREFIX=<same prefix>
  ```

- A host C compiler with ASan/UBSan (clang or gcc), Python 3.11+, and for the iOS part Xcode 16+ and
  optionally `xcodegen`.

## Building

```sh
make -C fw                           # bootloader + app for both slots
make -C fw FW_VERSION=0x010006       # set the app version (0xMMmmpp); bootloader: BOOT_VERSION
make -C fw clean                     # needed after changing FW_VERSION: the version is not a make dependency
```

Outputs: `fw/boot/build/boot.bin`, `fw/app/build/app_slotA.bin`, `fw/app/build/app_slotB.bin`. The app
build also stamps the image descriptor (`fw/app/mkdesc.py`) and **fails if any CAN transmit code is
linked or referenced**.

`fw/bringup/` is the first bring-up image (LEDs, clocks, BLE echo), kept for reference; see
`fw/bringup/RESULTS.md`.

## Tests

| Command | Covers |
|---|---|
| `make -C fw test` | builds the firmware, then host tests (common, bootloader, app) with ASan/UBSan, motor and CAN replay tests, the simulator integration test, and `tools/tests` |
| `cd tools/wtctl && pip install -e '.[test]' && pytest` | codec vectors, every message, session, client against the fake device, OTA with resume and rollback |
| `cd ha && pip install -r requirements_test.txt -e ../tools/wtctl && pytest` | HA config flow, device, setup |
| `cd ios/WTProtocol && swift test` | Swift codec and client against the in-package demo device |
| `python3 -m unittest discover -s tools/tests -q` (repo root) | provisioning, migration, install and release tools (also run by `make -C fw test`) |

`make -C fw/sim test` runs only the simulator test. The CAN replay test (`fw/app/test/replay.c`) needs a
truck capture that is not in the repo and is skipped without it; record your own with
`re/tools/canlog.py` and pass it with `make -C fw/app/test CAP=<file>`.

On hardware: `fw/bench/bench_test.py` (protocol, OTA, resume, rollback, rejected FINISH, CAN-silent) and
`fw/bench/sleep_test.py` (sleep without a reset) run on the Pi next to a board fed 3.3 V. Results:
[fw/BENCH_RESULTS.md](../fw/BENCH_RESULTS.md).

## Simulator

`wtsim` runs the real firmware logic natively and speaks the protocol on TCP port 7590:

```sh
make -C fw/sim
fw/sim/build/wtsim --init --key 00112233445566778899aabbccddeeff \
    --image fw/app/build/app_slotA.bin --flash /tmp/wt.flash --doors
wtctl --tcp localhost:7590 --key 00112233445566778899aabbccddeeff status
```

A control port (`nc localhost 7591`) opens and closes doors, cuts CAN, changes the supply, resets, and cuts
power at a chosen flash operation. Options and commands: [fw/sim/README.md](../fw/sim/README.md). The iOS
app can connect to it too, and `python -m wtctl.fakedev --key <hex32>` is a lighter Python stand-in.

## Releases

```sh
make -C fw clean && make -C fw FW_VERSION=0x010007
python3 tools/mkrelease.py [--build fw/app/build] [--out DIR]
```

`mkrelease.py` checks both image descriptors (magic, hardware id, slot, size, same version and git hash) and
writes a deterministic `wt-fw-<version>.zip` with `app_slotA.bin`, `app_slotB.bin` and `manifest.json`.
Bundles are not signed: every client computes the HMAC tag with the device's own key at install time.

For a first install or SWD recovery, `tools/mkinstall.py` builds a slot trailer (install record + confirmed
flag) for an image; see [GETTING_STARTED.md](GETTING_STARTED.md#5-build-or-get-the-firmware).

## Conventions

- **Safety rules are code, not configuration.** Hard limits (max run 3.5 s, over-current ceiling, dead time
  ≥ 200 ms, deploy rate ≤ 24/min) are compiled in; config can only tighten them. Never energise both coils
  of one motor. Over-current is cut in the ADC interrupt; the watchdog is fed only from the main loop after
  every task checked in.
- **CAN is receive-only.** Do not add transmit code; the build check will reject it.
- **Anti-brick rules** for flash (trailer erased first, install record magic written last, tolerant flag
  reading, only the bootloader erases slots) are in the spec, section 7. Keep the power-cut tests passing.
- **Hardware-independent core.** Logic goes in `fw/app/core` behind `hw.h` so it runs in host tests and the
  simulator; `fw/app/hw/main.c` stays a thin driver layer.
- C11 with `-Wall -Wextra -Werror`, `-Os` for the target; tabs for indentation in C. Python: type hints in
  wtctl, stdlib-only codec.
- Field findings are recorded where they change behaviour: the spec changelog, `ARCHITECTURE.md`, the
  commit message (with the measured numbers), and a host test that reproduces the field case.
- RE notes tag claims as **[C]** confirmed in code/dump, **[V]** verified from a capture, **[I]** inferred,
  **[A]** assumption.
- Commit messages: `Area: what changed` (e.g. `wtctl: …`, `1.0.6: …`, `Sleep loop: …`).
- Never commit vendor binaries or app code, stock dumps, BLE snoops or truck CAN logs (`.gitignore` covers
  the usual paths). Use the placeholder serial `WTTB01234567890` and address `00:10:80:12:34:56` in docs
  and tests.
