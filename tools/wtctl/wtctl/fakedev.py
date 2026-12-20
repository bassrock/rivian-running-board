"""A minimal in-process fake WT device (app + bootloader) speaking protocol v2.

Used by the tests and for client development until the firmware's host simulator (fw/sim) is
available. It models the session, response cache, lockout, config staging, the event log, CAN
introspection with synthetic data, and the bootloader's A/B slots, trailer rules, PAGE_END
algorithm, FINISH checks and target-slot rule.

Run as a TCP server (same port as the simulator):  python -m wtctl.fakedev --key <hex32>
"""

from __future__ import annotations

import argparse
import asyncio
import hmac
import os
import struct
from collections.abc import Callable
from dataclasses import dataclass, field

from . import protocol as p
from .protocol import MsgType

SLOT_BASE = {p.SLOT_A: 0x08003400, p.SLOT_B: 0x08010000}
SRAM_TOP = 0x20004FF0


def make_test_image(slot: int, version: str | int, git: int = 0x1234ABCD, size: int = 6000, seed: int = 1) -> bytes:
    """A synthetic app image with a sane vector table and a descriptor at 0x200."""
    ver = p.parse_version(version) if isinstance(version, str) else version
    rnd = bytearray((seed * 7919 + i * 31 + (i >> 5)) & 0xFF for i in range(size))
    struct.pack_into("<II", rnd, 0, SRAM_TOP, SLOT_BASE[slot] + 0x221)
    desc = p.ImageDescriptor(p.DESCRIPTOR_MAGIC, p.HW_ID, slot, ver, git, size)
    rnd[p.DESCRIPTOR_OFFSET : p.DESCRIPTOR_OFFSET + 32] = desc.pack()
    return bytes(rnd)


@dataclass
class Slot:
    flash: bytearray = field(default_factory=lambda: bytearray(b"\xff" * p.MAX_IMAGE))
    record: tuple[int, int, int, bytes] | None = None  # seq, size, crc32, tag
    tries: int = 3
    confirmed: bool = False
    bad: bool = False

    def erase_trailer(self) -> None:
        self.record = None
        self.tries = 3
        self.confirmed = False
        self.bad = False

    def image(self) -> bytes:
        assert self.record
        return bytes(self.flash[: self.record[1]])

    def descriptor(self) -> p.ImageDescriptor | None:
        if not self.record:
            return None
        return p.parse_descriptor(self.image())

    def bootable(self) -> bool:
        if not self.record or self.bad:
            return False
        if p.crc32(self.image()) != self.record[2]:
            return False
        return self.confirmed or self.tries > 0


