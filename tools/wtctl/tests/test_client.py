import asyncio
import os

import pytest

from wtctl import protocol as p
from wtctl.client import (
    AuthFailed,
    DeviceError,
    LockedError,
    WTClient,
    load_devices,
    lookup_key,
    save_device,
)
from wtctl.fakedev import FakeDevice, LoopbackTransport, make_test_image, serve
from wtctl.protocol import MsgType


async def test_connect_and_status(client, device):
    assert client.hello.serial == "WTTB01234567890"
    assert client.hello.mode == 0
    s = await client.status()
    assert s.door(0) == p.DoorState.CLOSED and s.session_auth
    fw = await client.fw_info()
    assert fw.running_slot == p.SLOT_A and fw.slot_a.confirmed == 1


async def test_move_stop_mode(client, device):
    await client.deploy(p.SIDE_RIGHT)
    s = await client.status()
    assert s.state_r == p.MotorState.DEPLOYED and s.state_l == p.MotorState.RETRACTED
    await client.retract()
    await client.stop()
    await client.set_mode("observe")
    assert (await client.status()).mode == p.Mode.OBSERVE
    with pytest.raises(DeviceError) as ei:
        await client.deploy()
    assert ei.value.code == p.ErrCode.STATE
    assert (await client.config_get()).mode == p.Mode.OBSERVE


async def test_config_get_set_commit(client):
    cfg = await client.config_get()
    assert cfg == p.Config.defaults()
    new = await client.config_set({"dwell_ms": 1500, "rules[1].debounce": 4, "speed.enabled": 1})
    assert new.dwell_ms == 1500 and new.rules[1].debounce == 4 and new.speed.enabled == 1
    assert (await client.config_get()) == new
    d = await client.config_defaults()
    assert d == p.Config.defaults()


async def test_config_device_rejects(client, device):
    # stage a blob with a bad CRC directly: device must answer reason 1
    blob = bytearray(p.Config.defaults().to_bytes())
    blob[252] ^= 0xFF
    for off, chunk in p.config_chunks(bytes(blob)):
        await client.request(MsgType.CFG_SET, p.CfgSetReq(off, chunk))
    r = await client.request(MsgType.CFG_COMMIT, p.CfgCommitReq(0))
    assert r.reason == 1
    # out-of-range with a correct CRC: reason 2
    bad = p.Config.defaults()
    bad.max_run_ms = 5000
    blob = bad.to_bytes()
    for off, chunk in p.config_chunks(blob):
        await client.request(MsgType.CFG_SET, p.CfgSetReq(off, chunk))
    r = await client.request(MsgType.CFG_COMMIT, p.CfgCommitReq(0))
    assert r.reason == 2


async def test_log_iter_and_events(client, device):
    events = []
    client.add_listener(lambda t, m: events.append(m) if t == MsgType.EVT_EVENT else None)
    for _ in range(5):
        await client.deploy(p.SIDE_LEFT)
    await asyncio.sleep(0.01)
    recs = [r async for r in client.log_iter()]
    assert recs[0].type == 1 and recs[1].type == 11  # BOOT, WAKE (reset/boot)
    assert len(recs) == 2 + 10
    assert recs[2].type == 3 and recs[2].b == 1 and "cause: command" in recs[2].describe()
    assert [r.seq for r in recs] == sorted(r.seq for r in recs)
    assert len(events) == 10 and events[-1].type == 4


async def test_bus_health_census_snapshot(client):
    h = await client.bus_health()
    assert h.fps == 2600 and len(h.rules) == 4
    ents = await client.can_census()
    assert len(ents) == 17 and len({e.id for e in ents}) == 17
    assert h.has_extension and h.wakes == 1 and h.stale_episodes == [0, 0, 0, 0]
    st = await client.can_snapshot_status()
    assert st.state_name == "rolling" and not st.has_trigger
    st = await client.can_snapshot_arm(0x245, 10)
    assert st.state == 2 and st.reason == 0
    recs = await client.can_snapshot_read()
    assert len(recs) == 20 and recs[3].data[0] == 3
    st = await client.can_snapshot_clear()
    assert st.state_name == "rolling" and st.reason == 0


async def test_black_box_freeze(client, device):
    device.freeze(1, trigger_index=12)
    device.freeze(3)  # later triggers do not overwrite a frozen ring
    st = await client.can_snapshot_status()
    assert (st.state_name, st.reason_name, st.trigger_index) == ("frozen", "move by CAN-silent rule", 12)
    assert st.has_trigger and st.trigger_age_ms == 1500
    recs = [r async for r in client.log_iter()]
    snaps = [r for r in recs if r.type == 13]
    assert len(snaps) == 1 and snaps[0].details() == {"reason": "move by CAN-silent rule", "frames": 12}


async def test_subscriptions_deliver_notifications(client):
    got = []
    client.add_listener(lambda t, m: got.append((t, m)))
    await client.subscribe_status(True)
    await client.can_subscribe([p.CanSubscription(0x245), p.CanSubscription(0x208)])
    await asyncio.sleep(0.01)
    types = [t for t, _ in got]
    assert MsgType.EVT_STATUS in types and MsgType.EVT_CAN_RECORDS in types
    recs = next(m for t, m in got if t == MsgType.EVT_CAN_RECORDS).records
    assert [r.id for r in recs] == [0x245, 0x208]


async def test_lost_response_is_retransmitted_and_served_from_cache(client, device, transport):
    # swallow the next device frame (the MOVE response)
    real = device.output
    dropped = []

    def drop_once(data):
        f = p.Deframer().feed(data)[0]
        if not dropped and f.type == MsgType.MOVE | 0x80:
            dropped.append(data)
            return
        real(data)

    device.output = drop_once
    await client.deploy(p.SIDE_LEFT)
    assert dropped
    assert device.counters["cached"] == 1  # retransmission answered from the cache, not re-executed
    assert sum(1 for r in device.log if r.type == 3) == 1


