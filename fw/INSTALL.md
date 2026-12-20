# Vehicle install checklist

Short version of [docs/GETTING_STARTED.md](../docs/GETTING_STARTED.md) sections 7–9, for a box that has
already been backed up, provisioned and flashed over SWD.

## Before it leaves the bench

1. `wtctl fw-info`: the running slot is confirmed. `wtctl status`: mode is what you expect (`auto`, or
   `observe` for a cautious first drive), `no_12v` set (normal on 3.3 V).
2. The stock backup (`stock.bin`, several matching readbacks) and `~/.config/wtctl/devices.json` (the key)
   are stored somewhere other than the Pi.
3. If you used a CAN adapter on the bench, make sure it is back on listen-only firmware before it goes near
   the truck.
4. Disconnect every SWD wire from P1 (VCC first: **never 3.3 V from the probe and 12 V together**), close
   the box.

## In the vehicle

5. Plug the box into its harness. It boots from 12 V and listens to CAN.
6. With the truck awake, nobody near the boards:
   - `wtctl status`: CAN alive, frames/s in the thousands, all four doors decode (closed = CLOSED, not
     INVALID), supply about 12–14 V, `no_12v` clear.
   - `wtctl health`: each door rule has a small age and no checksum or counter failures.
7. Doors: open and close each door (driver, passenger, rear left, rear right) a few times. The board on
   that side deploys at once and retracts when the last door on that side closes. `wtctl log` shows `DOOR`
   and `MOVE_START` / `MOVE_END` for each. If you started in `observe`, switch with `wtctl mode auto`.
8. Sleep: lock the truck, wait until it sleeps (15–30 min), come back and open a door. The board deploys
   about 1.6 s after the truck wakes its bus. `wtctl log` shows `SLEEP`, `WAKE` and `TIMELINE`;
   `wtctl can timeline` shows the details.
9. `wtctl can census`: if 0x208 (vehicle speed) is present, the optional speed rule can be enabled with
   `wtctl config set speed.enabled=1`.

## If something is wrong

- `wtctl mode observe` decodes and logs but never moves a board; `wtctl mode disabled` turns it off;
  `wtctl mode auto` goes back to normal.
- Collect `wtctl log`, `wtctl health`, `wtctl can snapshot` and `wtctl can timeline --raw`
  ([docs/USAGE.md](../docs/USAGE.md#reading-the-black-box)).
- Firmware fixes go over Bluetooth: `wtctl ota wt-fw-<x.y.z>.zip`. An update that is never confirmed rolls
  back by itself after 3 tries.
- Back to stock: box out, probe on SWD, `restore.sh stock.bin`
  ([docs/GETTING_STARTED.md](../docs/GETTING_STARTED.md#12-restoring-stock)).

## Not supported

Light bars (RS-485) and hall-sensor motors are not supported in 1.0.x. There is no Bluetooth while the
truck sleeps.
