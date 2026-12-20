"""Firmware update entity and the `wt_running_board.ota` service."""

from __future__ import annotations

import logging
from pathlib import Path
from typing import Any

import voluptuous as vol

from homeassistant.components.update import UpdateEntity, UpdateEntityFeature
from homeassistant.core import HomeAssistant, callback
from homeassistant.exceptions import HomeAssistantError
from homeassistant.helpers import config_validation as cv, entity_platform
from homeassistant.helpers.entity_platform import AddEntitiesCallback

from . import WTConfigEntry
from .client import ClientError, OtaProgress, images_from_file
from .const import ATTR_BUNDLE_PATH, SERVICE_OTA
from .entity import WTEntity
from .protocol import ProtocolError, parse_descriptor, version_str

_LOG = logging.getLogger(__name__)

# Rough weight of each phase in the progress bar (transfer dominates).
_PHASE_PCT = {"connect": 1, "enter_dfu": 3, "compare": 5, "finish": 92, "boot": 94, "verify": 96, "confirm": 98, "done": 100}


async def async_setup_entry(hass: HomeAssistant, entry: WTConfigEntry, add: AddEntitiesCallback) -> None:
    add([WTFirmwareUpdate(entry.runtime_data, "firmware")])
    platform = entity_platform.async_get_current_platform()
    platform.async_register_entity_service(SERVICE_OTA, {vol.Required(ATTR_BUNDLE_PATH): cv.string}, "async_ota")


class WTFirmwareUpdate(WTEntity, UpdateEntity):
    _attr_supported_features = UpdateEntityFeature.INSTALL | UpdateEntityFeature.PROGRESS
    _attr_title = "WT running-board firmware"

    def __init__(self, coordinator, key: str) -> None:
        super().__init__(coordinator, key)
        self._images: dict[int, bytes] | None = None
        self._staged_version: str | None = None

    @property
    def available(self) -> bool:
        return self.coordinator.ota_running or (self.coordinator.last_update_success and self.coordinator.data is not None)

    @property
    def installed_version(self) -> str | None:
        data = self.coordinator.data
        fw = data.fw_info if data else None
        if fw and not fw.in_bootloader:
            return version_str(fw.slot(fw.running_slot).version)
        if data and data.hello and data.hello.mode == 0:
            return version_str(data.hello.fw_version)
        return None

    @property
    def latest_version(self) -> str | None:
        return self._staged_version or self.installed_version

    @property
    def extra_state_attributes(self) -> dict[str, Any]:
        fw = self.coordinator.data.fw_info if self.coordinator.data else None
        attrs: dict[str, Any] = {}
        if fw:
            attrs["running_slot"] = {0: "A", 1: "B", 0xFF: "bootloader"}.get(fw.running_slot)
            attrs["bootloader"] = fw.in_bootloader
        p = self.coordinator.device.ota_progress
        if p:
            attrs["ota_phase"] = p.phase
            if p.message:
                attrs["ota_message"] = p.message
        return attrs

    async def async_ota(self, bundle_path: str) -> None:
        """Service: load a release bundle (or slot image) from a path HA may read, and install it."""
        if not self.hass.config.is_allowed_path(bundle_path):
            raise HomeAssistantError(f"{bundle_path} is not in allowlist_external_dirs")
        try:
            data = await self.hass.async_add_executor_job(Path(bundle_path).read_bytes)
            images = images_from_file(data)
        except (OSError, ProtocolError) as e:
            raise HomeAssistantError(f"cannot use {bundle_path}: {e}") from e
        self._images = images
        self._staged_version = version_str(parse_descriptor(next(iter(images.values()))).version)
        self.async_write_ha_state()
        await self.async_install(self._staged_version, False)

    async def async_install(self, version: str | None, backup: bool, **kwargs: Any) -> None:
        if not self._images:
            raise HomeAssistantError("no firmware loaded: call wt_running_board.ota with a bundle_path")
        coord = self.coordinator
        if coord.ota_running:
            raise HomeAssistantError("an update is already running")
        coord.ota_running = True
        self._attr_in_progress = True
        self._attr_update_percentage = 0
        self.async_write_ha_state()
        try:
            await coord.device.ota(self._images, self._on_progress)
        except ClientError as e:
            raise HomeAssistantError(f"firmware update failed: {e}") from e
        finally:
            coord.ota_running = False
            self._attr_in_progress = False
            self._attr_update_percentage = None
            self.async_write_ha_state()
        self._images = None
        self._staged_version = None
        await coord.async_request_refresh()

    @callback
    def _on_progress(self, pr: OtaProgress) -> None:
        if pr.phase == "transfer" and pr.total:
            pct = 5 + 87 * pr.fraction
        else:
            pct = _PHASE_PCT.get(pr.phase, self._attr_update_percentage or 0)
        self._attr_update_percentage = round(pct)
        _LOG.debug("OTA %s %s/%s %s", pr.phase, pr.done, pr.total, pr.message)
        self.async_write_ha_state()
