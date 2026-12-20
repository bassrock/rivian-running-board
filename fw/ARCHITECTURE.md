# WT1075N open firmware: architecture decisions

Status: design, 2026-12-19. Inputs: the approved plan, `re/firmware/dump/README.md`, `re/firmware/BOOTLOADER.md`,
`re/PROTOCOL.md`, `re/can/DOORS.md`, `re/can/captures/cap3-live-doors.log`, the board photo.
`HARDWARE.md` and `STOCK_LOGIC.md` did not exist yet, so every pin, polarity and motor fact below is an
assumption to confirm. Code sizes and crypto timings are estimates, not measurements. Tags: **[V]** verified
from files in this repo, **[A]** assumption.

## 0. Decisions in one screen

| Topic | Decision |
|---|---|
| Layout | 12 KB write-protected bootloader + 1 provisioning page + **true A/B, 51 KB slots, execute in place** + 4 KB config + 9 KB event log |
| A/B linking | No PIC, no copy-on-boot. Build the app twice (linked for A and for B); the update bundle carries both; the client sends the one for the inactive slot |
| Who receives OTA | **Only the bootloader.** The app has no code that can erase a slot or the bootloader. "Update" = app reboots into the bootloader |
| Recovery path | The bootloader's own BLE-UART DFU mode. It is entered when no slot is bootable, on request, or after a crash loop. SWD stays the last resort |
| Image authenticity | **HMAC-SHA256 with a per-device 128-bit key**, not Ed25519/ECDSA. Hardware CRC32 for the per-boot check |
| Confirm rule | A new image becomes permanent only after an **authenticated client reconnects to it and sends CONFIRM**. 3 tries, then automatic rollback |
| Protocol | New protocol, one framing for bootloader and app: COBS frames, CRC16, HMAC session tags. No stock-app compatibility |
| CAN | bxCAN in **silent mode**, CAN_TX pin never given to the peripheral, no transmit code linked |
| Motor safety | Per-side state machine, hard limits compiled in (config can only tighten), current cut-off in the 1 kHz ISR, IWDG as backstop |
| CAN silent | Fail stowed: retract once after a timeout, then no automatic moves until valid frames return |

Not kept: the stock app cannot run under this layout (it is 67.8 KB and linked at 0x08005000 [V]). Going back
to stock is a full-image SWD restore with `re/firmware/pi/restore.sh`.

## 1. Flash map (128 × 1 KB pages)

| Pages | Range | Size | Contents |
|---|---|---|---|
| 0–11 | 0x08000000–0x08002FFF | 12 KB | Bootloader. Write-protected by option bytes (WRP bits 0–2, 4 pages per bit [A]) once frozen |
| 12 | 0x08003000–0x080033FF | 1 KB | Provisioning: device key, serial, hardware id. Written over SWD only |
| 13–63 | 0x08003400–0x0800FFFF | 51 KB | Slot A: 50 KB image + 1 trailer page |
| 64–114 | 0x08010000–0x0801CBFF | 51 KB | Slot B: 50 KB image + 1 trailer page |
| 115–118 | 0x0801CC00–0x0801DBFF | 4 KB | Config: two 2-page banks, ping-pong |
| 119–127 | 0x0801DC00–0x0801FFFF | 9 KB | Event log ring, 16-byte records |

**Why true A/B.** The stock app is 67.8 KB [V] and would not fit twice, but ours drops the LED-strip and
multi-product code. Estimate 30–40 KB [A]. CI fails the build above 50 KB and warns above 44 KB.
A/B gives the two properties that matter on this part:
- The running image is never erased, so a failed transfer costs nothing.
- **The boot path never erases flash.** Erase is the operation that misbehaved on this GD32 (the OpenOCD mass
  erase timed out). Erases happen only inside a DFU session, one page at a time, on the inactive slot.

Rejected:
- Single slot + staging with swap: the bootloader would have to erase and copy the live app on boot, with a
  power-fail-safe swap. That is the most erase-heavy and most complex option.
