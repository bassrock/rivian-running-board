# Using the open firmware

Three clients speak the same authenticated BLE protocol ([fw/PROTOCOL_V2.md](../fw/PROTOCOL_V2.md)):
the `wtctl` CLI, the iOS app and the Home Assistant integration. All need the device key from
provisioning ([GETTING_STARTED.md](GETTING_STARTED.md#4-provision-a-device-key-and-migrate-the-stock-settings)).

The BLE module accepts **one connection at a time**, and the box turns Bluetooth off while the truck sleeps
(30 s after the last door frame). Wake the truck (open a door) before connecting. Five wrong keys lock the
box out for 30 s.

## Modes

| Mode | Door-driven moves | Commands (`deploy`/`retract`) | Notes |
|---|---|---|---|
| `auto` | yes | yes | normal operation |
| `manual` | no | yes | boards move only on command |
| `observe` | no | no | decodes CAN and logs everything; safe for testing |
| `disabled` | no | no | off |

The mode is stored on the device (`wtctl mode <mode>`). Moves are also blocked when the stock inhibit input
(PB0) is held low, in safe mode after repeated watchdog resets, and while an update is pending. A box with
no valid config at all starts in `observe`.

## wtctl

Install: `pip install ./tools/wtctl` (Python 3.11+, uses `bleak`). Keys come from
`~/.config/wtctl/devices.json`; `--key HEX` overrides.

Global options go **before** the command: `--address/-a` (MAC, macOS UUID or the advertised name),
`--key`, `--json`, `-v`, `--tcp HOST:PORT` (simulator).

| Command | What it does |
|---|---|
| `wtctl scan [--timeout S]` | list nearby controllers |
| `wtctl status [--watch]` | mode, doors, board states, supply, temperature, CAN rate, flags; `--watch` at 1 Hz |
| `wtctl deploy\|retract [left\|right\|both] [--force]` | move boards (`--force` overrides the speed-unknown interlock) |
| `wtctl stop [side]` | stop |
| `wtctl mode auto\|manual\|observe\|disabled` | set the mode (persisted) |
| `wtctl config show` / `config set k=v …` / `config defaults` | read, change, or reset the configuration |
| `wtctl log [-n N] [--from SEQ] [--follow]` | event log (flash, survives power loss) |
| `wtctl health` | CAN bus health: rate, errors, per-rule age and failures, sleep/wake counters |
| `wtctl can census` | every CAN ID heard, with count, period and last data |
| `wtctl can watch 245 208 [--interval MS]` | live frames for up to 8 IDs (hex) |
| `wtctl can snapshot [--arm \| --trigger ID --pre N \| --status \| --clear]` | the CAN black box |
| `wtctl can timeline [--index 0\|1] [--raw]` | the last two bus wake-ups |
| `wtctl fw-info` | both slots: version, git hash, confirmed, bootloader version, reset reason |
| `wtctl ota FILE` | update from `wt-fw-<version>.zip` (or a raw `app_slotX.bin` for the target slot) |
| `wtctl confirm` / `wtctl reboot` | confirm the running image / reboot |
| `wtctl keys list` / `keys add SERIAL HEXKEY` / `keys add wt1:SERIAL:KEY` | manage the key store (`--qr` prints the QR) |

More detail: [tools/wtctl/README.md](../tools/wtctl/README.md).

## iOS app

Source in `ios/` (SwiftUI, iOS 17+, no third-party dependencies). There is no App Store build; you build
it with your own Apple developer account. Details: [ios/README.md](../ios/README.md).

1. Pick your own bundle id: edit `PRODUCT_BUNDLE_IDENTIFIER` in `ios/project.yml` (the committed value is
   the maintainer's), then regenerate the project:

   ```sh
   brew install xcodegen
   cd ios && xcodegen
   ```

2. Open `ios/RunningBoards.xcodeproj`, choose your team under *Signing & Capabilities* and run on your
   phone. From the command line, pass the team as a build setting:

   ```sh
   xcodebuild -project RunningBoards.xcodeproj -scheme RunningBoards \
     -destination 'generic/platform=iOS' DEVELOPMENT_TEAM=<your team id> build
   ```

3. Pair: wake the truck, *Pair a device*, pick `WTTB…`, then *Scan QR code* and scan the `wt1:` QR printed
   by `provision.py` (or type the 32 hex characters). The key is kept in the iOS Keychain. *Import
   devices.json* also works.

Bluetooth needs a real phone. Without hardware, use the in-app demo controller or the host simulator over
TCP ([ios/README.md](../ios/README.md#without-hardware)).

Screens: Home (boards, doors, CAN, supply, mode), Settings (timings, CAN, sleep option, door rules, speed
rule), Log (live, share as CSV), CAN (census, live watch, snapshot), Firmware (update from a `.zip` in
Files), Diagnostics (bus health, motor counters).

## Home Assistant

Custom integration in `ha/custom_components/wt_running_board`. It uses Home Assistant's Bluetooth stack, so
a local adapter or **ESPHome Bluetooth proxies** both work. Details: [ha/README.md](../ha/README.md).

- **Manual install**: copy `ha/custom_components/wt_running_board` to `<config>/custom_components/` and
  restart Home Assistant.
- **HACS**: add the repository as a custom repository (type *Integration*). The integration's `hacs.json`
  is in `ha/`, not at the repository root; if HACS does not find it, use the manual install.
- Add it under *Settings → Devices & services*; it discovers `WTTB…` devices. Enter the key as 32 hex
  characters or the `wt1:<serial>:<key>` text. The truck must be awake.
- Entities: the four doors, board states and deployed sensors, supply, temperature, run counters, wake
  latency, CAN diagnostics, deploy/retract/stop buttons, a mode select, and a firmware update entity.
  Updates run through the `wt_running_board.ota` service with a bundle under `/config/www/`.
- **ESPHome proxy**: the proxy must be active (`bluetooth_proxy: active: true`, active scanning) with a free
  connection slot within range of the truck. The integration connects on demand and drops the link 10 s
  after the last operation so the phone or `wtctl` can connect in between.

## Settings that matter

`wtctl config show` prints the whole configuration; `wtctl config set` changes fields by name and the
device checks ranges before it stores anything. Full list and ranges: [fw/PROTOCOL_V2.md](../fw/PROTOCOL_V2.md)
section 7.

| Setting | Default | Meaning |
|---|---|---|
| `dwell_ms` | 1000 | minimum time a board stays out before it may retract |
| `retract_delay_ms` | 0 | extra wait after the last door on a side closes |
| `max_run_ms` | 2600 (max 3500) | motor run time limit; ending on the timer is normal |
| `oc_counts`, `oc_hold_ms`, `oc_blank_ms` | 2300, 80, 800 | over-current cut (ADC counts, hold time, blanking at start); can only be tightened |
| `dead_ms` | 200 | both relays off before reversing |
| `max_deploys_per_min` | 20 (max 24) | per-side deploy rate limit (retracts are never limited) |
| `min_supply_dv` | 105 | no new move below 10.5 V |
| `silent_ms` | 2000 | CAN considered lost after this long without frames |
| `silent_open_retract_s` | 1800 | with CAN lost and a door last seen open, retract after this many seconds (300–7200, or 0 = never) |
| `rules[i].*` | 0x245 byte 2 | door rules: `id`, `byte`, `mask`, `v_open`, `v_closed`, `side` (0 L, 1 R), `csum`, `ctr_byte`, `ctr_mask`, `debounce` (frames, default 2), `timeout_ms` (500), `enabled` |
| `speed.*` | disabled | optional speed rule on 0x208: `enabled`, `deploy_max_kph_x100` (500), `retract_above_kph_x100` (1500) |
| `options` | 0 | bit0 = never sleep (box stays awake and keeps Bluetooth on; draws more current). bit1 is for bench tests only |

Examples:

```sh
wtctl config set dwell_ms=1500
wtctl config set silent_open_retract_s=0        # never retract a board left out when CAN is lost
wtctl config set 'rules[0].debounce=3'
wtctl config set speed.enabled=1                # only if `wtctl can census` shows 0x208
wtctl config set options=1                      # disable sleep
```

**CAN-lost behaviour.** If the bus goes silent for `silent_ms` while all doors were last seen closed, any
deployed board retracts. If a door was last seen open, the board stays out until valid frames show it
closed, or until `silent_open_retract_s` (30 min by default; the stock box used 5 min, which once retracted
a board while children were getting in).

## Reading the black box

Send these when reporting a problem: `wtctl log`, `wtctl health`, `wtctl can snapshot`, `wtctl can
timeline --raw` (add `--json` for machine-readable output).

**Event log** (`wtctl log`): 16-byte records in flash with a sequence number and seconds since boot (no
wall clock).

| Record | Meaning |
|---|---|
| `BOOT` | reset reason, firmware version |
| `DOOR` | a door rule changed (open / closed) |
| `MOVE_START` / `MOVE_END` | side, direction, cause (door, command, CAN-silent rule, reversal, boot recovery, speed rule); end reason, peak current, duration |
| `FAULT` | weld (current with relays off) or rate limit |
| `CAN_SILENT` | bus lost / back, with the last raw door bytes |
| `RULE_STALE` | one door rule invalid while the rest of the bus is alive |
| `SLEEP` / `WAKE` | sleep entry; wake source (CAN edge, RTC listen, PA0, reset) and ms to the first frame and first valid door reading |
| `SNAPSHOT` | the CAN black box froze (reason, frames) |
| `TIMELINE`, `TIMELINE_ID`, `TIMELINE_DOOR` | summary of a bus wake-up: first IDs, first door frame, why early door frames were not valid |
| `MODE`, `CFG`, `OTA` | mode change, config write, update confirmed or rolled back |

**CAN snapshot** (`wtctl can snapshot`): a 256-frame ring that records from boot and freezes itself on an
anomaly: a move started by the CAN-silent rule, a door rule timing out while a board is out, five or more
checksum/counter failures in a second, or a retract within 10 s of a wake. The output shows the trigger
reason and the frames with times relative to the trigger (marked `>`). It lives in RAM (lost on reset);
`--clear` returns to rolling, `--arm` / `--trigger ID` captures on demand.

**Wake timeline** (`wtctl can timeline`): for the last two times the bus woke up, the first appearance and
data of up to 32 IDs, the first accepted door frame and the first valid door reading. `--raw` (1.0.6, latest
timeline) adds the first 40 door frames with the decoder's verdict and data changes on a few candidate IDs.
This is how the wake numbers in [VEHICLE_NOTES.md](VEHICLE_NOTES.md) were measured.

**Bus health** (`wtctl health`): bit rate, frames/s, error counters, per door rule the age and
checksum/counter failures, and the sleep, wake, silent-episode and listen counters.
