# wtctl

Python client for the WT1075N running-board open firmware (BLE protocol v2, `fw/PROTOCOL_V2.md`).

- `wtctl/protocol.py`: pure codec, stdlib only (COBS, CRC16/CRC32, HMAC tags, session counters, every
  message, `struct status`, config blob, log records, CAN messages, DFU, release bundles). Vendored by the
  Home Assistant integration (`tools/sync_ha_protocol.sh`).
- `wtctl/client.py`: async client over any transport: auth, retries/resync, status, moves, config, log,
  CAN, OTA with resume. Also vendored by HA.
- `wtctl/transport.py`: BLE (bleak; 20 B writes ≥ 30 ms apart, notify reassembly, reconnect) and TCP (the
  host simulator on `localhost:7590`).
- `wtctl/fakedev.py`: an in-process fake device (app + bootloader) used by the tests; also runs as a TCP
  server: `python -m wtctl.fakedev --key <hex32>`.

## Install

```
pip install ./tools/wtctl          # add [qr] for QR codes, [test] for pytest
```

## Keys

Keys live in `~/.config/wtctl/devices.json` (`{"WTTB…": {"key": "hex32", "address": "…"}}`, mode 0600):

```
wtctl -a 00:10:80:12:34:56 keys add WTTB01234567890 0123456789abcdef0123456789abcdef [--qr]
wtctl keys add wt1:WTTB01234567890:0123456789abcdef0123456789abcdef   # the provisioning QR text
wtctl keys list
```

The key is chosen after HELLO from the serial the device reports, so `--address` (a global option, before the command) can be a MAC, a macOS
UUID or the advertised name. `--key` overrides the store.

## Use

```
wtctl scan
wtctl status [--watch]
wtctl deploy|retract [left|right|both] [--force];  wtctl stop [side]
wtctl mode auto|manual|observe|disabled
wtctl config show | set dwell_ms=1500 'rules[0].debounce=3' speed.enabled=1 | defaults
wtctl log [-n 20] [--follow]
wtctl health;  wtctl can census | can watch 245 208 | can snapshot [--arm | --trigger 245 --pre 32 | --status | --clear]
wtctl fw-info;  wtctl ota wt-fw-0.2.0.zip;  wtctl confirm;  wtctl reboot
```

Global options: `--tcp localhost:7590` (simulator), `--address/-a`, `--key`, `--json`, `-v`.

`log` decodes every record type, including SLEEP, WAKE (source and the ms to the first CAN frame and to the
first valid door reading), RULE_STALE, SNAPSHOT, the MOVE_START cause and the last raw door bytes of
CAN_SILENT; `--json` adds the decoded fields. `health` adds the sleep/wake/silent-episode counters and the
stale episodes per rule when the firmware sends them. `can snapshot` reads the black box (rolling from boot,
frozen automatically on an anomaly): a status line with the trigger reason, then the frames oldest first with
the trigger frame marked `>` and times relative to it; `--status` only shows the state, `--clear` returns to
the rolling black box (op 3).

`ota` runs the whole §8 flow (ENTER_DFU, reconnect, DFU_INFO, PAGE_CRCS resume, per-page retry, FINISH with
the HMAC tag, BOOT, reconnect, version check, CONFIRM). It can be interrupted and run again, from any
client: finished pages are skipped. A raw `app_slotX.bin` works only if it matches the device's target slot.

## Tests

```
cd tools/wtctl && pip install -e '.[test]' && pytest
```

Codec vectors (CRC check values, RFC 4231, COBS edge cases), round-trips of every message, session window
and replay, client behaviour against the fake device, and end-to-end OTA including resume, lost fragments,
a bad image tag and rollback detection. Choices made where the spec is open: `SPEC_NOTES.md`.
