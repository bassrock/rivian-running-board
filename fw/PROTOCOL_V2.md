# WT open firmware: BLE protocol v2 (normative)

This is the wire contract between the firmware (bootloader + app) and every client (Python `wtctl`,
Home Assistant, iOS). Design rationale is in `ARCHITECTURE.md` sections 3–4; where they differ, **this file wins**.
All integers little-endian, all structs packed. Sizes in bytes.

## 1. Transport

- BLE module = transparent UART bridge. Service `0000ffe0-0000-1000-8000-00805f9b34fb`, characteristic
  `0000ffe1-…` (write-without-response + notify). Client writes ≤ 20 B per ATT write, **≥ 30 ms apart**
  (measured: faster pacing loses data). The stream may be split anywhere; frames never rely on packet edges.
- Device side: USART1 115200 8N1. The module prints `+CONNECTED\r\n` / `+DISCONNECTED\r\n` (and possibly
  other `+…\r\n` lines) to the MCU. At a frame start (after a 0x00 or power-up) the MCU consumes **exactly**
  these two strings as module events (no valid frame can begin with them: the byte after the COBS code would
  be type 0x43/0x44). Anything else is frame data; unknown module text merges into the next frame, fails
  CRC and is dropped. Either event ends the session (as an idle timeout does, without the power pulse).
- Empty frames (consecutive 0x00) are ignored. Clients send one 0x00 before every HELLO to flush garbage.
- The device paces its own UART output to the same limit (≤ 20 B per 30 ms) until measured otherwise.
- Every device reset (REBOOT, ENTER_DFU, BOOT, watchdog, 5-minute unconfirmed reboot) ends the session and
  may or may not drop the BLE link. After one, the client waits 1 s, reconnects if needed, and sends HELLO.
- Advertised name = serial (e.g. `WTTB01234567890`).

## 2. Framing

```
raw   = type:u8 | seq:u8 | payload:0..136 | tag:4 | crc:u16
wire  = COBS(raw) | 0x00
```
- COBS: standard (Cheshire/Baker), no 0x00 inside the encoded block; raw is 8..144 B (other decoded
  lengths are dropped like a bad CRC), so wire ≤ 146 B including the delimiter.
- CRC32 everywhere in this file = CRC-32/ISO-HDLC (zlib `crc32`: reflected, init and xorout 0xFFFFFFFF),
  check value for "123456789" = 0xCBF43926. The STM32/GD32 hardware CRC unit is **not** this without bit reversal.
- `crc` = CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, no reflection, no xorout) over `type..tag`, stored LE.
  Check value: CRC of ASCII "123456789" = 0x29B1.
- A receiver drops frames with bad COBS/CRC silently (counted), then resyncs on the next 0x00.
- `tag` = 4 zero bytes on exactly these frames: HELLO, HELLO_R, and the unauthenticated ERR of section 3.
  Zero-tag frames never consume a counter.

## 3. Session and authentication

- Device key `K`: 16 random bytes in the provisioning page (section 7), also held by the owner's clients.
- `HELLO(cn[8])` → `HELLO_R(dn[8], …)`. Both sides then compute
  `Ks = HMAC-SHA256(K, "s" | cn | dn)` (32 bytes; "s" is the single byte 0x73).
- `cn` is 8 fresh random bytes per HELLO. `dn` MUST differ on every HELLO **and across resets** (a repeated
  `dn` lets an attacker replay a recorded session, e.g. MOVE or a whole DFU). The MCU has no TRNG, so:
  `dn = HMAC-SHA256(K, "n" | cn | n:u32 | entropy)[0:8]`, `n` a per-boot HELLO counter, `entropy` = a
  free-running timer captured at HELLO arrival plus raw ADC samples, plus `boot_count` in the app.
- Every later frame: `tag = HMAC-SHA256(Ks, dir | ctr:u32 | type | seq | payload)[0:4]`,
  `dir` = 0x43 ('C') client→device, 0x44 ('D') device→client. `ctr` is LE in the HMAC input and is **not
  transmitted**. Each side keeps its own send counter: 1 for its first tagged frame after HELLO_R (client:
  AUTH; device: the AUTH response), +1 per tagged frame sent, including retransmissions and notifications.
  The receiver starts with `last_rx = 0`, accepts `ctr` in `last_rx+1 … last_rx+16` (tries each), then sets
  `last_rx = ctr`. This tolerates lost frames and blocks replay.
- After HELLO_R the client must send `AUTH` (empty payload, tagged). A correctly tagged other request before
  AUTH gets a tagged `ERR(AUTH)`. Clients must verify the AUTH response tag before trusting the device, and
  take `mode` from an authenticated source (FW_INFO `running_slot`) before any DFU decision.
- Unauthenticated ERR: a frame with a good CRC that the device cannot authenticate (no HELLO yet, or the tag
  matches no counter in the window) is not processed and is answered with zero-tag `ERR(AUTH)`; it counts as
  a bad tag. Clients treat a zero-tag ERR only as a hint to restart with HELLO, never as a result. Clients
  silently drop device frames whose tag fails.
