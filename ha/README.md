# WT Running Board: Home Assistant integration

Custom integration for running-board controllers (WT1075N) running the open firmware. It talks the
authenticated BLE protocol v2 (`fw/PROTOCOL_V2.md`) through Home Assistant's Bluetooth stack, so it works with
a local adapter **or ESPHome Bluetooth proxies**.

## Install

- **HACS**: add this repository as a custom repository (type *Integration*); `hacs.json` lives in `ha/`.
- **Manual**: copy `ha/custom_components/wt_running_board` to `<config>/custom_components/` and restart.

Then *Settings → Devices & services*: the controller is discovered by its name (`WTTB…`, the serial) or its
FFE0 service. Enter the device key printed by `tools/provision.py`: 32 hex characters, or the QR text
`wt1:<serial>:<key>`. The truck must be awake (open a door) while you add it.

## What you get

| Platform | Entities |
|---|---|
| binary_sensor | 4 doors (open = on; *unknown* while the CAN signal is invalid), left/right board deployed, CAN bus (diagnostic), firmware unconfirmed (diagnostic) |
| sensor | left/right board state (unknown, deploying, deployed, retracting, retracted, fault), fault, supply voltage, temperature, lifetime runs, CAN frame rate (disabled by default); diagnostic: last wake door latency (ms from the last wake to the first valid door reading; attributes: wake source, ms to the first CAN frame), CAN silent episodes (attributes: longest silence, stale episodes per rule), wakes from sleep, ADC restarts (disabled by default) |
| button | deploy / retract left, right, both; stop |
| select | mode: auto, manual, observe, disabled (persisted on the device) |
| update | installed firmware; progress while an update runs |

Diagnostics (key redacted) include the last STATUS, FW_INFO, HELLO, BUS_HEALTH, the CAN black-box state
(read when the diagnostics are downloaded), the newest 32 event-log records (decoded) and link counters.
Each poll reads STATUS and BUS_HEALTH, and LOG_READ only when STATUS shows new records.

## Connection behaviour

- The BLE module accepts **one central**. The integration connects on demand, polls STATUS every 30 s while
  the device advertises, and drops the link 10 s after the last operation, so the phone app or `wtctl` can
  connect in between. Buttons connect immediately when pressed.
- The controller turns its radio off when the truck sleeps (30 s without CAN traffic). Entities are then
  *unavailable*; they come back on the next poll after the device advertises again.
- A wrong key starts a re-authentication flow. Five wrong keys lock the device for 30 s.

## Firmware update

Put a release bundle (`wt-fw-<version>.zip`, from `tools/mkrelease.py`) where HA may read it, by default
`/config/www/`, then call:

```yaml
service: wt_running_board.ota
target:
  entity_id: update.running_board_wttb01234567890_firmware
data:
  bundle_path: /config/www/wt-fw-0.2.0.zip
```

The full flow runs (enter DFU, reconnect, resume from the pages already in flash, FINISH with the HMAC tag made
from your key, boot, verify, CONFIRM); expect 1–3 minutes over a proxy. An interrupted update can be restarted
from HA, the phone or `wtctl`: finished pages are skipped. If the new image fails to come up the device rolls
back by itself and the service reports it.

## ESPHome Bluetooth proxy

The protocol needs no pairing, an MTU of 23 and only write-without-response + notify, so a proxy works. The
proxy must be **active** (allowed to make connections) and have a free connection slot near the truck:

```yaml
esp32_ble_tracker:
  scan_parameters:
    active: true

bluetooth_proxy:
  active: true
```

Keep `connection_slots` at the default (3) or higher if the proxy also serves other devices. Writes are paced
at 20 bytes every 30 ms, which proxies handle without flow-control problems.

## Development

`protocol.py` and `client.py` are vendored copies of `tools/wtctl/wtctl/` (no PyPI dependency); refresh them
with `tools/sync_ha_protocol.sh`. Tests run against the fake device from `tools/wtctl`:

```
cd ha
pip install -r requirements_test.txt -e ../tools/wtctl
pytest
```
