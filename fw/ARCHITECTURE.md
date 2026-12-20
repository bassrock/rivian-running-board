# WT1075N open firmware: architecture decisions

Status: design, 2026-12-19, revised after the hardware reverse-engineering was finished.
Inputs: `re/firmware/HARDWARE.md` (pin map), `re/firmware/STOCK_LOGIC.md` (stock behaviour and config format),
`re/firmware/BOOTLOADER.md`, `re/firmware/dump/README.md`, `re/can/DOORS.md`, `re/can/captures/cap3-live-doors.log`.

Tags: **[C]** confirmed in the stock code or the flash dump (address in the RE docs), **[V]** verified from a
capture or file in this repo, **[I]** inferred, not proven, **[A]** assumption of this design, still to measure.
Code sizes and crypto timings are estimates.

## 0. Decisions in one screen

| Topic | Decision |
|---|---|
| Layout | 12 KB write-protected bootloader + 1 provisioning page + **true A/B, 51 KB slots, execute in place** + 4 KB config + 9 KB event log |
| A/B linking | No PIC, no copy-on-boot. Build the app once per slot address; the client sends the image for the inactive slot |
| Who receives OTA | **Only the bootloader.** The app has no code that can erase a slot or the bootloader |
| Recovery path | The bootloader's own BLE-UART DFU mode (no bootable slot, on request, or crash loop). SWD is the last resort |
| Image authenticity | **HMAC-SHA256 with a per-device 128-bit key.** Hardware CRC32 for the per-boot check |
| Confirm rule | A new image becomes permanent only after an authenticated client reconnects to it and sends CONFIRM. 3 tries, then rollback |
| Protocol | New protocol, one framing for bootloader and app: COBS frames, CRC16, HMAC session tags. No stock-app compatibility |
| Clock | App: 8 MHz HSE → 24 MHz, the stock setting, so the stock CAN bit timing carries over. Bootloader: HSI only |
| CAN | One bxCAN on PA11/PA12 in **silent mode**, transceiver S pin (PA8) held high, no transmit code linked |
| Doors | 0x245 byte 2 = four 2-bit fields (FL, FR, RL, RR), 1 = open, 2 = closed, 0/3 = invalid. Left doors drive the left board, right doors the right |
| Motor | Four relay coils PA4–PA7, one coil per direction per side. Stock timings as defaults: 1 s minimum dwell, 2.6 s maximum run, 2300-count over-current after 0.8 s blanking |
| Motor safety | Hard limits compiled in (config can only tighten), over-current cut in the ADC ISR, IWDG as backstop, PB0 low = disabled |
| CAN silent | Doors last closed: fail stowed (retract once). A door last seen open: stay out until valid frames show it closed (fallback 30 min, configurable, or never). Sleep after 30 s without a door frame; wake on a door frame (edge wake while the bus is quiet, 1 s RTC polls while it is busy) |
| Not in v1 | Light bars (USART3 RS-485, PB8/PB9 power), hall sensors (PB6/PB7), BLE while asleep |

The stock app cannot run under this layout (67.8 KB, linked at 0x08005000 [C]). Going back to stock is a
full-image SWD restore with `re/firmware/pi/restore.sh`.

## 1. Hardware as used by this firmware

Full evidence is in `HARDWARE.md`. This table is what our code does with each pin.

| Pin | Fact | Our use |
|---|---|---|
| PA4 / PA5 | left relay coil A / B, active high [C] | left motor. On this unit deploy = PA5, retract = PA4 (motor-reverse flag set [C]) |
| PA6 / PA7 | right relay coil A / B [C] | right motor. On this unit deploy = PA7, retract = PA6 |
| PB15 | high whenever any coil is on [C]; purpose unknown, the factory test runs the motors without it | mirror stock: high while a coil is on, low otherwise |
| PA1 / PA3 | ADC ch1 / ch3, left / right motor current [C] | over-current and end-of-travel detection |
| PA2 | ADC ch2, supply; V×10 = counts/20; stock samples it only with all relays off [C] | supply check before a move and before flash writes |
| PB0 | input pull-up; low for 600 ms = boards disabled [C] | same: global inhibit |
| PB3 | heartbeat LED [C] | heartbeat and fault blink codes |
| PB4 / PB5 | right / left door LED, low = a door on that side is open [C] | same |
| PA9 / PA10 | USART1 TX / RX to the BLE module, 115200 8N1 [C] | protocol link, bootloader and app |
| PB13 | BLE module power, **0 = on**, 1 = off [C] | on while awake; 1 s off-pulse to drop a central (stock does the same [C]) |
| PB14 | input pull-down; factory-jig strap in the app [C], watched by the stock bootloader [I: maybe BLE status] | input only, level reported in STATUS until its meaning is settled |
| PA11 / PA12 | bxCAN RX / TX, no remap [C] | PA11 = CAN RX. PA12 is a GPIO held high, never the alternate function |
| PA8 | transceiver S pin: 1 = silent, 0 = normal [C for the levels, I for the pin name] | input pull-up with ODR = 1, exactly as stock runs it. Never written 0 |
| PA0 | rising edge wakes from STOP [C]; what drives it is unknown | wake input |
| PB8 / PB9, PB10–PB12 | light-bar power, RS-485 to the light bars [C] | parked: PB8 = PB9 = 0, PB12 = 0 (receive), USART3 off |
| PB6 / PB7 | hall inputs, unused on this unit (motor type 0) [C] | inputs, unused |
| PB2, PC13, PC14 | outputs that stay 0 outside the factory test [C] | outputs, 0 |
| PA13 / PA14 | SWD on header P1 | never remapped. JTAG off, SWD on, as stock |

- Each motor is reversed by two changeover relays: one coil on = run, both off = motor braked [I]. Both coils
  of one side on is never allowed. There is **no series FET** in the code path.
- Reset state: the stock bootloader leaves PA4–PA7 as inputs and nothing moves [C], so floating pins = relays
  off. Our images still drive them low as push-pull outputs in their first instructions.
- There is **one** CAN controller. The second transceiver on JP3 is RS-485 for the light bars [I, strong], so
  there is no port selection.
