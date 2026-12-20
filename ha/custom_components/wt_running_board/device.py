"""Connection manager for one WT device, independent of Home Assistant.

Connects on demand, serialises operations, keeps the link for IDLE_DISCONNECT_S after the last one
and then disconnects (the BLE module accepts a single central).
"""

from __future__ import annotations

import asyncio
import contextlib
import logging
from collections import deque
from collections.abc import Awaitable, Callable
from dataclasses import dataclass, field
from typing import Any, TypeVar

from . import protocol as p
from .client import AuthFailed, ClientError, ConnectionLost, LockedError, OtaProgress, RequestTimeout, WTClient
from .const import CONNECT_TIMEOUT_S, IDLE_DISCONNECT_S, LOG_KEEP

_LOG = logging.getLogger(__name__)
T = TypeVar("T")


@dataclass
class WTData:
    status: p.Status | None = None
    fw_info: p.FwInfo | None = None
    hello: p.HelloResp | None = None
    bus_health: p.BusHealth | None = None
    # the newest event-log records (read incrementally) and the newest WAKE record seen
    events: deque[p.LogRecord] = field(default_factory=lambda: deque(maxlen=LOG_KEEP))
    last_wake: p.LogRecord | None = None
    extra: dict[str, Any] = field(default_factory=dict)


class WTDevice:
    def __init__(
        self,
        key: bytes,
        transport_factory: Callable[[], Any],
        *,
        idle_disconnect: float = IDLE_DISCONNECT_S,
        connect_timeout: float = CONNECT_TIMEOUT_S,
        client_kwargs: dict[str, Any] | None = None,
    ) -> None:
        self.key = key
        self._factory = transport_factory
        self.idle_disconnect = idle_disconnect
        self.connect_timeout = connect_timeout
        self._client_kwargs = client_kwargs or {}
        self.client: WTClient | None = None
        self.data = WTData()
        self.ota_progress: OtaProgress | None = None
        self.last_error: str | None = None
        self.connects = 0
        self._lock = asyncio.Lock()
        self._idle: asyncio.TimerHandle | None = None
        self._idle_task: asyncio.Task | None = None
        self._busy = False  # OTA: no idle disconnect
        self._fw_conn = -1
        self._log_next: int | None = None  # seq of the next log record to read

    @property
    def connected(self) -> bool:
        return bool(self.client and self.client.connected)

    async def _ensure(self) -> WTClient:
        if self.client is not None and self.client.connected:
            return self.client
        if self.client is not None:
            with contextlib.suppress(Exception):
                await self.client.close()
        client = WTClient(self._factory(), self.key, **self._client_kwargs)
        try:
            hello = await asyncio.wait_for(client.connect(), self.connect_timeout)
        except BaseException:
            with contextlib.suppress(Exception):
                await client.close()
            raise
        self.connects += 1
        self.client = client
        self.data.hello = hello
        return client

    async def run(self, fn: Callable[[WTClient], Awaitable[T]], *, retry: bool = True) -> T:
        """Run fn(client) with a connected, authenticated client."""
        async with self._lock:
            self._cancel_idle()
            try:
                for attempt in (0, 1):
                    try:
                        client = await self._ensure()
                        result = await fn(client)
                        self.last_error = None
                        return result
                    except (AuthFailed, LockedError) as e:
                        self.last_error = str(e)
                        await self._drop()
                        raise
                    except ClientError as e:
                        if not isinstance(e, (ConnectionLost, RequestTimeout)):
                            raise  # a device answer (ERR, config rejected, OTA failure): link is fine
                        err: BaseException = e
                    except Exception as e:  # transport/backend errors (bleak, OSError, timeouts)
                        err = e
                    self.last_error = str(err) or type(err).__name__
                    await self._drop()
                    if not retry or attempt:
                        raise ClientError(f"device not reachable: {self.last_error}") from err
                raise AssertionError("unreachable")
            finally:
                self._schedule_idle()

    async def poll(self) -> WTData:
        async def op(c: WTClient) -> WTData:
            if self.data.fw_info is None or self._fw_conn != self.connects:
                # once per connection: slots only change across resets, which end the connection
                self.data.fw_info = await c.fw_info()
                self._fw_conn = self.connects
            if self.data.fw_info.in_bootloader:
                self.data.status = None
            else:
                self.data.status = await c.status()
                self.data.bus_health = await c.bus_health()
                await self._read_log(c, self.data.status.log_head)
            return self.data

        return await self.run(op)

    async def _read_log(self, c: WTClient, head: int) -> None:
        """Read the records written since the last poll (at most the newest LOG_KEEP)."""
        if self._log_next is None or head < self._log_next:  # first poll, or the log was erased
            self._log_next = max(0, head - LOG_KEEP)
        if head <= self._log_next:
            return
        async for rec in c.log_iter(max(self._log_next, head - LOG_KEEP)):
            self.data.events.append(rec)
            if rec.type == 11 and (self.data.last_wake is None or rec.seq > self.data.last_wake.seq):
                self.data.last_wake = rec
            self._log_next = rec.seq + 1
        self._log_next = max(self._log_next, head)

    async def ota(self, images: dict[int, bytes], progress: Callable[[OtaProgress], None] | None = None) -> p.FwInfo:
        def report(pr: OtaProgress) -> None:
            self.ota_progress = pr
            if progress:
                progress(pr)

        self._busy = True
        try:
            fw = await self.run(lambda c: c.ota(images, report), retry=False)
            self.data.fw_info = fw
            return fw
        finally:
            self._busy = False
            self.ota_progress = None

    # ---------------------------------------------------------------- idle handling

    def _cancel_idle(self) -> None:
        if self._idle:
            self._idle.cancel()
            self._idle = None

    def _schedule_idle(self) -> None:
        self._cancel_idle()
        if self.idle_disconnect <= 0 or self._busy:
            return
        loop = asyncio.get_running_loop()
        self._idle = loop.call_later(self.idle_disconnect, self._idle_fire)

    def _idle_fire(self) -> None:
        self._idle = None
        if not self._lock.locked():
            self._idle_task = asyncio.get_running_loop().create_task(self.disconnect())

    async def _drop(self) -> None:
        if self.client is not None:
            with contextlib.suppress(Exception):
                await self.client.close()
        self.client = None

    async def disconnect(self) -> None:
        async with self._lock:
            self._cancel_idle()
            await self._drop()

    async def shutdown(self) -> None:
        self._cancel_idle()
        await self._drop()
