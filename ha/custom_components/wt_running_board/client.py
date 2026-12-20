# Vendored from tools/wtctl/wtctl/client.py by tools/sync_ha_protocol.sh (repo rev cad2b52).
# Do not edit here: change the source and re-run the script.
"""High-level async client for the WT protocol v2.

Transport-agnostic: any object implementing `transport.Transport` works (bleak BLE, TCP to the
simulator, Home Assistant's bleak-retry-connector wrapper, an in-process fake). This module imports
only the standard library and `.protocol`, so it can be vendored next to protocol.py.
"""

from __future__ import annotations

import asyncio
import contextlib
import json
import logging
import os
import time
from collections.abc import AsyncIterator, Callable, Iterable
from dataclasses import dataclass
from pathlib import Path
from typing import Any

from . import protocol as p
from .protocol import Msg, MsgType

_LOG = logging.getLogger(__name__)

# --------------------------------------------------------------------------- errors


class ClientError(Exception):
    pass


class DeviceError(ClientError):
    """Device answered with a tagged ERR."""

    def __init__(self, err: p.Err) -> None:
        self.err = err
        try:
            req = MsgType(err.req_type).name
        except ValueError:
            req = f"0x{err.req_type:02x}"
        super().__init__(f"device error {err.name} for {req}")

    @property
    def code(self) -> int:
        return self.err.code


class LockedError(ClientError):
    """Device is in its 30 s bad-tag lockout (zero-tag ERR(LOCKED))."""


class AuthFailed(ClientError):
    """Device rejected our tags (zero-tag ERR(AUTH)): wrong key or lost session."""


class RequestTimeout(ClientError):
    pass


class ConnectionLost(ClientError):
    pass


class ConfigRejected(ClientError):
    def __init__(self, reason: int) -> None:
        self.reason = reason
        super().__init__(f"config rejected: {p.CFG_REASONS.get(reason, reason)}")


class OtaError(ClientError):
    pass


class _ZeroTagErr(Exception):
    def __init__(self, err: p.Err) -> None:
        self.err = err


# --------------------------------------------------------------------------- key store

CONFIG_DIR = Path(os.environ.get("WTCTL_CONFIG_DIR", Path.home() / ".config" / "wtctl"))


def devices_path() -> Path:
    return CONFIG_DIR / "devices.json"


def load_devices(path: Path | None = None) -> dict[str, dict[str, str]]:
    path = path or devices_path()
    try:
        return json.loads(path.read_text())
    except FileNotFoundError:
        return {}


def save_device(serial: str, key: bytes | str, address: str | None = None, path: Path | None = None) -> None:
    path = path or devices_path()
    devs = load_devices(path)
    k = key if isinstance(key, str) else key.hex()
    p.parse_key(k)
    ent = devs.get(serial, {})
    ent["key"] = k.lower()
    if address:
        ent["address"] = address
    ent.setdefault("address", None)
    ent.setdefault("hw_id", p.HW_ID)  # section 10 layout; unknown fields are kept
    devs[serial] = ent
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_suffix(".tmp")
    tmp.write_text(json.dumps(devs, indent=2, sort_keys=True) + "\n")
    os.chmod(tmp, 0o600)
    tmp.replace(path)


def lookup_key(serial_or_address: str, path: Path | None = None) -> bytes | None:
    devs = load_devices(path)
    needle = serial_or_address.lower()
    for serial, ent in devs.items():
        if serial.lower() == needle or str(ent.get("address") or "").lower() == needle:
            return p.parse_key(ent["key"])
    return None


# --------------------------------------------------------------------------- client


@dataclass
class OtaProgress:
    phase: str  # connect, enter_dfu, compare, transfer, finish, boot, verify, confirm, recover, done
    done: int = 0
    total: int = 0
    message: str = ""

    @property
    def fraction(self) -> float:
        return self.done / self.total if self.total else 0.0