- Compressed staging: needs a decompressor in the bootloader and loses rollback once the copy starts.
- PIC: costs code size and a GOT; linking twice is a build-system detail.

Fallback if the app cannot stay under 50 KB: single slot (101 KB) + the same resident DFU bootloader. That is
the stock shape with real integrity checks. It loses automatic rollback, not recoverability.

**Bootloader budget (12 KB)** [A]: startup, clock and GPIO 1.5 KB; UART with DMA 0.8; flash driver 0.5;
SHA-256 + HMAC 2; COBS and framing 0.6; DFU state machine 2; boot decision 0.8. About 8–9 KB. Measure a
skeleton before freezing the map. If it overflows, the bootloader takes 16 KB and each slot loses 2 KB.

**Slot format.** The image is the linker output, unchanged: vector table at offset 0 and a descriptor at offset
0x200 (`magic, hw_id, slot_id, version, git hash, size`). The trailer page holds:

```
install record   magic, seq, size, crc32, hmac tag    written LAST: this is the commit
try[3]           0xFFFF -> 0x0000, one burned per boot attempt
confirmed        0xFFFF -> 0x0000, written by the app after CONFIRM
bad              0xFFFF -> 0x0000, written by the bootloader on rollback
```

Flags are single half-words programmed from 0xFFFF to 0x0000, so no flag update needs an erase [A: confirm
the GD32 accepts this]. There is no separate metadata page to corrupt.

**Boot decision.**
1. Relay outputs to the off state first, before anything else.
2. A slot is bootable if: install record valid, hardware CRC32 matches, vector table sane (SP in RAM, reset
   vector inside the slot), not `bad`, and (`confirmed` or a `try` flag is left).
3. Boot the bootable slot with the highest `seq`. If it is unconfirmed, burn one `try` flag first.
4. Stay in DFU mode if no slot is bootable, or if the app asked for it.
5. Crash loop: a 16-byte handoff block in no-init RAM (kept across resets) counts consecutive watchdog resets.
   The app clears it after 30 s of healthy running. At 3 the app boots with default config (safe mode). At 5
   the bootloader switches to the other slot, or to DFU if there is none.

**Config** (about 400 B): one versioned blob with CRC32, appended to the active bank. A new copy goes to the
other bank before the old bank is erased, so one valid copy always exists. If no copy is valid: compiled
defaults, auto-deploy off.

**Event log:** 16-byte records (`time, type, args`) for door changes, moves, faults, resets and OTA. One page
is erased when the ring wraps. At 100 events a day each page is erased about every 5 days, so wear is not a
concern.

**Flash rules, both images:**
- One page per erase, generous timeout (500 ms), blank-check after erase, read-back after program, 3 retries.
  Never mass erase.
- Short delay after setting STRT before polling BSY (a known GD32 difference from STM32 [A]).
- No flash write while a motor is running: an erase stalls the CPU for tens of ms. No flash write when the
  supply reads low or the PVD flag is set.
- The app's flash driver has a compile-time address floor at 0x0801CC00, plus its own trailer flag.
- RDP stays off. Changing RDP forces a mass erase, which is the operation that timed out.

## 2. OTA over the UART-BLE bridge

Link facts: USART1 at 115200 8N1 with PA9 as TX [V, stock bootloader]; FFE1 write-without-response and notify;
20-byte ATT payloads [V]. So the UART is not the bottleneck; BLE is, at roughly 0.5–2 KB/s [A]. A 40 KB
image should take 30–90 s.

**Framing** (shared source file, used by the bootloader and the app):

```
wire  = COBS( type:1 | seq:1 | payload:0..136 | tag:4 | crc16:2 ) 0x00
tag   = first 4 bytes of HMAC-SHA256(Ks, direction | counter32 | type | seq | payload)
```

- The byte stream is cut into ATT packets at arbitrary points, so framing never relies on packet boundaries.
  The 0x00 delimiter gives resync after any loss.
