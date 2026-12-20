"""End-to-end scenarios against a device, run with tools/wtctl as the client.

Used by fw/sim/test_sim.py (TCP simulator) and fw/bench/bench_test.py (real board over BLE).
Each scenario logs what it proved; any failed check raises AssertionError.
"""
import asyncio
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "tools", "wtctl"))
from wtctl import protocol as p  # noqa: E402
from wtctl.client import OtaError, WTClient  # noqa: E402
from wtctl.protocol import MsgType  # noqa: E402


class Interrupt(Exception):
    pass


def log(msg):
    print(f"[{time.strftime('%H:%M:%S')}] {msg}", flush=True)


def load_images(build_dir):
    return {0: open(os.path.join(build_dir, "app_slotA.bin"), "rb").read(),
            1: open(os.path.join(build_dir, "app_slotB.bin"), "rb").read()}


def vstr(v):
    return p.version_str(v)


async def basics(c: WTClient, can_move=True):
    st = await c.status()
    fw = await c.fw_info()
    log(f"status: mode {st.mode} flags 0x{st.flags:02x} supply {st.supply_dv / 10} V, running slot "
        f"{'AB'[fw.running_slot]} {vstr(fw.slot(fw.running_slot).version)}, boot_count {fw.boot_count}")
    cfg = await c.config_get()
    assert cfg is not None
    await c.set_mode("manual")
    assert (await c.status()).mode == 1
    if can_move:
        await c.deploy(p.SIDE_LEFT)
        await asyncio.sleep(0.3)
        st = await c.status()
        assert st.state_l in (1, 2), st.state_l          # deploying or deployed
        await c.stop(p.SIDE_LEFT)
        log("manual MOVE/STOP accepted, left board moved")
    lr = await c.log_read(0, 7)
    assert lr.head >= 2
    log(f"log head {lr.head}, oldest {lr.oldest}")
    await c.bus_health()
    await c.can_census()
    return fw


async def ota(c: WTClient, images, *, interrupt_after=None, skip_confirm=False):
    seen = {"first_transfer": None}

    def progress(pr):
        if pr.phase == "transfer" and seen["first_transfer"] is None:
            seen["first_transfer"] = pr.done
        if interrupt_after is not None and pr.phase == "transfer" and pr.done >= interrupt_after:
            raise Interrupt()

    if skip_confirm:
        async def no_confirm(**kw):
            log("(CONFIRM deliberately not sent)")
        c.confirm = no_confirm
    t0 = time.time()
    try:
        fw = await c.ota(images, progress)
    except Interrupt:
        log(f"transfer interrupted after {interrupt_after} pages")
        return None, seen["first_transfer"]
    except OtaError as e:
        if skip_confirm and "CONFIRM" in str(e):
            fw = await c.fw_info()
            log(f"new image running unconfirmed: slot {'AB'[fw.running_slot]} {vstr(fw.slot(fw.running_slot).version)}")
            return fw, seen["first_transfer"]
        raise
    log(f"OTA done in {time.time() - t0:.0f} s: slot {'AB'[fw.running_slot]} "
        f"{vstr(fw.slot(fw.running_slot).version)} confirmed={fw.slot(fw.running_slot).confirmed}")
    return fw, seen["first_transfer"]


async def reboot_and_wait(c: WTClient):
    try:
        await c.reboot()
    except Exception:
        pass
    await asyncio.sleep(1.5)
    await c.reconnect()
    return await c.fw_info()


async def corrupted_finish(c: WTClient, image_wrong):
    """Enter DFU, transfer an image, FINISH with a wrong tag: must be rejected (status 1), and the
    target slot must not become bootable."""
    fw = await c.fw_info()
    if not fw.in_bootloader:
        await c.enter_dfu()
        await c.reconnect()
    info = await c.request(MsgType.DFU_INFO)
    target = info.target_slot
    image = image_wrong[target]
    pages = p.image_pages(image)
    for i, pg in enumerate(pages):
        await c._send_page(i, pg, 5)
    bad_tag = bytes(32)
    fr = await c.request(MsgType.FINISH, p.FinishReq(len(image), bad_tag))
    assert fr.status == 1, fr.status
    fw = await c.fw_info()
    t = fw.slot(target)
    assert not t.valid or t.bad, t
    log(f"FINISH with a wrong tag rejected (status 1); slot {'AB'[target]} not bootable "
        f"(valid={t.valid} bad={t.bad})")
    # a truncated size is rejected too (descriptor/size check, status 2)
    fr = await c.request(MsgType.FINISH, p.FinishReq(len(image) - 2, p.image_tag(c.key, image[:-2])))
    assert fr.status == 2, fr.status
    log("FINISH with a size that does not match the descriptor rejected (status 2)")
    try:
        await c.request(MsgType.BOOT, resync=False)
    except Exception:
        pass
    await asyncio.sleep(1.5)
    await c.reconnect()
    return target
