import os
import struct

import pytest

from wtctl import protocol as p
from wtctl.fakedev import make_test_image

M = p.MsgType

REQUEST_SAMPLES = [
    (M.HELLO, p.HelloReq(b"12345678"), 8),
    (M.AUTH, p.Empty(), 0),
    (M.STATUS, p.Empty(), 0),
    (M.MOVE, p.MoveReq(p.SIDE_LEFT, p.Direction.RETRACT, 1), 3),
    (M.STOP, p.StopReq(p.SIDE_BOTH), 1),
    (M.SET_MODE, p.SetModeReq(p.Mode.OBSERVE), 1),
    (M.CFG_GET, p.CfgGetReq(128, 128), 3),
    (M.CFG_SET, p.CfgSetReq(250, b"\x01\x02\x03\x04\x05\x06"), 8),
    (M.CFG_COMMIT, p.CfgCommitReq(2), 1),
    (M.LOG_READ, p.LogReadReq(1234, 7), 5),
    (M.BUS_HEALTH, p.Empty(), 0),
    (M.CAN_CENSUS, p.CanCensusReq(14), 1),
    (M.CAN_SUBSCRIBE, p.CanSubscribeReq([p.CanSubscription(0x245, b"\x00\xff" * 4, 100)] * 8), 97),
    (M.CAN_SNAPSHOT, p.CanSnapshotReq(p.SNAP_ARM, trigger_id=0x245, pre=200), 4),
    (M.CAN_SNAPSHOT, p.CanSnapshotReq(p.SNAP_STATUS), 1),
    (M.CAN_SNAPSHOT, p.CanSnapshotReq(p.SNAP_READ, index=300, max=8), 4),
    (M.CAN_SNAPSHOT, p.CanSnapshotReq(p.SNAP_CLEAR), 1),
    (M.FW_INFO, p.Empty(), 0),
    (M.CONFIRM, p.Empty(), 0),
    (M.ENTER_DFU, p.Empty(), 0),
    (M.REBOOT, p.Empty(), 0),
    (M.SUBSCRIBE_STATUS, p.SubscribeStatusReq(1), 1),
    (M.DFU_INFO, p.Empty(), 0),
    (M.PAGE_CRCS, p.PageCrcsReq(18, 32), 3),
    (M.DATA, p.DataReq(49, 7, bytes(range(128))), 131),
    (M.PAGE_END, p.PageEndReq(3, 0xDEADBEEF), 6),
    (M.FINISH, p.FinishReq(40000, bytes(range(32))), 36),
    (M.BOOT, p.Empty(), 0),
]


@pytest.mark.parametrize("t,msg,size", REQUEST_SAMPLES, ids=lambda x: getattr(x, "name", None))
def test_request_roundtrip(t, msg, size):
    enc = msg.encode()
    assert len(enc) == size
    assert len(enc) <= p.MAX_PAYLOAD
    assert p.decode_request(t, enc) == msg


def _status():
    return p.Status(
        uptime_s=123456,
        mode=1,
        flags=0x7F,
        doors=p.Status.pack_doors(1, 2, 0, 3),
        state_l=2,
        state_r=5,
        fault_l=0,
        fault_r=1,
        end_l=1,
        end_r=2,
        supply_dv=131,
        temp_c=-12,
        current_l=10,
        current_r=2400,
        peak_l=1800,
        peak_r=2500,
        runs_l=4117,
        runs_r=3059,
        timeouts_l=988,
        timeouts_r=2433,
        can_fps=2600,
        can_last_age_ms=65535,
        can_rec=1,
        can_lec=2,
        speed_kph_x100=1234,
        fw_version=0x000203,
        log_head=9999,
        bitrate_idx=1,
    )