- Clocks: 8 MHz crystal [I], SYSCLK = HCLK = PCLK1 = PCLK2 = 24 MHz (HSE/2 × 6), 0 wait states [C]. libopencm3
  has this as `rcc_hse_configs[RCC_CLOCK_HSE8_24MHZ]` [V].
- Option bytes today: RDP off, watchdog software-started, no write protection [C].

## 2. Flash map (128 × 1 KB pages)

| Pages | Range | Size | Contents |
|---|---|---|---|
| 0–11 | 0x08000000–0x08002FFF | 12 KB | Bootloader. Write-protected by option bytes (WRP bits 0–2, 4 pages per bit [A]) once frozen |
| 12 | 0x08003000–0x080033FF | 1 KB | Provisioning: device key, serial, hardware id, install facts (motor reverse, side swap), legacy PIN. Written over SWD only |
| 13–63 | 0x08003400–0x0800FFFF | 51 KB | Slot A: 50 KB image + 1 trailer page |
| 64–114 | 0x08010000–0x0801CBFF | 51 KB | Slot B: 50 KB image + 1 trailer page |
| 115–118 | 0x0801CC00–0x0801DBFF | 4 KB | Config: two 2-page banks, ping-pong |
| 119–127 | 0x0801DC00–0x0801FFFF | 9 KB | Event log ring, 16-byte records |

- **The stock config pages (121, 123, 126, 127) lie inside our event-log ring.** They are archived and
  migrated on the host before the first image that writes the log is flashed (section 7). No firmware of ours
  parses the stock format.
- Install facts live in the provisioning page, not in config: if config is lost, "retract" must still drive
  the right coil.
- The app's origin is a linker parameter: 0x08000000 for the standalone bench images before the bootloader
  exists (section 10), then slot A and slot B.

**Why true A/B.** The stock app would not fit twice, but ours drops the light-bar, vehicle-database, learn-mode
and factory-test code. Estimate 30–40 KB [A]. CI fails the build above 50 KB and warns above 44 KB.
- The running image is never erased, so a failed transfer costs nothing.
- **The boot path never erases flash.** Erase is the operation that misbehaved on this GD32 (the OpenOCD mass
  erase timed out). Erases happen only inside a DFU session, one page at a time, on the inactive slot.

Rejected: single slot with swap (the bootloader would erase and copy the live app on boot), compressed
staging (decompressor in the bootloader, no rollback once the copy starts), PIC (code size, GOT).
Fallback if the app cannot stay under 50 KB: single slot (101 KB) + the same resident DFU bootloader. That
loses automatic rollback, not recoverability.

**Bootloader budget (12 KB)** [A]: startup, clock and GPIO 1.5 KB; UART with DMA 0.8; flash driver 0.5;
SHA-256 + HMAC 2; COBS and framing 0.6; DFU state machine 2; boot decision 0.8. About 8–9 KB. The stock
loader is 15.1 KB [C]. Measure a skeleton before freezing the map; if it overflows, the bootloader takes
16 KB and each slot loses 2 KB.

**Slot format.** The image is the linker output, unchanged: vector table at offset 0 and a descriptor at offset
0x200 (`magic, hw_id, slot_id, version, git hash, size`). The trailer page holds:

```
install record   magic, seq, size, crc32, hmac tag    written LAST: this is the commit
try[3]           0xFFFF -> 0x0000, one burned per boot attempt
confirmed        0xFFFF -> 0x0000, written by the app after CONFIRM
bad              0xFFFF -> 0x0000, written by the bootloader on rollback
```

Flags are single half-words programmed from 0xFFFF to 0x0000, so no flag update needs an erase [A: confirm
the GD32 accepts this].

**Boot decision.**
1. PA4–PA7 and PB15 low first, before anything else.
2. A slot is bootable if: install record valid, hardware CRC32 matches, vector table sane (SP in RAM, reset
   vector inside the slot), not `bad`, and (`confirmed` or a `try` flag is left).
3. Boot the bootable slot with the highest `seq`. If it is unconfirmed, burn one `try` flag first.
4. Stay in DFU mode if no slot is bootable, or if the app asked for it.
5. Crash loop: a 16-byte handoff block in no-init RAM counts consecutive watchdog resets. The app clears it
   after 30 s of healthy running. At 3 the app boots with default config (safe mode). At 5 the bootloader
   switches to the other slot, or to DFU if there is none.

**Config** (about 400 B): one versioned blob with CRC32, appended to the active bank. A new copy goes to the
other bank before the old bank is erased. If no copy is valid: compiled defaults, auto-deploy off.

**Event log:** 16-byte records (`time, type, args`) for door changes, moves, faults, resets and OTA. One page
is erased when the ring wraps; at 100 events a day that is one erase about every 5 days.

**Flash rules, both images:**
- One page per erase, 500 ms timeout, blank-check after erase, read-back after program, 3 retries. Never mass
  erase.
- Short delay after setting STRT before polling BSY (a known GD32 difference from STM32 [A]).
- No flash write while a relay is on, or when the supply reads below 9.0 V (the stock rule [C]), or with the
  PVD flag set.
- The app's flash driver has a compile-time address floor at 0x0801CC00, plus its own trailer flag.
- RDP stays off. Changing RDP forces a mass erase.

## 3. OTA over the UART-BLE bridge

Link facts: USART1 at 115200 8N1 on PA9/PA10 [C]; the module is a transparent FFE0/FFE1 bridge with 20-byte
notifications [C]; it is powered through PB13 and already carries the serial as its name [C]. BLE is the
bottleneck at roughly 0.5–2 KB/s [A], so a 40 KB image should take 30–90 s.

**Module handling.** Neither image sends AT commands. Stock sends `AT+STARTEN` / `AT+NAME` only when it
provisions a new serial [C], and that is already done on this unit. PB13 low is all the bootloader needs: the
stock bootloader does exactly that and then receives OTA [C].

**Framing** (shared source file, used by the bootloader and the app):

```
wire  = COBS( type:1 | seq:1 | payload:0..136 | tag:4 | crc16:2 ) 0x00
tag   = first 4 bytes of HMAC-SHA256(Ks, direction | counter32 | type | seq | payload)
```

