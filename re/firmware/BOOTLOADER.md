# WT1075N bootloader (stock, from the V09.01.53 flash dump)

Static analysis of `dump/wt1075n_stock_V09.01.53_gd32f103_128k.bin`, base 0x08000000, Thumb-2.
Tools: arm-none-eabi-objdump plus rizin `aaa`. Every address is a flash address.
**[C]** means confirmed: the instructions or bytes at that address show it.
**[I]** means inferred: likely, but not proven.

## Memory map

| Range | Page(s) | Contents |
|---|---|---|
| 0x08000000–0x08003C63 | 0–15 | Bootloader code. Keil/ARMCC scatter table at 0x08003BCC: RW-data init image at 0x08003BF0–0x08003C63 goes to 0x20000000 (0x74 bytes), ZI 0x20000074..0x20001C58 [C] |
| 0x08003C64–0x08003FFF | 15 | erased |
| 0x08004000–0x080043FF | 16 | unused (no reference from either image) [C] |
| 0x08004400–0x080047FF | 17 | **Identity record** (48 bytes), written by the **app** just before an OTA and read by the bootloader. Erased in this dump [C] |
| 0x08004800–0x08004BFF | 18 | **Update-request flag record** (32 bytes), set by the app and cleared by the bootloader. Erased in this dump [C] |
| 0x08004C00–0x08004FDF | 19 | erased |
| 0x08004FE0–0x08004FFF | 19 (last 32 B) | **32-byte image header** of the installed app [C] |
| 0x08005000–0x08015EBF | 20–87 | Application, 0x10EC0 bytes (vector table at 0x08005000) [C] |
| 0x08015EC0–0x0801E3FF | | erased |
| 0x0801E400 / 0x0801EC00 | 121 / 123 | App settings record, primary and mirror (identical) [C] |
| 0x0801F800 / 0x0801FC00 | 126 / 127 | App identity/settings record with the serial, primary and mirror (identical) [C] |

Option bytes (from `dump/optbytes.bin` / `id.log`):
- RDP = 0xA5, so read protection is off.
- USER = 0xFF, so the watchdog is software-started (IWDG_SW=1).
- All WRP bytes = 0xFF, so no flash page is write-protected.

## 1. Reset / boot decision

The reset handler at 0x080019BC calls SystemInit at 0x0800056C, then `__main`, which ends in `main` at 0x0800038E [C].
- SystemInit sets up the RCC/PLL. At 0x080005B0 it writes **VTOR = 0x08000000** [C].

`main` (0x0800038E):
1. Sets the NVIC priority grouping: AIRCR = 0x05FA0500 (0x08000392 → 0x080019FC) [C].
2. Runs the GPIO init at 0x08000E2C:
   - PB13 output, then cleared through the bit-band alias 0x422181B4.
   - PA9 set to AF push-pull. Other pins are inputs [C].
3. Enables AFIO and disables JTAG with `GPIO_PinRemapConfig(0x00300200)`, which leaves SWD working (0x0800039A–0x080003A6) [C].
4. **Checks for an update request** with `check_update_flag()` at 0x080016A6 [C]. It reads 32 bytes from 0x08004800. The request is valid only if all of these hold:
   - `u16[0] == 0x5555`
   - `u16[15]` (offset 30) == the 16-bit sum of halfwords 1..7 (offsets 2..15)
   - `u16[1] == 0x5501`
   - `u16[2] == 1`

   If the request is valid:
   - It increments `u16[3]`, the boot attempt counter, recomputes the checksum and **rewrites page 18 on every boot** (0x080016E4–0x08001700).
   - It returns 1. The bootloader then stays resident and sets the RAM flags `[0x200006FC]=1` and `[0x200001FC]=1` (0x080003E2).
   - There is **no retry limit**: the bootloader stays resident until an OTA succeeds [C].
5. If there is no request, it **validates the app** with `validate_app()` at 0x08001618 [C]:
   - It copies the header from 0x08004FE0 into RAM.
   - The header must satisfy:
     - `u16 @0 == 0x55AA` (bytes `AA 55`)
     - `u16 @30 == Σ bytes[2..29] & 0xFFFF`
     - `u16 @8 == Σ bytes of payload[0 .. u32@20) & 0xFFFF`, where the payload starts at 0x08005000
   - This check is only an additive 16-bit sum: no CRC and no signature.