slot = p.SlotInfo(1, 0, 2, 0, 7, 0x000300, 0xCAFEBABE, 40960)
RESPONSE_SAMPLES = [
    (M.HELLO, p.HelloResp.make(b"abcdefgh", "WTTB01234567890", mode=1, caps=0x1F, fw_version=0x10203, git=0xABCDEF01), 41),
    (M.AUTH, p.Ok(), 1),
    (M.STATUS, _status(), 64),
    (M.CFG_GET, p.CfgGetResp(128, bytes(range(128))), 130),
    (M.CFG_COMMIT, p.CfgCommitResp(0, 2), 2),
    (M.LOG_READ, p.LogReadResp(500, 100, [p.LogRecord(i, 100 + i, 4, 1, 2, 0x05DC0A28) for i in range(7)]), 121),
    (M.BUS_HEALTH, p.BusHealth(0, 2600, 3, 1, 2, 3, 4, 5, [p.RuleHealth(65535, 1, 2, 3)] * 12), 17 + 84),
    (
        M.BUS_HEALTH,
        p.BusHealth(0, 2600, 3, 1, 2, 3, 4, 5, [p.RuleHealth(65535, 1, 2, 3)] * 12, 7, 6, 3, 61000, list(range(12))),
        33 + 8 * 12,
    ),
    (M.CAN_CENSUS, p.CanCensusResp(63, 7, [p.CensusEntry(0x245, 99, 100, 5, bytes(range(8)))] * 7), 122),
    (M.FW_INFO, p.FwInfo(1, 0x000100, slot, p.SlotInfo(), 3, 42), 50),
    (M.DFU_INFO, p.DfuInfo(1, 0x08010000, 51200, 1024), 11),
    (M.PAGE_CRCS, p.PageCrcsResp(18, list(range(32))), 131),
    (M.PAGE_END, p.PageEndResp(4, 1, 0b10100000), 4),
    (M.FINISH, p.FinishResp(1), 1),
]


@pytest.mark.parametrize("t,msg,size", RESPONSE_SAMPLES, ids=lambda x: getattr(x, "name", None))
def test_response_roundtrip(t, msg, size):
    enc = msg.encode()
    assert len(enc) == size
    assert len(enc) <= p.MAX_PAYLOAD
    assert p.decode_response(t, enc) == msg
    # append-only: longer responses must be accepted
    if t not in (M.CFG_GET, M.LOG_READ, M.PAGE_CRCS):
        assert p.decode_response(t, enc + b"\x99\x98") == msg


def test_ok_responses():
    for t in (M.MOVE, M.STOP, M.SET_MODE, M.CFG_SET, M.CAN_SUBSCRIBE, M.CONFIRM, M.ENTER_DFU, M.REBOOT, M.SUBSCRIBE_STATUS, M.BOOT):
        assert p.decode_response(t, b"\x00") == p.Ok(0)


def test_can_snapshot_responses_depend_on_op():
    st = p.CanSnapshotState(1, 77)
    assert p.decode_response(M.CAN_SNAPSHOT, st.encode(), p.CanSnapshotReq(p.SNAP_STATUS)) == st
    rd = p.CanSnapshotRead(16, [p.SnapshotRecord(i, 0x208, 8, bytes(range(8))) for i in range(8)])
    enc = rd.encode()
    assert len(enc) == 3 + 15 * 8 <= p.MAX_PAYLOAD
    assert p.decode_response(M.CAN_SNAPSHOT, enc, p.CanSnapshotReq(p.SNAP_READ)) == rd


def test_err():
    e = p.Err(0x04, p.ErrCode.BUSY)
    assert p.Err.decode(e.encode()) == e and e.name == "BUSY"


def test_hello_fields():
    h = p.HelloResp.make(b"\x01" * 8, "WTTB01234567890", fw_version=0x010203)
    d = p.HelloResp.decode(h.encode())
    assert d.serial == "WTTB01234567890"
    assert d.hw_id == 0x0D75 and d.proto_major == 2
    assert d.to_dict()["fw_version_str"] == "1.2.3"


def test_status_layout_offsets():
    s = _status()
    b = s.encode()
    assert struct.unpack_from("<I", b, 0)[0] == 123456
    assert b[4] == 1 and b[5] == 0x7F and b[6] == 0b01_10_00_11
    assert struct.unpack_from("<H", b, 14)[0] == 131
    assert struct.unpack_from("<b", b, 16)[0] == -12
    assert struct.unpack_from("<I", b, 26)[0] == 4117
    assert struct.unpack_from("<H", b, 42)[0] == 2600
    assert struct.unpack_from("<H", b, 48)[0] == 1234
    assert struct.unpack_from("<I", b, 50)[0] == 0x000203
    assert struct.unpack_from("<I", b, 54)[0] == 9999
    assert b[58] == 1
    d = p.Status.decode(b)
    assert d.door(0) == p.DoorState.OPEN and d.door_open(0) is True
    assert d.door(1) == p.DoorState.CLOSED and d.door_open(1) is False
    assert d.door_open(2) is None and d.door_open(3) is None
    assert d.can_alive and d.session_auth and d.speed_kph == 12.34 and not d.no_12v
    assert p.Status(flags=0x80).no_12v
    assert d.to_dict()["doors"] == {"FL": "OPEN", "FR": "CLOSED", "RL": "INVALID", "RR": "INVALID3"}