- The byte stream is cut into ATT packets at arbitrary points, so framing never relies on packet boundaries.
  The 0x00 delimiter gives resync after any loss.
- UART RX uses circular DMA in both images, so bytes keep arriving while a flash erase stalls the CPU.
- CRC16 is checked before the tag, so line noise is not counted as a forgery attempt.

**Transfer.** The unit is one flash page (1024 B):
1. `HELLO` and auth (section 4). The reply says mode = BOOT, the inactive slot and the limits.
2. `PAGE_CRCS(first, count)`: the device returns the CRC32 of pages already in the slot and the client skips
   pages that match. **This is resume**: stateless, survives power loss, and a transfer started on the phone
   can finish from Home Assistant.
3. Per page: 8 × `DATA(page, frag, 128 B)`, then `PAGE_END(page, crc32)`. The device checks the fragments in
   RAM, erases if the page is not blank, programs, reads back, and answers `PAGE_ACK(page, status, missing
   bitmap)`. One page in flight at a time: this is the flow control.
4. `FINISH(size, hmac tag)`: the device computes HMAC-SHA256 over the slot and runs the descriptor checks
   (hardware id, slot id, vector sanity). Only then does it write the install record with `seq` = other slot + 1.
5. `BOOT`: reset into the new image, `try` state.
6. The client reconnects, authenticates to the **app**, checks the version and self-test bits, sends `CONFIRM`.

**Anti-brick rules.**
- The image pages are written first and the install record last. Stock does the opposite [C].
- An unconfirmed image does not sleep, and reboots itself 5 minutes after boot if no CONFIRM arrived. After
  3 tries the bootloader marks it bad and the previous slot runs again.
- CONFIRM needs the whole path to work in the new image: UART RX and TX, framing, auth, a flash write. An
  image that cannot be updated again can therefore never become permanent.
- Bootloader DFU mode times out after 5 idle minutes and boots the best slot, if there is one. Stock has no
  such exit [C].
- The bootloader has no self-update. Changing it means SWD.

**Why HMAC and not a signature.** The firmware is open and every owner builds or downloads it, so there is no
vendor key to protect. What must be stopped is someone in BLE range installing firmware; a per-device secret
does that. With RDP off, physical access already means full control. HMAC-SHA256 is about 2 KB and a few
tens of ms per image; Ed25519 or ECDSA verify is roughly 6–10 KB plus about a second per verify [A] and would
not fit a 12 KB bootloader. If signed public releases are wanted later: Ed25519 verify-only, a 16 KB
bootloader, slots 49 KB.

**Home Assistant through ESPHome proxies.**
- Needs `bluetooth_proxy: active: true` and a free connection slot on a proxy in range of the truck.
- One Python package (`bleak`) is the client for both the CLI and the HA integration.
- The protocol asks nothing a proxy cannot do: no bonding, no MTU above 23, no timing below 2 s, every
  request idempotent and retried by `(type, seq)`.
- The module accepts one central. Clients connect on demand and drop the link after 30 s idle. The device
  drops an idle session after 60 s by pulsing PB13 high for 1 s.
- The device is reachable only while it is awake (section 5, sleep). An open session keeps it awake.

## 4. BLE application protocol

- Same frames as section 3. Stock `55…/AA…` frames are not understood.
- **Auth:** key K (16 random bytes) is generated by the provisioning script, written to page 12 over SWD and
  shown as a QR code and hex for the iOS keychain, the CLI config and HA secrets. The stock 6-digit PIN is
  not used: stock returns it to any authenticated reader and accepts OTA start without checking it [C], and a
  6-digit PIN can be brute-forced offline from one sniffed handshake.
  `HELLO(client nonce)` → `HELLO_R(device nonce, protocol version, mode, fw info)`, then
  `Ks = HMAC(K, "s" | cn | dn)`. Every later frame carries the 4-byte tag over a 32-bit counter, which stops
  replay. Five bad tags: 30 s lockout. Traffic is authenticated, not encrypted.
- **Versioning:** `protocol major.minor` and a capability bitmap in `HELLO_R`. Messages are fixed structs,
  fields are append-only, an unknown type returns `ERR_UNSUPPORTED`.
- **Requests:** `STATUS`, `MOVE(side mask, direction, force)`, `STOP`, `SET_MODE(auto | manual | observe |
  disabled)`, `CFG_GET / CFG_SET / CFG_COMMIT` (staged, validated as a whole, then written), `LOG_READ`,
  `BUS_HEALTH`, `CAN_CENSUS`, `CAN_SUBSCRIBE`, `CAN_SNAPSHOT`, `FW_INFO`, `CONFIRM`, `ENTER_DFU`, `REBOOT`.
- **Notifications:** `EVENT` on every door, board or fault change. `STATUS` at 1 Hz only while subscribed.
- `STATUS` carries what the stock status did (door bits, board out bits, disabled, CAN alive, supply V×10,
  die temperature [C]) plus state-machine states, fault codes, PB0 and PB14 levels, and the lifetime counters.
- **CAN log budget.** The bus carries about 2,600 frames/s over 63 IDs [V], near 30 KB/s; the link carries
  0.5–2 KB/s. So raw streaming is impossible, and the modes are:
  - `CAN_CENSUS`: one table of ID, count, period and last data. About 1 KB for the whole bus.
  - `CAN_SUBSCRIBE`: up to 8 IDs, each with an 8-byte change mask and a minimum interval. Records are
    `time delta, id, dlc, data` (13 B or less), batched per frame.
  - `CAN_SNAPSHOT`: a 256-frame RAM ring (3.5 KB) with a trigger and pre-trigger, read out afterwards.
  - A token bucket caps the stream at half the link. Commands and events go first. Drops are counted.

## 5. Motor control, safety, sleep

**Outputs.** Logical outputs are `left/right × deploy/retract`. One function maps them to pins, applies the
motor-reverse flag from the provisioning page, refuses any state with both coils of a side on, and sets PB15
when any coil is on. Nothing else writes PA4–PA7 or PB15.

**Behaviour, stock-equivalent by default** (values from `STOCK_LOGIC.md` [C]):

