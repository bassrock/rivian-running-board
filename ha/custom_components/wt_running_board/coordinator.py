"""Polling coordinator: STATUS every 30 s while the device is reachable."""

from __future__ import annotations

import logging
from collections.abc import Awaitable, Callable
from typing import Any, TypeVar

from homeassistant.components import bluetooth
from homeassistant.config_entries import ConfigEntry
from homeassistant.core import HomeAssistant, callback
from homeassistant.exceptions import ConfigEntryAuthFailed, HomeAssistantError
from homeassistant.helpers.update_coordinator import DataUpdateCoordinator, UpdateFailed

from .client import AuthFailed, ClientError, LockedError, WTClient
from .const import DOMAIN, POLL_INTERVAL
from .device import WTData, WTDevice

_LOG = logging.getLogger(__name__)
T = TypeVar("T")


class WTCoordinator(DataUpdateCoordinator[WTData]):
    config_entry: ConfigEntry

    def __init__(self, hass: HomeAssistant, entry: ConfigEntry, device: WTDevice, address: str) -> None:
        super().__init__(hass, _LOG, config_entry=entry, name=f"{DOMAIN} {address}", update_interval=POLL_INTERVAL)
        self.device = device
        self.address = address
        self.ota_running = False

    def reachable(self) -> bool:
        """True while some adapter or proxy that can connect hears the device (it is awake)."""
        return bluetooth.async_address_present(self.hass, self.address, connectable=True)

    async def _async_update_data(self) -> WTData:
        if self.ota_running:
            return self.device.data  # the OTA owns the link
        if not self.device.connected and not self.reachable():
            raise UpdateFailed("device not advertising (asleep or out of range)")
        try:
            return await self.device.poll()
        except AuthFailed as e:
            raise ConfigEntryAuthFailed(str(e)) from e
        except LockedError as e:
            raise UpdateFailed("device is in its 30 s bad-key lockout") from e
        except ClientError as e:
            raise UpdateFailed(str(e)) from e

    async def async_command(self, fn: Callable[[WTClient], Awaitable[T]]) -> T:
        """Run a command for an entity; refresh afterwards."""
        if self.ota_running:
            raise HomeAssistantError("firmware update in progress")
        try:
            result = await self.device.run(fn)
        except AuthFailed as e:
            self.config_entry.async_start_reauth(self.hass)
            raise HomeAssistantError(f"authentication failed: {e}") from e
        except ClientError as e:
            raise HomeAssistantError(str(e)) from e
        await self.async_refresh()  # immediate (not debounced): show the command's effect
        return result

    @callback
    def async_advertisement(self, _info: Any, _change: Any) -> None:
        """The device advertised: refresh soon if our last poll failed (it just woke up)."""
        if not self.last_update_success and not self.ota_running:
            self.hass.async_create_task(self.async_request_refresh())