async def test_resync_after_device_silence(client, device):
    real = device.output
    n = {"drop": 4}  # drop 4 responses: all retransmissions time out -> HELLO -> retry once

    def dropper(data):
        if n["drop"] > 0:
            n["drop"] -= 1
            return
        real(data)

    device.output = dropper
    hello_before = device.hello_n
    s = await client.status()
    assert isinstance(s, p.Status)
    assert device.hello_n == hello_before + 1


async def test_wrong_key_rejected(device, transport):
    c = WTClient(transport, os.urandom(16), reset_wait=0.01, timeout_scale=0.05)
    with pytest.raises(AuthFailed):
        await c.connect()


async def test_bad_tag_lockout(device, transport, key):
    c = WTClient(transport, os.urandom(16), reset_wait=0.01, timeout_scale=0.05)
    for _ in range(5):
        with pytest.raises((AuthFailed, LockedError)):
            await c.connect()
    assert device.locked
    good = WTClient(transport, key, reset_wait=0.01, timeout_scale=0.05)
    with pytest.raises(LockedError):
        await good.connect()


async def test_forged_device_frames_are_dropped(client, device):
    # a device frame with a wrong tag must be ignored by the client
    got = []
    client.add_listener(lambda t, m: got.append(t))
    raw = p.encode_raw(MsgType.EVT_STATUS, 1, p.Status().encode(), b"\x01\x02\x03\x04")
    client._on_bytes(p.wire(raw))
    assert got == [] and client.rx_bad_tag == 1
    await client.status()  # session still fine


async def test_request_before_auth_gets_err(device, transport, key):
    # Hand-rolled: HELLO then a tagged STATUS without AUTH -> tagged ERR(AUTH)
    sess = p.Session(key)
    out = []
    device.output = out.append
    cn = os.urandom(8)
    device.feed(b"\x00" + p.wire(p.encode_raw(MsgType.HELLO, 1, cn, p.ZERO_TAG)))
    f = p.Deframer().feed(out.pop())[0]
    hello = p.HelloResp.decode(f.payload)
    sess.start(cn, hello.dn)
    device.feed(sess.encode(MsgType.STATUS, 2))
    f = sess.accept(p.Deframer().feed(out.pop())[0])
    assert f.type == MsgType.ERR and p.Err.decode(f.payload).code == p.ErrCode.AUTH


async def test_key_lookup_by_serial(device, transport, key):
    save_device("WTTB01234567890", key, "AA:BB:CC:DD:EE:FF")
    assert lookup_key("wttb01234567890") == key
    assert lookup_key("aa:bb:cc:dd:ee:ff") == key
    ent = load_devices()["WTTB01234567890"]
    assert ent["address"] == "AA:BB:CC:DD:EE:FF" and ent["hw_id"] == 3445
    # unknown fields written by provision.py are kept
    import json
    import wtctl.client as wc

    data = json.loads(wc.devices_path().read_text())
    data["WTTB01234567890"]["provisioned"] = "2026-12-19T10:00:00Z"
    data["WTTB1"] = {"key": "00" * 16, "address": None}
    wc.devices_path().write_text(json.dumps(data))
    save_device("WTTB01234567890", key)
    assert load_devices()["WTTB01234567890"]["provisioned"] == "2026-12-19T10:00:00Z"
    assert lookup_key("WTTB1") == bytes(16)
    c = WTClient(transport, key_lookup=lookup_key, reset_wait=0.01, timeout_scale=0.05)
    await c.connect()
    assert (await c.status()).session_auth


async def test_reboot_and_reconnect(client, device, transport):
    boots = device.boot_count
    await client.reboot()
    await client.reconnect()
    assert device.boot_count == boots + 1
    assert (await client.status()).uptime_s == 0


async def test_tcp_transport_against_fake_server(key):
    from wtctl.transport import TcpTransport

    dev = FakeDevice(key, install={p.SLOT_A: make_test_image(p.SLOT_A, "0.1.0")})
    srv = await serve(dev, "127.0.0.1", 0)
    port = srv.sockets[0].getsockname()[1]
    async with srv:
        c = WTClient(TcpTransport("127.0.0.1", port), key, timeout_scale=0.2)
        await c.connect()
        assert (await c.status()).supply_dv == 128
        cfg = await c.config_set({"dwell_ms": 2000})
        assert cfg.dwell_ms == 2000
        await c.close()


async def test_paced_writer_chunks_and_spacing():
    import time

    from wtctl.transport import PacedWriter

    sent = []
    w = PacedWriter(lambda b: sent.append((time.monotonic(), b)), gap=0.01)
    await w.write(bytes(65))
    assert [len(b) for _, b in sent] == [20, 20, 20, 5]
    gaps = [b[0] - a[0] for a, b in zip(sent, sent[1:])]
    assert min(gaps) >= 0.009


def test_keys_list_qr(monkeypatch, capsys):
    import argparse
    import asyncio
    from wtctl import cli

    monkeypatch.setattr(cli, "load_devices", lambda: {"WTTB01234567890": {"key": "00112233445566778899aabbccddeeff"}})
    args = argparse.Namespace(action="list", serial=None, hexkey=None, qr=True, invert=False, json=False)
    asyncio.run(cli.cmd_keys(args))
    out = capsys.readouterr().out
    assert "WTTB01234567890" in out and "\u2588" in out