- 5 consecutive bad tags → 30 s lockout. The count is reset only by a valid tagged frame, **not** by HELLO.
  During lockout every frame, HELLO included, is answered with zero-tag `ERR(LOCKED)`; then a new HELLO is needed.
- A new HELLO at any time restarts the session (counters reset). HELLO is always executed, never answered
  from the section-4 response cache. HELLO, session end and disconnect clear the response cache, all
  subscriptions (STATUS, CAN) and the CFG staging copy. Notifications are sent only on an authenticated session.
- Client resync: after 3 consecutive request timeouts (section 4) or more than 16 lost device frames, the
  client starts over with HELLO.
- Device drops an idle session after 60 s without a valid frame **from the client** (pulses BLE power, PB13
  high 1 s). A client holding a session open (e.g. for notifications) sends any request at least every 20 s.
- Traffic is authenticated, not encrypted.

## 4. Request / response rules

- Client `seq`: u8, +1 (mod 256) for every new request; a retransmission keeps its `seq`. Response:
  `type | 0x80`, same `seq`. Every `ok:u8` is 0. One request outstanding at a time.
- A request repeated with the same `(type, seq)` as the last one processed is **not** re-executed; the device
  re-sends the cached response (new ctr/tag). The cache holds one entry; HELLO and DATA (0x22) are always
  executed and never read or replace it. Clients retransmit after 1.5 s (3 s for CFG_COMMIT, SET_MODE,
  CONFIRM, PAGE_END, PAGE_CRCS; 6 s for FINISH), up to 3 times, then resync (section 3).
- Bad length or out-of-range argument → `ERR(BAD_ARG)`. A request valid only in the other image (section 6
  in the bootloader, section 8 in the app) → `ERR(UNSUPPORTED)`.
- Errors: type `0xFF`, payload `req_type:u8, code:u8`. Codes: 1 UNSUPPORTED, 2 AUTH, 3 BAD_ARG, 4 BUSY,
  5 STATE (wrong mode/state), 6 FLASH, 7 LOCKED, 8 TOO_BIG.
- Device notifications: types `0xC0–0xCF`, `seq` = device notification counter (u8 wraps).
- Unknown request type → `ERR(UNSUPPORTED)`. Structs are append-only: clients must accept longer responses.

## 5. Messages available in both images

