# Door signals on the live passenger-footwell bus (2023 R1S Gen 1)

Captured 2026-12-19 with a CANable 2.0 on patched listen-only firmware (`re/canable2-fw`),
using `re/tools/canlog.py`. Analysed with `re/tools/canbits.py`. Capture: `captures/cap3-live-doors.log`.

## Buses at the passenger door-well / A-pillar base
- **The kit's CAN pair** (the T-harness wires the CAN module uses): powered (both wires ~2.7 V, and it stays that
  way with the module unplugged) but **completely idle**. The FDCAN status read "idle" at 100k–1M and
  classic/FD 2M/5M, with zero frames, zero protocol errors and REC 0, while the truck was awake and doors were opening.
- **A neighbouring twisted pair**: 500 kbit/s classic CAN, about 2,600 frames/s, 63 IDs, no errors.

## Passenger front door: 0x245 (10 Hz, 5 bytes)
```
byte0  checksum (changes every frame)
byte1  low nibble = rolling counter 0..E
byte2  0x6A closed  /  0x5A passenger door open
       -> bits 5:4 = 2 (closed) / 1 (open), same 1=Open/2=Closed encoding as opendbc's Rivian door fields
byte3  0x55   byte4 0x09   (other 2-bit fields; probably other doors / closures; unmapped)
```
Toggle times in the capture (open→close): 1.0→4.0, 14.1→17.3, 24.1→26.6, 29.0→31.4, 32.8→41.1, 41.9→44.1 s.
0x340/0x341 have one-frame events at each close (probably chime or lighting).

- opendbc's `0x235 IndicatorLights` door fields are **not on this bus** (0x235 is absent).
- 0x5FF here carries ASCII text ("adas_lo", "tc_heal", "Network"), not DoorStatus.

## Still to map
The driver and rear doors: open each door 3× and rerun `canbits.py`, then check which 2-bit field in
0x245 byte2/byte3 moves.

## Root cause (2026-12-19)
User found a rat had chewed the kit's CAN wire. After repairing it the system works again.
So the "silent pair" was a severed harness, not a firmware or Rivian change.
