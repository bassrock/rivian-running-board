# WT1075N stock firmware behaviour (application V09.01.53)

Companion to HARDWARE.md. Tags: **[C]** confirmed in code (function address), **[I]** inferred.
RAM names used below: `S` = state block 0x20000148, `cfg` = device config mirror 0x20000368 (persisted part = 0x84 bytes),
`prof` = CAN profile block S+0x2c (0xE4 bytes, mirror of flash page 0x0801EC00).

## 1. Execution model

- Keil/armcc image. `.data` is LZ-compressed at 0x08015E70 (decompressor 0x08005128), bss 0x20000148..0x200012E8 [C].
- `main` = 0x080098cc: init (0x08005a98: GPIO 0x08005350, TIM3, USART3, ADC, EXTI0, DMA, USART1), the optional CAN
  learn window, CAN setup (0x0800654a), IWDG+RTC (0x0800ca9c), then a cooperative scheduler [C].
- TIM3 ISR 0x0800afb8 fires every 5 ms; every second tick sets `S+0x14`, so the scheduler runs every **10 ms**.
  The slot index `S+0x16` runs 0..9, and table 0x0801469c (5 bytes per slot) selects the tasks [C]:

| Task | Entry | Runs | Does |
|---|---|---|---|
| 0 | 0x08008730 | never | empty |
| 1 | 0x08008732 | every 100 ms (slot 0) | sleep check 0x0800699e, PB0 enable input 0x08006a62/0x08006ab2, voltage/temperature 0x0800868e |
| 2 | 0x08008746 | every 10 ms | feed IWDG; motor over-current check (0x08006af6 for motor type 0, which this unit uses) |
| 3 | 0x08008788 | every 10 ms | outputs 0x08007246, BLE 0x080072da, light bars 0x080075ea, status bits 0x08007aea |
| 4 | 0x0800879c | every 50 ms (slots 0, 5) | door→motor state machine 0x08007b72, aux-signal logic 0x08008212, max-run timeout 0x08008620 |

- TIM3 ISR also: increments motor run timers `0x20000024` (left) / `0x20000028` (right) every 10 ms (cap 350);
  every 1 s decrements the idle timer `0x200000f2` (seconds); counts down the CAN-alive timer (`cfg[0x84]` bit7 is
  cleared 2 s after the last frame); sets `0x20000006` at 5 s after boot (ends the learn window) [C].

## 2. CAN door logic (what actually moves the boards)

### Configuration in effect on this unit
Flash CAN profile 0x0801EC00 (identical backup at 0x0801E400) = built-in vehicle-database entry **0xC3** (the last one;
see §5) except byte 2:

```
aa 55 01 00 45 02 00 08 | 00 00 00 00 00 00 00 00 | 00 00 40 00.. | 00 00 10 00.. | 00 00 04 00.. | 00 00 01 00.. | 00.. (aux) |
magic flg    ID=0x245 br=0 dlc=8   reference frame      door1(LT)     door2(RT)      door3(LB)      door4(RB)
```

0x0800654a reads it, and 0x08005b32 turns each door frame into {byte index, closed value, XOR mask} by finding the
first byte that differs from the reference frame [C]:

| Door | Status bit (`cfg[0x84]`) | Byte | Mask | Board |
|---|---|---|---|---|
| door1 = LT (left front / driver) | bit5 | data[2] | 0x40 (bits 7:6 field) | left |
| door3 = LB (left rear) | bit4 | data[2] | 0x04 (bits 3:2) | left |
| door2 = RT (right front / passenger) | bit3 | data[2] | 0x10 (bits 5:4) | right |
| door4 = RB (right rear) | bit2 | data[2] | 0x01 (bits 1:0) | right |

### Receive path (CAN RX0 ISR 0x0800b880) [C]
1. Every accepted frame: `cfg[0x84] |= 0x80` (the app's "door signal received", cleared after 2 s without
   frames) and **idle-sleep timer = 30 s**.
