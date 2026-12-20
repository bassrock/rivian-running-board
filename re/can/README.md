# CAN notes and reference files

| File | What |
|---|---|
| `DOORS.md` | first capture notes: the kit's (severed) CAN pair, door frame 0x245 on the neighbouring pair, root cause |
| `rivian_primary_actuator.dbc` | third-party DBC from comma.ai's opendbc (below), used as a reference |
| `captures/` | personal truck captures; gitignored, not in the repo (they can contain the VIN) |

The summary of everything learned about the bus is in [docs/VEHICLE_NOTES.md](../../docs/VEHICLE_NOTES.md).

## rivian_primary_actuator.dbc

**Source:** [opendbc](https://github.com/commaai/opendbc) by comma.ai, file
`opendbc/dbc/rivian_primary_actuator.dbc`, copied without changes here (not re-checked byte for byte
against upstream). The file itself carries no header naming its
origin; it was identified by its file name, its `VERSION "PrimaryActuatorCAN"` network, its messages
(`ESP_Status` 0x208, `IndicatorLights` 0x235, `DoorStatus` 0x5FF, ...) and opendbc's `XXX` placeholder
node. Compare with upstream before relying on that.

**What we use it for:** reference only. It gave the 1 = open / 2 = closed door-field encoding (seen again in
0x245, which this DBC does not contain), the `ESP_Vehicle_Speed` layout of 0x208 (bytes 6–7, big-endian,
0.01 km/h) used by the optional speed rule, and showed that 0x235 and 0x5FF are not usable on the bus the
kit taps. The firmware does not parse DBC files.

**License:** opendbc is distributed under the MIT License, copyright comma.ai, Inc. The license text
applies to this file:

```
MIT License

Copyright (c) comma.ai, Inc.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

(The copyright line should match upstream's `LICENSE` exactly, including its year; check it when updating
the file.)
