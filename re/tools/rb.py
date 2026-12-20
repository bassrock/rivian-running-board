#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.10"
# dependencies = ["bleak>=0.22"]
# ///
"""Standalone client for the "WT*" BLE running-board controller.

Protocol reverse engineered from the WeChat MiniProgram (see ../PROTOCOL.md).

  ./rb.py scan
  ./rb.py status  [--pin 123456] [--name WTTB...]
  ./rb.py out     [--pin ...]      # deploy both boards
  ./rb.py in      [--pin ...]      # retract both boards
  ./rb.py watch   [--pin ...]      # live status: boards, door signal, door bits
  ./rb.py frame opt 16 1 1         # just print a frame, no radio
"""
import argparse
import asyncio
import sys

SERVICE = "0000ffe0-0000-1000-8000-00805f9b34fb"
CHAR = "0000ffe1-0000-1000-8000-00805f9b34fb"  # write + notify

SYNC_TX = 0x55
READ, WRITE, OPT, GET, OPT_II = 0, 1, 2, 3, 18


def frame(order_type: int, index: int, data=()) -> bytes:
    """55 | type | index | data (12 bytes, or 16 if type >= 16) | sum(type+index+data) & 0xFF"""
    n = 16 if order_type >= 16 else 12
    data = list(data)[:n] + [0] * (n - len(data))
    body = [order_type, index] + data
    return bytes([SYNC_TX] + body + [sum(body) & 0xFF])


def parse(buf: bytes):
    if len(buf) < 16:
        return None
    t, i = buf[1], buf[2]
    n = 16 if t >= 16 else 12
    data = list(buf[3:3 + n])
    ok = buf[3 + n] == (t + i + sum(data)) & 0xFF
    return {"sync": buf[0], "type": t, "index": i, "data": data, "checksum_ok": ok}


def auth(pin: str) -> bytes:
    assert len(pin) == 6 and pin.isdigit()
    return frame(OPT, 0, [17] + [int(c) for c in pin])


BOARD_OUT = frame(OPT, 16, [1, 1])
BOARD_IN = frame(OPT, 16, [2, 2])
STATUS = frame(GET, 3)          # also the heartbeat
INFO = frame(GET, 0)            # firmware / serial info


def decode_status(d):
    b = d[0]
    return {
        "left_out": bool(b & 0x02), "right_out": bool(b & 0x01),
        "door_signal": bool(b & 0x80),
        "doors_open": [n for n, m in (("LF", 0x20), ("LR", 0x10), ("RF", 0x08), ("RR", 0x04)) if b & m],
        "lock_closed": bool(b & 0x40),
        "voltage_V": d[9] / 10,
        "temp_C": (-1 if d[10] & 0x80 else 1) * (d[10] & 0x7F),
        "raw": " ".join(f"{x:02x}" for x in d),
    }


async def run(args):
    from bleak import BleakClient, BleakScanner

    if args.cmd == "scan":
        for d, adv in (await BleakScanner.discover(timeout=8, return_adv=True)).values():
            if (d.name or "").startswith("WT") or SERVICE in adv.service_uuids:
                print(f"{d.address}  {d.name}  rssi={adv.rssi}")
        return

    dev = await BleakScanner.find_device_by_filter(
        lambda d, a: (d.name or "").startswith(args.name), timeout=10)
    if not dev:
        sys.exit(f"no device named {args.name}* found")
    print(f"connecting to {dev.name} ({dev.address})")
    q: asyncio.Queue = asyncio.Queue()
    async with BleakClient(dev) as c:
        await c.start_notify(CHAR, lambda _, b: q.put_nowait(bytes(b)))

        async def send(pkt, wait=True):
            # The device also pushes unsolicited status frames, so wait for the reply
            # whose type/index matches the request instead of taking the next notification.
            print(">>", pkt.hex(" "))
            await c.write_gatt_char(CHAR, pkt, response=False)
            if not wait:
                return None
            loop = asyncio.get_running_loop()
            deadline = loop.time() + 3
            while (left := deadline - loop.time()) > 0:
                try:
                    r = parse(await asyncio.wait_for(q.get(), left))
                except asyncio.TimeoutError:
                    break
                if r and r["type"] == pkt[1] and r["index"] == pkt[2]:
                    print("<<", r)
                    return r
            print("<< (no matching reply)")
            return None

        r = await send(auth(args.pin))
        if r is None:
            sys.exit("no reply to PIN auth")
        if not any(r["data"]):
            sys.exit("wrong PIN")
        if args.cmd == "status":
            r = await send(STATUS)
            if r:
                print(decode_status(r["data"]))
            await send(INFO)
        elif args.cmd == "watch":
            # Poll status like the MiniProgram does; print only when something changes.
            last = None
            while True:
                await c.write_gatt_char(CHAR, STATUS, response=False)
                try:
                    r = parse(await asyncio.wait_for(q.get(), 2))
                except asyncio.TimeoutError:
                    print("(no reply)")
                    continue
                if r and r["type"] == GET and r["index"] == 3:
                    s = decode_status(r["data"])
                    key = (r["data"][0], r["data"][1:9])
                    if key != last:
                        last = key
                        print(asyncio.get_running_loop().time().__round__(1), s)
                await asyncio.sleep(0.2)
        elif args.cmd == "out":
            await send(BOARD_OUT)
        elif args.cmd == "in":
            await send(BOARD_IN)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("cmd", choices=["scan", "status", "watch", "out", "in", "frame"])
    p.add_argument("rest", nargs="*")
    p.add_argument("--pin", default="123456")
    p.add_argument("--name", default="WTTB")
    a = p.parse_args()
    if a.cmd == "frame":
        kind, idx, *data = a.rest
        t = {"read": READ, "write": WRITE, "opt": OPT, "get": GET, "optii": OPT_II}[kind.lower()]
        print(frame(t, int(idx), [int(x, 0) for x in data]).hex(" "))
        return
    asyncio.run(run(a))


if __name__ == "__main__":
    main()
