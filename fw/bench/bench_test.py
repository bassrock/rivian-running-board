#!/usr/bin/env python3
"""Bench test over BLE (run on the Pi next to the board): the fw/test/scenarios.py flows against the real
device with tools/wtctl. Expects the board running our bootloader + app 1.0.0 confirmed in slot A,
provisioned, with the key in ~/.config/wtctl/devices.json, and three images next to this script:
  v101/app_slot{A,B}.bin, v102/app_slot{A,B}.bin  (built with FW_VERSION=0x010001 / 0x010002)

    python3 bench_test.py --address 00:10:80:12:34:56 --serial WTTB01234567890 [--wait-5min]
"""
import argparse
import asyncio
import json
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "test"))
import scenarios as sc  # noqa: E402
from wtctl.client import WTClient  # noqa: E402
from wtctl.transport import BleTransport  # noqa: E402


def key_for(serial):
    store = json.load(open(os.path.expanduser("~/.config/wtctl/devices.json")))
    return bytes.fromhex(store[serial]["key"])


async def main(a):
    key = key_for(a.serial)

    def client():
        return WTClient(BleTransport(a.address), key, reconnect_timeout=90)

    c = client()
    await c.connect()
    cfg0 = await c.config_read_raw()          # the provisioned (migrated) blob
    fw = await sc.basics(c)
    assert fw.running_slot == 0 and fw.slot(0).confirmed, "expected slot A confirmed at start"

    # 1. OTA 1.0.1 -> slot B over BLE, interrupted after 6 pages, resumed by a new connection
    v101, v102 = sc.load_images(os.path.join(HERE, "v101")), sc.load_images(os.path.join(HERE, "v102"))
    await sc.ota(c, v101, interrupt_after=6)
    await c.close()
    await asyncio.sleep(2)
    c = client()
    await c.connect()
    fw, first = await sc.ota(c, v101)
    assert first is not None and first >= 6, first
    assert fw.running_slot == 1 and fw.slot(1).confirmed and fw.slot(1).version == 0x010001
    sc.log(f"BENCH: OTA to B over BLE with resume ({first} pages skipped), CONFIRM ok")

    # 2. unconfirmed 1.0.2 -> slot A, rolled back after 3 boots
    fw, _ = await sc.ota(c, v102, skip_confirm=True)
    assert fw.running_slot == 0 and not fw.slot(0).confirmed and fw.slot(0).version == 0x010002
    reboots = 3
    if a.wait_5min:
        sc.log("waiting for the 5-minute unconfirmed self-reboot")
        t0 = time.time()
        await c.close()
        await asyncio.sleep(305)
        c = client()
        await c.connect()
        fw = await c.fw_info()
        sc.log(f"after {time.time() - t0:.0f} s: slot {'AB'[fw.running_slot]}, A tries_left {fw.slot(0).tries_left}, "
               f"reset_reason {fw.reset_reason}")
        assert fw.running_slot == 0 and fw.slot(0).tries_left == 1 and fw.reset_reason == 3
        reboots = 2
    for i in range(reboots):
        fw = await sc.reboot_and_wait(c)
        sc.log(f"reboot: slot {'AB'[fw.running_slot]}, A tries_left {fw.slot(0).tries_left} bad {fw.slot(0).bad}")
    assert fw.running_slot == 1 and fw.slot(0).bad and fw.slot(1).version == 0x010001, fw
    recs = [r async for r in c.log_iter(0)]
    assert any(r.type == 9 and r.a == 1 for r in recs)
    sc.log("BENCH: unconfirmed image rolled back after 3 tries; rollback event in the log")

    # 3. corrupted image rejected by FINISH
    target = await sc.corrupted_finish(c, v101)
    fw = await c.fw_info()
    assert fw.running_slot == 1 and not fw.in_bootloader
    sc.log(f"BENCH: wrong-tag and wrong-size FINISH rejected (target {'AB'[target]}), device back on B 1.0.1")

    # leave it in the provisioned (migrated) config, mode auto
    await c.set_mode("auto")
    cfg1 = await c.config_read_raw()
    assert cfg1 == cfg0, "config differs from the provisioned blob"
    sc.log("config is the provisioned (migrated) blob again, mode auto")
    st = await c.status()
    sc.log(f"final: mode {st.mode}, flags 0x{st.flags:02x}, runs L/R {st.runs_l}/{st.runs_r}, log head {st.log_head}")
    await c.close()


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--address", default="00:10:80:12:34:56")
    ap.add_argument("--serial", default="WTTB01234567890")
    ap.add_argument("--wait-5min", action="store_true")
    asyncio.run(main(ap.parse_args()))
    print("bench test: all scenarios passed")