| Item | Default | Hard limit (compiled) |
|---|---|---|
| Deploy | as soon as a door on that side is validly open | – |
| Retract | when all doors on that side are closed, but not before the board has been out 1.0 s | dwell 0–10 s |
| A door re-opening while out | cancels the pending retract | – |
| Maximum run time | 2.6 s | 3.5 s |
| Over-current cut | ADC above 2300 counts for more than 80 ms, ignoring the first 0.8 s | threshold may only go down, blanking may only shrink |
| Deploys per side | 20 per minute | 24 per minute; retract is never rate-limited (replay of a real door session showed 6/min leaves a board out) |

- A run that ends on the 2.6 s timer is a **normal end, not a fault**: in stock it ended 24 % of left and
  80 % of right moves (988/4117 and 2433/3059 [C]). What the motor does at the end stop (stall below the
  threshold, or an internal limit switch) is unknown until the current is logged on a 12 V bench.
- The shunt scaling is unknown: 2300 counts is about 1.85 V at the pin, about 12 A if the 0.15 Ω shunt has no
  amplifier [I]. Thresholds stay in ADC counts until measured.

**State machine, one per side:** `UNKNOWN → DEPLOYING → DEPLOYED → RETRACTING → RETRACTED`, with `DEAD_TIME`
after every stop and `FAULT` (latched until a command or a door event). Global inhibit in `observe`,
`disabled`, safe mode, with PB0 low, and while a DFU request is pending.

Interlocks:
- **Break before make:** both coils off for at least 200 ms before the opposite direction. Stock has no dead
  time; this is added.
- **Current:** ADC channels 1, 2, 3 scanned at 1 kHz from a timer, results by DMA. The over-current cut
  happens **in the ISR**, not in the main loop. A trip well before the expected travel time means an
  obstruction: stop, back off 300 ms when retracting, no retry.
- **Weld check:** motor current with both coils off is a latched fault and an alert.
- **Supply:** no new move below 10.5 V, measured with the relays off. Stock has no such check [C]. Whether
  PA2 is usable while a motor runs is unknown (stock avoids it [C]); log it on the 12 V bench before adding
  an in-move abort. PVD interrupt: relays off at once.
- **Speed:** stock has no speed lockout [C]. Ours is optional and off by default: 0x208 was seen on a
  neighbouring pair, not yet on the kit's own pair (section 9). When the rule is enabled and valid, deploy
  needs 5 km/h or less and a deployed board retracts above 15 km/h. Manual `MOVE` with the rule enabled but
  no valid speed needs `force`.
- **Position** is not stored in flash. RAM keeps the state and the last valid door value per side through
  STOP; the handoff RAM block keeps them across a reset, and the app restores a side that was DEPLOYED or
  RETRACTED (a power-on reset, or a mid-travel state, starts `UNKNOWN`).
- **Boot recovery, as stock:** while a side is `UNKNOWN`, the first valid door reading counts as a door
  event: open deploys, closed retracts (a move to the end stop is idempotent; it ends on the timer or the
  stall current). Otherwise an event is a change between two valid readings. This replaced the earlier "the
  first reading after boot is no event" rule: with it, a door opened right after a wake or reset (or already
  open at boot) did not deploy the step.
- **Door decoder after a gap** (bus lost, sleep): a rule starts over, so a value from before the gap is never
  reported as current: the first frame with a good checksum is accepted whatever its counter (no frames are
  spent resyncing; continuity is checked from then on), and the value is debounced again (2 frames, about
  100 ms at 10 Hz). A wake by the door opening therefore deploys about 100 ms after the first frame.
  Exception (1.0.6): once the counter is in step, the first valid value after none counts at once when its
  frame advanced the counter (the truck sends 0x245 with every door field 0 for ~1.4 s after waking; the
  first real value then deploys with no debounce wait). The first frame after a gap is always debounced, so a
  stuck counter (one accepted frame per timeout) never yields a valid value.

**Watchdog.** The bootloader starts the IWDG at 1 s (the option byte leaves it software-started [C]). The app
feeds it only from the main loop, and only if the 1 kHz motor tick, the ADC and the protocol task have all
checked in since the last feed. Never from an ISR. A hang therefore ends every move within 1 s.

**Sleep** (stock [C], changed after the 2026-12-19 field log):
- Enter after **30 s without a door frame that a rule accepted** (stock: without any CAN frame), with no
  authenticated session, no relay on, no door request, no pending CAN-silent retract and a confirmed image.
  Field finding: while the truck sleeps one node can repeat an unacknowledged frame for ever (0x634 every
  ~0.3 ms, nothing else); "no frame" never happens then, and "any edge wakes" thrashed (thousands of
  SLEEP/WAKE pairs, then a shifted ADC scan and false weld faults).
- On entry: relays, PB15 and light power off, door LEDs off (PB4 = PB5 = 1), BLE module off (PB13 = 1, PA9
  to input pull-down), IWDG re-timed to about 12.8 s [A: the GD32 accepts a prescaler change while running],
  then STOP mode.
- Wake (stock): PA0 rising edge (EXTI0), or the RTC alarm on LSI about every 8 s, which feeds the IWDG.
- **Sleep loop (1.0.4, `app_sleep_run`)**: a 20 ms edge probe before the first STOP, then STOP. A line (PA11
  CAN RX, PA0, which follows the bus on this board) is armed as a wake source only if it saw no edges in the
  last probe/listen and no frame was received meanwhile. Bus quiet: edge wake + RTC every 8 s. Bus busy without door frames: no edge wakes, RTC
  every 1 s. Every wake listens for door frames (150 ms after an RTC wake, 300 ms after an edge wake); a door
  frame a rule accepts ends the sleep, anything else goes back to STOP without a log record (`listens`
  counter) and updates the quiet/busy decision. Worst case from the first door frame to awake: about 1.2 s.
  SLEEP and WAKE records are rate-limited to one per minute each (skipped ones counted in `side`).
