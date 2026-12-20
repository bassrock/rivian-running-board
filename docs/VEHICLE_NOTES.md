# Rivian Gen 1 CAN: what we learned

Notes from a 2023 Gen 1 truck, from the stock controller's configuration, listen-only captures and the
open firmware's own field logs. Nothing here was ever transmitted on the bus. Sources:
[re/can/DOORS.md](../re/can/DOORS.md), [fw/ARCHITECTURE.md](../fw/ARCHITECTURE.md) sections 5–6,
[fw/PROTOCOL_V2.md](../fw/PROTOCOL_V2.md) changelog, and the commit history. Personal captures are not in
the repo (they can contain the VIN).

## The bus the kit uses

- Classic CAN at **500 kbit/s**. A capture of the bus at the passenger door well / A-pillar base showed
  about 2,600 frames/s across 63 IDs, no errors.
- The kit taps it with a T-harness. The controller has one CAN controller; the second differential pair on
  its connector is RS-485 for the light bars.

## 0x245: door status (10 Hz, 5 bytes)

```
byte 0   checksum
byte 1   low nibble: rolling counter 0..14
byte 2   four 2-bit door fields
bytes 3-4  other 2-bit fields, unmapped
```

| byte 2 bits | Door | Board |
|---|---|---|
| 7:6 | left front (driver) | left |
| 5:4 | right front (passenger) | right |
| 3:2 | left rear | left |
| 1:0 | right rear | right |

- Field values: **1 = open, 2 = closed**, 0 and 3 = invalid (the same encoding as the door fields in
  opendbc's Rivian DBC). So 0x6A = driver door open, 0x5A = driver and passenger open, and all doors closed
  should read 0xAA.
- The stock controller tests only the low bit of each field. The open firmware compares the whole field, so
  0 or 3 never moves a board.
- **Checksum: CRC-8, polynomial 0x1D, init 0x00, no final XOR**, over `[ID low byte, ID high byte,
  data[1..]]`, stored in `data[0]`. The same checksum verified on every frame of 0x208, 0x209, 0x150 and
  0x246 in the capture.
- The open firmware accepts a frame only if the checksum passes and the counter advanced, and debounces a
  new value over 2 frames (about 100 ms). A rule with no valid frame for 500 ms is invalid.
- The passenger field was seen toggling in a capture; the driver and rear fields come from the stock
  controller's working profile (Rivian entry: ID 0x245, 500 kbit/s, byte 2 masks 0x40/0x10/0x04/0x01) and
  are what the firmware uses in the truck.

## 0x208: vehicle speed (50 Hz)

`ESP_Status` in opendbc. Speed in `data[6..7]`, big-endian, 0.01 km/h; same CRC-8 and counter scheme.
It was seen on the neighbouring capture; whether it is on the kit's own tap depends on the harness
(check with `wtctl can census`). The speed rule that uses it is off by default.

## Not useful here

- opendbc's `0x235 IndicatorLights` (which has door fields) is absent on this bus.
- 0x5FF carries ASCII text here (`adas_lo`, `tc_heal`, `Network`), not opendbc's `DoorStatus`.
- 0x340 / 0x341 have one-frame events at each door close (probably chime or lighting).

## Sleep

- When the truck sleeps, the bus does not go quiet: one node keeps repeating **0x634** (unacknowledged) and
  nothing else is sent. The 1.0.3 field log measured it at about 3.5 kHz (one frame every ~0.3 ms); the
  host tests model it as a 1 kHz flood.
- Consequence: "sleep when the bus is silent" never sleeps, and "wake on any CAN edge" wakes constantly
  (1.0.3 logged thousands of SLEEP/WAKE pairs). Since 1.0.4 the box sleeps 30 s after the last *door frame*
  and only a door frame ends a sleep. On a busy sleeping bus it polls every 1 s with a 150 ms listen; on a
  quiet bus it wakes on the CAN RX edge. Worst case from the first door frame to awake: about 1.2 s.
- Typical time for the truck to fall asleep after locking: 15–30 minutes.

## Wake timing (measured in the truck)

Recorded by the firmware's wake timeline (1.0.5 / 1.0.6), times from the first new frame after the bus
woke up:

| Event | Time |
|---|---|
| first frames on the bus (the timeline starts) | 0 ms |
| first 0x245 frame | 298–299 ms |
| 0x245 door fields | all 0 (invalid) for about 1.3–1.4 s |
| first valid door value | 1599–1698 ms |

So **about 1.6 s after the bus wakes is the floor for any CAN-based deploy** from a sleeping truck: the door
frame exists earlier but says nothing until then. Firmware 1.0.6 removed its own debounce wait for that
first valid value (when its frame advanced the counter), so the board starts as soon as the truck reports
the door. Finding an earlier signal (the 1.0.6 timeline watches 0x54F, 0x541, 0x40A, 0x20B, 0x50F, 0x130,
0x140, 0x150 in the first 3 s) is open.

## The original failure

The stock box stopped deploying (and once moved minutes late after the truck had sat). Probing in the truck,
the kit's CAN pair was powered but carried no frames at any bit rate, while the neighbouring pair was busy. The
cause was a **rodent-chewed CAN wire** in the kit harness; after the repair the stock box worked again. The
stock firmware's behaviour on a lost bus (retract after 5 minutes; nothing to report why) made it hard to
see; the open firmware's black box (`CAN_SILENT`, `RULE_STALE`, snapshot, wake records) exists because of it.

If your boards stop following the doors, check the harness first: `wtctl status` (CAN alive, frames/s) and
`wtctl health` tell you whether the box hears the bus at all.

## Tools for your own captures

- `re/canable2-listen-only.patch`: CANable 2.0 firmware patch with transmit disabled, for capturing safely.
- `re/tools/canlog.py` (logger), `re/tools/canprobe.py` (activity per bit rate), `re/tools/canbits.py`
  (find bits that toggle, e.g. while opening a door).
- `re/can/rivian_primary_actuator.dbc`: opendbc's DBC, used as a reference ([re/can/README.md](../re/can/README.md)).
