#!/usr/bin/env python3
"""Simulator integration test: wtsim (real app + bootloader DFU code on the flash model) driven by
tools/wtctl over TCP. Builds versioned app images, then: protocol basics, door-driven auto mode, OTA to
slot B with CONFIRM, interrupted transfer + resume (power cut mid-transfer too), unconfirmed rollback after
3 tries, corrupted image rejected by FINISH, sleep after CAN silence and wake."""
import asyncio
import os
import socket
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
FW = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(FW, "test"))
import scenarios as sc  # noqa: E402
from wtctl.client import WTClient  # noqa: E402
from wtctl.transport import TcpTransport  # noqa: E402

KEY = bytes.fromhex("00112233445566778899aabbccddeeff")


def build(version, out):
    subprocess.run(["make", "-s", "-C", os.path.join(FW, "app"), f"B={out}", f"FW_VERSION={version}"],
                   check=True, stdout=subprocess.DEVNULL)
    return os.path.join(FW, "app", out)


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


class Sim:
    def __init__(self, image, extra=(), speed=1):
        self.port, self.ctl = free_port(), free_port()
        self.dir = tempfile.mkdtemp()
        self.proc = subprocess.Popen([os.path.join(HERE, "build", "wtsim"), "--init", "--key", KEY.hex(),
                                      "--image", image, "--flash", os.path.join(self.dir, "flash.bin"),
                                      "--port", str(self.port), "--ctl", str(self.ctl), "--speed", str(speed),
                                      *extra], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        self.proc.stdout.readline()
        self.c = socket.create_connection(("127.0.0.1", self.ctl))
        self.f = self.c.makefile("rw")

    def cmd(self, line):
        self.f.write(line + "\n")
        self.f.flush()
        r = self.f.readline().strip()
        assert r.startswith("ok"), r
        return r

    def close(self):
        try:
            self.cmd("quit")
        except Exception:
            pass
        self.proc.wait(5)
        return self.proc.stdout.read()


def client(sim):
    return WTClient(TcpTransport("127.0.0.1", sim.port), KEY, reset_wait=0.3)


async def main_flow():
    v100 = build(0x010000, "build-sim-100")
    v101 = build(0x010001, "build-sim-101")
    v102 = build(0x010002, "build-sim-102")
    v103 = build(0x010003, "build-sim-103")
    sim = Sim(os.path.join(v100, "app_slotA.bin"), ["--doors"])
    try:
        c = client(sim)
        await c.connect()
        await sc.basics(c)
        # door-driven auto mode with the simulated motors (provisioned motor_reverse = 1)
        await c.set_mode("auto")
        sim.cmd("door closed open closed closed")
        await asyncio.sleep(2.5)
        st = await c.status()
        assert st.state_r in (1, 2), st.state_r
        assert "relays=0x0080" in sim.cmd("status") or st.state_r == 2
        sim.cmd("door closed closed closed closed")
        await asyncio.sleep(4.5)
        st = await c.status()
        assert st.state_r == 4, st.state_r
        sc.log("auto mode: FR open deployed the right board, closing retracted it after the dwell")

        # OTA 1.0.1 -> empty slot B, interrupted after 6 pages (client gives up), resumed by a new client
        fw, _ = await sc.ota(c, sc.load_images(v101), interrupt_after=6)
        await c.close()
        c = client(sim)
        await c.connect()
        fw, first = await sc.ota(c, sc.load_images(v101))
        assert first is not None and 6 <= first <= 7, first
        assert fw.running_slot == 1 and fw.slot(1).confirmed and fw.slot(1).version == 0x010001
        sc.log(f"resume: {first} of the pages were already on the device and were skipped")

        # OTA 1.0.2 -> slot A
        fw, _ = await sc.ota(c, sc.load_images(v102))
        assert fw.running_slot == 0 and fw.slot(0).version == 0x010002

        # power cut in the middle of a transfer, resume again (target B)
        fw, _ = await sc.ota(c, sc.load_images(v103), interrupt_after=4)
        sim.cmd("cut 3")
        await c.close()
        c = client(sim)
        for _ in range(20):
            try:
                await c.connect()
                fwi = await c.fw_info()
                if fwi.in_bootloader:
                    await c.enter_dfu() if False else None
                break
            except Exception:
                await asyncio.sleep(0.3)
        # after the power cut the bootloader boots A (B has no install record); OTA resumes
        fw, first = await sc.ota(c, sc.load_images(v103), skip_confirm=True)
        assert fw.running_slot == 1 and not fw.slot(1).confirmed
        sc.log(f"power cut mid-transfer: resumed with {first} pages present; 1.0.3 runs unconfirmed")

        # unconfirmed rollback: every boot burns a try; after 3 the bootloader marks it bad
        for i in range(3):
            fw = await sc.reboot_and_wait(c)
            sc.log(f"reboot {i + 1}: slot {'AB'[fw.running_slot]} tries_left B={fw.slot(1).tries_left}")
        assert fw.running_slot == 0 and fw.slot(1).bad and fw.slot(0).version == 0x010002, fw
        recs = [r async for r in c.log_iter(0)]
        assert any(r.type == 9 and r.a == 1 for r in recs), "rollback event"
        sc.log("rollback after 3 unconfirmed boots: back on A 1.0.2, B marked bad, OTA rollback logged")

        # corrupted image (wrong tag) rejected by FINISH
        target = await sc.corrupted_finish(c, sc.load_images(v101))
        fw = await c.fw_info()
        assert fw.running_slot == 0 and not fw.in_bootloader
        sc.log(f"after the rejected FINISH the device boots A again (target was {'AB'[target]})")
        await c.close()
    finally:
        out = sim.close()
    if os.environ.get("V"):
        print(out)


async def sleep_flow():
    v100 = os.path.join(FW, "app", "build-sim-100")
    sim = Sim(os.path.join(v100, "app_slotA.bin"), ["--doors"], speed=20)
    try:
        time.sleep(1)
        assert "sleeping=0" in sim.cmd("status")
        sim.cmd("can off")
        time.sleep(5)                       # 100 s simulated: 30 s silence (60 s after boot) -> STOP
        assert "sleeping=1" in sim.cmd("status")
        sim.cmd("door closed closed closed closed")   # bus activity wakes it
        time.sleep(0.5)
        assert "sleeping=0" in sim.cmd("status")
        sc.log("sleep after CAN silence (STOP), woken by CAN activity")
    finally:
        sim.close()


if __name__ == "__main__":
    asyncio.run(main_flow())
    asyncio.run(sleep_flow())
    print("sim integration test: all scenarios passed")
