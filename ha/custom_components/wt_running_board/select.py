"""Operating mode select."""

from __future__ import annotations

from homeassistant.components.select import SelectEntity
from homeassistant.const import EntityCategory
from homeassistant.core import HomeAssistant
from homeassistant.helpers.entity_platform import AddEntitiesCallback

from . import WTConfigEntry
from .const import MODES
from .entity import WTEntity


async def async_setup_entry(hass: HomeAssistant, entry: WTConfigEntry, add: AddEntitiesCallback) -> None:
    add([WTModeSelect(entry.runtime_data, "mode")])


class WTModeSelect(WTEntity, SelectEntity):
    _attr_options = MODES
    _attr_entity_category = EntityCategory.CONFIG

    @property
    def current_option(self) -> str | None:
        s = self.status
        return MODES[s.mode] if s and s.mode < len(MODES) else None

    async def async_select_option(self, option: str) -> None:
        await self.coordinator.async_command(lambda c: c.set_mode(option))