class FakeDevice:
    def __init__(self, key: bytes, serial: str = "WTTB00000000001", *, install: dict[int, bytes] | None = None) -> None:
        self.key = key
        self.serial = serial
        self.session = p.Session(key, role="device")
        self.deframer = p.Deframer()
        self.output: Callable[[bytes], None] | None = None
        self.on_reset: Callable[[], None] | None = None  # e.g. drop the link
        self.slots = {p.SLOT_A: Slot(), p.SLOT_B: Slot()}
        self.mode = 0  # 0 app, 1 bootloader
        self.running_slot = p.SLOT_A
        self.handoff_dfu = False
        self.boot_count = 0
        self.hello_n = 0
        self.authed = False
        self.bad_tags = 0
        self.locked = False
        self.cache: tuple[int, int, int, bytes] | None = None  # req type, seq, resp type, payload
        self.notif_seq = 0
        self.sub_status = False
        self.sub_can: list[p.CanSubscription] = []
        self.config = p.Config.defaults().to_bytes()
        self.staging = bytearray(self.config)
        self.status = p.Status(doors=p.Status.pack_doors(2, 2, 2, 2), state_l=4, state_r=4, supply_dv=128, temp_c=21, flags=0x01)
        self.log: list[p.LogRecord] = []
        self.log_seq = 100
        # black box: rolling from boot (state 3); arm = manual capture, freeze() = automatic trigger
        self.snapshot_state = 3
        self.snapshot_reason = 0
        self.snapshot_trigger_index = 0
        self.wakes = 1
        self.sleeps = 0
        self.silent_episodes = 0
        self.longest_silent_ms = 0
        self.stale_episodes = [0, 0, 0, 0]
        self.page_buf = bytearray(b"\xff" * p.PAGE_SIZE)
        self.page_no: int | None = None
        self.page_rx = 0
        # fault injection
        self.drop_after_data: int | None = None  # drop link after this many DATA frames
        self.data_seen = 0
        self.lose_data_frags: set[tuple[int, int]] = set()  # (page, frag) silently lost once
        self.counters = {"rx": 0, "bad_tag": 0, "executed": 0, "cached": 0}
        for slot, img in (install or {}).items():
            self.install(slot, img, confirmed=True)
        self._boot(reset_reason=1)

    # -------------------------------------------------------------- flash helpers

    def install(self, slot: int, image: bytes, confirmed: bool = True) -> None:
        s = self.slots[slot]
        s.erase_trailer()
        s.flash[:] = b"\xff" * p.MAX_IMAGE
        s.flash[: len(image)] = image
        other = self.slots[1 - slot]
        seq = (other.record[0] if other.record else 0) + 1
        s.record = (seq, len(image), p.crc32(image), p.image_tag(self.key, image))
        s.confirmed = confirmed

    def _keep_slot(self) -> int | None:
        boot = [i for i, s in self.slots.items() if s.bootable()]
        conf = [i for i in boot if self.slots[i].confirmed]
        pool = conf or boot
        if not pool:
            return None
        return max(pool, key=lambda i: self.slots[i].record[0])  # type: ignore[index]

    def target_slot(self) -> int:
        keep = self._keep_slot()
        return p.SLOT_A if keep is None else 1 - keep

    def _boot(self, reset_reason: int = 0) -> None:
        self.boot_count += 1
        self.status.uptime_s = 0
        self._end_session()
        self.page_no = None
        boot = [i for i, s in self.slots.items() if s.bootable()]
        if self.handoff_dfu or not boot:
            self.handoff_dfu = False
            self.mode = 1
            self.running_slot = p.SLOT_BOOTLOADER
            return
        best = max(boot, key=lambda i: self.slots[i].record[0])  # type: ignore[index]
        s = self.slots[best]
        if not s.confirmed:
            s.tries -= 1
        self.mode = 0
        self.running_slot = best
        d = s.descriptor()
        self.status.fw_version = d.version if d else 0
        self.status.flags = (self.status.flags & ~0x10) | (0x10 if not s.confirmed else 0)
        self._log(1, 0, reset_reason, self.status.fw_version)
        self._log(11, 0, 2, (180 << 16) | 12)  # WAKE from reset/boot: first frame 12 ms, first door 180 ms

    def _end_session(self) -> None:
        self.session.clear()
        self.authed = False
        self.cache = None
        self.sub_status = False
        self.sub_can = []
        self.staging = bytearray(self.config)

    def reset(self, reset_reason: int = 0) -> None:
        self.deframer.reset()
        self._boot(reset_reason)
        if self.on_reset:
            self.on_reset()

    def link_down(self) -> None:
        """Module reported +DISCONNECTED."""
        self._end_session()

    # -------------------------------------------------------------- I/O

    def _emit(self, data: bytes) -> None:
        if self.output:
            self.output(data)

    def _send(self, t: int, seq: int, payload: bytes, *, zero: bool = False) -> None:
        if zero:
            self._emit(p.wire(p.encode_raw(t, seq, payload, p.ZERO_TAG)))
        else:
            self._emit(self.session.encode(t, seq, payload))

    def notify(self, t: int, msg: p.Msg) -> None:
        if not self.authed:
            return
        self.notif_seq = (self.notif_seq + 1) & 0xFF
        self._send(t, self.notif_seq, msg.encode())

    def feed(self, data: bytes) -> None:
        for f in self.deframer.feed(data):
            self.counters["rx"] += 1
            self._handle(f)

    # -------------------------------------------------------------- dispatcher

    def _handle(self, f: p.Frame) -> None:
        if self.locked:
            self._send(MsgType.ERR, f.seq, p.Err(f.type, p.ErrCode.LOCKED).encode(), zero=True)
            return
        if f.type == MsgType.HELLO:
            try:
                req = p.HelloReq.decode(f.payload)
            except p.ProtocolError:
                return
            self._end_session()
            self.hello_n += 1
            dn = p.device_nonce(self.key, req.cn, self.hello_n, os.urandom(8) + struct.pack("<I", self.boot_count))
            d = self.slots[self.running_slot].descriptor() if self.mode == 0 else None
            resp = p.HelloResp.make(
                dn,
                self.serial,
                mode=self.mode,
                caps=(p.CAP_APP | p.CAP_CAN_SUBSCRIBE | p.CAP_CAN_SNAPSHOT | p.CAP_EVENT_LOG) if self.mode == 0 else p.CAP_DFU,
                fw_version=d.version if d else 0x000100,
                git=d.git if d else 0,
            )
            self.session.start(req.cn, dn)
            self._send(MsgType.HELLO | 0x80, f.seq, resp.encode(), zero=True)
            return
        try:
            if not self.session.established:
                raise p.AuthError("no session")
            self.session.accept(f)
        except p.AuthError:
            self.counters["bad_tag"] += 1
            self.bad_tags += 1
            if self.bad_tags >= 5:
                self.locked = True
                self._end_session()
            self._send(MsgType.ERR, f.seq, p.Err(f.type, p.ErrCode.AUTH).encode(), zero=True)
            return
        self.bad_tags = 0
        if f.type == MsgType.DATA:
            self._data(f.payload)
            return
        if f.type != MsgType.AUTH and not self.authed:
            self._send(MsgType.ERR, f.seq, p.Err(f.type, p.ErrCode.AUTH).encode())
            return
        if self.cache and self.cache[0] == f.type and self.cache[1] == f.seq:
            self.counters["cached"] += 1
            self._send(self.cache[2], f.seq, self.cache[3])
            return
        self.counters["executed"] += 1
        after: Callable[[], None] | None = None
        try:
            payload, after = self._dispatch(f.type, f.payload)
            rtype = f.type | 0x80
        except _Err as e:
            rtype, payload = MsgType.ERR, p.Err(f.type, e.code).encode()
        except p.ProtocolError:
            rtype, payload = MsgType.ERR, p.Err(f.type, p.ErrCode.BAD_ARG).encode()
        self.cache = (f.type, f.seq, rtype, payload)
        self._send(rtype, f.seq, payload)
        if after:
            after()

    def _dispatch(self, t: int, pl: bytes) -> tuple[bytes, Callable[[], None] | None]:
        app_only = {
            MsgType.STATUS, MsgType.MOVE, MsgType.STOP, MsgType.SET_MODE, MsgType.CFG_GET, MsgType.CFG_SET,
            MsgType.CFG_COMMIT, MsgType.LOG_READ, MsgType.BUS_HEALTH, MsgType.CAN_CENSUS, MsgType.CAN_SUBSCRIBE,
            MsgType.CAN_SNAPSHOT, MsgType.CONFIRM, MsgType.ENTER_DFU, MsgType.SUBSCRIBE_STATUS,
        }
        boot_only = {MsgType.DFU_INFO, MsgType.PAGE_CRCS, MsgType.PAGE_END, MsgType.FINISH, MsgType.BOOT}
        if t not in p.REQUESTS or (self.mode == 1 and t in app_only) or (self.mode == 0 and t in boot_only):
            raise _Err(p.ErrCode.UNSUPPORTED)
        req = p.decode_request(t, pl)
        h = getattr(self, f"_h_{MsgType(t).name.lower()}")
        return h(req)

    # -------------------------------------------------------------- common

    def _h_auth(self, _req: p.Msg):
        self.authed = True
        self.staging = bytearray(self.config)
        return p.Ok().encode(), None

    def _h_fw_info(self, _req: p.Msg):
        def info(s: Slot) -> p.SlotInfo:
            if not s.record or p.crc32(s.image()) != s.record[2]:
                return p.SlotInfo()
            d = s.descriptor()
            return p.SlotInfo(1, int(s.confirmed), s.tries, int(s.bad), s.record[0], d.version, d.git, s.record[1])

        fw = p.FwInfo(self.running_slot, 0x000100, info(self.slots[0]), info(self.slots[1]), 1, self.boot_count)
        return fw.encode(), None

    def _h_reboot(self, _req: p.Msg):
        return p.Ok().encode(), lambda: self.reset(0)

    # -------------------------------------------------------------- app

    def _h_status(self, _req: p.Msg):
        self.status.flags |= 0x40
        return self.status.encode(), None

    def _h_move(self, req: p.MoveReq):
        if req.side_mask == 0 or req.side_mask > 3 or req.dir not in (1, 2):
            raise _Err(p.ErrCode.BAD_ARG)
        if self.status.mode in (p.Mode.OBSERVE, p.Mode.DISABLED):
            raise _Err(p.ErrCode.STATE)
        st = p.MotorState.DEPLOYED if req.dir == 1 else p.MotorState.RETRACTED
        for bit, side in ((1, 0), (2, 1)):
            if req.side_mask & bit:
                setattr(self.status, "state_l" if side == 0 else "state_r", st)
                if req.dir == 1:
                    setattr(self.status, "runs_l" if side == 0 else "runs_r", getattr(self.status, "runs_l" if side == 0 else "runs_r") + 1)
                self._log(3, side, req.dir, 1)  # cause: command
                self._log(4, side, p.EndReason.TIMER, (1500 << 16) | 2600)
        return p.Ok().encode(), None

    def _h_stop(self, req: p.StopReq):
        return p.Ok().encode(), None

    def _h_set_mode(self, req: p.SetModeReq):
        if req.mode > 3:
            raise _Err(p.ErrCode.BAD_ARG)
        cfg = p.Config.from_bytes(self.config)
        cfg.mode = req.mode
        self.config = cfg.to_bytes()
        self.staging = bytearray(self.config)
        self.status.mode = req.mode
        self._log(7, 0, req.mode, 0)
        return p.Ok().encode(), None

    def _h_cfg_get(self, req: p.CfgGetReq):
        if req.length > 128 or req.offset + req.length > 256:
            raise _Err(p.ErrCode.BAD_ARG)
        return p.CfgGetResp(req.offset, self.config[req.offset : req.offset + req.length]).encode(), None

    def _h_cfg_set(self, req: p.CfgSetReq):
        if not 1 <= len(req.data) <= 128 or req.offset + len(req.data) > 256:
            raise _Err(p.ErrCode.BAD_ARG)
        self.staging[req.offset : req.offset + len(req.data)] = req.data
        return p.Ok().encode(), None

    def _h_cfg_commit(self, req: p.CfgCommitReq):
        reason = 0
        if req.action == 0:
            try:
                cfg = p.Config.from_bytes(bytes(self.staging))
            except p.ConfigError:
                reason = 1
            else:
                if cfg.validate():
                    reason = 2
                else:
                    self.config = bytes(self.staging)
                    self.status.mode = cfg.mode
        elif req.action == 2:
            self.config = p.Config.defaults().to_bytes()
            self.status.mode = 0
        elif req.action != 1:
            raise _Err(p.ErrCode.BAD_ARG)
        self.staging = bytearray(self.config)
        self._log(8, 0, reason, 0)
        return p.CfgCommitResp(0, reason).encode(), None

    def _log(self, t: int, side: int, a: int, b: int) -> None:
        rec = p.LogRecord(self.status.uptime_s, self.log_seq, t, side, a, b)
        self.log_seq += 1
        self.log.append(rec)
        self.log = self.log[-64:]
        self.status.log_head = self.log_seq
        self.notify(MsgType.EVT_EVENT, rec)

    def _h_log_read(self, req: p.LogReadReq):
        if req.max > 7:
            raise _Err(p.ErrCode.BAD_ARG)
        oldest = self.log[0].seq if self.log else self.log_seq
        start = max(req.from_seq, oldest)
        recs = [r for r in self.log if r.seq >= start][: req.max]
        return p.LogReadResp(self.log_seq, oldest, recs).encode(), None

    def _h_bus_health(self, _req: p.Msg):
        rules = [p.RuleHealth(40, 1, 0, 0) for _ in range(4)]
        h = p.BusHealth(0, 2600, 0, 0, 0, 0, 3, 123456, rules)
        h.wakes, h.sleeps, h.silent_episodes, h.longest_silent_ms = self.wakes, self.sleeps, self.silent_episodes, self.longest_silent_ms
        h.stale_episodes = list(self.stale_episodes)
        return h.encode(), None

    CENSUS = [(0x100 + i * 0x11, 1000 + i, 10 * (i + 1), 8, bytes([i] * 8)) for i in range(17)]

    def _h_can_census(self, req: p.CanCensusReq):
        ents = [p.CensusEntry(*e) for e in self.CENSUS[req.start : req.start + 7]]
        return p.CanCensusResp(len(self.CENSUS), req.start, ents).encode(), None

    def _h_can_subscribe(self, req: p.CanSubscribeReq):
        if len(req.entries) > 8:
            raise _Err(p.ErrCode.BAD_ARG)
        self.sub_can = req.entries

        def burst() -> None:
            recs = [p.CanRecord(10, e.id, bytes([1, 2, 3])) for e in self.sub_can]
            if recs:
                self.notify(MsgType.EVT_CAN_RECORDS, p.CanRecords(0, recs))

        return p.Ok().encode(), burst

    SNAP_FRAMES = 20

    def freeze(self, reason: int, trigger_index: int = 12) -> None:
        """Automatic black-box trigger (only from the rolling state), with its SNAPSHOT record."""
        if self.snapshot_state == 3:
            self.snapshot_state, self.snapshot_reason, self.snapshot_trigger_index = 2, reason, trigger_index
            self._log(13, 0, reason, trigger_index)

    def _snap_status(self) -> bytes:
        st = self.snapshot_state
        trig = st in (2, 4)
        return p.CanSnapshotState(
            st, self.SNAP_FRAMES if st else 0, self.snapshot_reason, self.snapshot_trigger_index if trig else 0, 1500 if trig else 0
        ).encode()

    def _h_can_snapshot(self, req: p.CanSnapshotReq):
        n = self.SNAP_FRAMES
        if req.op == p.SNAP_ARM:
            # instantly "done" with synthetic frames (manual: reason 0, trigger frame 0)
            self.snapshot_state, self.snapshot_reason, self.snapshot_trigger_index = 2, 0, 0
            return self._snap_status(), None
        if req.op == p.SNAP_STATUS:
            return self._snap_status(), None
        if req.op == p.SNAP_CLEAR:
            self.snapshot_state, self.snapshot_reason, self.snapshot_trigger_index = 3, 0, 0
            return self._snap_status(), None
        if req.op == p.SNAP_READ:
            if req.max > 8:
                raise _Err(p.ErrCode.BAD_ARG)
            recs = [p.SnapshotRecord(i * 5, 0x245, 5, bytes([i, 1, 0xAA, 0, 0, 0, 0, 0])) for i in range(req.index, min(n, req.index + req.max))]
            return p.CanSnapshotRead(req.index, recs).encode(), None
        raise _Err(p.ErrCode.BAD_ARG)

    def _h_confirm(self, _req: p.Msg):
        s = self.slots[self.running_slot]
        if not s.confirmed:
            s.confirmed = True
            self.status.flags &= ~0x10
            self._log(9, 0, 0, 0)
        return p.Ok().encode(), None

    def _h_enter_dfu(self, _req: p.Msg):
        def go() -> None:
            self.handoff_dfu = True
            self.reset(0)

        return p.Ok().encode(), go

    def _h_subscribe_status(self, req: p.SubscribeStatusReq):
        self.sub_status = bool(req.on)
        return p.Ok().encode(), (lambda: self.notify(MsgType.EVT_STATUS, self.status)) if req.on else None

    # -------------------------------------------------------------- bootloader

    def _h_dfu_info(self, _req: p.Msg):
        t = self.target_slot()
        return p.DfuInfo(t, SLOT_BASE[t], p.MAX_IMAGE, p.PAGE_SIZE).encode(), None

    def _h_page_crcs(self, req: p.PageCrcsReq):
        if not 1 <= req.count <= 32 or req.first + req.count > p.MAX_PAGES:
            raise _Err(p.ErrCode.BAD_ARG)
        fl = self.slots[self.target_slot()].flash
        crcs = [p.crc32(bytes(fl[i * 1024 : (i + 1) * 1024])) for i in range(req.first, req.first + req.count)]
        return p.PageCrcsResp(req.first, crcs).encode(), None

    def _data(self, pl: bytes) -> None:
        if self.mode != 1:
            return
        try:
            d = p.DataReq.decode(pl)
        except p.ProtocolError:
            return
        if d.page >= p.MAX_PAGES or d.frag >= 8:
            return
        self.data_seen += 1
        if (d.page, d.frag) in self.lose_data_frags:
            self.lose_data_frags.discard((d.page, d.frag))
        else:
            if self.page_no != d.page:
                self.page_no, self.page_rx = d.page, 0
                self.page_buf[:] = b"\xff" * p.PAGE_SIZE
            self.page_buf[d.frag * 128 : (d.frag + 1) * 128] = d.data
            self.page_rx |= 1 << d.frag
        if self.drop_after_data is not None and self.data_seen >= self.drop_after_data:
            self.drop_after_data = None
            self.page_no = None  # page buffer lost with the session
            self.link_down()
            if self.on_reset:
                self.on_reset()

    def _h_page_end(self, req: p.PageEndReq):
        if req.page >= p.MAX_PAGES:
            raise _Err(p.ErrCode.BAD_ARG)
        slot = self.slots[self.target_slot()]
        off = req.page * 1024
        if p.crc32(bytes(slot.flash[off : off + 1024])) == req.crc32:
            self.page_no = None
            return p.PageEndResp(req.page, 0, 0).encode(), None
        if self.page_no != req.page or self.page_rx != 0xFF:
            missing = 0xFF if self.page_no != req.page else (~self.page_rx) & 0xFF
            return p.PageEndResp(req.page, 1, missing).encode(), None
        if p.crc32(bytes(self.page_buf)) != req.crc32:
            self.page_no = None
            return p.PageEndResp(req.page, 2, 0).encode(), None
        if slot.record:
            slot.erase_trailer()
        slot.flash[off : off + 1024] = self.page_buf
        self.page_no = None
        return p.PageEndResp(req.page, 0, 0).encode(), None

    def _h_finish(self, req: p.FinishReq):
        t = self.target_slot()
        slot = self.slots[t]
        if not p.IMAGE_MIN_SIZE <= req.size <= p.MAX_IMAGE:
            return p.FinishResp(2).encode(), None
        img = bytes(slot.flash[: req.size])
        if not hmac.compare_digest(p.image_tag(self.key, img), req.tag):
            return p.FinishResp(1).encode(), None
        d = p.parse_descriptor(img)
        if not d.valid or d.hw_id != p.HW_ID or d.slot != t or d.size != req.size:
            return p.FinishResp(2).encode(), None
        sp, rv = struct.unpack_from("<II", img)
        if not (0x20000000 <= sp <= SRAM_TOP) or not (rv & 1) or not SLOT_BASE[t] <= rv < SLOT_BASE[t] + req.size:
            return p.FinishResp(3).encode(), None
        other = self.slots[1 - t]
        slot.erase_trailer()
        slot.record = ((other.record[0] if other.record else 0) + 1, req.size, p.crc32(img), req.tag)
        return p.FinishResp(0).encode(), None

    def _h_boot(self, _req: p.Msg):
        if not any(s.bootable() for s in self.slots.values()):
            raise _Err(p.ErrCode.STATE)
        return p.Ok().encode(), lambda: self.reset(0)