- UART RX uses circular DMA in both images. Bytes keep arriving while the CPU is stalled by a flash erase.
- CRC16 is checked before the tag, so line noise is not counted as a forgery attempt.

**Transfer.** The unit is one flash page (1024 B):
1. `HELLO` and auth (section 3). The reply says mode = BOOT, the inactive slot and the limits.
2. `PAGE_CRCS(first, count)`: the device returns the CRC32 of pages already in the slot. The client skips
   pages that match. **This is resume**: stateless, survives power loss, and a transfer started on the phone
   can finish from Home Assistant. Unchanged pages between versions are also skipped.
3. Per page: 8 × `DATA(page, frag, 128 B)`, then `PAGE_END(page, crc32)`. The device checks the fragments in
   RAM, erases if the page is not blank, programs, reads back, and answers `PAGE_ACK(page, status, missing
   bitmap)`. The client resends only the missing fragments. One page in flight at a time: this is the flow
   control.
4. `FINISH(size, hmac tag)`: the device computes HMAC-SHA256 over the slot and runs the descriptor checks
   (hardware id, slot id, vector sanity). Only then does it write the install record with `seq` = other slot + 1.
5. `BOOT`: reset into the new image, `try` state.
6. The client reconnects, authenticates to the **app**, checks the version and self-test bits, sends `CONFIRM`.

**Anti-brick rules.**
- The image pages are written first and the install record last. A partial image never looks valid.
- An unconfirmed image reboots itself 5 minutes after boot if no CONFIRM arrived. After 3 tries the
  bootloader marks it bad and the previous slot runs again.
- CONFIRM needs the whole path to work in the new image: UART RX and TX, framing, auth, a flash write. An
  image that cannot be updated again can therefore never become permanent.
- Bootloader DFU mode times out after 5 idle minutes and boots the best slot, if there is one.
- The bootloader has no self-update. Changing it means SWD.
- The bootloader never sends a persistent AT command to the BLE module.

**Why HMAC and not a signature.** The firmware is open and every owner builds or downloads it, so there is no
vendor key to protect. What must be stopped is someone in BLE range installing firmware. A per-device secret
does that. With RDP off, physical access already means full control, so an asymmetric key on the device adds
nothing. Cost: HMAC-SHA256 is about 2 KB and a few tens of ms per image. Ed25519 or ECDSA P-256 verify-only
is roughly 6–10 KB plus a second or so per verify on an M3 [A, from memory], and would not fit a 12 KB
bootloader. If signed public releases are wanted later: Ed25519 verify-only, a 16 KB bootloader, slots 49 KB.

**Home Assistant through ESPHome proxies.**
- Needs `bluetooth_proxy: active: true` and a free connection slot on a proxy in range of the truck.
- One Python package (`bleak`) is the client for both the CLI and the HA integration.
- The protocol asks nothing a proxy cannot do: no BLE bonding, no MTU above 23, no timing below 2 s, every
  request idempotent and retried by `(type, seq)`.
- The module accepts one central. Clients connect on demand and drop the link after 30 s idle, so HA does
  not lock the phone out. The device drops an idle session after 60 s.

## 3. BLE application protocol

- Same frames as section 2. Stock `55…/AA…` frames are not understood.
- **Auth:** key K (16 random bytes) is generated by the provisioning script, written to page 12 over SWD and
  shown as a QR code and hex for the iOS keychain, the CLI config and HA secrets. No PIN: a 6-digit PIN can
  be brute-forced offline from one sniffed handshake.
  `HELLO(client nonce)` → `HELLO_R(device nonce, protocol version, mode, fw info)`, then
  `Ks = HMAC(K, "s" | cn | dn)`. Every later frame carries the 4-byte tag over a 32-bit counter, which stops
  replay. Five bad tags: 30 s lockout. Traffic is authenticated, not encrypted.
- **Versioning:** `protocol major.minor` and a capability bitmap in `HELLO_R`. Messages are fixed structs,
  fields are append-only, an unknown type returns `ERR_UNSUPPORTED`. A major bump is a breaking change.