| Type | Name | Request payload | Response payload |
|---|---|---|---|
| 0x01 | HELLO | `cn[8]` | `dn[8], proto_major:u8 (=2), proto_minor:u8 (=0), mode:u8 (0 app, 1 bootloader), caps:u32, hw_id:u16 (=0x0D75), fw_version:u32 (maj<<16 \| min<<8 \| patch), git:u32, serial[16] (NUL-padded)` (41 B; `fw_version`/`git` are those of the image answering, i.e. the bootloader's in mode 1) |
| 0x02 | AUTH | – | `ok:u8 (=0)` |
| 0x10 | FW_INFO | – | `running_slot:u8 (0 A, 1 B, 0xFF bootloader), boot_ver:u32, slotA: info, slotB: info, reset_reason:u8, boot_count:u32` where `info = valid:u8, confirmed:u8, tries_left:u8, bad:u8, seq:u32, version:u32, git:u32, size:u32` |
| 0x13 | REBOOT | – | `ok:u8` (sent before reset; plain reset with no DFU request, relays off first. In the bootloader it is the same as BOOT) |

`caps` bits: 0 app protocol, 1 DFU, 2 CAN subscribe, 3 CAN snapshot, 4 event log.
`reset_reason`: 0 unknown, 1 power-on/brown-out, 2 reset pin, 3 software (REBOOT, ENTER_DFU, BOOT, 5-minute
rule), 4 independent watchdog, 5 window watchdog, 6 low-power; in the app it is the reason of the last reset
before the bootloader handed over. `boot_count` = number of app boots recorded in the event log (0 in the bootloader).
FW_INFO `info`: `valid` = install record present and image CRC32 matches; `tries_left` = unburned try flags
(0..3); `confirmed`/`bad` = 0 or 1; the other fields are 0 when `valid` = 0.

## 6. App messages (mode 0)

| Type | Name | Request | Response |
|---|---|---|---|
| 0x03 | STATUS | – | `struct status` (below) |
| 0x04 | MOVE | `side_mask:u8 (bit0 L, bit1 R), dir:u8 (1 deploy, 2 retract), force:u8` | `ok:u8` |
| 0x05 | STOP | `side_mask:u8` | `ok:u8` |
| 0x06 | SET_MODE | `mode:u8` (0 auto, 1 manual, 2 observe, 3 disabled); persisted | `ok:u8` |
| 0x07 | CFG_GET | `offset:u16, len:u8 (≤128)`; offset+len ≤ 256 | `offset:u16, bytes[len]` of the **active** config |
| 0x08 | CFG_SET | `offset:u16, bytes[1..128]`; offset+len ≤ 256. Writes a RAM staging copy, which is reset to the active config at every AUTH and after every CFG_COMMIT | `ok:u8` |
| 0x09 | CFG_COMMIT | `action:u8` (0 validate+write staging, 1 discard staging, 2 write factory defaults). For action 0 the **client** must have staged a correct `crc32` at offset 252; the device checks magic, version, size, crc, then ranges, and never fixes the CRC | `ok:u8, reason:u8` (0 ok, 1 crc/magic/version/size, 2 range, 3 flash); always this response, never ERR, for a well-formed request |
| 0x0B | LOG_READ | `from:u32 (a record's seq), max:u8 (≤7)` | `head:u32 (seq of the next record to be written), oldest:u32, n:u8, n × record(16)` (≤ 121 B); `from` < `oldest` starts at `oldest` |
| 0x0C | BUS_HEALTH | – | `bitrate_idx:u8, fps:u16, last_age_ms:u16 (sat), rec:u8, tec:u8, lec:u8, overruns:u32, frames:u32, n_rules:u8, n × (age_ms:u16 sat, val:u8, csum_fail:u16 sat, ctr_fail:u16 sat)` (17 + 7n ≤ 101 B), then the diagnostics extension `wakes:u32, sleeps:u32, silent_episodes:u32, longest_silent_ms:u32, n × stale_episodes:u8 (sat)`, then (1.0.4) `listens:u32` = sleep-loop wakes that went back to STOP without a door frame (total 37 + 8n ≤ 133 B; clients must accept a response longer than they know) |
| 0x0D | CAN_CENSUS | `start:u8` | `total:u8, start:u8, n:u8 (≤7), n × (id:u16, count:u32, period_ms:u16, dlc:u8, data[8])` (17 B each) |
| 0x0E | CAN_SUBSCRIBE | `n:u8 (0 = stop, ≤8), n × (id:u16, change_mask[8], min_interval_ms:u16)` (12 B each) | `ok:u8` |
| 0x0F | CAN_SNAPSHOT | `op:u8`: 0 arm `(trigger_id:u16 (0xFFFF = now), pre:u8 (frames before trigger, ≤255))`, 1 status, 2 read `(index:u16, max:u8 ≤ 8)`, 3 clear (back to the rolling black box) | op 0/1/3: `state:u8 (0 idle, 1 armed, 2 done/frozen, 3 rolling, 4 freezing), count:u16, reason:u8, trigger_index:u16, trigger_age_ms:u32` (10 B; see "black box" below); op 2: `index:u16, n:u8, n × (t_ms:u32, id:u16, dlc:u8, data[8])` (15 B each), oldest first |
| 0x11 | CONFIRM | – | `ok:u8`, sent only after the flag reads back 0x0000 (rule in section 7). Already confirmed → `ok` without writing. `ERR(BUSY)` while a relay is on or the supply is low (retry), `ERR(FLASH)` on read-back failure |
| 0x12 | ENTER_DFU | – | `ok:u8`, then relays off, handoff request = 1, reset into bootloader DFU mode |
| 0x14 | SUBSCRIBE_STATUS | `on:u8` | `ok:u8`; while on, `0xC1 STATUS` notification at 1 Hz |
| 0x15 | WAKE_TIMELINE | `index:u8 (0 latest, 1 previous), first:u8, [section:u8]` (section 0 IDs, first < 32 — the default when the byte is absent; 1 door frames, first < 40; 2 watched-ID changes, first < 64; fw 1.0.6) | (fw 1.0.5) `index:u8, valid:u8, trigger:u8 (1 first new frame, 2 PA0 edge wake, 3 CAN RX edge wake), n:u8 (IDs recorded, ≤ 32), age_s:u32 (since the start), door_frame_ms:u16 (first door frame a rule accepted), door_valid_ms:u16 (first valid door reading), door_raw:u8 (rule 0 raw byte then), door_vals:u8 (rules 0..3, 2 bits each, FL<<6), first:u8, k:u8, k × (id:u16, dt_ms:u16, dlc:u8, data:8)` with k ≤ 9 (16 + 13k ≤ 133 B); times in ms from the start, 0xFFFF = none/later. Sections 1 and 2 (fw 1.0.6, latest timeline only: `n` = 0 for index 1): same header with `n` = entries in that section. Section 1 entry: `dt_ms:u16, flags:u8 (bit0 ID matched, bit1 checksum ok, bit2 counter ok, bit3 accepted, bit4 decoder reset after a gap), vals:u8 (this frame's field decode, rules 0..3, 2 bits each, FL<<6: 0 invalid, 1 open, 2 closed), dlc:u8, data:8`; a frame failing a check has the later bits clear. Section 2 entry: as section 0 (`id, dt_ms, dlc, data`), one per change of data on 0x54F 0x541 0x40A 0x20B 0x50F 0x130 0x140 0x150 in the first 3 s (first sighting included, ≤ 8 per ID). Recorder rules in ARCHITECTURE.md section 5 |

**Black box.** From boot (and after op 3) the 256-frame snapshot ring records every received frame
continuously (state 3, rolling). On an anomaly the device freezes it: it keeps recording 64 more frames or
2 s, whichever comes first (state 4), then stops (state 2) and writes a SNAPSHOT record. Triggers (`reason`):
1 a move started by the CAN-silent rule, 2 a door rule went invalid (timed out) while a board was DEPLOYED or
DEPLOYING, 3 five or more checksum/counter failures within one second, 4 a retract started within 10 s of a
wake from sleep. A frozen ring is kept (RAM; lost on reset) until op 3 or op 0; reading it (op 2) does not
clear it, and later triggers do not overwrite it. A manual capture (op 0) disables the automatic triggers
until op 3. `reason` is 0 for a manual capture; `trigger_index` is the index (op 2 order) of the first frame
at or after the trigger (manual: the trigger frame), `trigger_age_ms` the time since the trigger (both 0 while
idle or rolling).

Notifications: `0xC0 EVENT` (one log record, 16 B), `0xC1 STATUS` (struct status), `0xC2 CAN_RECORDS`
(`drops:u16, n × (dt_ms:u16, id:u16, dlc:u8, data[dlc])`, payload ≤ 136; there is no count field, records
run to the end of the payload).

`struct status` (current v1, 64 B; append-only):
```
 0 u32 uptime_s
 4 u8  mode                 (0 auto,1 manual,2 observe,3 disabled)
 5 u8  flags                bit0 can_alive, bit1 inhibit (PB0 low), bit2 PB14, bit3 safe_mode,
                            bit4 image_unconfirmed, bit5 speed_valid, bit6 session_auth,
                            bit7 no_12v (supply < 5.0 V: board fed from the 3.3 V debug header, see section 7;
                            the app does not sleep while it is set)
 6 u8  doors                FL<<6 | FR<<4 | RL<<2 | RR (2-bit: 0 invalid, 1 open, 2 closed) = config rules 0..3
 7 u8  state_l              motor state: 0 UNKNOWN,1 DEPLOYING,2 DEPLOYED,3 RETRACTING,4 RETRACTED,5 FAULT
 8 u8  state_r
 9 u8  fault_l              0 none, 1 weld, 2 rate
10 u8  fault_r
11 u8  end_l                last stop reason: 0 none,1 timer,2 overcurrent,3 stop,4 inhibit,5 reverse
12 u8  end_r
13 u8  adc_restarts         times the ADC/timer/DMA chain had to be restarted since boot (sat 255; diagnostics)
14 u16 supply_dv            (decivolts)
16 i8  temp_c
17 u8  health               bit0 adc_valid (ADC data known good: 64 consecutive scans with a plausible temperature
                            slot), bit1 sleep_busy (the last sleep saw bus traffic without door frames, so the edge
                            wakes were off and the RTC polled every second)
18 u16 current_l            (ADC counts, live)
20 u16 current_r
22 u16 peak_l               (peak of last run)
24 u16 peak_r
26 u32 runs_l               (lifetime, includes migrated stock counters)
30 u32 runs_r
34 u32 timeouts_l
38 u32 timeouts_r
42 u16 can_fps
44 u16 can_last_age_ms      (saturating 65535)
46 u8  can_rec
47 u8  can_lec
48 u16 speed_kph_x100
50 u32 fw_version
54 u32 log_head
58 u8  bitrate_idx
59 u8  reserved[5]
```

Event / log record (16 B): `time_s:u32 (uptime-based, see note), seq:u32, type:u8, side:u8, a:u16, b:u32`.
Types (clients show unknown types raw):
- 1 BOOT: a = reset reason, b = fw_version.
- 2 DOOR: side = rule index, a = new value (1 open, 2 closed).
- 3 MOVE_START: side, a = dir (1 deploy, 2 retract), b = cause: 0 door (a door change, or a door open/closed
  rule), 1 command (MOVE), 2 CAN-silent rule, 3 reversal (queued opposite move after a stop), 4 boot recovery
  (first valid door reading while the side is UNKNOWN), 5 speed rule. A move delayed by the dead time keeps
  its cause.
- 4 MOVE_END: side, a = end reason, b = peak<<16 | duration_ms.
- 5 FAULT: side, a = fault.
- 6 CAN_SILENT: a = 1 lost / 0 back, b = last accepted raw door byte of rules 0..3 (rule i in bits 8i..8i+7).
- 7 MODE (a = mode), 8 CFG (a = reason), 9 OTA (side = slot, a = 0 confirmed, 1 rollback, b = seq).
- 10 SLEEP: a = reason (1 = no door frame for 30 s), b = ms since the last door frame a rule accepted (or since
  the boot/wake if none), side = sleeps not logged since the previous SLEEP record (sat 255). Written before
  STOP is entered, at most one record per minute (rate limit; the sleeps in between only count).
- 11 WAKE: a = source (0 PA0 edge, 1 RTC listen heard a door frame, 2 reset/boot, 3 CAN RX edge), b = ms from
  the wake to the first CAN frame (bits 0..15) | ms to the first valid door reading (bits 16..31), each
  saturating at 0xFFFF (= none); side = wakes not logged since the previous WAKE record (sat 255). Written when
  the first valid door reading arrives, after 65.5 s, or before the next sleep, whichever is first; at most one
  per minute. A wake that hears no door frame goes back to STOP without any record (BUS_HEALTH `listens`).
- 12 RULE_STALE: side = rule index, a = 1 stale / 0 valid again, b = door value (1 open, 2 closed; for a = 1
  the last valid one) | last raw byte << 8. "Stale" = the rule has been invalid for `silent_ms` + 100 ms while
  the bus stayed alive (a whole-bus loss is a CAN_SILENT record instead); a = 0 follows only a logged a = 1.
- 13 SNAPSHOT: a = trigger reason (black box above), b = frames in the ring at the trigger.
- 14 TIMELINE (fw 1.0.5): a wake timeline finished. side = IDs recorded, a = ms to the first valid door reading,
  b = trigger (bits 0..7) | door_vals (8..15) | ms to the first accepted door frame (16..31); 0xFFFF = none.
- 15 TIMELINE_ID: follows TIMELINE for the first 8 IDs in order of appearance: side = index, a = CAN ID,
  b = ms from the start (bits 0..15) | data[0] << 16 | data[1] << 24. The full list: WAKE_TIMELINE.
- 16 TIMELINE_DOOR (fw 1.0.6): follows them. side = door frames recorded (≤ 40); a = of the door frames before
  the first valid reading, by the first check they failed: field invalid (bits 0..5) | repeated counter (6..10) |
  bad checksum (11..15), each saturated; b = first door frame: ms from the start (bits 0..15) | its flags
  (16..23, as WAKE_TIMELINE section 1) | its byte 2 (24..31); b = 0xFFFF: no door frame.

`time_s` is seconds since that boot (the device has no wall clock; time asleep counts); `seq` is a global
monotonic record number and is the ordering key. The log is in flash and survives resets and power loss.

## 7. Flash layout and persistent structures

| Pages | Range | Contents |
|---|---|---|
| 0–11 | 0x08000000–0x08002FFF | bootloader (12 KB; grows to 16 KB only if it must, then slots shrink by 2 KB each) |
| 12 | 0x08003000 | provisioning |
| 13–63 | 0x08003400–0x0800FFFF | slot A: image ≤ 50 KB at 0x08003400, trailer page 0x0800FC00 |
| 64–114 | 0x08010000–0x0801CBFF | slot B: image ≤ 50 KB at 0x08010000, trailer page 0x0801C800 |
| 115–118 | 0x0801CC00–0x0801DBFF | config, two 2-page banks |
| 119–127 | 0x0801DC00–0x0801FFFF | event log ring |

Provisioning page (written over SWD only, by `tools/provision.py`):
```
0 u32 magic 'PRV1' (0x31565250)   4 u16 version=1   6 u16 hw_id=0x0D75
8 key[16]   24 serial[16] (NUL-padded)   40 u8 motor_reverse   41 u8 swap_sides   42 legacy_pin[6]
48 u32 stock_runs_l  52 u32 stock_runs_r  56 u32 stock_timeouts_l  60 u32 stock_timeouts_r
64..1019 reserved 0xFF   1020 u32 crc32 (IEEE, over bytes 0..1019)
```

Image descriptor at image offset 0x200 (32 B):
`magic 'WTIM' (0x4D495457), hw_id:u16 (0x0D75), slot:u8 (0 A, 1 B), reserved:u8, version:u32, git:u32,
size:u32 (filled by post-link tool, whole image incl. descriptor), reserved[12]`.
Initial SP in the vector table is ≤ 0x20004FF0 (below the handoff block).
The bootloader carries a 32-byte info block at 0x08000200: `magic 'WTBL' (0x4C425457), version:u32, git:u32,
reserved`; the app reports `version` as FW_INFO `boot_ver` (0 if the magic is absent).

Slot trailer page (last page of the slot):
```
0x000 install record: magic 'INST' u32, seq u32, size u32, crc32 u32 (IEEE over image bytes), tag[32] (HMAC-SHA256(K, image))
0x040 try[3]   u16 each, 0xFFFF unused → 0x0000 burned (one per unconfirmed boot)
0x046 confirmed u16 (0x0000 = confirmed, written by app on CONFIRM)
0x048 bad       u16 (0x0000 = marked bad by bootloader)
```
Bytes 0x030–0x03F and 0x04A onward stay 0xFF. 'INST' = 0x54534E49. Rules (they are the anti-brick contract):
- The install record is written **last** by the bootloader, after the whole image and tag verify, in the
  order seq, size, crc32, tag, then `magic` as the final word. No magic = no record. `seq` starts at 1.
- **Before the first erase or program of any image page of a slot, the bootloader erases that slot's
  trailer page** (if not blank), so a slot being rewritten is never bootable. Only the bootloader erases
  trailer or image pages, and only in a DFU session.
- Flag reading tolerates a power cut mid-program: `try[i]` is burned and `bad` is set if the half-word is
  anything other than 0xFFFF; `confirmed` is set **only** if it reads exactly 0x0000.
- Bootable = record valid, image CRC32 matches, vectors sane, not `bad`, and (`confirmed` or a try left).
  The bootloader boots the bootable slot with the highest `seq`, burning one try first if it is unconfirmed.
- CONFIRM (app): the only flash write the app may make below 0x0801CC00 is programming the half-word 0x0000
  at `trailer + 0x046` of **its own** slot (slot from its descriptor), never an erase, under the normal
  flash rules (no relay on, supply OK), then read back. A partly programmed flag is simply programmed again.

Config blob v1 (256 B), stored in the config banks (append-style copies, each copy 256 B aligned, 8 per
bank, the 2-byte magic programmed last; newest valid copy wins; when a bank fills, write the next copy to slot 0
of the other bank, then invalidate the old bank's copies by programming their magic to 0x0000, newest first, then
erase the old bank). Newest = the last valid copy in its bank; if both banks hold a valid copy (power cut during a
bank switch), the bank whose 8 slots are all used is the old one. Before writing, the device first erases
leftovers of an interrupted switch in the inactive bank.
The CRC is computed by whoever builds the blob (client for CFG_COMMIT 0, device for defaults and SET_MODE):
```
  0 u16 magic 0x4643 ('CF')   2 u16 version=1   4 u16 size=256   6 u8 mode   7 u8 bitrate_idx (0 500k,1 250k,2 125k)
  8 u16 dwell_ms (1000)       10 u16 max_run_ms (2600, hard max 3500)   12 u16 oc_counts (2300)
 14 u16 oc_hold_ms (80)       16 u16 oc_blank_ms (800)  18 u16 dead_ms (200)  20 u16 weld_counts (600)
 22 u16 min_supply_dv (105)   24 u16 silent_ms (2000)   26 u16 silent_open_retract_s (1800; 0 = never, else 300..7200)
 28 u8  max_deploys_per_min (20, ≤24)   29 u8 n_rules (≤12)   30 u16 retract_delay_ms (0)
 32 rules[12] × 16: id:u16, byte:u8, mask:u8, v_open:u8, v_closed:u8, side:u8 (0 L,1 R,2 none), csum:u8 (0 none,1 rivian crc8),
                    ctr_byte:u8, ctr_mask:u8, debounce:u8, enabled:u8, timeout_ms:u16, reserved:u16
224 speed rule (16): id:u16, byte:u8, len:u8 (1|2), big_endian:u8, enabled:u8 (default 0), scale_x100:u16 (raw→kph×100 multiplier ×100; 0x208: raw is 0.01 kph so 100),
                    deploy_max_kph_x100:u16 (500), retract_above_kph_x100:u16 (1500), reserved[4]
240 u8 options (bit0 = sleep disabled; bit1 = sleep allowed without 12 V, bench test only; other bits 0)   241 reserved[11] (0)   252 u32 crc32 (IEEE over 0..251)
```
Range checks of CFG_COMMIT action 0 (reason 2), after magic/version/size/crc (reason 1); clients should apply
the same: `mode` ≤ 3, `bitrate_idx` ≤ 2, `dwell_ms` ≤ 10000, `max_run_ms` 500..3500, `oc_counts` ≤ 2300,
`oc_hold_ms` 5..80, `oc_blank_ms` ≤ 800, `dead_ms` 200..2000, `weld_counts` 100..4095, `min_supply_dv` 90..150,
`silent_ms` 500..10000, `silent_open_retract_s` 0 or 300..7200, `max_deploys_per_min` 1..24, `n_rules` ≤ 12,
`retract_delay_ms` ≤ 10000; for each of the first `n_rules` rules: `id` ≤ 0x7FF, `byte` ≤ 7, `side` ≤ 2,
`csum` ≤ 1, `ctr_byte` ≤ 7, `debounce` ≤ 50, `enabled` ≤ 1, `timeout_ms` 50..10000 (unused rule slots are not
checked); speed rule (always checked): `id` ≤ 0x7FF, `len` 1|2, `byte + len` ≤ 8, `big_endian` and `enabled`
0|1; `options` only bits 0 and 1.

Defaults: rules 0–3 = 0x245 byte 2: FL mask 0xC0 open 0x40 closed 0x80 side L; FR 0x30/0x10/0x20 R;
RL 0x0C/0x04/0x08 L; RR 0x03/0x01/0x02 R; csum 1, ctr_byte 1, ctr_mask 0x0F, debounce 2, timeout 500.
Speed rule default: id 0x208, byte 6, len 2, big-endian, disabled, scale_x100 100
(`kph_x100 = raw × scale_x100 / 100`). Mode default auto (but auto-deploy off
— mode `observe` — if no valid config copy exists at all).

Handoff block (no-init RAM, last 16 B of SRAM, 0x20004FF0): `magic u32 'HOFF' (0x46464F48), request u8 (1 = stay in DFU),
wdt_resets u8, flags u8, reset_reason u8 (written by the bootloader, codes as in FW_INFO), last_state_l u8, last_state_r u8,
last_door_l u8, last_door_r u8, reserved[4]`. The app keeps the motor state and the last valid door value per
side there; after a reset other than power-on it restores a side that was DEPLOYED or RETRACTED together with
its door value (any other state starts UNKNOWN). `wdt_resets` counts consecutive watchdog resets (the app clears it after 30 s of healthy running):
at 3 the app runs in safe mode (compiled default config, mode observe); at 5–7 the bootloader boots the next
bootable slot instead of the best one; at 8 it stays in DFU mode (its idle timeout clears the count and boots).

Supply rule for flash writes and motor starts: refused while a relay is on or the supply (PA2) reads 5.0–9.0 V
(flash) / 5.0 V–`min_supply_dv` (motor), or the PVD flag is set. A reading below 5.0 V means the 12 V input is
absent and the MCU is fed from the 3.3 V debug header (bench; the regulator cannot run the MCU from less, and the
bench unit reads about 3.3 V there, back-fed through the regulator); it is reported as STATUS flag `no_12v` and does
not block (stock has no supply check for moves at all).

## 8. Bootloader DFU messages (mode 1)

Entered when: no bootable slot, handoff request = 1 (from ENTER_DFU), or crash loop. Times out after 5 idle
minutes → boots best slot if any. Uses HSI 8 MHz only.

| Type | Name | Request | Response |
|---|---|---|---|
| 0x20 | DFU_INFO | – | `target_slot:u8` (rule below), `slot_base:u32, max_image:u32 (51200), page_size:u16 (1024)` |
| 0x21 | PAGE_CRCS | `first:u16, count:u8 (1..32)`; pages 0..49 relative to the target slot image, first+count ≤ 50 | `first:u16, n:u8, n × crc32` (CRC32 of each 1 KB page as it is in flash) |
| 0x22 | DATA | `page:u16 (0..49), frag:u8 (0..7), bytes[128]` (always 128; frag covers page bytes frag×128…) | none. Stored in a one-page RAM buffer; never answered, not even with ERR (invalid ones are ignored) |
| 0x23 | PAGE_END | `page:u16, crc32:u32` (of the 1024 B page; last page padded with 0xFF) | `page:u16, status:u8 (0 ok, 1 missing frags, 2 crc, 3 flash), missing:u8` (bit n set = frag n not received; 0 unless status 1) |
| 0x24 | FINISH | `size:u32, tag[32]` = HMAC-SHA256(K, image[0:size]) | `status:u8` (0 ok, 1 tag, 2 descriptor (magic/hw_id/slot ≠ target/descriptor size ≠ `size`/size out of 0x220..51200), 3 vectors, 4 flash) — on 0 the trailer page is erased if not blank and the install record is written (order in section 7) with seq = (seq of the other slot if it has a record, else 0) + 1; the erased page gives fresh flags |
| 0x25 | BOOT | – | `ok:u8`, then reset (DFU request cleared); the bootloader boots per section 7. `ERR(STATE)` if no slot is bootable |

**Target slot** (fixed for a given flash state, so it survives resets): let *keep* = the bootable **confirmed**
slot with the highest seq; if there is none, the bootable slot with the highest seq; if none, B. The target is
the other slot. (So an unconfirmed newer image is overwritten before a confirmed older one.)

**Page buffer.** One 1024 B buffer with a current page number and a received bitmap. DATA for another page
than the current one resets the buffer to that page first. PAGE_END(page, crc32), in this order:
1. If the flash page already has CRC32 = `crc32`: status 0, nothing written, buffer cleared. (This makes
   PAGE_END safe to repeat with a new `seq`, after a lost response, a reset or a power cut.)
2. If the buffer is for another page or frags are missing: status 1 + `missing` (0xFF if none); buffer kept.
3. If the buffer CRC32 ≠ `crc32`: status 2, buffer cleared (resend all 8).
4. Erase the trailer if needed (section 7), erase the page if not blank, program, read back: status 0 or 3;
   buffer cleared.

Client OTA flow: HELLO/AUTH to app → ENTER_DFU → reconnect → HELLO/AUTH (mode=1) → DFU_INFO → pick the image
built for `target_slot` → PAGE_CRCS for pages 0..ceil(size/1024)−1 (skip identical pages = resume) → per page
8×DATA + PAGE_END → FINISH → BOOT → reconnect → HELLO/AUTH (app) → FW_INFO: `running_slot` = target and
version/git match (otherwise report a rollback, do not CONFIRM) → CONFIRM → FW_INFO shows `confirmed` = 1.
- PAGE_END status 1: resend only the missing frags, then PAGE_END with a **new** `seq` (the same `seq` only
  returns the cached answer). Status 2: resend the page. Status 3 or 5 failures on one page: abort and report.
- Any timeout, disconnect or reset mid-transfer (the page buffer and session are lost; after a power cut the
  bootloader boots the kept slot): reconnect, HELLO/AUTH, FW_INFO. If the new image is already running, go to
  the CONFIRM step. If in the app, ENTER_DFU again. Then restart from DFU_INFO; PAGE_CRCS skips what is done.
An unconfirmed image reboots after 5 minutes without CONFIRM; after 3 tries the bootloader marks it bad and
boots the other slot.

## 9. Release bundle

`wt-fw-<version>.zip` contains `app_slotA.bin`, `app_slotB.bin`, `manifest.json`
(`{"version": "x.y.z", "git": "…", "hw_id": 3445, "slots": {"A": {"file":…, "size":…, "sha256":…}, "B": {…}}}`).
Clients compute the HMAC tag themselves with the device key.

## 10. Client key store (shared by `tools/provision.py`, `wtctl`, HA, iOS import)

`~/.config/wtctl/devices.json`, mode 0600, a JSON object keyed by serial:
`{"WTTB01234567890": {"key": "<32 lowercase hex>", "address": "00:10:80:12:34:56" or null, "hw_id": 3445,
"provisioned": "<ISO-8601 time>"}}`. Unknown fields are kept by every writer. The QR code printed at provisioning
encodes `wt1:<serial>:<key hex>`. A serial is 1–16 printable ASCII characters without spaces or ':'.

## Changelog

- 2026-12-19 review: exact module-line matching, leading 0x00, device TX pacing, reset/reconnect rule; raw
  length bounds and one CRC32 definition; `dn` uniqueness, counter not transmitted, zero-tag ERR, lockout
  count, HELLO exempt from the response cache, session-scoped subscriptions/staging, keepalive and resync;
  `seq` and per-request timeouts; payload overflows fixed (LOG_READ max 7, CAN_SNAPSHOT read max 8,
  BUS_HEALTH fail counters u16); CFG CRC owner; CONFIRM write rule; trailer erase-first, magic-last and flag
  reading rules; deterministic target slot; PAGE_END algorithm and DATA-loss handling; FINISH checks and
  seq; DFU recovery flow.
- 2026-12-19 firmware implementation: config byte 240 = `options` (bit0 sleep disabled, default 0 = sleep like
  stock); STATUS flag bit7 `no_12v` and the explicit supply rule (bench boards read PA2 ≈ 0); handoff byte 7 =
  `reset_reason` and the crash-loop thresholds; `reset_reason` codes and `boot_count`; STATUS `doors` = rules 0..3;
  section 10 key store and QR format.
- 2026-12-19 client (wtctl): §8 "Status 3 or 5 failures on one page" is ambiguous; clients implement
  "status 3, or 5 unsuccessful PAGE_END rounds on one page: abort". Other client-side interpretations
  (HELLO retry uses a new `seq`, DATA takes a `seq`, retry-once after resync) are in `tools/wtctl/SPEC_NOTES.md`.
- 2026-12-19 firmware implementation, part 2: config-bank rule made exact (8 copies per bank, magic last, old
  bank invalidated by zeroing magics before its erase, the full bank is the old one); the complete CFG_COMMIT
  range list (clients that check fewer ranges get reason 2 from the device for the rest); bootloader info block
  at 0x08000200 as the source of FW_INFO `boot_ver`; no sleep while `no_12v`; serial character set.
- 2026-12-19 bench: the `no_12v` threshold is 5.0 V, not 1.0 V (the bench unit on 3.3 V reads 3.3 V on PA2).
- 2026-12-19 field symptom (stock: step did not deploy on a door opened after the truck sat, then moved
  minutes later): event types 10 SLEEP, 11 WAKE, 12 RULE_STALE, 13 SNAPSHOT; MOVE_START b = cause;
  CAN_SILENT b = last raw door bytes; BUS_HEALTH diagnostics extension (wakes, sleeps, silent episodes,
  longest silent, stale episodes per rule); CAN_SNAPSHOT black box (rolling from boot, automatic freeze,
  op 3 clear, 10-byte status with reason/trigger index/age); `silent_open_retract_s` default 1800, range 0 or
  300..7200 (0 = never); options bit1 (bench sleep); handoff bytes 10-11 = last door value per side.
- 2026-12-19 bench: STATUS byte 13 = `adc_restarts` (was reserved).
- 2026-12-19 field (truck, 1.0.3: thousands of SLEEP/WAKE pairs while one node repeated 0x634 at ~3.5 kHz with
  the truck asleep; ADC scan shifted after the wakes): sleep criterion is now 30 s without a door frame a rule
  accepted (other traffic does not keep the box awake); only a door frame ends a sleep (wake source 1 now
  means "the RTC listen heard a door frame"); SLEEP b = ms since the last door frame; SLEEP and WAKE side =
  records skipped by the one-per-minute rate limit; STATUS byte 17 = health flags (adc_valid, sleep_busy);
  BUS_HEALTH appends `listens:u32` (fw 1.0.4).
- 2026-12-19 (fw 1.0.5): request 0x15 WAKE_TIMELINE and event types 14 TIMELINE / 15 TIMELINE_ID: a recorder of
  the bus waking up (first appearance of each ID, first door frame) to look for a signal that precedes 0x245.
- 2026-12-19 field (truck, 1.0.5: first 0x245 at 298 ms after the wake, first valid door reading at 1698 ms;
  CAN_SILENT logged door bytes 00) (fw 1.0.6): WAKE_TIMELINE takes an optional `section` byte: 1 = the first 40
  door frames raw with the decoder's verdict, 2 = data changes on eight candidate IDs in the first 3 s; event
  type 16 TIMELINE_DOOR. A timeline with door frames but no valid reading is now kept (10 s), and lasts at
  least 3 s. Decoder: the first valid value after none counts without the debounce wait when its frame advanced
  the counter (never on the first frame after a gap).