class _Err(Exception):
    def __init__(self, code: int) -> None:
        self.code = code


# ---------------------------------------------------------------------------- in-process link


class LoopbackTransport:
    """Transport connected straight to a FakeDevice, with BLE-like 20 B chunking (no real delay)."""

    def __init__(self, device: FakeDevice, *, drop_link_on_reset: bool = True, chunk: int = p.BLE_CHUNK) -> None:
        self.device = device
        self.drop_link_on_reset = drop_link_on_reset
        self.chunk = chunk
        self._connected = False
        self._rx: Callable[[bytes], None] | None = None
        self._on_disc: Callable[[], None] | None = None
        self.connects = 0
        self.refuse_connects = 0

    @property
    def is_connected(self) -> bool:
        return self._connected

    def set_receiver(self, cb: Callable[[bytes], None]) -> None:
        self._rx = cb

    def set_disconnect_callback(self, cb: Callable[[], None] | None) -> None:
        self._on_disc = cb

    async def connect(self) -> None:
        if self.refuse_connects > 0:
            self.refuse_connects -= 1
            raise ConnectionError("fake: connect refused")
        loop = asyncio.get_running_loop()
        self.device.output = lambda data: loop.call_soon(self._deliver, data)
        self.device.on_reset = self._device_reset
        self._connected = True
        self.connects += 1

    def _deliver(self, data: bytes) -> None:
        if self._connected and self._rx:
            self._rx(data)

    def _device_reset(self) -> None:
        if self.drop_link_on_reset:
            # after already-queued output (the response is sent before the reset)
            asyncio.get_running_loop().call_soon(self.drop)

    def drop(self) -> None:
        """Simulate the BLE link dropping."""
        if not self._connected:
            return
        self._connected = False
        self.device.link_down()
        if self._on_disc:
            asyncio.get_running_loop().call_soon(self._on_disc)

    async def disconnect(self) -> None:
        self._connected = False
        self.device.link_down()

    async def write(self, data: bytes) -> None:
        if not self._connected:
            raise ConnectionError("not connected")
        for i in range(0, len(data), self.chunk):
            if not self._connected:
                raise ConnectionError("link dropped")
            self.device.feed(data[i : i + self.chunk])
            await asyncio.sleep(0)


# ---------------------------------------------------------------------------- TCP server


async def serve(device: FakeDevice, host: str = "127.0.0.1", port: int = 7590) -> asyncio.base_events.Server:
    async def handle(reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
        device.output = writer.write
        device.on_reset = None
        try:
            while data := await reader.read(4096):
                device.feed(data)
        except OSError:
            pass
        finally:
            device.link_down()
            writer.close()

    return await asyncio.start_server(handle, host, port)


def main() -> None:
    ap = argparse.ArgumentParser(description="fake WT device on TCP (stand-in for fw/sim)")
    ap.add_argument("--key", required=True, help="device key, 32 hex chars")
    ap.add_argument("--serial", default="WTTB00000000001")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=7590)
    a = ap.parse_args()
    dev = FakeDevice(p.parse_key(a.key), a.serial, install={p.SLOT_A: make_test_image(p.SLOT_A, "0.1.0")})

    async def run() -> None:
        srv = await serve(dev, a.host, a.port)
        print(f"fake device {a.serial} on {a.host}:{a.port}")
        async with srv:
            await srv.serve_forever()

    asyncio.run(run())


if __name__ == "__main__":
    main()