2. Standard ID, DLC ≤ 8, ID == 0x245: door is **open if `(data[idx] ^ closed) & mask != 0`**. With closed = 0 this is
   simply `data[2] & mask`, i.e. the low bit of each 2-bit door field (Rivian 1 = open, 2 = closed).
3. Left request: `S+0x112 |= 0x03` if LT or LB is open, else cleared; LED byte bit6 (PB5) goes low while open.
   Right request: `S+0x112 |= 0x0C` if RT or RB is open, else cleared; bit5 (PB4) goes low while open.
   Per-door status bits 5..2 are updated as in the table.
4. With profile ID 0x7FE/0x7FF ("multi-message" profiles: each door has its own 32-bit ID, 0x7FF = extended IDs) the same
   test runs per message (not used here).
5. Optional aux signal (profile bytes 0x30..0x36: ID, byte, mask, two match values) feeds 0x08008212: deploy both
   boards while the signal equals the value, retract otherwise. It is disabled here (ID 0 and cfg[0x52] = 0). Because it
   is a generic "value == X" signal, it could be used for gear or lock state [I].
6. Turn-signal profile (filters 5/6, S+0x129/0x12A) only drives the light-bar animation, never the motors.

> ⚠️ DOORS.md recorded byte2 = **0x6A** with "all closed except the passenger door". By the stock rule 0x6A has bit6 set,
> which means **LT (driver) open**. So either the driver door was open during that capture, or the rule mis-handles
> bits 7:6. With every door closed the stock firmware expects `byte2 & 0x55 == 0` (e.g. 0xAA). Re-capture with all doors
> shut to confirm.

### Motor state machine (task 4, 0x08007b72, every 50 ms) [C]
- Runs only while **enabled** (`S+0x13c` = 1, which needs PB0 high and the app "disable" flag `cfg[0x4c]` bit4 clear;
  0x08006ab2).
- **Deploy**: as soon as a side's request goes non-zero and the board is in, set the OUT bit (left `+0xc` bit3 /
  right bit1), mark it out (`S+0x134`), increment the actuation counter (cfg+0x38 left / +0x3c right), and reset the
  run timer.
- **Retract**: when the request goes back to 0 with the board out, the IN bit is set once the per-side counter
  (`0x20000010` / `0x20000014`, +1 per 50 ms) equals `S+0x135`:
  - `S+0x135` = 20 ticks = **1.0 s** (cfg[0x5a] = 0, this unit) — counted from when the door opened: the board stays out
    at least 1 s, and if the door was open longer it retracts immediately on close.
  - `S+0x135` = 60 ticks = **3.0 s** (cfg[0x5a] = 1) — the counter is zeroed at close, so it retracts 3 s after close.
  - A door re-opening while the board is out cancels the pending retract.
- Reversal mid-travel: with hall sensors the position is mirrored (`pos = travel − pos`); without them nothing special
  happens [C].
- Manual BLE commands (0x0800acaa) set the same output bits directly and bypass the delays.