def test_log_record_layout_and_describe():
    r = p.LogRecord(5, 77, 4, 1, 2, (1800 << 16) | 2100)
    b = r.encode()
    assert len(b) == 16 and struct.unpack("<IIBBHI", b) == (5, 77, 4, 1, 2, (1800 << 16) | 2100)
    assert "OVERCURRENT" in r.describe() and "peak=1800" in r.describe() and "2100ms" in r.describe()
    assert p.LogRecord(0, 1, 2, 1, 1, 0).describe() == "door FR -> OPEN"


def test_notifications():
    assert p.decode_notification(M.EVT_STATUS, _status().encode()) == _status()
    rec = p.LogRecord(1, 2, 6, 0, 1, 0)
    assert p.decode_notification(M.EVT_EVENT, rec.encode()) == rec
    cr = p.CanRecords(3, [p.CanRecord(10, 0x245, b"\x01\x02\x03\x04\x05"), p.CanRecord(0, 0x7FF, b""), p.CanRecord(65535, 0x208, bytes(8))])
    enc = cr.encode()
    assert len(enc) == 2 + 10 + 5 + 13
    assert p.decode_notification(M.EVT_CAN_RECORDS, enc) == cr
    with pytest.raises(p.ProtocolError):
        p.CanRecords.decode(enc + b"\x01\x00")  # truncated record header
    big = p.CanRecords(0, [p.CanRecord(0, 1, bytes(8))] * 11)
    with pytest.raises(p.ProtocolError):
        big.encode()  # 2 + 11*13 = 145 > 136


def test_snapshot_read_max_fits():
    # 8 records of 15 B + 3 header = 123 <= 136 (spec caps max at 8)
    assert 3 + 15 * 8 <= p.MAX_PAYLOAD


# ---------------------------------------------------------------- config blob


def test_config_defaults_layout():
    blob = p.Config.defaults().to_bytes()
    assert len(blob) == 256
    assert struct.unpack_from("<HHHBB", blob, 0) == (0x4643, 1, 256, 0, 0)
    assert struct.unpack_from("<HHHHHHHHHHBBH", blob, 8) == (1000, 2600, 2300, 80, 800, 200, 600, 105, 2000, 1800, 20, 4, 0)
    # rule 1 = FR
    r1 = struct.unpack_from("<HBBBBBBBBBBHH", blob, 32 + 16)
    assert r1 == (0x245, 2, 0x30, 0x10, 0x20, 1, 1, 1, 0x0F, 2, 1, 500, 0)
    # rule 4..11 zero
    assert blob[32 + 64 : 224] == bytes(128)
    sp = struct.unpack_from("<HBBBBHHH", blob, 224)
    assert sp == (0x208, 6, 2, 1, 0, 100, 500, 1500)
    assert blob[240:252] == bytes(12)
    assert struct.unpack_from("<I", blob, 252)[0] == p.crc32(blob[:252])
    assert p.Config.from_bytes(blob) == p.Config.defaults()
    assert p.Config.defaults().validate() == []


def test_config_crc_and_header_checks():
    blob = bytearray(p.Config.defaults().to_bytes())
    blob[8] ^= 1
    with pytest.raises(p.ConfigError):
        p.Config.from_bytes(bytes(blob))
    blob = bytearray(p.Config.defaults().to_bytes())
    blob[2] = 2
    struct.pack_into("<I", blob, 252, p.crc32(bytes(blob[:252])))
    with pytest.raises(p.ConfigError):
        p.Config.from_bytes(bytes(blob))


