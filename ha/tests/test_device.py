"""WTDevice (connection manager) against the fake device, without Home Assistant."""

import asyncio

import pytest
from wtctl import protocol as wp
from wtctl.fakedev import LoopbackTransport, make_test_image

from custom_components.wt_running_board import protocol as p
from custom_components.wt_running_board.client import AuthFailed, ClientError
from custom_components.wt_running_board.device import WTDevice


def make(fake, key, **kw):
    made = []

    def factory():
        t = LoopbackTransport(fake)
        made.append(t)
        return t

    kw.setdefault("client_kwargs", {"reset_wait": 0.01, "timeout_scale": 0.05, "reconnect_timeout": 2})
    return WTDevice(key, factory, **kw), made


async def test_poll_reads_fw_info_once_per_connection(fake, key):
    dev, made = make(fake, key, idle_disconnect=0)
    data = await dev.poll()
    assert data.status.door(0) == p.DoorState.CLOSED
    assert data.fw_info.running_slot == p.SLOT_A and data.hello.serial == "WTTB01234567890"
    n = fake.counters["executed"]
    await dev.poll()
    assert fake.counters["executed"] == n + 2  # STATUS and BUS_HEALTH; no new log records, so no LOG_READ
    assert len(made) == 1
    await dev.shutdown()


async def test_poll_reads_health_and_new_log_records(fake, key):
    dev, _ = make(fake, key, idle_disconnect=0)
    data = await dev.poll()
    assert data.bus_health.has_extension and data.bus_health.wakes == 1
    assert [r.type for r in data.events] == [1, 11] and data.last_wake.wake_door_ms == 180
    fake._log(12, 1, 1, (0x10 << 8) | 1)  # RULE_STALE FR
    fake._log(11, 0, 3, (250 << 16) | 3)
    data = await dev.poll()
    assert [r.type for r in data.events] == [1, 11, 12, 11]  # only the new records were read
    assert data.last_wake.a == 3 and data.last_wake.wake_door_ms == 250
    for i in range(40):
        fake._log(7, 0, 0, i)
    data = await dev.poll()
    assert len(data.events) == 32 and data.events[-1].b == 39  # capped at LOG_KEEP
    assert data.last_wake.wake_door_ms == 250  # kept although it scrolled out of the buffer
    await dev.shutdown()


async def test_idle_disconnect_and_reconnect(fake, key):
    dev, made = make(fake, key, idle_disconnect=0.05)
    await dev.poll()
    assert dev.connected
    await asyncio.sleep(0.15)
    assert not dev.connected and not made[0].is_connected
    await dev.run(lambda c: c.deploy(p.SIDE_LEFT))
    assert len(made) == 2 and fake.status.state_l == wp.MotorState.DEPLOYED
    await dev.shutdown()


async def test_retry_once_after_link_drop(fake, key):
    dev, made = make(fake, key, idle_disconnect=0)
    await dev.poll()
    made[0].drop()
    await asyncio.sleep(0)
    s = await dev.run(lambda c: c.status())
    assert isinstance(s, p.Status) and len(made) == 2
    await dev.shutdown()


async def test_unreachable_raises_client_error(fake, key):
    dev, made = make(fake, key, idle_disconnect=0, connect_timeout=0.5)

    def refuse():
        t = LoopbackTransport(fake)
        t.refuse_connects = 99
        return t

    dev._factory = refuse
    with pytest.raises(ClientError):
        await dev.poll()
    assert dev.last_error


async def test_wrong_key(fake):
    import os

    dev, _ = make(fake, os.urandom(16), idle_disconnect=0)
    with pytest.raises(AuthFailed):
        await dev.poll()


async def test_ota_through_device(fake, key):
    dev, _ = make(fake, key, idle_disconnect=0.01)
    await dev.poll()
    imgs = {
        wp.SLOT_A: make_test_image(wp.SLOT_A, "0.2.0", seed=4),
        wp.SLOT_B: make_test_image(wp.SLOT_B, "0.2.0", seed=5),
    }
    phases = []
    fw = await dev.ota(imgs, lambda pr: phases.append(pr.phase))
    assert fw.running_slot == p.SLOT_B and fw.slot_b.confirmed
    assert "transfer" in phases and dev.ota_progress is None
    data = await dev.poll()
    assert data.fw_info.running_slot == p.SLOT_B
    await dev.shutdown()


def test_vendored_copies_in_sync():
    """ha/custom_components/... protocol.py and client.py must equal tools/wtctl (run tools/sync_ha_protocol.sh)."""
    from pathlib import Path

    root = Path(__file__).resolve().parents[2]
    for name in ("protocol.py", "client.py"):
        src = (root / "tools/wtctl/wtctl" / name).read_text()
        vend = (root / "ha/custom_components/wt_running_board" / name).read_text()
        header, body = vend.split("\n", 2)[:2], vend.split("\n", 2)[2]
        assert header[0].startswith("# Vendored from tools/wtctl/wtctl/")
        assert body == src, f"{name} is out of date: run tools/sync_ha_protocol.sh"