- **Requests:** `STATUS`, `MOVE(side mask, direction, force)`, `STOP`, `SET_MODE(auto | manual | observe |
  disabled)`, `CFG_GET / CFG_SET / CFG_COMMIT` (staged, validated as a whole, then written), `LOG_READ`,
  `BUS_HEALTH`, `CAN_CENSUS`, `CAN_SUBSCRIBE`, `CAN_SNAPSHOT`, `FW_INFO`, `CONFIRM`, `ENTER_DFU`, `REBOOT`.
- **Notifications:** `EVENT` on every door, board or fault change, pushed without polling. `STATUS` at 1 Hz
  only while subscribed.
- **CAN log budget.** The bus carries about 2,600 frames/s over 63 IDs [V], near 30 KB/s. The link carries
  0.5–2 KB/s. So raw streaming is impossible, and the modes are:
  - `CAN_CENSUS`: one table of ID, count, period and last data. About 1 KB for the whole bus.
  - `CAN_SUBSCRIBE`: up to 8 IDs, each with an 8-byte change mask (to ignore checksum and counter bytes) and
    a minimum interval. Records are `time delta, id, dlc, data` (13 B or less), batched per frame.
  - `CAN_SNAPSHOT`: a 256-frame RAM ring (3.5 KB) with a trigger and pre-trigger, read out afterwards.
  - A token bucket caps the stream at half the link. Commands and events go first. Drops are counted and
    reported in the stream.

## 4. Motor safety

Hardware assumed [A]: two twin relays, one per side, each wired as an H-bridge (both coils off = motor
shorted = brake); R150 shunts into the ADC; supply voltage on the ADC (stock reports 13.8 V [V]). Whether a
series FET exists is unknown.

**State machine, one per side:** `UNKNOWN → DEPLOYING → DEPLOYED → RETRACTING → RETRACTED`, with `DEAD_TIME`
after every stop and `FAULT` (latched until a command or a door event). Global inhibit in `observe`,
`disabled`, safe mode, and while a DFU request is pending.

Interlocks:
- **Hard limits are compile-time constants.** Config can only tighten them: run time 8 s or less, current
  ceiling, at most 6 moves per minute per side.
- **Break before make:** both coils off for at least 200 ms before the opposite direction. Never both coils
  on. If a series FET exists: relays switch with the FET off, 20 ms settle, then FET on.
- **Current:** ADC at 1 kHz by DMA. 150 ms inrush blanking, then the hard over-current cut happens **in the
  ISR**, not in the main loop. End of travel is a stall, or the current falling to zero (internal limit
  switch), or the timeout. Which one applies comes from STOCK_LOGIC and a bench measurement. A stall well
  before the expected travel time means an obstruction: stop, back off 300 ms when retracting, no retry.
- **Weld check:** current with the relays off is a latched fault and an alert.
- **Speed:** deploy needs a valid speed at or below 5 km/h. Above 15 km/h a deployed board retracts whatever
  the doors say. Manual `MOVE` without a valid speed needs `force`, which is how the bench works.
- **Supply:** no new move below 10.5 V; abort if under 9 V for 50 ms. PVD interrupt: relays off at once.
- **Position** is not stored in flash. After a reset the state is `UNKNOWN` and nothing moves until a door
  event or a command; a move to a stall is idempotent. The last state is kept in the handoff RAM block.
- **Reset state:** the relays must be off with the MCU pins floating. Confirm on the board. The bootloader
  and the app both drive them off in their first instructions.

**Watchdog.** The bootloader starts the IWDG (1 s) and it cannot be stopped. The app feeds it only from the
main loop, and only if the 1 kHz motor tick, the ADC and the protocol task have all checked in since the
last feed. Never from an ISR. A hang therefore ends every move within 1 s, because reset floats the pins.
First version sleeps with WFI on HSI and no STOP mode: the IWDG keeps running in STOP and the longest period
is about 26 s. Measure the stock sleep current first, then decide whether STOP is needed.

