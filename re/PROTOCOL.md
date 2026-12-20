# Running-board BLE protocol

Reverse engineered from the WeChat MiniProgram "智能电动踏板…" (package `_-753569107_59.wxapkg`,
pulled from a rooted Pixel 6a on 2026-11-27). Source of truth: `pretty/BTProperty.js`,
`pretty/pages/index/index.js`, `pretty/pages/taban/taban.js`.

> Status: **confirmed on the wire** against an HCI snoop capture of a real session
> (`capture/btsnoop_hci.log`, decoded to `capture/att.txt` with `tools/snoop_att.py`).
> Every frame in the capture had a valid checksum.

## Captured session (2026-11-27, PIN 123456)

```
 5.239 >> 55 02 00 11 01 02 03 04 05 06 00 00 00 00 00 28            auth 123456
 5.354 << aa 02 00 01 22 33 44 55 66 77 00 00 00 00 00 ce 00 00 00 00 ok, kind=1 (running board)
 8.419 >> 55 02 10 01 01 00 00 00 00 00 00 00 00 00 00 14            deploy
 8.579 << status data[0]=03                                         both boards out
11.169 >> 55 02 10 02 02 00 00 00 00 00 00 00 00 00 00 16            retract
11.295 << status data[0]=00                                         both boards in
28.141 >> 55 02 10 00 00 00 03 00 00 11 ff 00 ff 64 00 88            LED mode (sent on page load)
```

Observed details:
- ATT value handle `0x000D` (FFE1), CCCD `0x000E`; writes are Write Command (no response).
- Device notifications are always **20 bytes**: the 16-byte frame followed by 4 zero padding bytes.
- The status reports the new board position about 150–300 ms after a deploy or retract command.
- Idle status: `aa 03 03 00 00 31 63 00 00 00 00 00 8a 1f 00 43` → 13.8 V, 31 °C.

## Transport

| | |
|---|---|
| Advertised name | `WTTB…` running board · `WTJL…` roll-up cover · `WTDD…` ambient light · `WT…` generic |
| Service | `0000FFE0-0000-1000-8000-00805F9B34FB` (HM-10 / JDY-style UART) |
| Characteristic | `0000FFE1-…` — used for **both** write and notify |
| Security | No BLE pairing/bonding; app-level 6-digit PIN (default `123456`) |

## Frame format (standard)

```
TX:  55 | type | index | data[N] | sum
RX:  AA | type | index | data[N] | sum      (sync byte is not checked by the app)

N   = 12 if type < 16 else 16      → 16-byte or 20-byte frames
sum = (type + index + Σdata) & 0xFF   (sync byte excluded)
```

| type | name in app | meaning |
|---|---|---|
| 0 | `read` | read a settings block |
| 1 | `write` | write a settings block |
| 2 | `opt` | perform an operation |
| 3 | `get` | get live state |
| 18 | `optII` | extended op (20-byte frame) |

The device replies with the same `type`/`index`. The app keys pending requests by `(type<<8)|index`,
retries every 3 s, gives up after 3 tries ("Communication error"). Sends are spaced ≥50 ms.

A second "MX" framing exists (used by firmware update): `55 5D type index sum len data[len]`,
reply `AA 5D …`, sum = Σ bytes[2..] excluding byte 4.

## Session

1. Connect, enable notifications on `FFE1`.
2. **Auth**: `opt` index 0, data = `[0x11, d1, d2, d3, d4, d5, d6]` (PIN digits as values 0–9).
   - Reply `type 2 / index 0` with all-zero data → wrong PIN.
   - Otherwise `data[0]` = device kind: 1 running board, 2 roll-up cover, 3 ambient light, 255 generic.
3. Poll `get` index 3 (status / heartbeat) periodically.

## Running-board commands

| Action | Call | Frame |
|---|---|---|
| Auth with 123456 | `opt([17,1,2,3,4,5,6], 0)` | `55 02 00 11 01 02 03 04 05 06 00 00 00 00 00 28` |
| **Deploy (out)** | `opt([1,1], 16)` | `55 02 10 01 01 00 00 00 00 00 00 00 00 00 00 14` |
| **Retract (in)** | `opt([2,2], 16)` | `55 02 10 02 02 00 00 00 00 00 00 00 00 00 00 16` |
| Enable boards | `opt([0,0,2], 16)` | `55 02 10 00 00 02 … 14` |
| Disable boards (app asks to confirm) | `opt([0,0,1], 16)` | `55 02 10 00 00 01 … 13` |
| LED style/count/colors | `opt([0,0,0,style,count,colors], 16)` | |
| LED mode | `opt(a, 16)`: a[3]=style, a[6]=mode, a[7..9]=RGB, a[10]=brightness 10–100, a[11]=on/off | |
| Change PIN | `opt([d1..d6], 2)` | |
| Status / heartbeat | `get([], 3)` | `55 03 03 00 … 06` |
| Device info | `get([], 0)` | |
| Settings blocks | `get` 1, 2 · `read` 1, 5, 6 · `write` 1, 2 · `opt` 4 | see `taban.js` ~L528–700, 870–940 |

Data bytes 0 and 1 of the deploy/retract command look like left/right; `[1,0]` / `[0,1]`
probably move one side (unconfirmed).

### Status reply (`get` 3) — `data[]`

| byte | meaning |
|---|---|
| 0 | bit7 "door signal received" (app: menHasTag; exact semantics unverified) · bit6 lock closed · bit5..2 door LT/LB/RT/RB open · **bit1 left board out · bit0 right board out** |
| 1 | LED style |
| 2 / 3 | LED max (type 0 / other) |
| 4 | LED light count |
| 5 | LED type |
| 6 | LED color count |
| 7 / 8 | left / right light |
| 9 | supply voltage × 10 |
| 10 | temperature, sign-magnitude (bit7 = negative) |

## Tools

- `tools/rb.py` — standalone CLI (`uv run tools/rb.py scan|status|out|in`, `frame` prints bytes offline)
- `tools/unwxapkg.py`, `tools/split_modules.py` — package unpacking

## Firmware update (from `pages/update/update.js`, not yet observed on the wire)

- Check: `POST https://yswx.dreamact.cn/UpdateLog/CheckUpdate` JSON `{XLH, HardVersion, SoftVersion}`.
  Reply `true` = no update; otherwise an object with `FilePath`, `FileSize`, `FileVersion`, `DeviceType`.
  For this unit (`WTTB2025-09-18-309`, `WT1075N`, `V09.01.53`) the server answered `true`, and it also
  answered `true` when sent the older versions V09.01.00, V09.00.00, V08.00.00 and V01.00.00. No image is published for this hardware.
- Image format: 32-byte header + payload.
  `u16le @30` = Σ bytes[2..29]; `u16le @8` = Σ payload bytes (from offset 32), both & 0xFFFF.
- Transfer uses MX frames (`55 5D 12 idx sum len data`): idx 32 = start (64-byte header block),
  33/34 = control, 35 = data chunks; MTU raised first.

## Device identity (`get 0` reply)

`25 09 18 35 01 0d 75 09 01 53 02 00` →
serial `WTTB2025-09-18-309` · hardware `WT1075N` (`WT10` + hex(d6) + letter[d5]) · software `V09.01.53`.