def test_config_set_paths_and_validation():
    c = p.Config.defaults()
    c.set("dwell_ms", "1500")
    c.set("mode", "observe")
    c.set("rules[0].debounce", "3")
    c.set("rules.5.id", "0x246")
    c.set("speed.enabled", "on")
    assert (c.dwell_ms, c.mode, c.rules[0].debounce, c.rules[5].id, c.n_rules, c.speed.enabled) == (1500, 2, 3, 0x246, 6, 1)
    c.rules[5].mask = 0x01
    c.rules[5].v_open = 1
    c.rules[5].side = 0
    assert "rules[4].timeout_ms" in " ".join(c.validate())  # rules up to n_rules are range-checked
    c.rules[4].timeout_ms = c.rules[5].timeout_ms = 500
    assert c.validate() == []
    back = p.Config.from_bytes(c.to_bytes())
    assert back == c
    c.set("max_run_ms", 4000)
    c.set("silent_open_retract_s", 30)
    c.set("max_deploys_per_min", 25)
    c.set("speed.len", 3)
    c.set("options", 4)
    errs = " ".join(c.validate())
    for k in ("max_run_ms", "silent_open_retract_s", "max_deploys_per_min", "speed.len", "options"):
        assert k in errs
    assert "speed.byte+len" in errs
    c2 = p.Config.defaults()
    c2.set("oc_counts", 0)
    assert c2.validate() == [] and "oc_counts" in c2.warnings()[0]
    with pytest.raises(p.ConfigError):
        c.check()
    with pytest.raises(p.ConfigError):
        c.set("nope", 1)
    with pytest.raises(p.ConfigError):
        c.set("mode", "fast")


def test_config_dict_roundtrip():
    c = p.Config.defaults()
    d = c.to_dict()
    assert d["mode"] == "auto" and len(d["rules"]) == 4 and d["speed"]["id"] == 0x208
    c2 = p.Config.from_dict(d)
    assert c2.to_bytes() == c.to_bytes()
    c3 = p.Config.from_dict({"dwell_ms": 0, "speed": {"enabled": 1}}, base=c)
    assert c3.dwell_ms == 0 and c3.speed.enabled == 1 and c.speed.enabled == 0


def test_config_chunks():
    blob = bytes(range(256))
    ch = p.config_chunks(blob)
    assert ch == [(0, blob[:128]), (128, blob[128:])]
    assert all(len(p.CfgSetReq(o, b).encode()) <= p.MAX_PAYLOAD for o, b in ch)


# ---------------------------------------------------------------- images / bundles


def test_image_descriptor_and_pages():
    img = make_test_image(p.SLOT_B, "1.2.3", git=0xAABBCCDD, size=5000)
    d = p.check_image(img, slot=p.SLOT_B)
    assert (d.version, d.git, d.size, d.slot) == (0x010203, 0xAABBCCDD, 5000, 1)
    with pytest.raises(p.ProtocolError):
        p.check_image(img, slot=p.SLOT_A)
    pages = p.image_pages(img)
    assert len(pages) == 5 and all(len(x) == 1024 for x in pages)
    assert pages[-1][5000 - 4096 :] == b"\xff" * (5 * 1024 - 5000)
    assert b"".join(p.page_frags(pages[0])) == pages[0]
    key = os.urandom(16)
    assert p.image_tag(key, img) == p.hmac_sha256(key, img)
    with pytest.raises(p.ProtocolError):
        p.check_image(img + b"\x00")  # size mismatch


def test_bundle_roundtrip_and_checks():
    a = make_test_image(p.SLOT_A, "0.3.0")
    b = make_test_image(p.SLOT_B, "0.3.0")
    z = p.make_bundle({0: a, 1: b}, "0.3.0", "deadbeef")
    bun = p.parse_bundle(z)
    assert bun.version == "0.3.0" and bun.images == {0: a, 1: b}
    assert bun.image_for(1) == b
    # wrong version in manifest
    with pytest.raises(p.ProtocolError):
        p.parse_bundle(p.make_bundle({0: a}, "0.4.0"))
    # image for the wrong slot under the A name
    with pytest.raises(p.ProtocolError):
        p.parse_bundle(p.make_bundle({0: b}, "0.3.0"))
    with pytest.raises(p.ProtocolError):
        p.parse_bundle(b"not a zip")


