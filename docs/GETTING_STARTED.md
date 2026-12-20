# Getting started

From a stock WT1075N box to the open firmware running in the truck, and back again if you need to. Read
the safety section of the [README](../README.md) first.

Time: an evening for the first install. Later firmware updates take a minute over Bluetooth.

## 1. What you need

| Item | Notes |
|---|---|
| Raspberry Pi with a 40-pin header | The scripts in `re/firmware/pi/` bit-bang SWD from a Pi 4 with OpenOCD's `raspberrypi-native` driver. A Pi 5 uses a different GPIO block and is untested with this config |
| OpenOCD 0.12 or later on the Pi | the config uses the `adapter gpio` syntax; `sudo apt install openocd` on current Raspberry Pi OS |
| 5 female-female jumper wires | to the board's P1 header |
| A computer with Bluetooth LE, Python 3.11+ | for `wtctl` and the host tools (macOS or Linux) |
| Optional: iPhone (iOS 17+) or Home Assistant | see [USAGE.md](USAGE.md) |
| Optional: Arm GNU toolchain | only to build the firmware yourself, see [DEVELOPMENT.md](DEVELOPMENT.md) |

Another SWD probe (ST-Link, CMSIS-DAP, J-Link) should work with the equivalent OpenOCD commands, but only
the Pi scripts have been used here. The probe must be able to hold the reset line: the stock firmware only
attaches with *connect under reset*.

On the computer:

```sh
git clone --recurse-submodules <this repo>   # or: git submodule update --init
pip install ./tools/wtctl                    # add '[qr]' to print QR codes from wtctl
```

## 2. Open the box and wire SWD

1. Unplug the controller box from the truck harness and take it to the bench. **It must not be connected
   to 12 V while the probe's 3.3 V is wired.**
2. Open it and find header **P1** (SWD). The board map is in
   [re/firmware/HARDWARE.md](../re/firmware/HARDWARE.md); the wiring used for every dump and flash is in
   [re/firmware/dump/README.md](../re/firmware/dump/README.md).
3. Wire P1 to the Pi (match P1's signal names; check with a meter if the silkscreen is unclear):

| P1 signal | Raspberry Pi pin | GPIO |
|---|---|---|
| VCC (3.3 V) | 1 | 3V3 |
| GND | 6 | GND |
| SWCLK | 22 | GPIO25 |
| SWDIO | 18 | GPIO24 |
| RST | 12 | GPIO18 |

The board runs from the Pi's 3.3 V (MCU and BLE module work; the CAN transceiver and the motors need
12 V and do not). Copy the SWD scripts to the Pi and work from that directory:

```sh
scp re/firmware/pi/* pi@<pi>:wt/      # pi-swd.cfg, flash.tcl, readback.sh, restore.sh, flash_at.sh
```

All scripts connect under reset and freeze the watchdogs while the core is halted.

## 3. Back up the stock flash

On the Pi:

```sh
cd ~/wt
./readback.sh stock.bin       # full 128 KB, prints its sha256
./readback.sh stock2.bin
./readback.sh stock3.bin      # all three sha256 must be identical
```

- Identical hashes mean the read is stable. The hash is different for every unit (serial number and usage
  counters live in flash) and changes as the box is used, so there is no reference hash to compare with.
- Check the image parses as a known stock configuration (on the computer, after copying `stock.bin` over):

  ```sh
  python3 tools/migrate_stock.py stock.bin            # human-readable; --json for JSON
  python3 tools/migrate_stock.py stock.bin --archive stock-records/   # keep the raw config records
  ```

  It prints the serial, motor direction, door rules and lifetime counters, and refuses anything that is not
  exactly the known Rivian configuration. If it refuses, stop here and keep the stock firmware.
- Store `stock.bin` in at least two places off the Pi. Take a fresh readback right before you install
  (counters move while the box is in use) and provision from that one.

## 4. Provision a device key and migrate the stock settings

```sh
python3 tools/provision.py --stock stock.bin --address 00:10:80:12:34:56
```

