# WT1075N hardware map (from stock application V09.01.53)

Source: static analysis of `dump/wt1075n_stock_V09.01.53_gd32f103_128k.bin`, application at 0x08005000.
Decompiled with Ghidra 12.1.4 headless (scratch work: `<local scratch>/re-app/`,
`app3.c` = annotated pseudo-C, `app.dis` = linear disassembly).

Tags: **[C]** confirmed in code (function address given), **[I]** inferred (reason given).

## Clock, core, interrupts

| Item | Value | Evidence |
|---|---|---|
| HSE | 8 MHz crystal [I] | PLL = HSE/2 × 6 and SystemCoreClock const = 24 000 000 (.data 0x200000d8) |
| SYSCLK / HCLK / PCLK1 / PCLK2 | 24 MHz, all prescalers /1, flash 0 WS [C] | SetSysClock 0x08009af8 (RCC_CFGR \|= 0x130000: PLLSRC=HSE, PLLXTPRE=/2, PLLMUL=×6) |
| VTOR | 0x08005000 [C] | SystemInit 0x08009bd0 |
| NVIC grouping | 2 (AIRCR = 0x05FA0500) [C] | main 0x080098cc → 0x0800de24 |
| SysTick | HCLK/8 = 3 MHz, used only for blocking delay_us/ms [C] | 0x0800da6c, delay 0x0800dae6 |
| JTAG | disabled, SWD kept (AFIO remap SWJ_JTAGDisable 0x00300200), frees PA15/PB3/PB4 [C] | 0x08005a98 → 0x0800e162 |

Vector table at 0x08005000 (59 entries); used IRQs [C]:

| IRQ | Handler | Purpose |
|---|---|---|
| SysTick | 0x08009af4 (empty) | – |
| EXTI0 (6) | 0x0800cd74 | wake from STOP on PA0 rising edge |
| USB_LP_CAN_RX0 (20) | 0x0800b880 | CAN FIFO0 receive → door logic |
| EXTI9_5 (23) | 0x0800b21e | PB6/PB7 hall/pulse counters (only motor types 2–5) |
| TIM3 (29) | 0x0800afb8 | 5 ms system tick |
| USART1 (37) | 0x0800dbf6 | BLE module RX |
| USART3 (39) | 0x0800dcd8 | RS-485 light-bar link RX |
| RTCAlarm (41) | 0x0800cb6c | periodic wake (~11.5 s) during STOP to feed IWDG |

## Pin map

All GPIO setup is in 0x08005350 (one GPIO_Init call per group; RCC APB2 GPIOA|B|C), then peripheral init
functions reconfigure some pins. Outputs are written through Cortex-M3 bit-band aliases (0x4221xxxx).

