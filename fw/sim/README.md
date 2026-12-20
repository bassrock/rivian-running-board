# wtsim: host simulator

Runs the real firmware logic natively: the app (`app/core`: protocol, session, config store, event log,
CAN decoding, motor state machines), the real bootloader DFU core (`boot/bootcore.c`, `boot/dfu.c`) and the
real flash driver on top of a NOR flash model (`flashsim.c`: page erase, half-word program that can only
clear bits, BSY latency, power cuts). Only the MCU drivers (`app/hw/main.c`, `boot/main.c`) are replaced,
by `hwhost.c` and the reset/boot logic in `sim.c`.

```
make -C fw/sim
fw/sim/build/wtsim --init --key 00112233445566778899aabbccddeeff \
    --image fw/app/build/app_slotA.bin --flash /tmp/wt.flash --doors
wtctl --tcp localhost:7590 --key 00112233445566778899aabbccddeeff status
```

## Options

| Option | |
|---|---|
| `--init --key HEX32 [--serial S] [--reverse 0\|1] [--image app_slotA.bin]` | fresh flash: provisioning page (key, serial, motor_reverse, default 1 like the real unit), the image in slot A with a confirmed install record (a synthetic 4 KB image if no `--image`). No config copy: the app starts in `observe` like a fresh board |
| `--flash FILE` | flash backing file: loaded at start (without `--init`), saved on `quit`, `save`, SIGINT/SIGTERM |
| `--port N` (7590) / `--pty` | protocol transport: TCP on 127.0.0.1, or a pseudo-terminal (path printed on stdout) |
| `--ctl N` (7591) | control port |
| `--doors` | start the synthetic door generator (0x245 every 50 ms with valid CRC/counter, plus 0x208 speed 0) |
| `--replay FILE [--loop]` | replay a candump/slcan log (`<ts> t<id><dlc><data>` lines, e.g. `re/can/captures/cap3-live-doors.log`) |
| `--speed N` | run the device clock N times faster than real time (sleep tests) |
| `-v` | log to stderr |

Transport behaviour: a TCP connect injects `+CONNECTED\r\n` into the device UART (as the BLE module does),
a disconnect injects `+DISCONNECTED\r\n`. The session-idle BLE power pulse and STOP mode close the
connection; while asleep no connection is accepted (the module is off). Output is not paced (wtctl's TCP
transport does not pace either).

Reset emulation follows `boot/main.c`: the handoff block survives resets (it is no-init RAM), watchdog resets
count up, `request = 1` or 8 watchdog resets stay in DFU, 5-7 boot the other slot, otherwise
`boot_decide()` (which burns try flags and marks slots bad on the flash model). A slot "runs" the native app
with the version and git hash from that slot's descriptor, so OTA images must be real slot images
(`fw/app/build/app_slotX.bin`, signed in FINISH with the provisioned key). The watchdog is emulated: no feed
for 1 s resets with reason IWDG.

Motors: per side a position 0..1 with 1.8 s travel; current about 900 counts while moving and 2600 at the end
stop (the over-current cut ends the run, as expected on the truck). The relay pins are mapped back to
directions with the provisioned `motor_reverse`.

## Control port (`nc localhost 7591`)

| Command | |
|---|---|
| `status` | mode (app/boot), running slot, sleeping, relay mask, motor positions, states, flash op count, handoff |
| `door FL FR RL RR` | each `open` or `closed`; starts the synthetic generator |
| `can on` / `can off` | all CAN traffic on/off (silence → CAN-silent rule, sleep after 30 s) |
| `replay PATH [loop]` | start a log replay |
| `supply DV` | supply in decivolts (126 = 12.6 V; below 10 = no 12 V, the bench case) |
| `pb0 0\|1`, `pvd 0\|1` | inhibit input, brown-out flag |
| `wake` | PA0 wake from STOP (CAN activity wakes too) |
| `reset`, `powercut` | reset pin / power-on reset (power-on clears the handoff block) |
| `cut N` | power cut at the N-th next flash operation (partial program/erase, then power-on reset) |
| `save`, `quit` | write the flash file / and exit |

## Tests

`make -C fw/sim test` (also part of `make -C fw test`) runs `test_sim.py`: it builds app images 1.0.0-1.0.3
and drives the simulator with `tools/wtctl` (the independent Python client) over TCP: protocol basics,
door-driven auto mode with the motor model, OTA to an empty slot interrupted after 6 pages and resumed by a
new client (exactly the missing pages are sent), a second OTA, a power cut during a transfer, an
unconfirmed image rolled back after 3 boots (with the rollback event in the log), FINISH with a wrong tag or
size rejected, and sleep after CAN silence with wake on bus activity. The scenarios are shared with the
bench test (`fw/test/scenarios.py`).