- Wake (added, after a field report of the stock unit not deploying when a door was opened after the truck
  sat): **CAN RX (PA11) falling edge on EXTI11** — the first dominant bit of any frame wakes the MCU. EXTI taps
  the pin input whatever the peripheral mode, so the pin stays configured for bxCAN. Clocks (HSE + PLL) and
  the CAN cell come back within a few ms; the cell needs 11 recessive bits to resync, so the frame that woke
  it is lost, the next one (100 ms later at 10 Hz) is received. **And on every RTC alarm a 150 ms CAN listen**
  (EXTI11 masked meanwhile): a door frame heard means stay awake (1.0.4: see the sleep loop above). Both need the transceiver's receiver to stay
  powered while the truck sleeps (the stock 12 V-fed transceiver with S high does); verified in the truck,
  not on the 3.3 V bench, where the transceiver does not work.
- On a wake: clocks back (SYSCLK checked to be the PLL again, retried; CAN bit timing and UART redone if the
  CPU clock changed), ms tick advanced by the RTC, CAN out of sleep; the ADC chain is reset through RCC (ADC1,
  TIM3), DMA flags cleared and DR drained before DMA is enabled (a stale result had shifted the scan by one
  channel). ADC data count as known good only after 64 consecutive scans with a plausible temperature slot;
  until then over-current and weld checks are off (timer-limited moves only), the supply average is not
  updated, and implausible data restart the chain (at most every 200 ms). A weld must persist 300 ms. BLE on,
  IWDG back to 1 s, 30 s idle timer; the WAKE record logs the source and the latency to the first frame and to
  the first valid door reading.
- **Wake timeline (1.0.5, `timeline.c`)**: the bus counts as asleep after 10 s without an accepted door frame.
  The background (an ID seen more than 50 times since then, such as the 0x634 repeat) is ignored. The next
  other frame, or an edge that woke the MCU, starts a timeline: the first appearance (ms from the start) and
  first 8 data bytes of up to 32 IDs, the first accepted door frame and the first valid door reading. 1.0.6
  adds, for the latest timeline only: the first 40 frames on a door rule ID, raw, each with the decoder's
  verdict (checksum, counter, accepted, gap reset) and the field decode of rules 0..3; and each change of data
  on 0x54F 0x541 0x40A 0x20B 0x50F 0x130 0x140 0x150 during the first 3 s (the first sighting counts; at most
  8 per ID, 64 in all). It ends 1 s after the first valid door reading but not before 3 s; with door frames
  but no valid reading within 10 s it is kept (the frames show why), with no door frame it is dropped. The
  last two are kept in RAM (WAKE_TIMELINE sections 0..2) and the header, the first 8 IDs and a door-frame
  summary go to the event log (types 14/15/16). While the box itself sleeps on a busy bus, the start is the first listen that heard a new ID, so up
  to ~1 s of the lead is not seen; with sleep disabled (options bit0) the timeline is exact.
- Consequence: no BLE while the truck sleeps. Keeping the module powered in STOP (wake on a PA10 edge) is a
  later option, decided after measuring current.

**Clock.** Bootloader on HSI 8 MHz only, so it has no crystal dependency. App on HSE + PLL at 24 MHz with the
clock security system. If HSE fails, CAN is marked unhealthy and the CAN-silent rule applies.