| Pin | Mode | Function | Tag / evidence |
|---|---|---|---|
| PA0 | IPD, EXTI0 rising, IRQ prio 2/2 | **Wake input** for STOP mode. Armed only when entering sleep (0x0800cd3c sets EXTI_RTSR bit0); ISR 0x0800cd74 restarts clocks + ADC, sets idle timer to 30 s | [C] 0x0800cda8, 0x0800cd3c, 0x0800cd74. What drives it is [I]: most likely the CAN transceiver RXD or a vehicle wake/ignition line; check the PCB trace |
| PA1 | AIN, ADC ch1 | **Left motor current** (shunt) | [C] 0x0800c91c (PA1–3 analog), 0x08006af6 reads ch1 for left; factory test 0x08009206 drives PA4 and expects current on ch1 |
| PA2 | AIN, ADC ch2 | **Supply voltage**: V×10 = avg(5 samples)/20, sampled only when no relay is on | [C] 0x0800868e. Divider ratio about 6.2:1 if Vref = 3.3 V [I] |
| PA3 | AIN, ADC ch3 | **Right motor current** | [C] 0x08006af6, 0x08009206 |
| PA4 | Out PP 50 MHz | **Left motor relay coil A** (output byte bit3) | [C] 0x08005286 |
| PA5 | Out PP | **Left motor relay coil B** (bit2) | [C] 0x08005286 |
| PA6 | Out PP | **Right motor relay coil A** (bit1) | [C] 0x08005286 |
| PA7 | Out PP | **Right motor relay coil B** (bit0) | [C] 0x08005286 |
| PA8 | Out PP or IPU, ODR selects level | **CAN transceiver S (silent/standby) pin**: 0 = normal (can transmit/ACK), 1 = silent. Driven 0 only in the boot learn window and factory test; in normal operation configured IPU with ODR = 1 (pulled high) | [C] 0x0800b76c (out, 0), 0x0800b384 (IPU), main 0x080098cc (ODR=1), 0x08009206 (0). "S pin" is [I] (TJA1050/1051-style transceiver) |
| PA9 | AF PP 50 MHz (USART1 TX); switched to input pull-down while BLE is powered off | **BLE module RXD** | [C] 0x0800db5e, 0x080072da, 0x0800699e |
| PA10 | input floating (USART1 RX) | **BLE module TXD** | [C] 0x0800db5e |
| PA11 | IPU (CAN RX) | bxCAN RX, no remap | [C] 0x0800b384 / 0x0800b76c |
| PA12 | AF PP (CAN TX) | bxCAN TX | [C] same |
| PA13/PA14 | SWD | header P1 | – |
| PA15 | IPU | unused | [C] only initialised in 0x08005350 |
| PB0 | IPU | **Enable/disable input**: low for 6 consecutive 100 ms polls → boards disabled (`+0x13c = 0`). Also part of the factory test-jig detection (PB0 and PB14 low) | [C] 0x08006a62, 0x08006ab2, 0x0800b880 |
| PB1 | IPU | unused | [C] |
| PB2 | Out PP | set high after factory-test steps (test indicator); otherwise 0 | [C] 0x08005350, 0x08009206 |
| PB3 | Out PP | **Heartbeat/status LED** (output byte bit4, toggled from TIM3: 120 ms during boot, 500 ms in normal running, 1 s in test mode) | [C] 0x0800afb8, 0x08005286. LED label ("S"?) is [I] |
| PB4 | Out PP | LED, output byte bit5: driven 0 while a right-side door is open, 1 when closed; set to 1 on sleep | [C] 0x0800b880, 0x0800699e. Probably an active-low "RD" (or "R") LED [I] |
| PB5 | Out PP | LED, output byte bit6: 0 while a left-side door is open, 1 when closed | [C] same. Probably "LD" (or "L") [I] |
| PB6 | IPU, EXTI6 both edges | left motor hall/pulse input → position counter 0x20000044 | [C] 0x0800b178, 0x0800b21e. Enabled only when cfg motor type > 1 (not on this unit) |
| PB7 | IPU, EXTI7 both edges | right motor hall/pulse input → 0x20000046 | [C] same |
| PB8 | Out PP | **Right light-bar power** (also the light output for LED type 2) | [C] 0x0800d2e4, 0x080075ea |
| PB9 | Out PP | **Left light-bar power** | [C] same |
| PB10 | AF PP (USART3 TX) | RS-485 transceiver DI | [C] 0x0800dc34 |
| PB11 | input floating (USART3 RX) | RS-485 transceiver RO | [C] 0x0800dc34 |
| PB12 | Out PP | **RS-485 DE/RE**: 1 while transmitting | [C] 0x0800dd70 |
| PB13 | Out PP | **BLE module power/enable**: 1 = module off (PA9 also switched to pull-down), 0 = on | [C] 0x080072da, 0x0800699e, 0x0800a4f8. Polarity suggests a P-MOSFET high-side switch or an active-high disable pin [I] |
| PB14 | IPD | factory test-jig strap (must read 0 with PB0 = 0 to enter test step 1) | [C] 0x0800b880 |
| PB15 | Out PP | output byte bit7 = 1 whenever any relay coil is on (motor-active output) | [C] 0x08007246. Indicator LED or common supply switch [I]; the factory test runs the motors without it, so it is probably not needed to drive them |
| PC13, PC14 | Out PP | configured but never written (stay 0) | [C] 0x08005350 |
| PC15 | IPU | unused | [C] |