6. It jumps only if the app is valid **and** `(*(u32*)0x08005000 & 0x2FFE0000) == 0x20000000`, which is a sanity check of the app's initial SP (0x080003B8–0x080003C8) [C].
   - The jump sets `MSP = *(0x08005000)` (0x08000188: `msr MSP, r0`), then `blx *(0x08005004)` [C].
   - **The bootloader does not set VTOR to 0x08005000.** The app does it itself at 0x08009C14: VTOR ← 0x08005000 [C].
   - Before the jump it has not initialised the UART, the timer or the IWDG, and it has not enabled any IRQ [C].
   - The clocks are still as SystemInit left them [C].
7. Otherwise (a request is set, or the app is invalid) the bootloader stays resident. It:
   - initialises the timers and USART1 at **115200 8N1** (0x08000198 → 0x080018CC; RX IRQ at 0x08001964) [C]
   - loads the identity record (step 3 below)
   - **starts the IWDG**: prescaler code 4 (/64), reload 1250, about 2 s at 40 kHz LSI (0x0800040E → 0x08000C9C) [C]
   - feeds the IWDG from its main-loop tick (0x08000428) [C]

There is no GPIO/button override, no backup-register flag, no RAM magic word and no timeout jump back to the app [C]. The only exit to the app is a reset.
- Whatever else the main-loop tick (0x080001C2) does, it never jumps to the app [C].
- It watches PB14 through the bit-band alias 0x42218138. PB14 is probably a BLE-module status pin [I].

## 2. OTA mechanism

**The bootloader receives the image itself** over the BLE-UART (USART1). There is no staging area. The app's only part is to request the update and reset [C].

### App side (V09.01.53)
The frame parser (0x0800D9C6) handles the legacy OTA start command. Its layout is:

| Offset | Bytes | Meaning |
|---|---|---|
| 0 | `55` | frame start |
| 1 | `12` | type |
| 2 | `20` | command |
| 3 | `01` | |
| 4–9 | 6 digits | password |
| 10–11 | u16 | packet count (16-byte packets) |
| 19 | 1 byte | checksum |

The handler at 0x0800D928:
1. Compares the 6-digit password with the stored one (0x0800D96A) [C].
2. Writes the page-17 identity record (0x0800D50C, which stamps version `53 01 09 00` and the serial) [C].
3. Writes the page-18 request: `5555 5501 0001 … 2222@28 sum@30` (0x0800D8D6) [C].
4. Calls 0x080051F4, which contains the SYSRESETREQ literal at 0x0800527C. So it most likely saves the config and resets [I].

Neither the app nor the bootloader contains a `cmp #0x5D`. The newer **MX (`55 5D`) framing / "BT5 high-speed" OTA path of the phone app is not supported** by this firmware. The phone must use its legacy `optII` path, the one taken when `bluetoothTag5 == false` [C for the absence of a 0x5D compare; I for the phone behaviour].

### Bootloader protocol (USART1, fixed 20-byte frames)

The byte parser at 0x08000EFE accepts these frames [C]:
- `0x55 …` command frames. The length is 16, or 20 when byte[1] == 0x12.
  - The checksum is the sum8 of bytes 1..n-2, stored in the last byte (0x08000B50).
  - Type 0x12 goes to 0x08001544. Types 0x00, 0x02 and 0x03 are also handled.
  - Type 0x02 answers from the identity RAM copy at 0x200015C8 [I].
- `0x66 idxL idxH data[16] sum` data packets.
  - Up to 128 of them are buffered in RAM at 0x2000070C.
  - The index is a 16-byte packet number counted from file offset 0, so the 32-byte header is packets 0–1.

Type 0x12 commands:

| Cmd | Handler | Action |
|---|---|---|
| 0x20 start | 0x08001092 | Requires byte3 == 1. Stores the packet count from bytes 10–11 (u16). **Does not check the password.** Enters update mode and replies `AA 12 20 02 00 … sum` [C] |
| data | 0x080012DC via 0x0800158C | Runs every 64 packets (1 KB), or on the last packet. See "Page programming" below [C] |
| 0x22 get-missing | 0x080014F2 | Replies with up to 8 missing u16 packet indices from the current 1 KB window [C] |
| resend | 0x0800146A | Programs a single 16-byte packet at `0x08004FE0 + idx*16` [C] |
| 0x21 finish | 0x08001564 | Re-runs `validate_app()` and replies `AA 12 21 00` (OK) or `01` (bad) [C] |

How a 1 KB window is processed (0x080012DC → 0x0800119E):
1. The window buffer is pre-filled with 0xFF, so missing packets end up programmed as FF.
2. Each packet is placed in the window by index, after its sum8 is checked.
3. The bootloader replies `BB 12 23 3F`.