**Clock.** Bootloader on HSI 8 MHz only, so it has no crystal dependency. App on HSE + PLL with the clock
security system: CAN needs crystal accuracy. If HSE fails, CAN is marked unhealthy and the CAN-silent rule
below applies.

**CAN silent** (no frame for 2 s):
- Doors last seen all closed: retract any board that is not retracted.
- A door last seen open: stay deployed, raise the fault, blink the LED. After 5 minutes (configurable 1–30,
  never off) retract once with normal stall protection.
- After that, no automatic move until valid door frames return.
The reasoning: a board left out while driving is the worse failure, and with the bus gone nothing else can
tell us the truck is moving. The chewed-wire fault would have ended stowed with a visible fault.

## 5. CAN decoding and bus health

**Listen-only is correct, and it is enforced four ways:**
1. `CAN_BTR.SILM` set: no ACK, no error frames, no transmission. Other ECUs ACK the traffic.
2. The CAN_TX pin is a GPIO output held high (recessive), never the peripheral's alternate function.
   Reception does not need it.
3. No transmit code exists. CI checks that `can_transmit` is not linked.
4. If the transceivers have a silent or standby pin, it is driven to listen-only [A].
Silent mode also makes baud probing harmless and means CAN FD frames on the bus are never answered with error
frames.

**Verified from cap3 [V]** (offline, every frame):
- Checksum of 0x245, 0x208, 0x209, 0x150 and 0x246: CRC-8, polynomial 0x1D, init 0x00, no final XOR, over
  `[ID low byte, ID high byte, data[1..]]`, stored in `data[0]`. 100 % match.
- Counter: low nibble of `data[1]`, counting 0..14.
- 0x208 (`ESP_Status` in the DBC, 50 Hz) is on this bus. `ESP_Vehicle_Speed` is `data[6..7]` big-endian,
  0.01 km/h. It reads 0 in the capture, which was stationary: confirm with a driving capture.
- 0x207 has no checksum and no counter, so validation must be per rule.

**Rule table** (config, 12 rules of about 16 B):

```
id, byte, mask, value_open, value_closed, role (door FL/FR/RL/RR, lock, ...), side,
checksum profile, counter byte and mask, timeout_ms, debounce_frames
numeric rule (speed): id, start bit, length, byte order, scale, validity field, threshold
```

- Decode is three-state: `open`, `closed`, otherwise `invalid`. The door fields are 2-bit with 1 = open and
  2 = closed [V], so 0 and 3 must not count as either.
- A frame is used only if the checksum passes, the counter advanced, and the value held for
  `debounce_frames` (default 2, so 200 ms at 10 Hz). A signal older than `timeout_ms` (default 500) is invalid.
- Default rule: 0x245 byte 2 mask 0x30, open = 0x10, closed = 0x20, passenger front [V]. The other doors are
  unmapped.
- Checksum profiles are data (polynomial, init, final XOR, how the ID is mixed in), so a Rivian change is a
  setting.

**Reception:** FIFO0 takes ID-list filters for the rule IDs, so decoded signals are never dropped. FIFO1
accepts everything for the health counters and the sniffer; an overrun there is harmless and counted.

**Health report:** bit rate, frames/s, age of the last frame, last-error-code histogram, receive error
counter, FIFO overruns, and per rule: age, valid, checksum failures, counter failures. LED: slow blink for no
traffic, fast blink for traffic without the configured signals. Bit rate is configured (500k default) with an
optional probe of 500k / 250k / 125k / 1M. `can_port` selects which transceiver feeds the one bxCAN [A].

## 6. Test strategy

**Host (every commit).** All logic is plain C behind a small HAL: motor state machine, rule decoder, framing,
session, config store, event log, boot decision, DFU. Built natively with sanitizers.
- **Flash model** with real NOR rules: bits only clear, half-word programming, page erase, injected erase
  failures. **Power-cut sweep:** for every flash operation index in an OTA, a config write and a log wrap,
  cut power there, reboot the model and assert that a bootable slot and a valid config exist.