### Relay/output byte (`0x20000148+0x0c`, written by 0x08005286 via 0x08007246)

```
bit7 PB15  motor-active        bit3 PA4  left  "OUT" (deploy)   bit1 PA6  right "OUT"
bit6 PB5   left-door LED       bit2 PA5  left  "IN"  (retract)  bit0 PA7  right "IN"
bit5 PB4   right-door LED
bit4 PB3   heartbeat LED
```
0x08007246 copies this byte to the pins. If setting **cfg[0x51] (motor reverse) = 1**, it inverts the low
nibble and then clears any pair whose two bits are both set. **This unit has cfg[0x51] = 1**, so here deploy-left
energises PA5, retract-left PA4, deploy-right PA7, retract-right PA6 [C, config 0x0801F851 = 01].
Each motor is reversed by two SPDT relays (the HFKA 012-2ZSPT packages are dual changeover relays: 2 packages =
4 coils = PA4..PA7) [I]. Energising one coil drives the motor; both off brakes it to ground [I].

## Peripherals

### bxCAN (CAN1) – vehicle bus, listen-only
- Pins PA11/PA12, no remap; transceiver S pin on PA8 [C 0x0800b384].
- PCLK1 = 24 MHz. CAN_Init(SJW=1tq, BS1, BS2, prescaler) from the CAN profile's bitrate byte (0x0800654a) [C]:

| profile byte | BS1/BS2 | prescaler | bitrate |
|---|---|---|---|
| 0, 3, 4, 5, other | 4tq / 3tq | 6 | **500 kbit/s** (sample point 62.5 %) |
| 1 | 4 / 3 | 24 | 125 kbit/s |
| 2 | 3 / 2 | 40 | 100 kbit/s |
| 6 | 4 / 3 | 12 | 250 kbit/s |

  The flash profile on this unit has bitrate byte 0 → **500 kbit/s** [C].
- **Mode = CAN_Mode_Silent (2)** in normal operation (`0x20000000[3] = 2`, 0x0800654a), plus the transceiver S pin
  pulled high, so the controller never ACKs or transmits on the truck bus [C]. ABOM = 1, NART = 1 [C 0x0800b384].
- Filters: 32-bit **ID-list** filters, FIFO0. Profile 1 in single-ID mode → filter 0 = {ID<<21, ID<<21}, i.e. only
  std ID **0x245** is accepted. Filters 5/6 are loaded from profile 3 (zeros here, so they list ID 0x000) [C 0x0800b4a0].
- Boot learn window (only when cfg[0x2e] = 0 and the BKP "just saved" flag is clear): 250 kbit/s, normal mode,
  one 32-bit mask filter of all zeros (accept everything), PA8 = 0 [C main 0x080098cc → 0x0800b76c]. Not taken on this
  unit (cfg[0x2e] = 1).
- RX: FIFO0 message-pending interrupt (CAN_IT_FMP0) [C 0x08010088]; TX is used only in factory/learn modes.

**There is only one CAN controller.** The second differential pair on JP3 (CAN0±) cannot be a second CAN bus,
because the code has no second CAN controller and no bit-banged CAN. The only other differential-capable link is
USART3 + DE (PB12), so the second SOIC-8 transceiver is almost certainly **RS-485** (MAX485-style) going to the LED
light bars in the boards [I, strong].