(`--address` is optional; use your box's BLE address.) This:

- generates a random 128-bit **device key**, prints it once together with a QR code of
  `wt1:<serial>:<key>`, and stores it in **`~/.config/wtctl/devices.json`** (mode 0600). `wtctl`, the
  install tools and the Home Assistant / iOS imports all read that file;
- migrates the stock settings through `migrate_stock.py`: serial, motor direction (`motor_reverse`),
  side swap, retract dwell, over-current level, door rules on 0x245, lifetime run counters;
- writes to `provision-<serial>/`: `prov_page.bin` (flash at 0x08003000), `data_region.bin` (config + empty
  event log, flash at 0x0801CC00), `config.bin`, `provision.json` (summary without the key) and `stock/`
  (raw copies of the stock records).

Every client must know the key: the firmware rejects unauthenticated commands and only accepts update
images signed with it (HMAC-SHA256). **Back up `devices.json`** or the printed QR code (password manager).
Photograph the QR code to pair the iPhone app later. Options: `--key HEX` to set the key yourself,
`--reuse-key` to keep the stored one when you provision again, `--invert-qr` for light terminals.

If you lose the key: provision again with `--replace-key` and flash only the new `prov_page.bin` over SWD
(`./flash_at.sh prov_page.bin 0x08003000`).

## 5. Build or get the firmware

Build from source (toolchain setup in [DEVELOPMENT.md](DEVELOPMENT.md)):

```sh
make -C fw clean
make -C fw FW_VERSION=0x010006         # version 1.0.6; FW_VERSION is 0xMMmmpp
make -C fw test                        # optional: host tests, simulator, tool tests
```

Outputs: `fw/boot/build/boot.bin` (bootloader) and `fw/app/build/app_slotA.bin` / `app_slotB.bin` (the
same app linked for each slot).

Build the slot-A install record. It is what an OTA would write: image size, CRC, HMAC tag with your key,
and the confirmed flag:

```sh
python3 tools/mkinstall.py --image fw/app/build/app_slotA.bin --slot A \
    --serial WTTB01234567890 --out trailer_A.bin
```

## 6. Install over SWD

Combine everything into one 128 KB image (erased flash = 0xFF):

```sh
P=provision-WTTB01234567890
python3 - fw/boot/build/boot.bin $P/prov_page.bin fw/app/build/app_slotA.bin trailer_A.bin \
    $P/data_region.bin install.bin <<'EOF'
import sys
boot, prov, app, trailer, data, out = sys.argv[1:]
img = bytearray(b"\xff" * 0x20000)
for path, addr in ((boot, 0x0000), (prov, 0x3000), (app, 0x3400), (trailer, 0xFC00), (data, 0x1CC00)):
    b = open(path, "rb").read()
    assert addr + len(b) <= len(img), path
    img[addr:addr + len(b)] = b
open(out, "wb").write(img)
EOF
```

| Offset | Address | Content |
|---|---|---|
| 0x00000 | 0x08000000 | bootloader (pages 0–11) |
| 0x03000 | 0x08003000 | provisioning page (key, serial, install facts) |
| 0x03400 | 0x08003400 | app, slot A |
| 0x0FC00 | 0x0800FC00 | slot A trailer (install record, confirmed) |
| 0x1CC00 | 0x0801CC00 | config banks + event log |

Slot B stays erased; the first OTA goes there. Copy `install.bin` to the Pi and flash it:

```sh
./restore.sh install.bin      # erases, writes, verifies, then reads back to rb_after.bin
```

The script prints `WT_FLASH_OK` on success. On failure, run it again; if it keeps failing, flash
`stock.bin` the same way. The flash layout is described in [fw/PROTOCOL_V2.md](../fw/PROTOCOL_V2.md)
section 7.

## 7. First boot on the bench

Still on 3.3 V from the Pi:

```sh
wtctl scan                                  # the box advertises as its serial, e.g. WTTB01234567890
wtctl -a WTTB01234567890 status             # flags show no_12v (expected on 3.3 V), mode auto
wtctl -a WTTB01234567890 fw-info            # running slot A, confirmed; bootloader version
wtctl -a WTTB01234567890 log -n 10          # a BOOT record
```

On macOS, BLE addresses are per-host UUIDs, so pass the name (`-a WTTB…`), not the MAC. With a single
device in `devices.json` that has an address, `-a` can be left out. Expect `CAN_SILENT` and no door values:
the transceiver needs 12 V. The box does not sleep while it reads less than 5 V (`no_12v`).

Then **disconnect all SWD wires** (VCC first) and close the box.

## 8. Install in the vehicle

Short checklist: [fw/INSTALL.md](../fw/INSTALL.md).

1. Plug the box back into its harness. It boots from 12 V and listens to CAN.
2. If you want to watch before anything moves: `wtctl mode observe` (decode and log only), then
   `wtctl mode auto` once the door tests below look right. The migrated config starts in `auto` (or
   `disabled` if the stock box was disabled).
3. With the truck awake (open a door), from a laptop or phone nearby:
   - `wtctl status`: CAN alive, frames/s in the thousands, all four doors decode (closed = CLOSED, not
     INVALID), supply about 12–14 V, `no_12v` clear.
   - `wtctl health`: each door rule has a small age and no checksum or counter failures.

## 9. First tests

With nobody near the boards:

1. Open and close each door (driver, passenger, rear left, rear right) a few times. The board on that side
   deploys at once and retracts when the last door on that side closes (a board stays out at least 1 s,
   `dwell_ms`). `wtctl log` shows a
   `DOOR` record and `MOVE_START` / `MOVE_END` for each.
2. Sleep test: lock the truck and leave it until it sleeps (15–30 min), come back, open a door. The board
   deploys; from a sleeping truck that takes about 1.6 s, because the truck's door frame carries no valid
   door value until then ([VEHICLE_NOTES.md](VEHICLE_NOTES.md)). `wtctl log` then shows `SLEEP`, `WAKE`
   (source and the ms to the first valid door reading) and `TIMELINE` records; `wtctl can timeline` shows
   the bus waking up.
3. `wtctl can census`: lists every CAN ID the box hears. If 0x208 (vehicle speed) is there, the optional
   speed rule can be enabled (`wtctl config set speed.enabled=1`, see [USAGE.md](USAGE.md)).

If something looks wrong: `wtctl mode observe` (or `disabled`), then collect `wtctl log`, `wtctl health`
and `wtctl can snapshot` ([USAGE.md](USAGE.md#reading-the-black-box)).

## 10. Daily use

Nothing to do: in `auto` the boards follow the doors. The box sleeps 30 s after the last door frame (the
truck asleep) and turns its Bluetooth off, so clients only see it while the truck is awake. See
[USAGE.md](USAGE.md) for the CLI, the iOS app and Home Assistant.

## 11. Updating over Bluetooth

```sh
make -C fw clean && make -C fw FW_VERSION=0x010007
python3 tools/mkrelease.py                  # fw/app/build/wt-fw-1.0.7.zip
wtctl ota fw/app/build/wt-fw-1.0.7.zip
```

`wtctl ota` asks the app to reboot into the bootloader, sends the image built for the inactive slot (pages
already in flash are skipped, so an interrupted update resumes from any client), signs it with your key,
boots it, checks the version and sends `CONFIRM`. The iOS app and Home Assistant run the same flow.

Rollback is automatic:

- An image that is never confirmed reboots after 5 minutes; after 3 unconfirmed boots the bootloader marks
  it bad and boots the previous slot. The log shows an `OTA` record with `rollback`.
- Repeated watchdog resets: after 3 the app runs in safe mode (built-in defaults, mode `observe`), after
  5–7 the bootloader boots the other slot, after 8 it stays in its Bluetooth DFU mode so a client can
  reinstall.
- The bootloader itself is never updated over the air. SWD is the last resort.

## 12. Restoring stock

Box out of the truck, probe wired as in step 2, then on the Pi:

```sh
./restore.sh stock.bin
```

This writes the complete stock image back (bootloader, application and the stock config pages as they
were when you read them) and verifies it. The stock firmware cannot coexist with the open firmware's
flash layout, so it is all or nothing. The stock box works with its WeChat MiniProgram again.

The option bytes are never changed by these scripts (read protection off, no write protection). Write
protection for the bootloader is documented in `re/firmware/pi/WRP.md` but not applied.
