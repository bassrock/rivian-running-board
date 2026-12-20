# Bench results (2026-12-19)

The bench unit is WT1075N serial WTTB01234567890, BLE 00:10:80:12:34:56. It is fed 3.3 V with no 12 V, so the
PA2 supply input reads 3.3 V and `no_12v` is set. The motors are connected. The Pi (`~/wt`) drives SWD
(`pi-swd.cfg`, bit-banged on GPIO 24/25, NRST on GPIO 18) and talks BLE with `tools/wtctl`. The scripts are in
`re/firmware/pi/` and `fw/bench/`.

## Stock image safety

| File | sha256 (prefix) | Where |
|---|---|---|
| stock.bin (V09.01.53 readback) | 1061c67f84970496 | Pi `~/wt`, Mac `~/wt/archive` |
| pre_m1.bin | 1061c67f84970496 | Pi `~/wt`, Mac `~/wt/archive` |
| rb_pre_fw_20261219_1739.bin (fresh readback before our first write) | 28eb07fe95e7e74f | Pi `~/wt`, Mac `~/wt/archive` |

`./restore.sh stock.bin` puts stock back: it does a full erase, writes and verifies the image, then reads it
back. Option bytes were not touched: RDP is 0, there is no WRP, and the watchdog is software-started. The WRP
command for the bootloader is documented in `re/firmware/pi/WRP.md` and has not been applied.

## Provisioning and flashing

1. `tools/provision.py` and `tools/migrate_stock.py` ran against the stock readback. They produced the
   provisioning page, a migrated config with profiles and door rules taken from the stock CAN profile, and a
   key. The key is in `~/.config/wtctl/devices.json` (mode 0600) on the Mac and on the Pi.
2. A composite image was assembled from: the bootloader at 0x0, the provisioning page at 0x3000, app slot A at
   0x3400, the slot A trailer (seq 1, confirmed) at 0xFC00 and the data region at 0x1CC00. It was flashed with
   `restore.sh`, which also verifies it.
3. Images 1.0.1 and 1.0.2 were built from the same tree with only FW_VERSION changed, for the OTA tests.

## Results

| Test | Result |
|---|---|
| Bootloader boots slot A (STATUS: running slot A 1.0.0, `boot_ver` 1.0.0) | pass |
| Protocol over BLE: HELLO and session, STATUS, CONFIG, LOG, BUS_HEALTH, MOVE/STOP (left board moved) | pass |
| ENTER_DFU, then OTA of 1.0.1 to slot B over BLE, then CONFIRM | pass, 38 s for 22 KB |
| Interrupted transfer resumes (link cut after 6 pages; the resumed transfer skipped those 6 pages) | pass |
| Unconfirmed 1.0.2 in A: tries 3 → 2 → 1, then the bootloader marks A bad and boots B; OTA rollback event logged | pass (3 reboots) |
| FINISH with a wrong tag rejected (status 1, slot stays invalid) | pass |
| FINISH with a size that does not match the descriptor rejected (status 2) | pass |
| Config unchanged after all of this (byte-equal to the provisioned blob), mode auto | pass |
| No CAN after boot: CAN_SILENT at t+2 s, both boards retract (MOVE_START cause 2), and the CAN-silent move freezes the snapshot (SNAPSHOT a=1). Boot recovery with a first valid door reading (cause 4) needs bus traffic, so it is host-tested only | pass |
| Sleep (`fw/bench/sleep_test.py --asleep 90`): SLEEP (a=1) logged, BLE gone, 90 s in STOP without a reset (the 12.8 s IWDG is fed from the RTC alarm, and each 150 ms CAN listen returns to STOP); the next record is BOOT (reset pin) | pass |

To run them: `python3 fw/bench/bench_test.py` (about 4 min) and `python3 fw/bench/sleep_test.py` (about 3 min),
both from `~/wt/fw/bench` on the Pi.

## Finding: IWDG resets about 1.1 s after boot (fixed in 55281d9)

The first bench_test run logged watchdog boots after the rollback test. Because one watchdog boot used up a
try, the rollback happened after 2 reboots instead of 3. The Pi sampled the PC and registers over SWD without
halting the core, across about 30 resets:

- In about half of the boots the TIM3-triggered ADC scan never started. ADC_SR.STRT stayed 0 although TIM3 was
  running, the ADC and DMA were configured, and the NVIC was enabled.
- With no scan, the 1 kHz tick never ran, the main loop never fed the watchdog, and the IWDG reset the chip
  1147–1151 ms after reset.
- The same happens without a debugger attached, so this was not an SWD artifact.

The fix in `adc_init()` checks that a conversion starts within 3 timer periods, and stops and restarts the
chain if it does not. The main loop also restarts the chain if the tick stalls for 50 ms. Restarts are counted
in STATUS byte 13 (`adc_restarts`).

After the fix: 40 SWD resets with 0 IWDG resets (18 boots needed a restart), and a full bench_test rerun had no
watchdog boots and rolled back after exactly 3 tries.

## Not verifiable on this bench

- **CAN wake (EXTI11 on PA11) and the RTC-alarm listen with traffic.** The board's transceiver runs from 12 V,
  and the bench CANable is the capture unit: its firmware is listen-only and must stay that way for the truck.
  The board sees no valid frames (BUS_HEALTH frames 0).
- **Waking the board from SWD.** SWD cannot reach this GD32 while it is in STOP: openocd hangs after DPIDR,
  even with DBGMCU 0x307. So the EXTI11 interrupt could not be poked from the bench either.
- Both paths are covered by the host tests (`test_app` wake test: sleep, then a door opens, then a CAN-edge wake
  deploys 104 ms after the first valid frame; WAKE latencies logged). They have to be verified on the real bus
  in the truck, together with the assumption that the transceiver stays powered with RX active while the truck
  sleeps.
- Supply-dependent behaviour (`no_12v` below 5.0 V, the PVD) was checked only at 3.3 V.

## Bench SWD notes

- With `connect_assert_srst`, use `reset halt` and not `halt`. Then `mww 0xE0042004 0x300` freezes the IWDG and
  WWDG while the core is halted. Without it, a long readback can trip the watchdog. `restore.sh`, `readback.sh`
  and `flash_at.sh` all do this.
- `flash_at.sh image.bin 0xADDR` erases only the pages it covers, writes and verifies (`wt_flash_at` in
  `flash.tcl`).
- On the GD32, vector catch does not stop at the reset vector.

## Final state of the bench unit

- Our bootloader 1.0.0 is installed.
- The board runs slot B 1.0.1 (the build with the ADC fix), confirmed. Slot A is invalid, left that way by
  the corrupted-FINISH test.
- The config is byte-equal to the provisioned (migrated) blob: mode auto, options 0.
- The key is in `~/.config/wtctl/devices.json` on the Mac and on the Pi.
