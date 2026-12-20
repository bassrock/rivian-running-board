# Truck install and test checklist (open firmware 1.0.x)

State of the box on the bench: our bootloader, slot A 1.0.2 and slot B 1.0.3 (both confirmed), the stock
settings migrated (motor-reverse, door rules on 0x245, lifetime counters), mode `auto`. The device key is in
`~/.config/wtctl/devices.json` on the Mac and on the Pi. `wtctl` is installed on the Mac (`~/.local/bin/wtctl`).

## Before it leaves the bench
1. CANable back to the listen-only firmware (it currently has stock, transmit-capable firmware from the
   bench test): plug it into the Pi in DFU mode (hold BOOT), flash `canable2-b158aa7-dirty.bin`, check `V`
   reports `LISTEN-ONLY-DIAG`.
2. Unplug the SWD wires from P1 (especially VCC from the Pi's 3.3 V pin) and close the box.

## In the truck
3. Plug the box into its harness. It boots, sees 12 V and CAN, and is in `auto`.
4. From the laptop next to the truck:
   - `wtctl status`: CAN alive, ~2,600 frames/s, all four doors decode (closed = CLOSED, not INVALID), supply ~12–14 V.
   - `wtctl health`: per-door rules have a small age, no checksum or counter failures.
5. Doors: open and close each door (driver, passenger, rear left, rear right) a few times. The board on that side
   deploys at once and retracts about 1 s after the doors on that side close. `wtctl log` shows a DOOR and
   MOVE_START/MOVE_END for each.
6. Sleep test (the old "step doesn't come out after the truck sat" problem): lock the truck and leave it until
   it sleeps (15–30 min), come back, open a door. The board should deploy immediately. Then `wtctl log`: the
   WAKE record shows the wake source (CAN edge expected) and the time to the first valid door frame.
7. `wtctl can census`: shows whether 0x208 (vehicle speed) is on the kit's pair. If it is, the speed rule can be
   enabled later with `wtctl config set speed.enabled=1`.

## If something is wrong
- `wtctl mode observe`: decodes and logs everything but never moves a board. `wtctl mode disabled`: off.
  `wtctl mode auto`: back to normal.
- `wtctl log`, `wtctl health`, `wtctl can snapshot` (a frozen recording around any anomaly): send these over.
- Firmware fixes go over Bluetooth: `wtctl ota wt-fw-<x.y.z>.zip` (about 15 s). An update that fails to
  confirm rolls back by itself after 3 tries.
- Back to stock: box out, Pi on SWD, `~/wt/restore.sh stock.bin` (verified stock image, sha256 1061c67f…).

## Known open items
- Wake-on-CAN is proven only in host tests; the truck test in step 6 is its first real check. If it misses, the
  timer wake (every ~10 s, with a 150 ms CAN listen) still catches the doors, so the worst case is a few seconds.
- The "longest silent episode" counter read 0 after a sleep/wake cycle in the simulator (diagnostic counter
  only; fix with the next OTA).
- Light bars (RS-485) and hall sensors are not supported in v1.