def test_bundle_sha_mismatch():
    import io
    import json
    import zipfile

    a = make_test_image(p.SLOT_A, "0.3.0")
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w") as zf:
        zf.writestr("app_slotA.bin", a)
        zf.writestr("manifest.json", json.dumps({"version": "0.3.0", "hw_id": 3445, "slots": {"A": {"file": "app_slotA.bin", "size": len(a), "sha256": "00" * 32}}}))
    with pytest.raises(p.ProtocolError, match="sha256"):
        p.parse_bundle(buf.getvalue())


# ---------------------------------------------------------------- 2026-12-19 protocol additions


def test_status_byte13_adc_restarts():
    s = _status()
    s.adc_restarts = 7
    enc = s.encode()
    assert enc[13] == 7
    d = p.Status.decode(enc)
    assert d.adc_restarts == 7 and d.to_dict()["adc_restarts"] == 7


def test_bus_health_extension_layout():
    rules = [p.RuleHealth(40, 1, 0, 2), p.RuleHealth(0xFFFF, 0, 0xFFFF, 0)]
    old = p.BusHealth(0, 2600, 5, 0, 0, 0, 1, 99, rules)
    enc_old = old.encode()
    assert len(enc_old) == 17 + 14
    d = p.BusHealth.decode(enc_old)
    assert not d.has_extension and d.wakes is None and "wakes" not in d.to_dict()
    # firmware layout: header, rules, then wakes, sleeps, silent_episodes, longest_silent_ms, stale per rule
    enc = enc_old + struct.pack("<IIII", 12, 11, 4, 95000) + bytes([3, 255])
    d = p.BusHealth.decode(enc)
    assert (d.wakes, d.sleeps, d.silent_episodes, d.longest_silent_ms, d.stale_episodes) == (12, 11, 4, 95000, [3, 255])
    assert d.encode() == enc and d.to_dict()["stale_episodes"] == [3, 255]
    assert p.BusHealth.decode(enc + b"\x01\x02\x03") == d  # longer than known: accepted
    assert p.BusHealth.decode(enc[:-1]).wakes is None  # incomplete extension: ignored


def test_can_snapshot_status_10_bytes_and_legacy():
    raw = struct.pack("<BHBHI", 2, 256, 3, 191, 4200)
    st = p.decode_response(M.CAN_SNAPSHOT, raw, p.CanSnapshotReq(p.SNAP_STATUS))
    assert (st.state, st.count, st.reason, st.trigger_index, st.trigger_age_ms) == (2, 256, 3, 191, 4200)
    assert st.encode() == raw and len(raw) == 10
    assert st.state_name == "frozen" and st.reason_name == "checksum/counter failure burst" and st.has_trigger
    assert st.describe() == "frozen, 256 frames, trigger: checksum/counter failure burst at frame 191, 4200 ms ago"
    assert st.to_dict()["state"] == "frozen"
    # op 3 (clear) answers with the same status
    assert p.decode_response(M.CAN_SNAPSHOT, raw, p.CanSnapshotReq(p.SNAP_CLEAR)) == st
    rolling = p.CanSnapshotState.decode(struct.pack("<BHBHI", 3, 40, 0, 0, 0))
    assert rolling.state_name == "rolling" and not rolling.has_trigger and rolling.describe() == "rolling, 40 frames"
    assert p.CanSnapshotState.decode(struct.pack("<BHBHI", 4, 70, 1, 5, 300)).state_name == "freezing"
    legacy = p.CanSnapshotState.decode(b"\x02\x10\x00")  # pre-black-box firmware
    assert (legacy.state, legacy.count, legacy.reason, legacy.trigger_index) == (2, 16, 0, 0)
    with pytest.raises(p.ProtocolError):
        p.CanSnapshotState.decode(b"\x02\x10")
    assert p.CanSnapshotReq(p.SNAP_CLEAR).encode() == b"\x03"


