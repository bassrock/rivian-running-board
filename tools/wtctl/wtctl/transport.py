"""Async byte transports for the WT protocol.

A transport moves raw bytes; framing lives in `protocol.Deframer` (used by the client).
Interface (duck-typed, see `Transport`):

    await t.connect(); await t.disconnect(); t.is_connected
    await t.write(data)            # paced as the link needs
    t.set_receiver(cb)             # cb(bytes) for every chunk received
    t.set_disconnect_callback(cb)  # cb() when the link drops unexpectedly
"""

from __future__ import annotations

import asyncio
import logging
import time
from collections.abc import Callable
from typing import Any, Protocol

from .protocol import BLE_CHUNK, BLE_GAP_S, CHAR_UUID, NAME_PREFIX, SERVICE_UUID

_LOG = logging.getLogger(__name__)

Receiver = Callable[[bytes], None]


class TransportError(Exception):
    pass


class Transport(Protocol):
    @property
    def is_connected(self) -> bool: ...

    async def connect(self) -> None: ...

    async def disconnect(self) -> None: ...

    async def write(self, data: bytes) -> None: ...

    def set_receiver(self, cb: Receiver) -> None: ...

    def set_disconnect_callback(self, cb: Callable[[], None] | None) -> None: ...


class BaseTransport:
    def __init__(self) -> None:
        self._rx: Receiver | None = None
        self._on_disc: Callable[[], None] | None = None
        self._closing = False

    def set_receiver(self, cb: Receiver) -> None:
        self._rx = cb

    def set_disconnect_callback(self, cb: Callable[[], None] | None) -> None:
        self._on_disc = cb

    def _deliver(self, data: bytes) -> None:
        if self._rx:
            self._rx(bytes(data))

    def _lost(self) -> None:
        if not self._closing and self._on_disc:
            self._on_disc()


class PacedWriter:
    """Splits writes into <=20 B chunks spaced >=30 ms apart (bench-measured limit)."""

    def __init__(self, send: Callable[[bytes], Any], chunk: int = BLE_CHUNK, gap: float = BLE_GAP_S) -> None:
        self._send = send
        self.chunk = chunk
        self.gap = gap
        self._last = 0.0
        self._lock = asyncio.Lock()

    async def write(self, data: bytes) -> None:
        async with self._lock:
            for i in range(0, len(data), self.chunk):
                wait = self._last + self.gap - time.monotonic()
                if wait > 0:
                    await asyncio.sleep(wait)
                r = self._send(data[i : i + self.chunk])
                if asyncio.iscoroutine(r):
                    await r
                self._last = time.monotonic()


class BleTransport(BaseTransport):
    """BLE via bleak: FFE1 write-without-response + notify.

    `target` is a MAC/UUID address string or a bleak BLEDevice.
    """

    def __init__(self, target: Any, *, connect_timeout: float = 20.0, gap: float = BLE_GAP_S) -> None:
        super().__init__()
        self._target = target
        self._client: Any = None
        self._timeout = connect_timeout
        self._writer = PacedWriter(self._send_chunk, gap=gap)

    @property
    def is_connected(self) -> bool:
        return bool(self._client and self._client.is_connected)

    async def connect(self) -> None:
        from bleak import BleakClient

        self._closing = False
        if self.is_connected:
            return
        last: Exception | None = None
        for attempt in range(3):
            try:
                self._client = BleakClient(
                    self._target, disconnected_callback=lambda _c: self._lost(), timeout=self._timeout
                )
                await self._client.connect()
                await self._client.start_notify(CHAR_UUID, lambda _h, d: self._deliver(bytes(d)))
                return
            except Exception as e:  # bleak raises a variety of backend errors
                last = e
                _LOG.debug("BLE connect attempt %d failed: %s", attempt + 1, e)
                await self._safe_disconnect()
                await asyncio.sleep(1.0 + attempt)
        raise TransportError(f"BLE connect failed: {last}")

    async def _safe_disconnect(self) -> None:
        if self._client is not None:
            try:
                await self._client.disconnect()
            except Exception:  # noqa: BLE001 - best effort
                pass

    async def disconnect(self) -> None:
        self._closing = True
        await self._safe_disconnect()
        self._client = None

    async def _send_chunk(self, chunk: bytes) -> None:
        if not self.is_connected:
            raise TransportError("not connected")
        await self._client.write_gatt_char(CHAR_UUID, chunk, response=False)

    async def write(self, data: bytes) -> None:
        await self._writer.write(data)


