"""Base entity."""

from __future__ import annotations

from homeassistant.helpers.device_registry import CONNECTION_BLUETOOTH, DeviceInfo
from homeassistant.helpers.update_coordinator import CoordinatorEntity

from .const import CONF_SERIAL, DOMAIN
from .coordinator import WTCoordinator
from .protocol import version_str


class WTEntity(CoordinatorEntity[WTCoordinator]):
    _attr_has_entity_name = True

    def __init__(self, coordinator: WTCoordinator, key: str) -> None:
        super().__init__(coordinator)
        entry = coordinator.config_entry
        serial = entry.data.get(CONF_SERIAL) or entry.title
        self._attr_unique_id = f"{coordinator.address}_{key}"
        self._attr_translation_key = key
        hello = coordinator.device.data.hello
        self._attr_device_info = DeviceInfo(
            identifiers={(DOMAIN, coordinator.address)},
            connections={(CONNECTION_BLUETOOTH, coordinator.address)},
            name=f"Running board {serial}",
            manufacturer="WT (open firmware)",
            model="WT1075N",
            serial_number=serial,
            sw_version=version_str(hello.fw_version) if hello else None,
        )

    @property
    def status(self):
        data = self.coordinator.data
        return data.status if data else None

    @property
    def available(self) -> bool:
        return super().available and self.status is not None