@pytest.mark.parametrize(
    "rec,text",
    [
        (p.LogRecord(0, 1, 3, 0, 1, 0), "move start L DEPLOY (cause: door)"),
        (p.LogRecord(0, 1, 3, 1, 2, 2), "move start R RETRACT (cause: CAN-silent rule)"),
        (p.LogRecord(0, 1, 3, 0, 1, 4), "move start L DEPLOY (cause: boot recovery)"),
        (p.LogRecord(0, 1, 3, 0, 1, 5), "move start L DEPLOY (cause: speed rule)"),
        (p.LogRecord(0, 1, 3, 0, 1, 9), "move start L DEPLOY (cause: cause 9)"),
        (p.LogRecord(0, 1, 6, 0, 1, 0x02014080), "CAN silent (last door bytes FL=80 FR=40 RL=01 RR=02)"),
        (p.LogRecord(0, 1, 6, 0, 0, 0), "CAN back (door bytes FL=00 FR=00 RL=00 RR=00)"),
        (p.LogRecord(0, 1, 9, 1, 0, 17), "OTA confirmed slot B seq=17"),
        (p.LogRecord(0, 1, 10, 0, 1, 30012), "sleep (bus idle), last CAN frame 30.0 s before"),
        (p.LogRecord(0, 1, 11, 0, 3, (220 << 16) | 4), "wake (CAN RX edge): first CAN frame 4 ms, first valid door 220 ms"),
        (p.LogRecord(0, 1, 11, 0, 0, 0xFFFFFFFF), "wake (PA0): first CAN frame none, first valid door none"),
        (p.LogRecord(0, 1, 11, 0, 1, (0xFFFF << 16) | 15), "wake (RTC listen heard traffic): first CAN frame 15 ms, first valid door none"),
        (p.LogRecord(0, 1, 11, 0, 2, (900 << 16) | 30), "wake (reset/boot): first CAN frame 30 ms, first valid door 900 ms"),
        (p.LogRecord(0, 1, 12, 2, 1, (0x04 << 8) | 1), "rule RL stale (bus alive), last valid OPEN, raw 04"),
        (p.LogRecord(0, 1, 12, 5, 0, (0x08 << 8) | 2), "rule #5 valid again: CLOSED, raw 08"),
        (p.LogRecord(0, 1, 13, 0, 2, 256), "CAN snapshot frozen: door rule timed out while deployed, 256 frames in ring"),
        (p.LogRecord(0, 1, 13, 0, 4, 10), "CAN snapshot frozen: retract within 10 s of wake, 10 frames in ring"),
        (p.LogRecord(0, 1, 42, 3, 4, 5), "type=42 side=3 a=4 b=5"),
    ],
)
def test_new_event_descriptions(rec, text):
    assert rec.describe() == text
    assert p.LogRecord.decode(rec.encode()) == rec


def test_new_event_names_and_details():
    assert [p.EVENT_TYPES[t] for t in (10, 11, 12, 13)] == ["SLEEP", "WAKE", "RULE_STALE", "SNAPSHOT"]
    assert p.LogRecord(type=42).type_name == "T42"
    w = p.LogRecord(0, 1, 11, 0, 3, (0xFFFF << 16) | 7)
    assert (w.wake_frame_ms, w.wake_door_ms) == (7, None)
    assert w.details() == {"source": "CAN RX edge", "first_frame_ms": 7, "first_door_ms": None}
    assert p.LogRecord(0, 1, 3, 1, 2, 3).details() == {"dir": "RETRACT", "cause": "reversal"}
    assert p.LogRecord(0, 1, 6, 0, 1, 0x0201).details() == {"lost": True, "raw_door_bytes": [1, 2, 0, 0]}
    assert p.LogRecord(0, 1, 10, 0, 1, 500).details() == {"reason": "bus idle", "ms_since_last_frame": 500}
    assert p.LogRecord(0, 1, 12, 1, 1, 0x1001).details() == {"rule": 1, "stale": True, "door": "OPEN", "raw": 0x10}
    assert p.LogRecord(0, 1, 13, 0, 1, 64).details() == {"reason": "move by CAN-silent rule", "frames": 64}
    assert p.LogRecord(0, 1, 1, 0, 1, 0).details() == {}


def test_config_silent_open_retract_and_options():
    c = p.Config.defaults()
    assert c.silent_open_retract_s == 1800 and c.options == 0
    for v, ok in ((0, True), (300, True), (7200, True), (299, False), (60, False), (7201, False)):
        c.silent_open_retract_s = v
        assert (c.validate() == []) is ok, v
    c.silent_open_retract_s = 1800
    c.set("options", p.OPT_SLEEP_DISABLED | p.OPT_BENCH_SLEEP)
    assert c.validate() == [] and c.to_bytes()[p.CFG_OPTIONS_OFFSET] == 3
    assert any("bench" in w for w in c.warnings())
    c.set("options", 4)
    assert "options" in " ".join(c.validate())