class TcpTransport(BaseTransport):
    """TCP byte stream, e.g. the host simulator (fw/sim) on localhost:7590.

    Pacing is off by default (the simulator has no ATT limit); pass pace=True to emulate BLE.
    """

    def __init__(self, host: str = "127.0.0.1", port: int = 7590, *, pace: bool = False) -> None:
        super().__init__()
        self.host, self.port = host, port
        self._reader: asyncio.StreamReader | None = None
        self._writer: asyncio.StreamWriter | None = None
        self._task: asyncio.Task | None = None
        self._paced = PacedWriter(self._raw_write) if pace else None

    @property
    def is_connected(self) -> bool:
        return self._writer is not None and not self._writer.is_closing()

    async def connect(self) -> None:
        self._closing = False
        if self.is_connected:
            return
        try:
            self._reader, self._writer = await asyncio.wait_for(asyncio.open_connection(self.host, self.port), 5)
        except (OSError, asyncio.TimeoutError) as e:
            raise TransportError(f"TCP connect to {self.host}:{self.port} failed: {e}") from None
        self._task = asyncio.create_task(self._read_loop())

    async def _read_loop(self) -> None:
        assert self._reader is not None
        try:
            while True:
                data = await self._reader.read(4096)
                if not data:
                    break
                self._deliver(data)
        except (OSError, asyncio.CancelledError):
            pass
        finally:
            w, self._writer = self._writer, None
            if w is not None:
                w.close()
                self._lost()

    async def disconnect(self) -> None:
        self._closing = True
        if self._writer is not None:
            self._writer.close()
            try:
                await self._writer.wait_closed()
            except OSError:
                pass
        self._writer = None
        if self._task:
            self._task.cancel()
            try:
                await self._task
            except asyncio.CancelledError:
                pass
            self._task = None

    def _raw_write(self, data: bytes) -> None:
        if self._writer is None:
            raise TransportError("not connected")
        self._writer.write(data)

    async def write(self, data: bytes) -> None:
        if self._paced:
            await self._paced.write(data)
        else:
            self._raw_write(data)
        if self._writer is not None:
            await self._writer.drain()


async def scan(timeout: float = 5.0) -> list[tuple[str, str, int | None]]:
    """Return [(address, name, rssi)] of devices advertising FFE0 or a WTTB name."""
    from bleak import BleakScanner

    found = await BleakScanner.discover(timeout=timeout, return_adv=True)
    out = []
    for addr, (dev, adv) in found.items():
        name = adv.local_name or dev.name or ""
        uuids = [u.lower() for u in (adv.service_uuids or [])]
        if name.startswith(NAME_PREFIX) or SERVICE_UUID in uuids:
            out.append((addr, name, adv.rssi))
    return sorted(out, key=lambda x: -(x[2] or -999))


async def find_device(name_or_address: str, timeout: float = 10.0) -> Any:
    """Find a BLEDevice by advertised name (serial) or address."""
    from bleak import BleakScanner

    target = name_or_address.lower()

    def match(dev: Any, adv: Any) -> bool:
        return dev.address.lower() == target or (adv.local_name or dev.name or "").lower() == target

    dev = await BleakScanner.find_device_by_filter(match, timeout=timeout)
    if dev is None:
        raise TransportError(f"device {name_or_address} not found")
    return dev