### USART1 – BLE module (FFE0/FFE1 transparent bridge)
- PA9 TX / PA10 RX, **115200 8N1**, RXNE interrupt (prio 3/3) [C 0x0800db5e, called 0x08005a98].
- TX by DMA1 Channel4 (memory→USART1_DR, byte-wide), one buffer at a time [C 0x0800d260].
- RX: ISR 0x0800dbf6 stores up to 50 bytes into 0x20000c1c; a 50 ms idle gap (5 × 10 ms) closes a frame, which goes to
  0x0800ce38. Byte-wise parser 0x0800d9c6 runs in parallel and catches 20-byte "optII" (type 0x12) frames.
- Module power: PB13 (see table). Module name and auto-start are set with AT commands; see STOCK_LOGIC.md.

### USART3 – RS-485 light-bar bus
- PB10 TX / PB11 RX / PB12 DE, **115200 8N1**, RXNE interrupt (prio 3/3) [C 0x0800dc34].
- Frames `55 <cmd> <side> 02 …` with a 12-byte checksum, alternating left/right every 50 ms [C 0x0800d2e4, 0x0800d432,
  0x080075ea]; replies start with 0xAA, 12 bytes [C 0x0800dcd8].

### ADC1
- ADCCLK = PCLK2/6 = 4 MHz, independent mode, single software-triggered conversion, sample time 239.5 cycles,
  temperature sensor/Vrefint enabled, calibrated at init [C 0x0800c91c, 0x0800c9c2].
- Channels: 1 = left current (PA1), 2 = supply (PA2), 3 = right current (PA3), 16 = internal temperature sensor.
- Temperature: T = (1.43 − adc·3.3/4096)/0.0043 + 14 °C (die temperature, reported to the app) [C 0x0800ca24].
- DMA1 Channel1 is only disabled before sleep; it is never set up for the ADC [C 0x0800699e].

### Timers
- **TIM3**: PSC = 239, ARR = 499 → 200 Hz (5 ms) update interrupt, prio 0/3 [C 0x0800aea8(499, 0xEF)]. This is the only timer used.
- TIM4 + PB6/PB7 init routine at 0x0800af0c is **dead code** (no callers, no pointer to it) [C].

### IWDG and RTC
- IWDG: prescaler /256, reload 2000 → about 12.8 s at LSI 40 kHz [C 0x0800ca9c(6, 2000)]. Fed from the 10 ms task
  (0x08008746 → 0x0800cb62) and before STOP entry. Not started in factory-test mode.
- RTC clocked from LSI, prescaler 0xFF (about 156 Hz), alarm = 1800 → interrupt every ~11.5 s, EXTI17 rising [C 0x0800ca9c,
  0x0800cb6c]. Purpose: wake from STOP to feed the IWDG; counts wakeups in `+0x124`.
- Backup registers: DR1 = 0x55AA marker, DR2 = "just saved/reset" flag (0x080051d8/0x080051c8) [C].

### Flash use
- Self-programming page-buffered writer 0x0800cc26 (read page, erase if needed, rewrite) [C].
- Pages used by the app: 0x0801E400 / 0x0801EC00 (CAN profile, backup/primary), 0x0801F800 / 0x0801FC00 (device
  config, backup/primary), 0x08004400 (bootloader info block) and 0x08004800 (update-request flag). Built-in vehicle
  database 0x08010380–0x08012ADF and second table at 0x08015000 (read-only). See STOCK_LOGIC.md.

## Open hardware questions
1. What drives PA0 (wake)? Trace it on the PCB; if it is the CAN transceiver RXD, waking on any bus edge is the design.
2. Confirm the PA8 → transceiver S/STB pin, and the type of U4/U6 (CAN vs RS-485), with a meter.
3. LED mapping to the silkscreen (U, L, R, S, LD, RD): only PB3/PB4/PB5/PB15 (and PB2 in test mode) are
   firmware-driven LED candidates, so U (and possibly LD/RD) are probably hardwired to UB or to the relay coils.
4. Shunt amplification: with R150 = 0.15 Ω and no amplifier, the 2300-count stall threshold would be about 12 A. Check
   whether there is an op-amp between the shunt and PA1/PA3.
