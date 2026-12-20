"""Deploy / retract / stop buttons."""

from __future__ import annotations

from dataclasses import dataclass

from homeassistant.components.button import ButtonEntity, ButtonEntityDescription
from homeassistant.core import HomeAssistant
from homeassistant.helpers.entity_platform import AddEntitiesCallback

from . import WTConfigEntry
from .entity import WTEntity
from .protocol import SIDE_BOTH, SIDE_LEFT, SIDE_RIGHT, Direction


@dataclass(frozen=True, kw_only=True)
class WTButtonDesc(ButtonEntityDescription):
    side: int
    direction: int | None  # None = stop


DESCRIPTIONS = [
    WTButtonDesc(key=f"{action}_{name}", side=mask, direction=d)
    for action, d in (("deploy", Direction.DEPLOY), ("retract", Direction.RETRACT))
    for name, mask in (("left", SIDE_LEFT), ("right", SIDE_RIGHT), ("both", SIDE_BOTH))
] + [WTButtonDesc(key="stop", side=SIDE_BOTH, direction=None)]


async def async_setup_entry(hass: HomeAssistant, entry: WTConfigEntry, add: AddEntitiesCallback) -> None:
    add(WTButton(entry.runtime_data, d) for d in DESCRIPTIONS)


class WTButton(WTEntity, ButtonEntity):
    entity_description: WTButtonDesc

    def __init__(self, coordinator, desc: WTButtonDesc) -> None:
        super().__init__(coordinator, desc.key)
        self.entity_description = desc

    @property
    def available(self) -> bool:
        # Commands connect on demand, so buttons work even when the last poll missed the device.
        return not self.coordinator.ota_running

    async def async_press(self) -> None:
        d = self.entity_description
        if d.direction is None:
            await self.coordinator.async_command(lambda c: c.stop(d.side))
        else:
            await self.coordinator.async_command(lambda c: c.move(d.side, d.direction))
