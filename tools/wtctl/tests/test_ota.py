"""End-to-end OTA against the in-process fake device."""

import os

import pytest

from wtctl import protocol as p
from wtctl.client import OtaError, WTClient, images_from_file
from wtctl.fakedev import make_test_image

NEW = "0.2.0"


def new_images(size=9000):
    return {
        p.SLOT_A: make_test_image(p.SLOT_A, NEW, git=0x22222222, size=size, seed=5),
        p.SLOT_B: make_test_image(p.SLOT_B, NEW, git=0x22222222, size=size, seed=6),
    }


async def test_full_ota(client, device):
    phases = []
    fw = await client.ota(new_images(), lambda pr: phases.append(pr.phase))
    assert fw.running_slot == p.SLOT_B
    assert fw.slot_b.confirmed == 1 and fw.slot_b.version == p.parse_version(NEW)
    assert fw.slot_b.seq == 2
    assert device.mode == 0 and device.running_slot == p.SLOT_B
    for ph in ("enter_dfu", "compare", "transfer", "finish", "boot", "verify", "confirm", "done"):
        assert ph in phases
    assert device.data_seen == 9 * 8  # 9 pages, every fragment once
    # a second OTA to the next version goes to slot A (the confirmed B is kept)
    img2 = {p.SLOT_A: make_test_image(p.SLOT_A, "0.3.0", seed=9)}
    fw = await client.ota(img2)
    assert fw.running_slot == p.SLOT_A and fw.slot_a.seq == 3 and fw.slot_a.confirmed


async def test_ota_resume_after_interruption(client, device):
    device.drop_after_data = 8 * 5 + 3  # link drops in the middle of page 5
    progress = []
    fw = await client.ota(new_images(), lambda pr: progress.append((pr.phase, pr.done, pr.message)))
    assert fw.running_slot == p.SLOT_B and fw.slot_b.confirmed
    assert any(ph == "recover" for ph, _, _ in progress)
    # after the drop, PAGE_CRCS skips the 5 finished pages: 5*8 + 3 + (9-5)*8 fragments total
    assert device.data_seen == 5 * 8 + 3 + 4 * 8
    resumed = [m for ph, _, m in progress if ph == "transfer" and "already present" in m]
    assert resumed[-1].startswith("5 pages")


async def test_ota_resume_from_new_client_session(device, transport, key):
    """Interrupted transfer finished later by another client (e.g. HA after the phone)."""
    c1 = WTClient(transport, key, reset_wait=0.01, timeout_scale=0.05, reconnect_timeout=1)
    await c1.connect()
    device.drop_after_data = 8 * 3
    real_drop = transport.drop

    def drop_and_go_away():
        if device.data_seen:
            transport.refuse_connects = 1000  # first client cannot come back after the mid-transfer drop
        real_drop()

    transport.drop = drop_and_go_away
    with pytest.raises(OtaError):
        await c1.ota(new_images(), max_recoveries=1)
    transport.drop = real_drop
    transport.refuse_connects = 0
    assert device.mode == 1  # still in the bootloader
    c2 = WTClient(transport, key, reset_wait=0.01, timeout_scale=0.05)
    await c2.connect()
    assert c2.in_bootloader
    seen = device.data_seen
    fw = await c2.ota(new_images())
    assert fw.slot_b.confirmed
    # the drop came after page 2's last fragment but before its PAGE_END: pages 0-1 are kept
    assert device.data_seen - seen == 7 * 8


async def test_ota_lost_fragment_resent(client, device):
    device.drop_after_data = None
    device.lose_data_frags = {(2, 5), (4, 0)}
    fw = await client.ota(new_images())
    assert fw.slot_b.confirmed
    assert device.data_seen == 9 * 8 + 2  # only the two missing fragments were resent


async def test_ota_bad_tag_rejected(device, transport, key):
    """FINISH with an image tag made with the wrong key is refused; the old image keeps running."""
    c = WTClient(transport, key, reset_wait=0.01, timeout_scale=0.05)
    await c.connect()
    c.key = os.urandom(16)  # session already authenticated; image tag now uses a wrong key
    with pytest.raises(OtaError, match="FINISH failed: tag"):
        await c.ota(new_images())
    assert device.slots[p.SLOT_B].record is None
    # BOOT from the bootloader goes back to the old, confirmed slot A
    c.key = key
    await c.request(p.MsgType.BOOT)
    await c.reconnect()
    fw = await c.fw_info()
    assert fw.running_slot == p.SLOT_A and fw.slot_a.version == p.parse_version("0.1.0")


async def test_ota_wrong_slot_image(client, device):
    only_a = {p.SLOT_A: new_images()[p.SLOT_A]}
    with pytest.raises(OtaError, match="slot B"):
        await client.ota(only_a)


async def test_ota_rollback_detected(client, device):
    imgs = new_images()
    # make the new image unbootable after FINISH by corrupting it as BOOT happens
    real_boot = device._h_boot

    def corrupt_then_boot(req):
        device.slots[p.SLOT_B].flash[100] ^= 0xFF  # CRC no longer matches the record
        return real_boot(req)

    device._h_boot = corrupt_then_boot
    with pytest.raises(OtaError, match="rollback"):
        await client.ota(imgs)
    fw = await client.fw_info()
    assert fw.running_slot == p.SLOT_A


async def test_ota_already_running_unconfirmed_goes_to_confirm(client, device):
    imgs = new_images()
    device.install(p.SLOT_B, imgs[p.SLOT_B], confirmed=False)
    await client.reboot()
    await client.reconnect()
    fw = await client.fw_info()
    assert fw.running_slot == p.SLOT_B and not fw.slot_b.confirmed
    fw = await client.ota(imgs)
    assert fw.slot_b.confirmed and device.data_seen == 0


async def test_ota_already_installed(client, device):
    imgs = new_images()
    await client.ota(imgs)
    seen = device.data_seen
    phases = []
    fw = await client.ota(imgs, lambda pr: phases.append(pr.message))
    assert device.data_seen == seen and "already installed" in phases[-1]
    assert fw.slot_b.confirmed


async def test_ota_bundle_file(client, device):
    imgs = new_images()
    z = p.make_bundle(imgs, NEW, "22222222")
    assert images_from_file(z) == imgs
    assert images_from_file(imgs[p.SLOT_B]) == {p.SLOT_B: imgs[p.SLOT_B]}
    fw = await client.ota(images_from_file(z))
    assert fw.slot_b.confirmed


async def test_ota_link_survives_reset(device, key):
    """Some resets keep the BLE link up: the client must re-HELLO on the same link."""
    from wtctl.fakedev import LoopbackTransport

    t = LoopbackTransport(device, drop_link_on_reset=False)
    c = WTClient(t, key, reset_wait=0.01, timeout_scale=0.05)
    await c.connect()
    fw = await c.ota(new_images())
    assert fw.slot_b.confirmed and t.connects == 1