def test_config_full_range_list():
    """Every CFG_COMMIT range of section 7 is checked (the device answers reason 2 for any of them)."""
    bad = {
        "dwell_ms": 10001, "max_run_ms": 499, "oc_counts": 2301, "oc_hold_ms": 4, "oc_blank_ms": 801,
        "dead_ms": 199, "weld_counts": 99, "min_supply_dv": 151, "silent_ms": 499, "max_deploys_per_min": 0,
        "n_rules": 13, "retract_delay_ms": 10001, "mode": 4, "bitrate_idx": 3,
    }
    for k, v in bad.items():
        c = p.Config.defaults()
        setattr(c, k, v)
        assert any(e.startswith(k) for e in c.validate()), k
    for path, v in (("id", 0x800), ("byte", 8), ("side", 3), ("csum", 2), ("ctr_byte", 8), ("debounce", 51),
                    ("enabled", 2), ("timeout_ms", 49), ("timeout_ms", 10001)):
        c = p.Config.defaults()
        setattr(c.rules[3], path, v)
        assert any(e.startswith(f"rules[3].{path}") for e in c.validate()), path
        c.n_rules = 3  # unused slots are not checked
        assert c.validate() == [], path
    for path, v in (("id", 0x800), ("len", 3), ("byte", 7), ("enabled", 2), ("big_endian", 2)):
        c = p.Config.defaults()
        setattr(c.speed, path, v)
        assert c.validate(), path


def test_wake_timeline_roundtrip():
    from wtctl import protocol as p

    tl = p.WakeTimeline(0, 1, 1, 2, 42, 800, 900, 0x6A, 0x5A, 0,
                        [p.TimelineEntry(0x100, 0, 8, bytes(range(8))), p.TimelineEntry(0x245, 800, 5, b"\x01\x02\x03\x04\x05")])
    raw = tl.encode()
    assert len(raw) == 16 + 13 * 2
    d = p.decode_response(p.MsgType.WAKE_TIMELINE, raw)
    assert d == tl
    assert p.WakeTimelineReq(1, 9).encode() == b"\x01\x09"
    assert p.WakeTimelineReq(0, 9, 1).encode() == b"\x00\x09\x01"
    assert p.WakeTimelineReq.decode(b"\x00\x09\x02") == p.WakeTimelineReq(0, 9, 2)
    # section 1: door frame entries share the 13-byte slot
    df = p.DoorFrameEntry(298, p.DF_MATCH | p.DF_CSUM_OK | p.DF_CTR_OK | p.DF_ACCEPTED | p.DF_GAP_RESET, 0, 8,
                          bytes([0x11, 0x03, 0, 0, 0, 0, 0, 0]))
    sec1 = p.WakeTimeline(0, 1, 1, 1, 5, 298, 1698, 0x9A, 0x96, 0, [df.to_entry()]).encode()
    assert sec1[16:18] == (298).to_bytes(2, "little") and sec1[18] == df.flags and sec1[19] == 0
    back = p.DoorFrameEntry.from_entry(p.decode_response(p.MsgType.WAKE_TIMELINE, sec1).entries[0])
    assert back == df
    assert p.df_flags_str(df.flags) == "accepted, gap reset"
    assert p.df_flags_str(p.DF_MATCH) == "BAD CHECKSUM"
    assert p.df_flags_str(p.DF_MATCH | p.DF_CSUM_OK) == "COUNTER REPEAT"
    rec16 = p.LogRecord.decode(bytes(16))
    rec16.type, rec16.side, rec16.a, rec16.b = 16, 29, 12 | 1 << 6 | 1 << 11, 298 | 0x1F << 16
    d16 = rec16.details()
    assert (d16["before_valid_field_invalid"], d16["before_valid_counter_repeat"], d16["before_valid_bad_checksum"]) == (12, 1, 1)
    assert "12 field invalid" in rec16.describe() and "byte2 00" in rec16.describe()
    rec = p.LogRecord.decode(bytes(16))
    rec.type, rec.side, rec.a, rec.b = 14, 3, 900, 1 | (0x5A << 8) | (800 << 16)
    assert "first door frame 800 ms" in rec.describe()