**CAN silent** (no frame for 2 s, the same threshold as the stock "signal received" bit [C]):
- Doors last seen all closed: retract any board that is not retracted.
- A door last seen open: stay deployed until valid door frames return and show it closed (then the normal
  retract). Fallback: retract once after `silent_open_retract_s`, default 30 min (300–7200 s, or 0 = never).
  Stock retracted after 5 minutes, which in the field retracted a board while children were still getting in
  (the kit's CAN wire was later found chewed: an intermittent bus is the likely cause).
- After that, no automatic move until valid door frames return, and sleep is allowed.
- Diagnostics for this (black box): CAN_SILENT, RULE_STALE, SLEEP and WAKE records, the move cause in
  MOVE_START, BUS_HEALTH counters, and the CAN snapshot ring rolling from boot and frozen on an anomaly
  (PROTOCOL_V2.md section 6).

Stock simply holds the last door state forever [C]. The reasoning for ours: a board left out while driving is
the worse failure, and with the bus gone nothing else can tell us the truck is moving.

## 6. CAN decoding and bus health

**Controller setup.** CAN1 on PA11, PCLK1 = 24 MHz, prescaler 6, BS1 = 4 tq, BS2 = 3 tq, SJW = 1 tq: 500 kbit/s,
sample point 62.5 %. This is the stock timing for this unit, proven in the truck [C]. Other bit rates use
the stock table (125k: prescaler 24; 250k: 12).

**Listen-only, enforced four ways:**
1. `CAN_BTR.SILM` set: no ACK, no error frames, no transmission. Stock runs in the same mode [C].
2. PA12 is a GPIO held high (recessive), never the peripheral's alternate function.
3. No transmit code exists. CI checks that `can_transmit` is not linked.
4. PA8 keeps the transceiver's S pin high (silent), as stock does in normal operation [C].

Stock transmits only in its boot learn window and factory test [C]. We have neither.

**0x245 [V] and [C]:** 10 Hz, 5 bytes. Byte 0 checksum, byte 1 low nibble counter 0..14, byte 2 doors:

| Bits | Door | Board | Stock mask |
|---|---|---|---|
| 7:6 | left front (driver) | left | 0x40 |
| 5:4 | right front (passenger) | right | 0x10 |
| 3:2 | left rear | left | 0x04 |
| 1:0 | right rear | right | 0x01 |

- Field value 1 = open, 2 = closed; 0 and 3 are invalid and count as neither.
- Stock tests only the low bit of each field (`data[2] & mask`) [C]. We compare the whole field, so a field
  of 3 does not deploy a board.
- The capture values are therefore: **0x6A = driver door open, others closed; 0x5A = driver and passenger
  open.** The driver door was open for the whole of cap3. All doors closed is expected to be 0xAA.
- Evidence: passenger field toggles in cap3 [V]. Driver and rear fields come from the stock profile that
  works in the truck [C]; none of the three has been seen changing in a capture yet (section 9).
- Checksum of 0x245, 0x208, 0x209, 0x150 and 0x246 [V, every frame of cap3]: CRC-8, polynomial 0x1D, init
  0x00, no final XOR, over `[ID low byte, ID high byte, data[1..]]`, stored in `data[0]`.
- 0x208 (`ESP_Status`, 50 Hz): speed in `data[6..7]` big-endian, 0.01 km/h; reads 0 in the stationary capture.

**Rule table** (config, 12 rules of about 16 B):

```
id, byte, mask, value_open, value_closed, role (door FL/FR/RL/RR, lock, ...), side,
checksum profile, counter byte and mask, timeout_ms, debounce_frames
numeric rule (speed): id, start bit, length, byte order, scale, validity field, threshold
```

- Default rules, all on 0x245 byte 2 with the CRC-8 profile and the byte-1 counter:

  | Role | Mask | Open | Closed | Side |
  |---|---|---|---|---|
  | FL | 0xC0 | 0x40 | 0x80 | left |
  | FR | 0x30 | 0x10 | 0x20 | right |
  | RL | 0x0C | 0x04 | 0x08 | left |
  | RR | 0x03 | 0x01 | 0x02 | right |

- A frame is used only if the checksum passes, the counter advanced, and the value held for
  `debounce_frames` (default 2, so 100 ms more at 10 Hz; see the 1.0.6 exception above). A signal older than `timeout_ms` (default 500) is invalid.
- An invalid or timed-out door neither deploys nor retracts by itself; the CAN-silent rule covers the bus
  going away.
- Checksum profiles are data (polynomial, init, final XOR, how the ID is mixed in).

**Reception:** FIFO0 takes ID-list filters for the rule IDs (stock: one filter, 0x245 only [C]), so decoded
signals are never dropped. FIFO1 accepts everything for the health counters and the sniffer; an overrun there
is harmless and counted.

**Health report:** bit rate, frames/s, age of the last frame, last-error-code histogram, receive error
counter, FIFO overruns, and per rule: age, valid, checksum failures, counter failures. PB3: slow blink for no
traffic, fast blink for traffic without the configured signals. Bit rate is configured (500k default) with an
optional probe of 500k / 250k / 125k, harmless in silent mode.

## 7. Settings to migrate from the stock config pages

Source: a **fresh** SWD readback taken just before the first flash (counters have moved since the December
dump). Both stock records are mirrored and checksummed [C]; the host tool `tools/migrate_stock.py` (to write)
checks magic and checksum, archives both raw records, and emits the page-12 image and the first config blob.
Values shown are from the dump.

Device config, 0x0801FC00 (mirror 0x0801F800), 0x84 bytes, magic `'U'`, byte 0x83 = sum of bytes 1..0x82:

| Offset | Value | Meaning | Destination |
|---|---|---|---|
| 0x04–0x13 | `WTTB01234567890` | serial = BLE module name | provisioning: serial |
| 0x1C–0x21 | `01 02 03 04 05 06` | PIN 123456 | provisioning: legacy PIN, kept for reference only, not used for auth |
| 0x51 | 1 | motor direction reverse | provisioning: `motor_reverse` (deploy = PA5 / PA7) |
| 0x54 | 0 | swap left/right doors | provisioning: `swap_sides` |
| 0x5A | 0 | retract mode: 0 = 1 s minimum dwell, 1 = 3 s after close | config: `dwell_ms` 1000, `retract_delay_ms` 0 |
| 0x7F | 3 | over-current table index | config: threshold 2300 counts, 80 ms, blanking 800 ms |
| 0x82 | 0 | motor type (0 = current sense only) | checked: tool refuses any other value (no hall support) |
| 0x4C bit 4 | 0 | boards disabled | config: mode `auto` (1 → `disabled`) |
| 0x52 | 0 | aux-signal deploy | checked: must be 0 |
| 0x50, 0x55–0x58 | 0 | profile 2 / built-in vehicle database select | checked: must be 0 (the flash profile is in use) |
| 0x38 / 0x3C | 4117 / 3059 | left / right actuations (u32) | lifetime counters |
| 0x40 / 0x44 | 988 / 2433 | left / right max-run timeouts (u32) | lifetime counters |
| 0x28–0x2B | 10.8 V, 15.1 V, −1 °C, 53 °C | min/max supply and temperature | statistics seed: recorded in `provision.json` only (no device field yet) |
| 0x2C | 276 | sleep-day counter [I] | statistics seed: `provision.json` only |

Not migrated, archive only: 0x03 and 0x2E (stock BLE-provisioning and learn-window flags), 0x53 (hall logic),
0x59–0x7A (light-bar type and light settings), and the fields with no traced consumer (0x24, 0x5B–0x5D, 0x7B,
0x7C, 0x7E, 0x80, 0x81). The 2.6 s maximum run is a constant in the stock code, not a setting.

CAN profile, 0x0801EC00 (mirror 0x0801E400), 0xE4 bytes, magic 0x55AA, byte 0xE3 = sum of bytes 2..0xE2:

| Offset | Value | Meaning | Destination |
|---|---|---|---|
| 0x04 | 0x0245 | door frame ID | rule ID |
| 0x06 | 0 | bit-rate index | config: 500 kbit/s |
| 0x10–0x2F | byte 2 = 0x40, 0x10, 0x04, 0x01 | door frames LT, RT, LB, RB | the four default rules, widened to 2-bit masks |
| 0x30–0x37 | 0 | aux signal | checked: must be empty |
| 0x38–0xE2 | profile 2 has 0x3F = 0x08 on this unit, profiles 3–4 are 0xFF | profiles 2–4 (turn signals for the lights) | not migrated, not checked |
| 0xE3 | sum | checksum of bytes 2..0xE2 | checked |

The tool fails rather than guesses if the profile is not exactly this Rivian entry (database entry 0xC3 [C]).
New at provisioning, not migrated: the 128-bit device key. The hardware id is the stock `0D 75` ("WT1075N").

## 8. Test strategy

**Host (every commit).** All logic is plain C behind a small HAL: motor state machine, rule decoder, framing,
session, config store, event log, boot decision, DFU. Built natively with sanitizers.
- **Flash model** with real NOR rules: bits only clear, half-word programming, page erase, injected erase
  failures. **Power-cut sweep:** for every flash operation index in an OTA, a config write and a log wrap,
  cut power there, reboot the model and assert that a bootable slot and a valid config exist.
- **CAN replay:** parse `cap3-live-doors.log` (slcan text) and feed the decoder. Expected: FL open for the
  whole capture (left board requested throughout), FR six open/close pairs at the times in `DOORS.md` within
  300 ms, RL and RR closed, zero other transitions. Then mutate: dropped frames, stuck counter, flipped
  bits, field values 0 and 3, bus silence in every state.
- **Motor:** scripted current traces for normal end, timeout, obstruction, weld and brown-out; assert the
  logical and pin outputs at every tick for both values of `motor_reverse`, including dead time.
- **Migration:** `migrate_stock.py` against the stock dump must give exactly the values in section 7.
- **Simulator:** the app built for the host, speaking the real protocol on a pty or socket. The Python
  client, the HA integration and the iOS app are tested against it. The Python client is the reference codec.
- Only cap3 has data; the other capture files are empty [V].

**Bench and truck:** per milestone, section 10.

## 9. Open questions and risks

Settled by the reverse-engineering: the pin map, relay polarity and reset state, that no series FET exists,
the crystal and clock tree, the single CAN controller, the stock bit timing, that stock never transmits in
normal operation, and the config format.

Still open, with the milestone that closes each:
1. **Restore works**: flash stock back and see it run (M1). Nothing else starts before this.
2. **What works at 3.3 V**: whether the BLE module and the CAN transceiver are powered from the P1 3.3 V rail
   (M1). A 5 V transceiver would need 12 V on the main connector.
3. **BLE module**: buffer depth, loss when written faster than it forwards, throughput through an ESPHome
   proxy, the meaning of `AT+STARTEN` and of PB14 (M1, M5).
4. **Door fields**: capture with all doors closed (expect 0xAA) and each of driver, left rear, right rear
   opened three times (M9, or earlier with the CANable).
5. **The kit's own CAN pair**: cap3 came from a neighbouring pair while the kit's pair was severed. Stock
   works again after the repair, so 0x245 at 500k is there [I]. Whether 0x208 (speed) is there decides the
   speed rule (M9).
6. **PA0**: what drives the wake pin (M7). Bus activity wakes us anyway (EXTI11 on CAN RX, and a 150 ms
   CAN listen on every RTC wake, section 5).
7. **Current sensing**: shunt gain, the current at the end stop, whether PA2 is valid during a move, what
   PB15 switches (M8).
8. **GD32 flash**: time 1,000 erases of one spare page, program 0x0000 over a programmed half-word, BSY
   timing, whether the mass-erase timeout was OpenOCD's or the part's (M4).
9. **Option bytes**: set and clear WRP on pages 0–11 over SWD without a mass erase, with connect-under-reset
   still attaching afterwards (M6).
10. **Size**: bootloader 12 KB or less, app 50 KB or less. Build skeletons at M6 and track the app from M2.
11. **Sleep**: IWDG re-timing on the GD32, and the stock sleep current as the target (M7).
12. **SWD stays reachable**: never remap PA13/PA14, never reuse NRST. A normal attach times out on stock [V],
    probably because stock sits in STOP [I]; connect-under-reset through the RST pin is the dependable way in.

## 10. Implementation order

Each milestone is a separate image or tool that can be tested and reverted on its own. Until M6 the app is
linked at 0x08000000 and flashed over SWD; nothing is ever flashed that cannot be undone with `restore.sh`.

**Bench setup.** Raspberry Pi 4, OpenOCD on the GPIO header, scripts in `re/firmware/pi/`: `pi-swd.cfg`,
`flash.tcl` (page-by-page erase with retries, write, verify), `restore.sh <image>`, `readback.sh`. The board
is powered from the Pi's 3.3 V pin through P1, with the main connector unplugged. Always connect under reset.
`wt_flash` writes at offset 0 only; M4 adds an offset variant for page 12 and M6 for the slots.

At 3.3 V from the Pi:

| Can be tested | Cannot be tested |
|---|---|
| Boot, clocks, flash, option bytes, watchdog, STOP entry and wake logic | Relay actuation: the coils are 12 V parts and will not pull in. Only the pin levels can be checked |
| Relay, LED and BLE-power **pin levels**, read from the GPIO registers over SWD | Motor current, thresholds, end-stop behaviour, weld check (PA1 / PA3 read about 0) |
| The motor state machine with ADC values injected over SWD (HIL build) | Supply measurement (PA2 reads about 0, so the undervoltage inhibit is active; the HIL build overrides it) |
| The BLE link, protocol, OTA, using the Pi's own Bluetooth [A: module runs from the 3.3 V rail] | PB15's function, brown-out behaviour, sleep current (needs a meter in the supply) |
| CAN receive from a bench bus on JP3 [A: transceiver runs from 3.3 V; if not, only internal loopback] | Anything about the truck bus or the real PA0 wake source |

Never feed the board from the Pi's 3.3 V pin and from 12 V at the same time: for 12 V work (M8) connect only
GND, SWCLK, SWDIO and RST.

### M1. Bring-up image (app only, no bootloader work)
- **Build:** `fw/bringup`, libopencm3, linked at 0x08000000, a few KB. It overwrites only the first pages of
  the stock bootloader; the stock app and config pages are left untouched. No IWDG, no flash writes, no sleep.
- **Does:** PA4–PA7, PB15 low first. HSE → 24 MHz. PB3 blinks at 1 Hz; PB4 and PB5 alternate. PB13 = 0, then
  USART1 at 115200 echoes every received byte. bxCAN silent at 500k with the stock timing, PA8 pulled high,
  PA12 GPIO high, accept-all filter, per-ID frame counts. A status block at a fixed RAM address holds a magic
  word, `RCC_CR`, `RCC_CFGR`, uptime in ms, UART byte counts, CAN frame and error counts, the last 0x245
  data, and the PB0 / PB14 / PA0 levels.
- **Bench test:**
  1. `readback.sh` first; keep the file as the restore image and as the migration source. It should differ
     from the December dump (sha256 `1061c67f…`) only in the config pages.
  2. `restore.sh bringup.bin`, then read the status block with OpenOCD.
  3. Clocks: `RCC_CFGR` shows PLL as the system clock with HSE as its source; uptime read twice 60 s apart
     matches the Pi's clock within 1 %.
  4. LEDs: by eye, and PB3–PB5 in `GPIOB_ODR`.
  5. BLE: a `bleak` script on the Pi connects to `WTTB01234567890`, writes 1,000 20-byte packets to FFE1 and
     counts the echoed notifications. Record loss and bytes/s; repeat with no pacing to find the module's limit.
  6. CAN: a USB CAN adapter on JP3 with 120 Ω across the pair, sending 0x245 frames at 500k. Pass: the frame
     count rises, ID and data match, the error counters stay 0, and the **sender never gets an ACK** (its
     transmit error counter climbs), which proves the board is silent. If nothing is received, check whether
     the transceiver is powered at 3.3 V before suspecting the code; fall back to silent + loopback mode to
     prove the controller setup and move the receive test to M8.
  7. `restore.sh <readback>`: the stock app runs again (BLE advertises, the stock phone app connects) and
     the readback matches.
- **Closes:** open questions 1, 2 and part of 3.

### M2. Door decoding, observe only
- **Build:** HAL boundary, rule decoder with checksum, counter, debounce and timeout, CAN health counters,
  door LEDs. Host tests with the cap3 replay come with it. No relay code is linked.
- **Bench test:** replay cap3 into JP3 from the Pi (a second normal-mode node is needed so the replayer gets
  ACKs). Read the decoded doors and the transition counters over SWD: FL open throughout, FR six pairs, RL
  and RR closed, zero checksum or counter failures. PB5 stays low, PB4 follows the passenger door. Stop the
  replay: all signals invalid after 500 ms, bus marked silent after 2 s.
- **Not testable here:** the driver and rear fields changing (no capture yet).

### M3. Motor state machine and relay outputs
- **Build:** output mapping with `motor_reverse`, per-side state machine, dead time, dwell, maximum run,
  1 kHz ADC scan with the ISR cut, PB0 inhibit, CAN-silent rule, IWDG with the check-in rule. HIL build: SWD
  can write fake ADC values and a fake supply into a RAM block.
- **Bench test** (relay pins sampled from `GPIOA_ODR` / `GPIOB_ODR` over SWD while cap3 replays):
  - deploy = PA5 / PA7 and retract = PA4 / PA6 with `motor_reverse` = 1, the opposite with 0; never both
    pins of a side high; PB15 high exactly while a coil pin is high;
  - 200 ms dead time, 1.0 s dwell, run ends at 2.6 s with no injected current;
  - injected current above 2300 counts: ignored for 0.8 s, cut within 80 ms after that;
  - injected current with coils off: weld fault; low injected supply: no move;
  - PB0 held low by a jumper for 600 ms: inhibit; bus silence: the CAN-silent sequence;
  - halt the main loop from SWD without halting the watchdog: reset within 1 s, pins low after reset.
- **Not testable here:** that a relay pulls in, real current, real thresholds.

### M4. Persistent data: migration, provisioning page, config store, event log
- **Build:** `tools/migrate_stock.py`, the page-12 format, the ping-pong config store, the log ring, the flash
  driver with its rules and address floor, an offset variant of `wt_flash`. This is the first image that
  erases the stock config pages, so the readback from M1 must be archived first.
- **Bench test:** run the migration on the M1 readback and compare with section 7. Flash page 12 and the
  image; the status block shows the serial, `motor_reverse` = 1 and the seeded counters. Power-cut test: a
  HIL flag makes the app rewrite config in a loop while the Pi pulls RST at random times, 500 times; a valid
  config and an intact page 12 every time. GD32 flash characterisation (open question 8) on a spare page.

### M5. Framing and the authenticated protocol
- **Build:** COBS framing, session and tags, `STATUS`, `MOVE`, `STOP`, `SET_MODE`, config requests, events,
  log read, CAN census / subscribe / snapshot; the Python client and the host simulator.
- **Bench test:** the Pi's Bluetooth runs the Python client against the real module: wrong key, replayed
  frame, lockout after five bad tags, session timeout with the PB13 pulse, events arriving during a cap3
  replay, `MOVE` checked on the relay pins, throughput and loss of a CAN subscription. Then the same through
  an ESPHome proxy.

### M6. Bootloader, A/B slots, DFU
- **Build:** bootloader (HSI, relays low first, boot decision, DFU, IWDG), slot-linked app builds, trailer
  flags, `CONFIRM`, `ENTER_DFU`, the client's update command, size checks in CI. WRP is set only after this
  milestone has passed.
- **Bench test:** over BLE from the Pi: good image, wrong tag, truncated image, image for the wrong slot,
  link dropped mid-page and resumed, RST pulled mid-program, image that never confirms (rollback after 3
  tries), image that crash-loops, DFU idle timeout. Then 100 A↔B updates in a row, counting erase retries.
  Then WRP on pages 0–11 set and cleared over SWD, and a restore to stock to prove the way back.

### M7. Sleep and wake
- **Build:** the sleep conditions, STOP entry, RTC alarm feeding the re-timed IWDG, PA0 wake, BLE power-down.
- **Bench test:** stop the CAN replay: STOP after 30 s, PB13 high, no reset over 10 minutes (the watchdog is
  being fed). Restart the replay: note whether the board wakes, which tells whether PA0 follows the bus. An
  open BLE session or an unconfirmed image prevents sleep. Sleep current with a meter in the 3.3 V feed,
  compared with stock measured the same way.

### M8. 12 V bench
- **Setup:** bench supply with a current limit on the main connector, the Pi on SWD without its 3.3 V pin.
- **Test:** first with nothing on the motor outputs (relays click, weld check quiet), then lamps, then one
  real actuator. Log PA1 / PA3 / PA2 at 1 kHz through a move to learn the shunt scale, the inrush, the
  current at the end stop and whether PA2 is valid in a move. Set the thresholds from the logs. Find out what
  PB15 switches. Repeat the M1 CAN test if it failed at 3.3 V.

### M9. Truck
- **Order:** `observe` mode with the motor connector unplugged, decoded doors compared with the CANable and
  the door-field capture of open question 4; then manual moves over BLE; then `auto`; then the speed rule if
  0x208 is on the kit's pair. The iOS app and the Home Assistant integration follow, built on the M5 client.
