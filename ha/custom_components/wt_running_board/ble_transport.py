"""BLE transport over Home Assistant's bluetooth stack (local adapters and ESPHome proxies)."""

from __future__ import annotations

import asyncio
import logging
import time
from collections.abc import Callable
from typing import Any

from bleak_retry_connector import BleakClientWithServiceCache, establish_connection

from homeassistant.components import bluetooth
from homeassistant.core import HomeAssistant

from .client import ConnectionLost
from .protocol import BLE_CHUNK, BLE_GAP_S, CHAR_UUID

_LOG = logging.getLogger(__name__)


class HABleTransport:
    """FFE1 write-without-response (20 B, >= 30 ms apart) + notify, via bleak-retry-connector.

    The BLEDevice is resolved at every connect, so HA picks whichever adapter or active proxy currently
    has the best signal and a free connection slot.
    """

    def __init__(self, hass: HomeAssistant, address: str, name: str | None = None) -> None:
        self.hass = hass
        self.address = address
        self.name = name or address
        self._client: Any = None
        self._rx: Callable[[bytes], None] | None = None
        self._on_disc: Callable[[], None] | None = None
        self._closing = False
        self._last = 0.0
        self._wlock = asyncio.Lock()

    @property
    def is_connected(self) -> bool:
        return bool(self._client and self._client.is_connected)

    def set_receiver(self, cb: Callable[[bytes], None]) -> None:
        self._rx = cb

    def set_disconnect_callback(self, cb: Callable[[], None] | None) -> None:
        self._on_disc = cb

    async def connect(self) -> None:
        self._closing = False
        if self.is_connected:
            return
        dev = bluetooth.async_ble_device_from_address(self.hass, self.address, connectable=True)
        if dev is None:
            raise ConnectionLost(f"{self.name} is not in range of a connectable adapter or proxy")
        self._client = await establish_connection(
            BleakClientWithServiceCache,
            dev,
            self.name,
            disconnected_callback=self._disconnected,
            max_attempts=3,
            ble_device_callback=lambda: bluetooth.async_ble_device_from_address(self.hass, self.address, connectable=True) or dev,
        )
        await self._client.start_notify(CHAR_UUID, self._notify)

    def _notify(self, _handle: Any, data: bytearray) -> None:
        if self._rx:
            self._rx(bytes(data))

    def _disconnected(self, _client: Any) -> None:
        _LOG.debug("%s: disconnected", self.name)
        if not self._closing and self._on_disc:
            self._on_disc()

    async def disconnect(self) -> None:
        self._closing = True
        client, self._client = self._client, None
        if client is not None:
            try:
                await client.disconnect()
            except Exception as e:  # noqa: BLE001 - best effort
                _LOG.debug("%s: disconnect: %s", self.name, e)

    async def write(self, data: bytes) -> None:
        async with self._wlock:
            for i in range(0, len(data), BLE_CHUNK):
                wait = self._last + BLE_GAP_S - time.monotonic()
                if wait > 0:
                    await asyncio.sleep(wait)
                if not self.is_connected:
                    raise ConnectionLost("not connected")
                await self._client.write_gatt_char(CHAR_UUID, data[i : i + BLE_CHUNK], response=False)
                self._last = time.monotonic()