### Motor stop conditions
| Condition | Value on this unit | Where |
|---|---|---|
| **Max run time** | relay off once the run timer > 260 × 10 ms = **2.6 s**; increments cfg+0x40 (left) / +0x44 (right) "timeout" counters | 0x08008620 [C] |
| **Over-current / end-stop stall** | ADC > threshold for more than N consecutive 10 ms samples, ignoring the first B × 10 ms (inrush blanking). Sets `S+0x114` and turns that side's relays off | 0x08006af6 [C] |
| Threshold table (index cfg[0x7f]) | idx 0/1/2/3 = 1000/1200/1400/**2300** counts; N = 2/4/6/**8**; B = 10/15/20/**80** (0.1/0.15/0.2/**0.8 s**). idx ≥ 4 → 1600, 8, 80 | .data 0x2000004a..0x2000005d, selected in 0x08005350 [C] |
| This unit | cfg[0x7f] = 3 → **2300 counts (≈1.85 V at the pin), > 8 samples, 0.8 s blanking** | config 0x0801F87F [C] |
| Hall/pulse travel (types 2–5) | travel 710/640/910/940 pulses; not used (cfg[0x82] = 0) | 0x08005350, 0x0800b21e [C] |

Lifetime counters in flash: left/right actuations 4117/3059, left/right 2.6 s timeouts 988/2433 [C, cfg+0x38..0x47].
The high timeout counts suggest that, at the 2300-count threshold, the motors often reach the end stop without
tripping the current limit and are stopped by the 2.6 s timer instead [I].

**No speed lockout** — no vehicle-speed signal is decoded anywhere. **No low-voltage motor inhibit** found. The only
voltage check is that flash saves need V > 9.0 V (0x080051f4) [C].

## 3. Sleep / wake / watchdog

- Sleep (task 1, 0x0800699e) when **no authenticated BLE session** (`cfg[0x87]` = 0), the idle timer `0x200000f2` = 0
  and no door request (`S+0x112 & 0xF` = 0) [C]. The idle timer is set to 60 s at boot and to 30 s on every CAN frame
  and on every wake.
- On entry: relays and light power off (PB15/PB8/PB9 = 0), LEDs to sleep state (PB3 = 0, PB4 = PB5 = 1), DMA/ADC off,
  **BLE module powered off** (PB13 = 1, PA9 → input pull-down), then in a loop: feed IWDG, arm EXTI0 rising on PA0,
  `PWR_EnterSTOPMode(LPDS, WFI)` (0x0800cd3c → 0x080137a0) [C].
- Wake sources: **PA0 rising edge** (EXTI0 ISR resets the idle timer to 30 s and leaves the loop) or the **RTC alarm
  every ~11.5 s**, which feeds the IWDG and goes back to STOP. After 22 500 RTC wakeups (~72 h) it adds `count/7500`
  to cfg+0x2c and saves (which resets the MCU) [C].
- So while asleep the unit does not advertise over BLE and does not watch CAN. Only a PA0 edge brings it back [C].
- IWDG ≈ 12.8 s; fed every 10 ms in task 2 [C].

## 4. BLE

### Module control (USART1, 0x080072da / 0x0800cf16) [C]
- At boot the module is held **off for 3 s** (`0x20000a0c+0x54` = 300 × 10 ms, PB13 = 1), then switched on.
- If **cfg[3] = 1** (set when the config is created fresh and after the serial number changes) a provisioning sequence
  runs:
  1. `AT+STARTEN\r\n` → expects `+STARTEN:<d>`; if d ≠ '0' it sends `AT+STARTEN0\r\n`. This is probably "auto-start
     advertising" or "start-up message" off [I]; the meaning depends on the module.
  2. `AT+NAME\r\n` → expects `+NAME:<name>`; if the name ≠ cfg serial ("WTTB01234567890") it sends `AT+NAME<serial>\r\n`.
  3. When done: cfg[3] = 0, `S+0x136` = 1 (BLE OK); on repeated failure `S+0x136` = 2.
  4. A single `AT+STARTEN\r\n` is also sent once from init (0x08005a98) while the module is still off.
- `AT+SLEEP`, `AT+DEFAULT`, `AT+DISC`, `AT+BAUD`, `+BAUD:` exist in the string table (0x080146ce..0x08014720) but
  **nothing references them** (no literal-pool pointer, no code path) [C]. They are dead strings in this version.
- Session: a correct PIN sets `cfg[0x8b]` (authenticated) and `cfg[0x87]` (session active, blocks sleep) and starts a
  **120 s** timer (`cfg[0x88]` = 12000 × 10 ms). Each `get 3` status poll reloads it. When it expires the module is
  power-cycled for 1 s (forces a disconnect) and the session flags are cleared [C 0x0800a4f8, 0x0800a9b0, 0x080072da].

### Frame handling
RX frames starting with 0x55 are queued (3 × 54-byte slots at 0x20000460) and dispatched by 0x0800ac3e: sync 0x55 plus
checksum (sum of bytes 1..14 == byte 15). **Type 2 (opt) is always accepted; types 0, 1 and 3 only after auth.** Replies
are 16 bytes with sync 0xAA, sent with 4 trailing zero bytes (20-byte notifications, 0x08009d90) [C].

**opt (type 2) — 0x0800a4f8**
| idx | Request data | Action / reply |
|---|---|---|
| 0 | `11 d1..d6` | PIN check against cfg+0x1c. OK → reply data `01 22 33 44 55 66 77` (kind 1 = running board, then fixed bytes), session on. Wrong → all-zero data |
| 1 | – | echo (ping) [auth] |
| 2 | `d1..d6` (0–9) | change PIN in RAM and echo. **No flash save here**; it is persisted only by the next save [auth] |
| 3 | 11 ASCII digits | set serial digits cfg+8..0x12 (prefix "WTTB" kept), set cfg[3] = 1 (rename BLE module), save + reset [auth] |
| 4 | data[0] ≤ 3 | echo only, no effect found [auth] |
| 16 | `L R E st n1 n2 mode r g b bri x` | **Motion and lights** [auth]. **L**: 1 = left out, 2 = left in; **R**: 1 = right out, 2 = right in (L/R only while enabled). **E**: 1 = disable boards (cfg[0x4c] \|= 0x10), 2 = enable. **mode** (data[6]) 0x00 → 30 s light preview with cfg+0x74..; 0x11 → board-out light cfg+0x62..0x67; 0x12 → welcome/CAN light cfg+0x68..; 0x13 → turn light cfg+0x6e..; values: [st, r, g, b, bri, x]. Ranges checked (L,R,E ≤ 2, st ≤ 100, n1 ≤ 3, n2 ≤ 5, bri ≤ 100). **No reply is sent** (checksum computed, send call absent) — the app learns the result from `get 3` |

This confirms PROTOCOL.md's guess: `[1,0]` moves only the left board and `[0,1]` only the right.

**get (type 3) — 0x0800a9b0** [auth]
| idx | Reply data |
|---|---|
| 0 | `YY MM DD` BCD from the serial digits, u16 LE build number (309), `0D 75` (hw → "WT1075N"), `09 01 53` (version), `02` |
| 1 | min V×10, max V×10, min temp (sign-magnitude), max temp, u16 cfg+0x2c (sleep-day counter [I]), u16 left actuations, u16 right actuations |
| 2 | u16 left timeouts, u16 right timeouts |
| 3 | status: [0] = `cfg[0x84]`, [2] = 0x31, [3] = 0x63 (constants written at boot), [5] = LED type cfg[0x59], [7]/[8] = left/right light-bar reply bytes (bar present/state), [9] = supply V×10, [10] = MCU temp °C (sign-magnitude). Reloads the 120 s session timer |
| 4 | same as 3 but reply index forced to 3 |

`cfg[0x84]` status byte: bit7 CAN frame seen within 2 s · **bit6 boards disabled** (`S+0x13c` = 0; the app calls it
"lock") · bit5 LT · bit4 LB · bit3 RT · bit2 RB door open · bit1 left board out · bit0 right board out [C 0x0800b880,
0x08007aea, 0x0800afb8].

**read (type 0) — 0x08009dfc** [auth]: idx1 settings (cfg[0x50..0x59]+1, cfg[0x56], cfg[0x58], packed cfg[0x5a..0x5d],
cfg[0x7a]) · idx2 **returns the PIN** · idx3 serial digits · idx5 LED block (data[0] = 1/2/3 → cfg+0x62/0x68/0x6e) ·
idx6 motor settings (cfg[0x7b], cfg[0x7f] \| cfg[0x80]<<2 \| cfg[0x81]<<3 \| cfg[0x82]<<4, cfg[0x7e], u16 cfg[0x7c]).

**write (type 1) — 0x0800a10e** [auth]: idx1 sets cfg[0x50..0x5d] and cfg[0x7a] (values 1..4, stored −1); idx2 sets
cfg[0x7b], current-threshold index cfg[0x7f], cfg[0x80], cfg[0x81], motor type cfg[0x82], cfg[0x7e], u16 cfg[0x7c]
(11..0x720). Both reply, then **save to flash and reset 2 s later** (cfg[0x8c]/[0x8d]) and set cfg[0x2e] = 1.

**optII (type 0x12, 20-byte frame) idx 0x20 — 0x0800d928**: `55 12 20 01 PIN[6] size_lo size_hi …` (PIN in the
frame, no session needed). Writes the bootloader info block 0x08004400 (`AA AA 0D 75 .. .. 53 01 09 …`, serial, …) and
the update-request flag 0x08004800 (`5555 5501 0001 … 2222` + checksum), then saves and resets into the bootloader for
OTA [C]. Both pages are erased (FF) in the dump, so the unit has never been updated.

## 5. Configuration storage

### Device config — 0x0801FC00 primary, 0x0801F800 backup (0x84 bytes, identical in the dump)
Loaded in 0x08005350: try 0x0801FC00, then 0x0801F800; valid if byte0 = 'U' and byte[0x83] == Σ bytes[1..0x82] (low 8 bits);
otherwise use defaults [C]. Saved by 0x080051f4 (only if supply > 9.0 V): stop peripherals, write 0x0801FC00 then 0x0801F800
if changed, set BKP DR2 = 1, **system reset**. Checksum of the dump verified (0x2F).

| Off | Dump | Meaning |
|---|---|---|
| 0x00 | 55 | magic 'U' |
| 0x01 | 01 | settings valid (copies cfg[0x50..] into S at boot) |
| 0x03 | 00 | 1 = run BLE AT provisioning at boot |
| 0x04–0x13 | "WTTB01234567890" | serial = BLE name (default "WTTB20770101001", 0x08014596) |
| 0x1C–0x21 | 01 02 03 04 05 06 | **PIN 123456** (default 0x08014590) |
| 0x24 | 2C 01 | u16 300, written at default creation; no use found |
| 0x28/0x29 | 6C 97 | min/max supply seen: 10.8 V / 15.1 V |
| 0x2A/0x2B | FF 35 | min/max temp: −1 °C / 53 °C |
| 0x2C | 14 01 | u16 276, sleep counter in units of 7500 RTC wakeups (~1 day) [I] |
| 0x2E | 01 | 1 = skip the boot CAN learn window (set by any app settings write) |
| 0x38/0x3C | 4117 / 3059 | u32 left/right actuations |
| 0x40/0x44 | 988 / 2433 | u32 left/right max-run timeouts |
| 0x4C | 0 | u32 flags; bit4 = boards disabled |
| 0x50 | 00 | 1 = use CAN profile 2 (S+0x137) |
| 0x51 | **01** | **motor direction reverse** (S+0x119) |
| 0x52 | 00 | aux-signal deploy enable (S+0x118) |
| 0x53 | 01 | motor mode, hall logic enable (S+0x138) |
| 0x54 | 00 | swap left/right doors (S+0x11e) |
| 0x55 | 00 | 1 = use built-in vehicle DB instead of the flash profile (S+0x11f) |
| 0x56 | 00 | DB index (valid 0x10..0xC3) |
| 0x57/0x58 | 00 00 | second-DB enable / index (0x08015000 table, idx < 0x43) |
| 0x59 | 00 | LED/light-bar type (0, 1, 2 = plain on/off via PB8/PB9) |
| 0x5A | 00 | retract-delay mode: 0 = 1 s min dwell, 1 = 3 s after close |
| 0x5B–0x5D | 00 | other 2-bit options (S+0x122/0x144/0x145) |
| 0x60–0x79 | … | light settings: 0x62 board-out, 0x68 welcome/CAN, 0x6e turn, 0x74 preview (6 bytes each: style, r, g, b, brightness, on) |
| 0x7A | 28 | light parameter (clamped 0x10..0x3C) |
| 0x7C | DA 02 | u16 730 (write-2 field, 11..0x720); no consumer found in the app |
| 0x7F | 03 | over-current table index → 2300 counts |
| 0x82 | 00 | motor type (0 = current-sense only; 2–5 = hall, travel 710/640/910/940) |
| 0x83 | 2F | checksum |
| 0x84.. | (RAM only) | status, session flags; not saved |

### CAN profile — 0x0801EC00 primary, 0x0801E400 backup (0xE4 bytes)
Valid if u16 @0 = 0x55AA and byte[0xE3] == Σ bytes[2..0xE2] (verified 0x3A) [C 0x0800654a]. Four 0x38-byte profiles:
@0x00 doors (used), @0x38 profile 2, @0x70 profile 3 (turn signals / filters 5–6), @0xA8 profile 4. Profile layout:
`[0..1] aa55 · [2] flag · [4..5] u16 LE CAN ID (or 0x7FE/0x7FF = multi-ID) · [6] bitrate idx · [7] DLC ·
[8..15] reference frame · [16..47] four door frames (LT, RT, LB, RB) · [48..55] aux signal`.
If invalid, defaults are ID 0x581, 500 k, multi-entry template (0x0800654a).

These pages are written by a **dealer/installer CAN tool**, not by the phone app: within 5 s of power-up (only if
cfg[0x2e] = 0) a frame `ID 0x7F0: 00 11 22 33 44 55 66 77` enters learn mode. IDs 0x7E1–0x7E7 / 0x7C1–0x7C7 /
0x7A1–0x7A7 / 0x781–0x787 write 8-byte rows of profiles 1–4, 0x7D1–0x7D7 / 0x7B1–0x7B7 / 0x791–0x797 read them back,
and 0x7E0 commits (checksum + both pages + save) (0x08008822) [C]. `ID 0x7F0: 77 66 55 44 33 22 11 00` enters factory
test mode (CAN ID 0x7A0/0x7A1 replies, relay/ADC self-test in 0x08009206) [C].

### Built-in vehicle database
0x08010000 + idx×0x38, idx 0x10..0xC3 (154 valid entries, same format). **Entry 0xC3 = ID 0x245, masks 0x40/0x10/0x04/0x01
on byte 2** — byte-identical to the flash profile, so the installer loaded the factory "Rivian" profile [C]. A second
table at 0x08015000 (idx < 0x43) holds multi-ID profiles (0x7FE).

## 6. Notes for replacement firmware
- Listen-only on 0x245 @ 500 k is enough to replicate the stock behaviour; the stock unit never transmits on the truck bus.
- Keep the relay interlock (never energise both coils of one motor) and remember this unit's reverse setting (cfg[0x51]).
- Stall detection in stock is weak (the timeouts dominate). A replacement could use a lower threshold or a current
  slope, with the 2.6 s timer as a backstop.
- If BLE is wanted while asleep, the stock design does not do it: the module is powered off in STOP.

## Open questions
1. Is 0x245 byte2 = 0xAA with every door closed? (The stock rule says the DOORS.md value 0x6A = driver door open.)
2. PA0 wake source (see HARDWARE.md).
3. Exact meaning of the AT+STARTEN setting on this BLE module.
4. Purpose of cfg[0x24] (300), cfg[0x7c] (730), cfg[0x7b], cfg[0x7e], cfg[0x80]/[0x81] and S+0x122/0x144/0x145 — they are
   stored and editable but no consumer was traced in this pass.