ProgressCb = Callable[[OtaProgress], None]
Listener = Callable[[int, Msg], None]


class WTClient:
    """One authenticated session over one transport.

    `key` is the 16-byte device key; alternatively `key_lookup(serial)` is called with the serial from
    HELLO_R (HELLO is unauthenticated, so the key can be chosen after it).
    """

    def __init__(
        self,
        transport: Any,
        key: bytes | None = None,
        *,
        key_lookup: Callable[[str], bytes | None] | None = None,
        timeout_scale: float = 1.0,
        reset_wait: float = 1.0,
        reconnect_timeout: float = 60.0,
        keepalive_s: float = 15.0,
    ) -> None:
        if key is None and key_lookup is None:
            raise ValueError("need key or key_lookup")
        self.transport = transport
        self.key = key
        self.key_lookup = key_lookup
        self.timeout_scale = timeout_scale
        self.reset_wait = reset_wait
        self.reconnect_timeout = reconnect_timeout
        self.keepalive_s = keepalive_s
        self.session: p.Session | None = p.Session(key) if key else None
        self.deframer = p.Deframer()
        self.hello: p.HelloResp | None = None
        self.seq = int.from_bytes(os.urandom(1), "little")
        self.notif_seq: int | None = None
        self.rx_bad_tag = 0
        self._lock = asyncio.Lock()
        self._pending: tuple[int, int, asyncio.Future] | None = None
        self._listeners: list[Listener] = []
        self._need_resync = False
        self._last_tx = 0.0
        self._subscriptions: set[str] = set()
        self._can_subs: list[p.CanSubscription] = []
        self._keepalive_task: asyncio.Task | None = None
        transport.set_receiver(self._on_bytes)
        transport.set_disconnect_callback(self._on_disconnect)

    # ------------------------------------------------------------------ lifecycle

    @property
    def connected(self) -> bool:
        return bool(self.transport.is_connected) and bool(self.session and self.session.established)

    @property
    def in_bootloader(self) -> bool:
        """Hint from HELLO_R (unauthenticated). Use fw_info() for DFU decisions."""
        return bool(self.hello and self.hello.mode == 1)

    async def connect(self) -> p.HelloResp:
        await self.transport.connect()
        async with self._lock:
            return await self._handshake()

    async def close(self) -> None:
        self._subscriptions.clear()
        self._can_subs = []
        if self._keepalive_task:
            self._keepalive_task.cancel()
            with contextlib.suppress(asyncio.CancelledError):
                await self._keepalive_task
            self._keepalive_task = None
        await self.transport.disconnect()
        if self.session:
            self.session.clear()

    async def __aenter__(self) -> WTClient:
        await self.connect()
        return self

    async def __aexit__(self, *exc: Any) -> None:
        await self.close()

    def add_listener(self, cb: Listener) -> Callable[[], None]:
        """cb(type, decoded message) for every authenticated notification."""
        self._listeners.append(cb)
        return lambda: self._listeners.remove(cb) if cb in self._listeners else None

    # ------------------------------------------------------------------ rx path

    def _on_disconnect(self) -> None:
        if self.session:
            self.session.clear()
        self.deframer.reset()
        self._fail_pending(ConnectionLost("link dropped"))

    def _fail_pending(self, exc: BaseException) -> None:
        if self._pending and not self._pending[2].done():
            self._pending[2].set_exception(exc)

    def _on_bytes(self, data: bytes) -> None:
        for frame in self.deframer.feed(data):
            try:
                self._handle(frame)
            except Exception:  # never let a bad frame kill the transport callback
                _LOG.exception("error handling frame type 0x%02x", frame.type)

    def _handle(self, f: p.Frame) -> None:
        if f.zero_tag and f.type in (MsgType.ERR, MsgType.HELLO | 0x80):
            if f.type == MsgType.ERR:
                try:
                    err = p.Err.decode(f.payload)
                except p.ProtocolError:
                    return
                self._fail_pending(_ZeroTagErr(err))
            elif self._pending and self._pending[0] == MsgType.HELLO and self._pending[1] == f.seq:
                if not self._pending[2].done():
                    self._pending[2].set_result(f.payload)
            return
        if not (self.session and self.session.established):
            return
        try:
            self.session.accept(f)
        except p.AuthError:
            self.rx_bad_tag += 1
            return
        if self.session.lost > p.CTR_WINDOW:
            self._need_resync = True
        if p.is_notification(f.type):
            self.notif_seq = f.seq
            try:
                msg = p.decode_notification(f.type, f.payload)
            except p.ProtocolError as e:
                _LOG.debug("bad notification: %s", e)
                return
            for cb in list(self._listeners):
                try:
                    cb(f.type, msg)
                except Exception:
                    _LOG.exception("listener failed")
            return
        if not self._pending or self._pending[2].done():
            return
        req_type, seq, fut = self._pending
        if f.seq != seq:
            return
        if f.type == MsgType.ERR:
            try:
                err = p.Err.decode(f.payload)
            except p.ProtocolError:
                return
            if err.req_type == req_type:
                fut.set_exception(DeviceError(err))
        elif f.type == (req_type | 0x80):
            fut.set_result(f.payload)

    # ------------------------------------------------------------------ tx path

    def _next_seq(self) -> int:
        self.seq = (self.seq + 1) & 0xFF
        return self.seq

    async def _send(self, data: bytes) -> None:
        if not self.transport.is_connected:
            raise ConnectionLost("not connected")
        self._last_tx = time.monotonic()
        try:
            await self.transport.write(data)
        except ConnectionLost:
            raise
        except Exception as e:
            raise ConnectionLost(f"write failed: {e}") from e

    async def _await_pending(self, timeout: float) -> bytes:
        assert self._pending is not None
        try:
            return await asyncio.wait_for(asyncio.shield(self._pending[2]), timeout * self.timeout_scale)
        except asyncio.TimeoutError:
            raise RequestTimeout() from None

    async def _handshake(self) -> p.HelloResp:
        """HELLO + AUTH (lock held). Retries HELLO with a fresh cn and seq each time."""
        self._need_resync = False
        last: Exception | None = None
        for _attempt in range(p.RETRIES + 1):
            cn = os.urandom(8)
            seq = self._next_seq()
            fut: asyncio.Future = asyncio.get_running_loop().create_future()
            self._pending = (MsgType.HELLO, seq, fut)
            try:
                raw = p.encode_raw(MsgType.HELLO, seq, p.HelloReq(cn).encode(), p.ZERO_TAG)
                await self._send(b"\x00" + p.wire(raw))
                payload = await self._await_pending(p.TIMEOUT_DEFAULT)
            except RequestTimeout as e:
                last = e
                continue
            except _ZeroTagErr as e:
                if e.err.code == p.ErrCode.LOCKED:
                    raise LockedError("device is locked out (5 bad tags); wait 30 s") from None
                last = AuthFailed(f"HELLO answered with {e.err.name}")
                continue
            finally:
                self._pending = None
            hello = p.HelloResp.decode(payload)
            if hello.proto_major != p.PROTO_MAJOR:
                raise ClientError(f"device speaks protocol {hello.proto_major}.{hello.proto_minor}, need 2.x")
            if self.session is None or self.key is None:
                key = self.key_lookup(hello.serial) if self.key_lookup else None
                if key is None:
                    raise ClientError(f"no key for {hello.serial} (wtctl keys add {hello.serial} <hex>)")
                self.key = key
                self.session = p.Session(key)
            self.session.start(cn, hello.dn)
            self.hello = hello
            try:
                # The response tag is verified in _handle; an unverifiable answer is dropped -> timeout.
                await self._xfer(MsgType.AUTH, b"")
            except RequestTimeout:
                self.session.clear()
                raise AuthFailed("AUTH not answered with a valid tag (wrong key?)") from None
            except _ZeroTagErr as e:
                self.session.clear()
                if e.err.code == p.ErrCode.LOCKED:
                    raise LockedError("device is locked out (5 bad tags); wait 30 s") from None
                raise AuthFailed("device rejected AUTH tag (wrong key?)") from None
            await self._restore_subscriptions()  # HELLO cleared them on the device
            return hello
        if isinstance(last, AuthFailed):
            raise last
        raise RequestTimeout("no HELLO response")

    async def _restore_subscriptions(self) -> None:
        if self.hello is None or self.hello.mode != 0:
            return
        try:
            if "status" in self._subscriptions:
                await self._xfer(MsgType.SUBSCRIBE_STATUS, p.SubscribeStatusReq(1).encode())
            if self._can_subs:
                await self._xfer(MsgType.CAN_SUBSCRIBE, p.CanSubscribeReq(self._can_subs).encode())
        except (ClientError, _ZeroTagErr) as e:
            _LOG.debug("could not restore subscriptions: %s", e)

    async def _xfer(self, t: int, payload: bytes, *, retries: int = p.RETRIES, timeout: float | None = None) -> bytes:
        """Send one request and wait for its response (lock held). Retransmits with the same seq."""
        assert self.session is not None
        seq = self._next_seq()
        tmo = timeout if timeout is not None else p.request_timeout(t)
        for _ in range(retries + 1):
            fut: asyncio.Future = asyncio.get_running_loop().create_future()
            self._pending = (t, seq, fut)
            try:
                await self._send(self.session.encode(t, seq, payload))
                return await self._await_pending(tmo)
            except RequestTimeout:
                continue
            finally:
                self._pending = None
        raise RequestTimeout(f"no response to {MsgType(t).name} after {retries + 1} tries")

    async def request_raw(self, t: int, payload: bytes = b"", *, resync: bool = True, timeout: float | None = None) -> bytes:
        async with self._lock:
            if not self.transport.is_connected:
                raise ConnectionLost("not connected")
            if self._need_resync or not (self.session and self.session.established):
                await self._handshake()
            try:
                return await self._xfer(t, payload, timeout=timeout)
            except (RequestTimeout, _ZeroTagErr) as e:
                if isinstance(e, _ZeroTagErr) and e.err.code == p.ErrCode.LOCKED:
                    raise LockedError("device is locked out") from None
                if not resync:
                    raise RequestTimeout(str(e)) from None
                _LOG.info("resync after %s", type(e).__name__)
                await self._handshake()
                try:
                    return await self._xfer(t, payload, timeout=timeout)
                except _ZeroTagErr as e2:
                    raise AuthFailed(f"device answered {e2.err.name}") from None

    async def request(self, t: int, msg: Msg | None = None, **kw: Any) -> Msg:
        msg = msg or p.Empty()
        payload = await self.request_raw(t, msg.encode(), **kw)
        return p.decode_response(t, payload, msg)

    async def send_nowait(self, t: int, msg: Msg) -> None:
        """Send a request that is never answered (DATA). Consumes a seq and a counter."""
        async with self._lock:
            if not (self.session and self.session.established):
                raise ConnectionLost("no session")
            await self._send(self.session.encode(t, self._next_seq(), msg.encode()))

    # ------------------------------------------------------------------ reconnect

    async def reconnect(self, *, wait: float | None = None) -> p.HelloResp:
        """After a device reset: wait, reconnect the link if it dropped, then HELLO/AUTH."""
        if self.session:
            self.session.clear()
        await asyncio.sleep(self.reset_wait if wait is None else wait)
        deadline = time.monotonic() + self.reconnect_timeout
        last: Exception | None = None
        while time.monotonic() < deadline:
            try:
                if not self.transport.is_connected:
                    await self.transport.connect()
                async with self._lock:
                    return await self._handshake()
            except LockedError:
                raise
            except Exception as e:  # transport errors vary by backend
                last = e
                _LOG.debug("reconnect: %s", e)
                if isinstance(e, (RequestTimeout, AuthFailed)) and self.transport.is_connected:
                    # link up but device silent (resetting) or stale: drop and retry
                    with contextlib.suppress(Exception):
                        await self.transport.disconnect()
                await asyncio.sleep(1.0)
        raise ConnectionLost(f"could not reconnect: {last}")

    # ------------------------------------------------------------------ keepalive

    def _ensure_keepalive(self) -> None:
        if self._keepalive_task is None or self._keepalive_task.done():
            self._keepalive_task = asyncio.create_task(self._keepalive())

    async def _keepalive(self) -> None:
        """Send a request at least every keepalive_s while subscriptions are active (device idles out at 60 s)."""
        while self._subscriptions:
            await asyncio.sleep(1.0)
            if time.monotonic() - self._last_tx >= self.keepalive_s and self.connected and not self._lock.locked():
                with contextlib.suppress(ClientError):
                    await self.request(MsgType.STATUS)

    # ------------------------------------------------------------------ app API

    async def fw_info(self) -> p.FwInfo:
        return await self.request(MsgType.FW_INFO)  # type: ignore[return-value]

    async def status(self) -> p.Status:
        return await self.request(MsgType.STATUS)  # type: ignore[return-value]

    async def move(self, side_mask: int, direction: int, force: bool = False) -> None:
        await self.request(MsgType.MOVE, p.MoveReq(side_mask, direction, int(force)))

    async def deploy(self, side_mask: int = p.SIDE_BOTH, force: bool = False) -> None:
        await self.move(side_mask, p.Direction.DEPLOY, force)

    async def retract(self, side_mask: int = p.SIDE_BOTH, force: bool = False) -> None:
        await self.move(side_mask, p.Direction.RETRACT, force)

    async def stop(self, side_mask: int = p.SIDE_BOTH) -> None:
        await self.request(MsgType.STOP, p.StopReq(side_mask))

    async def set_mode(self, mode: int | str) -> None:
        await self.request(MsgType.SET_MODE, p.SetModeReq(p.parse_mode(mode)))

    async def reboot(self) -> None:
        await self.request(MsgType.REBOOT)
        if self.session:
            self.session.clear()

    async def confirm(self, *, busy_retries: int = 15, busy_wait: float = 2.0) -> None:
        for _ in range(busy_retries):
            try:
                await self.request(MsgType.CONFIRM)
                return
            except DeviceError as e:
                if e.code != p.ErrCode.BUSY:
                    raise
                await asyncio.sleep(busy_wait)
        raise ClientError("CONFIRM: device stayed busy")

    async def enter_dfu(self) -> None:
        await self.request(MsgType.ENTER_DFU)
        if self.session:
            self.session.clear()

    async def subscribe_status(self, on: bool = True) -> None:
        await self.request(MsgType.SUBSCRIBE_STATUS, p.SubscribeStatusReq(int(on)))
        self._set_sub("status", on)

    def keep_alive(self, on: bool = True) -> None:
        """Keep the session open (periodic requests) e.g. while waiting for EVENT notifications."""
        self._set_sub("user", on)

    def _set_sub(self, name: str, on: bool) -> None:
        if on:
            self._subscriptions.add(name)
            self._ensure_keepalive()
        else:
            self._subscriptions.discard(name)

    # config
    async def config_read_raw(self) -> bytes:
        out = b""
        for off in (0, 128):
            r = await self.request(MsgType.CFG_GET, p.CfgGetReq(off, 128))
            assert isinstance(r, p.CfgGetResp)
            if r.offset != off or len(r.data) != 128:
                raise ClientError("CFG_GET returned an unexpected range")
            out += r.data
        return out

    async def config_get(self) -> p.Config:
        return p.Config.from_bytes(await self.config_read_raw())

    async def config_write(self, cfg: p.Config) -> p.Config:
        """Stage the whole blob (client computes the CRC), commit, and read back."""
        cfg.check()
        blob = cfg.to_bytes()
        for off, chunk in p.config_chunks(blob):
            await self.request(MsgType.CFG_SET, p.CfgSetReq(off, chunk))
        r = await self.request(MsgType.CFG_COMMIT, p.CfgCommitReq(p.CFG_COMMIT_WRITE))
        assert isinstance(r, p.CfgCommitResp)
        if r.reason != 0:
            raise ConfigRejected(r.reason)
        back = await self.config_read_raw()
        if back != blob:
            raise ClientError("config read-back differs from what was committed")
        return p.Config.from_bytes(back)

    async def config_set(self, changes: dict[str, Any]) -> p.Config:
        cfg = await self.config_get()
        for k, v in changes.items():
            cfg.set(k, v)
        return await self.config_write(cfg)

    async def config_defaults(self) -> p.Config:
        r = await self.request(MsgType.CFG_COMMIT, p.CfgCommitReq(p.CFG_COMMIT_DEFAULTS))
        assert isinstance(r, p.CfgCommitResp)
        if r.reason != 0:
            raise ConfigRejected(r.reason)
        return await self.config_get()

    # log
    async def log_read(self, from_seq: int = 0, max_n: int = 7) -> p.LogReadResp:
        return await self.request(MsgType.LOG_READ, p.LogReadReq(from_seq, max_n))  # type: ignore[return-value]

    async def log_iter(self, from_seq: int = 0) -> AsyncIterator[p.LogRecord]:
        """All records from `from_seq` (or the oldest) up to the current head."""
        nxt = from_seq
        while True:
            r = await self.log_read(nxt)
            for rec in r.records:
                yield rec
                nxt = rec.seq + 1
            if not r.records or nxt >= r.head:
                return

    # CAN
    async def bus_health(self) -> p.BusHealth:
        return await self.request(MsgType.BUS_HEALTH)  # type: ignore[return-value]

    async def can_census(self) -> list[p.CensusEntry]:
        out: list[p.CensusEntry] = []
        start = 0
        while True:
            r = await self.request(MsgType.CAN_CENSUS, p.CanCensusReq(start))
            assert isinstance(r, p.CanCensusResp)
            out += r.entries
            start = r.start + len(r.entries)
            if not r.entries or start >= r.total:
                return out

    async def can_subscribe(self, subs: Iterable[p.CanSubscription]) -> None:
        subs = list(subs)
        await self.request(MsgType.CAN_SUBSCRIBE, p.CanSubscribeReq(subs))
        self._can_subs = subs
        self._set_sub("can", bool(subs))

    async def can_snapshot_arm(self, trigger_id: int = 0xFFFF, pre: int = 0) -> p.CanSnapshotState:
        return await self.request(MsgType.CAN_SNAPSHOT, p.CanSnapshotReq(p.SNAP_ARM, trigger_id=trigger_id, pre=pre))  # type: ignore[return-value]

    async def can_snapshot_status(self) -> p.CanSnapshotState:
        return await self.request(MsgType.CAN_SNAPSHOT, p.CanSnapshotReq(p.SNAP_STATUS))  # type: ignore[return-value]

    async def can_snapshot_clear(self) -> p.CanSnapshotState:
        """Drop a frozen or manual capture: back to the rolling black box (op 3)."""
        return await self.request(MsgType.CAN_SNAPSHOT, p.CanSnapshotReq(p.SNAP_CLEAR))  # type: ignore[return-value]

    async def can_snapshot_read(self, st: p.CanSnapshotState | None = None) -> list[p.SnapshotRecord]:
        """All frames of the ring, oldest first (reading does not clear a frozen ring)."""
        if st is None:
            st = await self.can_snapshot_status()
        out: list[p.SnapshotRecord] = []
        idx = 0
        while idx < st.count:
            r = await self.request(MsgType.CAN_SNAPSHOT, p.CanSnapshotReq(p.SNAP_READ, index=idx, max=8))
            assert isinstance(r, p.CanSnapshotRead)
            if not r.records:
                break
            out += r.records
            idx = r.index + len(r.records)
        return out

    async def _timeline_section(self, index: int, section: int) -> tuple[p.WakeTimeline, list[p.TimelineEntry]]:
        r = await self.request(MsgType.WAKE_TIMELINE, p.WakeTimelineReq(index, 0, section))
        assert isinstance(r, p.WakeTimeline)
        ents = list(r.entries)
        while r.valid and r.entries and len(ents) < r.n:
            r2 = await self.request(MsgType.WAKE_TIMELINE, p.WakeTimelineReq(index, len(ents), section))
            assert isinstance(r2, p.WakeTimeline)
            if not r2.entries:
                break
            ents += r2.entries
        return r, ents

    async def wake_timeline(self, index: int = 0, raw: bool = False) -> p.WakeTimeline:
        """A recorded bus wake-up (0 latest, 1 previous), all entries (fw 1.0.5). With `raw` (fw 1.0.6, latest
        only) also the door frames with the decoder's verdict and the data changes on the watched IDs."""
        r, ents = await self._timeline_section(index, 0)
        r.entries = ents
        r.first = 0
        if raw and index == 0 and r.valid:
            _, df = await self._timeline_section(index, 1)
            _, ch = await self._timeline_section(index, 2)
            r.door_frames = [p.DoorFrameEntry.from_entry(e) for e in df]
            r.changes = ch
        return r

    # ------------------------------------------------------------------ OTA

    async def ota(
        self,
        images: dict[int, bytes],
        progress: ProgressCb | None = None,
        *,
        max_recoveries: int = 8,
        page_attempts: int = 5,
    ) -> p.FwInfo:
        """Full OTA flow of PROTOCOL_V2 section 8. `images` maps slot index -> image bytes.

        Resumable: any interruption reconnects and restarts from DFU_INFO; PAGE_CRCS skips finished
        pages. Returns the final FW_INFO (new image running and confirmed).
        """
        descs = {slot: p.check_image(img, slot=slot) for slot, img in images.items()}

        def report(phase: str, done: int = 0, total: int = 0, msg: str = "") -> None:
            if progress:
                progress(OtaProgress(phase, done, total, msg))

        recoveries = 0
        target: int | None = None
        booted = False
        while True:
            try:
                if not self.connected:
                    report("connect")
                    await self.reconnect(wait=0)
                fw = await self.fw_info()
                if not fw.in_bootloader:
                    running = self._running_new_image(fw, descs)
                    if running is not None and (target is None or running == target):
                        if fw.slot(running).confirmed and target is None:
                            report("done", 1, 1, "image already installed and confirmed")
                            return fw
                        break  # new image running: go confirm
                    if booted:
                        raise OtaError(
                            f"rollback: device runs slot {p.SLOT_NAMES.get(fw.running_slot)} "
                            f"{p.version_str(fw.slot(fw.running_slot).version)}, not the new image"
                        )
                    report("enter_dfu")
                    await self.enter_dfu()
                    await self.reconnect()
                    continue
                info = await self.request(MsgType.DFU_INFO)
                assert isinstance(info, p.DfuInfo)
                target = info.target_slot
                if target not in images:
                    raise OtaError(f"device wants an image for slot {p.SLOT_NAMES.get(target, target)}; not provided")
                image = images[target]
                if len(image) > info.max_image:
                    raise OtaError(f"image {len(image)} B exceeds device max {info.max_image}")
                pages = p.image_pages(image)
                report("compare", 0, len(pages))
                have: list[int] = []
                for first in range(0, len(pages), 32):
                    r = await self.request(MsgType.PAGE_CRCS, p.PageCrcsReq(first, min(32, len(pages) - first)))
                    assert isinstance(r, p.PageCrcsResp)
                    if r.first != first:
                        raise OtaError("PAGE_CRCS answered a different range")
                    have += r.crcs
                todo = [i for i, pg in enumerate(pages) if i >= len(have) or have[i] != p.crc32(pg)]
                done = len(pages) - len(todo)
                report("transfer", done, len(pages), f"{done} pages already present")
                for i in todo:
                    await self._send_page(i, pages[i], page_attempts)
                    done += 1
                    report("transfer", done, len(pages))
                report("finish")
                fr = await self.request(MsgType.FINISH, p.FinishReq(len(image), p.image_tag(self.key or b"", image)))
                assert isinstance(fr, p.FinishResp)
                if fr.status != 0:
                    raise OtaError(f"FINISH failed: {p.FINISH_STATUS.get(fr.status, fr.status)}")
                report("boot")
                booted = True
                try:
                    await self.request(MsgType.BOOT, resync=False)
                except (RequestTimeout, ConnectionLost):
                    pass  # reset may beat the response; FW_INFO below decides
                if self.session:
                    self.session.clear()
                report("verify")
                await self.reconnect()
            except (ConnectionLost, RequestTimeout, AuthFailed) as e:
                recoveries += 1
                if recoveries > max_recoveries:
                    raise OtaError(f"giving up after {max_recoveries} recoveries: {e}") from e
                report("recover", recoveries, max_recoveries, str(e))
                with contextlib.suppress(ConnectionLost):
                    await self.reconnect()
            except DeviceError as e:
                if e.code == p.ErrCode.UNSUPPORTED:
                    # mode changed under us (e.g. bootloader timed out into the app): re-evaluate
                    recoveries += 1
                    if recoveries > max_recoveries:
                        raise OtaError(str(e)) from e
                    continue
                raise OtaError(str(e)) from e

        report("confirm")
        await self.confirm()
        fw = await self.fw_info()
        if not fw.slot(fw.running_slot).confirmed:
            raise OtaError("CONFIRM sent but FW_INFO does not show the slot confirmed")
        report("done", 1, 1, f"running {p.version_str(fw.slot(fw.running_slot).version)} on slot {p.SLOT_NAMES[fw.running_slot]}")
        return fw

    @staticmethod
    def _running_new_image(fw: p.FwInfo, descs: dict[int, p.ImageDescriptor]) -> int | None:
        slot = fw.running_slot
        d = descs.get(slot)
        info = fw.slot(slot) if slot in (p.SLOT_A, p.SLOT_B) else None
        if d and info and info.valid and info.version == d.version and info.git == d.git:
            return slot
        return None

    async def _send_page(self, page_no: int, page: bytes, attempts: int) -> None:
        frags = p.page_frags(page)
        crc = p.crc32(page)
        missing = 0xFF
        for _ in range(attempts):
            for i in range(p.FRAGS_PER_PAGE):
                if missing & (1 << i):
                    await self.send_nowait(MsgType.DATA, p.DataReq(page_no, i, frags[i]))
            try:
                r = await self.request(MsgType.PAGE_END, p.PageEndReq(page_no, crc))
            except DeviceError as e:
                if e.code in (p.ErrCode.STATE, p.ErrCode.BUSY):
                    missing = 0xFF
                    continue
                raise
            assert isinstance(r, p.PageEndResp)
            if r.status == 0:
                return
            if r.status == 1:
                missing = r.missing or 0xFF
            elif r.status == 2:
                missing = 0xFF
            else:
                raise OtaError(f"page {page_no}: flash error (status {r.status})")
        raise OtaError(f"page {page_no} failed {attempts} times")


def images_from_file(data: bytes) -> dict[int, bytes]:
    """A release bundle zip -> both slots; a raw .bin -> the slot named in its descriptor."""
    if data[:2] == b"PK":
        return p.parse_bundle(data).images
    d = p.check_image(data)
    return {d.slot: data}