Two likely bugs in this protocol:
- The resend path truncates the index to 8 bits (`uxtb` at 0x0800147A). So **packet resends only work in the first 4 KB** [C].
- The window bound check compares against `count>>4` (0x080012B0) [C]. So missing-packet detection beyond the first windows is unreliable. That this is a bug is [I].

On finish OK:
1. It sets `[0x200006FD]=1`. After about 800 ticks (0x080001C2–0x080001E6) it calls `clear_update_flag()` at 0x0800170C [C]:
   - It keeps magic 0x5555, sets `u16[1]=u16[2]=0`, increments `u16[4]` (count of successful updates), and adds the resend count to `u16[6]`.
   - It recomputes the checksum and rewrites page 18.
2. Then it performs a SYSRESETREQ (0x08000190) [C].
3. On the next boot the request is no longer valid, so the bootloader validates the app and jumps.

### Page programming
The write helper is `flash_write(addr, u16 *buf, n_halfwords)` at 0x08000D16 [C]:
- It rejects only addresses below 0x08000000 or at or above 0x08020000.
- For each 1 KB page touched:
  - If the target halfwords are all 0xFFFF, it programs them directly.
  - Otherwise it **reads the page into RAM (0x200002D6), erases it and reprograms the merged page**.

Each received 1 KB window W, at file offset `off`, is written in two parts [C]:
- 32 bytes at `0x08004FE0 + off`
- 992 bytes at `0x08005000 + off`

The image file (header followed by payload) is therefore laid out linearly from 0x08004FE0.
- **The header is written first.** It erases page 19 and reprograms it.
- Pages 20, 21, … follow in ascending order. Each one is erased just before it is written.
- Old pages beyond the new image length are left in place.

### Power loss
- During OTA, the page-18 request stays set until `validate_app()` passes. On every reboot the bootloader stays resident and accepts a new OTA. A partial image has a new header but mismatched payload sums, so it fails validation [C].
- If power is lost while page 18 is being rewritten (this happens on every boot during a pending update), the request checksum fails. The bootloader then falls through to `validate_app()`, which also fails for a partial image, so it stays resident anyway [C].
- Residual risks:
  - The 16-bit additive sum can accept a wrong image.
  - The bootloader is not write-protected. It is also never erased by its own code paths, since every OTA address is ≥ 0x08004FE0, but the app's flash driver could erase it.
  - Recovery depends on a phone app that still speaks the legacy protocol [I].

### Image header (32 bytes, values from the installed V09.01.53 image at 0x08004FE0)
`AA 55 20 00 53 01 09 00 FB E2 24 20 02 28 14 47 04 04 00 00 C0 0E 01 00 00 00 00 00 00 00 FA 03`

| Off | Value | Meaning |
|---|---|---|
| 0 | `AA 55` | magic, u16 0x55AA, checked [C] |
| 2 | `20 00` | header length 32 [I] |
| 4 | `53 01 09 00` | version V09.01.53 [I] |
| 8 | u16 0xE2FB | Σ payload bytes & 0xFFFF, checked. Recomputed from the dump: it matches [C] |
| 10 | `24 20` | upper bytes of the u32 at offset 8. Not checked [C]. Possibly a year, "2024" [I] |
| 12 | `02 28 14 47` | unknown, not checked. Possibly a build date/time [I] |
| 16 | `04 04 00 00` | unknown, not checked |
| 20 | u32 0x00010EC0 | payload length, used for the sum. The app ends at 0x08015EBF [C] |
| 30 | u16 0x03FA | Σ bytes[2..29] & 0xFFFF, checked. It matches [C] |

## 3. Pages 16–18 and the config pages

- **Page 16 (0x08004000):** never referenced by either image [C].
- **Page 17 (0x08004400), identity record**, 48 bytes [C]:
  - `AA AA`
  - byte 2: hardware letter index, byte 3: model (0x75)
  - bytes 6..9: software version
  - bytes 12..27: serial (ASCII)
  - bytes 36..43
  - byte 46: sum8 of bytes 2..44

  The bootloader reads it at 0x08001784 and copies it to 0x200015C8 if the checksum is valid. Otherwise it uses defaults: `0C 75`, version `02 01 09 00`, serial `"WTTB028810110001"` (0x0800189C) [C]. The bootloader never writes page 17.

  It is erased in this dump. Together with the erased page 18, this means the unit has **never completed or started a field OTA**: a finished OTA leaves `5555 0000 0000 …` in page 18 [I].
