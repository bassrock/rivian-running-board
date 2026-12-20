#!/usr/bin/env python3
"""Bench test of the sleep path (run on the Pi; the board is fed 3.3 V and the bench CANable is listen-only,
so there is no CAN traffic to wake on). Uses config options bit1 (sleep without 12 V) for the duration.

1. set options bit1, mode auto; drop the BLE link
2. the device must log SLEEP and enter STOP: BLE disappears
3. stay asleep for --asleep seconds (default 60): the IWDG (12.8 s asleep) is fed only from the RTC alarm,
   and every alarm runs the 150 ms CAN listen and goes back to STOP; no reset may happen
4. wake with the reset pin (SWD cannot reach this GD32 while it is in STOP, even with DBGMCU DBG_STOP set:
   openocd hangs at examine, so the EXTI11 path cannot be poked from the bench), then check the log: SLEEP
   (a=1) followed directly by BOOT (reset pin), no watchdog boot in between; options restored

The CAN-edge wake (EXTI11) and the RTC-listen wake are covered by the host tests (test_app wake test) and
are verified on the real bus in the truck.

    python3 sleep_test.py [--address 00:10:80:12:34:56] [--serial WTTB01234567890] [--asleep 60]
"""
import argparse
import asyncio
import json
import os
import subprocess
import sys
import time
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "test"))
import scenarios as sc  # noqa: E402
from wtctl import protocol as p  # noqa: E402
from wtctl.client import WTClient  # noqa: E402
from wtctl.protocol import MsgType  # noqa: E402
from wtctl.transport import BleTransport, scan  # noqa: E402

WT = os.path.expanduser("~/wt")


def pin_reset():
    """pulse NRST through openocd (works while the target sleeps; no halt)."""
    args = ["openocd", "-f", "pi-swd.cfg", "-c", "adapter speed 500",
            "-c", "reset_config srst_only srst_nogate connect_assert_srst", "-c", "init", "-c", "reset run"]
    args += ["-c", "shutdown"]
    r = subprocess.run(args, cwd=WT, capture_output=True, text=True, timeout=30)
    return r.stdout + r.stderr


async def write_options(c, value):
    blob = bytearray(await c.config_read_raw())
    blob[240] = value
    blob[252:256] = (zlib.crc32(bytes(blob[:252])) & 0xFFFFFFFF).to_bytes(4, "little")
    for off, chunk in p.config_chunks(bytes(blob)):
        await c.request(MsgType.CFG_SET, p.CfgSetReq(off, chunk))
    r = await c.request(MsgType.CFG_COMMIT, p.CfgCommitReq(p.CFG_COMMIT_WRITE))
    assert r.reason == 0, r.reason


async def visible(address, timeout=6.0):
    found = await scan(timeout)
    return any(a.upper() == address.upper() for a, _n, _r in found)


async def main(a):
    key = bytes.fromhex(json.load(open(os.path.expanduser("~/.config/wtctl/devices.json")))[a.serial]["key"])
    c = WTClient(BleTransport(a.address), key, reconnect_timeout=90)
    await c.connect()
    await c.set_mode("auto")
    await write_options(c, 0x02)
    head0 = (await c.status()).log_head
    await c.close()
    sc.log("options bit1 set, link dropped; waiting for sleep (60 s after boot, 30 s idle, no session)")
    t0 = time.time()
    asleep = None
    while time.time() - t0 < 240:
        await asyncio.sleep(5)
        if not await visible(a.address):
            asleep = time.time()
            break
    assert asleep, "device did not go to sleep"
    sc.log(f"BLE gone after {asleep - t0:.0f} s: asleep")
    await asyncio.sleep(a.asleep)
    assert not await visible(a.address, 4), "woke up by itself"
    sc.log(f"still asleep after {a.asleep} s")
    out = pin_reset()
    assert "Error" not in out, out
    c = WTClient(BleTransport(a.address), key, reconnect_timeout=90)
    await c.connect()
    recs = [r async for r in c.log_iter(head0)]
    for r in recs:
        sc.log(f"  log #{r.seq} type {r.type} side {r.side} a {r.a} b 0x{r.b:08x}")
    sl = [i for i, r in enumerate(recs) if r.type == 10]
    assert sl, "no SLEEP record"
    i = sl[-1]
    assert recs[i].a == 1, "SLEEP reason"
    nxt = recs[i + 1] if i + 1 < len(recs) else None
    assert nxt is not None and nxt.type == 1, "no BOOT after SLEEP"
    sc.log(f"after SLEEP: BOOT a={nxt.a} (reset reason; expected the reset pin, not a watchdog)")
    fw = await c.fw_info()
    assert nxt.a == 2 and fw.reset_reason == 2, (nxt.a, fw.reset_reason)   # 2 = reset pin
    await write_options(c, 0x00)
    await c.close()
    print(f"sleep test: SLEEP logged, STOP held {a.asleep} s with no reset (RTC-fed IWDG), woke by reset pin")


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--address", default="00:10:80:12:34:56")
    ap.add_argument("--serial", default="WTTB01234567890")
    ap.add_argument("--asleep", type=int, default=60)
    asyncio.run(main(ap.parse_args()))