- **CAN replay:** parse `cap3-live-doors.log` (slcan text) and feed the decoder. Assert the six open/close
  pairs listed in `DOORS.md` within 300 ms and zero other transitions. Then mutate: dropped frames, stuck
  counter, flipped bits, bus silence in every state.
- **Motor:** scripted current traces for stall, obstruction, weld, timeout and brown-out; assert the relay
  outputs at every tick, including dead time.
- **Simulator:** the app built for the host, speaking the real protocol on a pty or socket. The Python
  client, the HA integration and the iOS app are tested against it. The Python client is the reference codec.
- Only cap3 has data; the other capture files are empty [V]. Captures still needed: all four doors, driving
  with speed, lock and unlock, sleep and wake.

**Bench HIL with the Pi (3.3 V, big connector unplugged).**
- Flash and reset over SWD. Read relay pins through SWD memory reads of the GPIO registers, with no extra
  wiring. A `HIL` build lets SWD write fake ADC values into a RAM block; release builds do not contain it.
- The Pi's own Bluetooth runs the real client against the real module. OTA cases: good image, wrong tag,
  truncated, wrong slot, link dropped mid-page, reset mid-program, image that never confirms, image that
  crash-loops. Then a soak of 100 A↔B updates, counting erase retries.
- CAN: replay cap3 into JP3 from a CAN interface. A silent node never ACKs, so the bench needs a second
  normal-mode node or the replayer retransmits forever.
- **Never-transmit proof:** count edges on the MCU's CAN_TX line for the whole session (must be zero), and
  the frames on the bus must equal the frames replayed.

**12 V bench, then the truck.** Lamps as loads, then a real actuator while logging current to set the
thresholds. In the truck: `observe` mode with the motor connector unplugged and decoded doors compared with
the CANable; then manual moves; then auto.

## 7. Top risks, and what to verify before writing the bootloader

Do these with a throwaway probe firmware flashed over SWD, then restore stock.

1. **Restore works.** Flash stock back with `restore.sh` and see the stock app run. Nothing else starts
   before this.
2. **BLE module behaviour.** The bootloader owns recovery, so it must be able to bring the bridge up alone.
   The stock bootloader does receive OTA itself at 115200 [V], which is encouraging. Still unknown: whether
   the module needs `AT+STARTEN` after power-up, what PB13 (driven low at boot) and PB14 (status?) do [V that
   they are used, A what for], the module's buffer depth, and whether it drops bytes when written faster
   than it forwards.
3. **Throughput and loss through an ESPHome proxy** with an echo firmware. This sets the fragment size and
   pacing. If the link is much worse than 0.5 KB/s the page-ACK design still works, only slower.
4. **GD32 flash:** time 1,000 erases of one spare page; program 0x0000 over a programmed half-word (the
   trailer flags depend on it); check the BSY timing; find out whether the mass-erase timeout was OpenOCD's
   timeout or the part.
5. **Option bytes:** set and clear WRP on pages 0–11 over SWD without a mass erase, and confirm
   connect-under-reset still attaches afterwards.
6. **Relay drive:** polarity, state with pins floating and in reset, and whether a series FET exists.
7. **Which bus the kit taps.** cap3 came from a *neighbouring* pair while the kit's own pair was dead from the
   chewed wire [V]. After the repair, capture on the kit's pair: bit rate, and whether 0x245 and 0x208 are
   there. The default rules depend on it. Also which transceiver the stock firmware uses, and whether stock
   ever transmits.
8. **Size:** build skeletons early. Bootloader 12 KB or less, app 50 KB or less. If either fails, take the
   fallback in section 1 before any unit is flashed.
9. **Crystal:** confirm the HSE frequency and that libopencm3's F1 clock setup starts it on this GD32.
10. **Quiescent current** of stock asleep, as the target for ours.
11. **SWD stays reachable:** never remap PA13/PA14, never reuse NRST. A normal attach already times out on
    stock [V], so connect-under-reset through the RST pin is the only dependable way in.