- **Page 18 (0x08004800), update-request record**, 16 halfwords:

  | Halfword | Offset | Contents |
  |---|---|---|
  | `[0]` | 0 | 0x5555 |
  | `[1]` | 2 | 0x5501 when an update is requested |
  | `[2]` | 4 | 1 when an update is requested |
  | `[3]` | 6 | boot count while pending |
  | `[4]` | 8 | count of successful updates |
  | `[6]` | 12 | accumulated resend count |
  | `[14]` | 28 | 0x2222, written by the app |
  | `[15]` | 30 | sum16 of halfwords 1..7 |

  [C] for the fields the code reads and writes.
- **0x0801F800, with a mirror at 0x0801FC00** (written by the app: 0x08005608/0x08005610) [C]:
  - starts with `55 01 00 00`
  - ASCII serial `WTTB01234567890` at +4 (16-byte field)
  - +0x1C `01 02 03 04 05 06`, then settings words, for example 0x012C and 0x35FF976C
  - sum8 in the last byte (+0x83 = 0x2F). Which byte range it covers is ambiguous: bytes 1..0x80 match [I]
- **0x0801E400, with a mirror at 0x0801EC00** [C]:
  - u16 0x55AA magic
  - a ~228-byte settings block. Fields are not decoded here.
  - byte +0xE3 = 0x3A = sum8 of bytes 2..0xE2 (this range matches) [I]

  The app writes both copies (0x08008D12–0x08008D36).
- Bootloader page 15 (0x08003C00–0x08003C63) holds RW-data initial values, not config [C].

## 4. Read-protection / option bytes, and what to keep

- The bootloader links the StdPeriph functions EraseOptionBytes, EnableWriteProtection, ReadOutProtection and UserOptionByteConfig (0x0800370A–0x08003926, which reference 0x1FFFF800). **None of them is called** [C]: no `bl` to them, and rizin does not reach them.
- The bootloader never sets RDP or WRP.
- The app also references 0x1FFFF800 (0x08013340, 0x0801350C). This is probably the same unused library code [I, not traced].
- Contracts a replacement bootloader must keep so that the stock app V09.01.53 still works:
  1. The app is linked at 0x08005000. It sets its own VTOR and SP, but it expects the clocks from a SystemInit. The app's own SystemInit reconfigures them anyway [I].
  2. The app's OTA entry writes **page 17** (identity) and **page 18** (request flag) and resets. Either honour `5555/5501/0001` at 0x08004800, or accept that a stock-app "update" just reboots.
  3. Keep 0x0801E400–0x0801FFFF untouched (the settings and serial with their mirrors). The bootloader never touches them.
  4. Do not start the IWDG before jumping, or make sure the app feeds it in time. The app starts its own IWDG (0x0800CB46) [C].
  5. The 32-byte header at 0x08004FE0 is required for the stock bootloader to boot an app. A replacement may keep this format so that stock images stay bootable.

## Recommendations for a recoverable A/B bootloader

- **Size budget:**
  - The stock loader is 15.1 KB. A minimal loader fits in 8 KB (pages 0–7).
  - Keep the app's link address 0x08005000, or use dual slots. 128 KB minus the loader and 3 KB of config allows two slots of about 56 KB.
  - The current app is 67.8 KB, which **does not fit twice** in 128 KB.
  - Realistic options:
    - Slot A (run, at 0x08005000) plus slot B used as a compressed staging slot.
    - A single slot plus a tiny always-resident **recovery** loader that speaks the BLE UART protocol. This is what stock does.
    - Shrink the app.
- **Integrity:**
  - Replace the sum16 with a CRC32 or SHA-256 over the whole image, and write the header **last**, once the payload verifies. Stock writes it first.
  - Keep a separate "confirmed" flag that the new app sets after it runs. Roll back, or stay in recovery, if the flag is not set after N boots. The boot counter in page 18 `[3]` is a ready-made hook.
- **Never erase the loader:**
  - Set WRP on pages 0–7 (or 0–19) through the option bytes once the design is final. With RDP 0, you can still remove it over SWD.
  - Add an address floor in the loader's flash writer. Stock only checks ≥ 0x08000000.
- **Recovery path:**
  - Keep a hardware fallback such as SWD (JTAG is disabled but SWD stays enabled by the stock code). Connect-under-reset works per `dump/README.md`.
  - Optionally add a GPIO/BLE-forced recovery entry. Stock has none: if a valid but broken app runs, only the app's own OTA entry or SWD can recover the unit.
- **Flag-page wear:** the stock loader rewrites page 18 on every boot while an update is pending. Use append-only records in a page instead.
- **Protocol:** if you reuse the phone app, implement the legacy 20-byte `55 12 2x` / `66 idx data sum` protocol. Fix the 8-bit resend index (0x0800147A) and the u16 packet-count limit: 65535 × 16 B = 1 MB, which is fine. Or support MX framing with 32-bit indices.
