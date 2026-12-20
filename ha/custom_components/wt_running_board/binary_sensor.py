"""Doors, boards and CAN link."""

from __future__ import annotations

from collections.abc import Callable
from dataclasses import dataclass

from homeassistant.components.binary_sensor import (
    BinarySensorDeviceClass,
    BinarySensorEntity,
    BinarySensorEntityDescription,
)
from homeassistant.const import EntityCategory
from homeassistant.core import HomeAssistant
from homeassistant.helpers.entity_platform import AddEntitiesCallback

from . import WTConfigEntry
from .entity import WTEntity
from .protocol import MotorState, Status


@dataclass(frozen=True, kw_only=True)
class WTBinaryDesc(BinarySensorEntityDescription):
    value: Callable[[Status], bool | None]


DESCRIPTIONS = [
    *(
        WTBinaryDesc(key=f"door_{n.lower()}", device_class=BinarySensorDeviceClass.DOOR, value=lambda s, i=i: s.door_open(i))
        for i, n in enumerate(("FL", "FR", "RL", "RR"))
    ),
    WTBinaryDesc(key="deployed_left", value=lambda s: s.state_l == MotorState.DEPLOYED),
    WTBinaryDesc(key="deployed_right", value=lambda s: s.state_r == MotorState.DEPLOYED),
    WTBinaryDesc(
        key="can_alive",
        device_class=BinarySensorDeviceClass.CONNECTIVITY,
        entity_category=EntityCategory.DIAGNOSTIC,
        value=lambda s: s.can_alive,
    ),
    WTBinaryDesc(
        key="image_unconfirmed",
        device_class=BinarySensorDeviceClass.PROBLEM,
        entity_category=EntityCategory.DIAGNOSTIC,
        value=lambda s: s.image_unconfirmed,
    ),
]


async def async_setup_entry(hass: HomeAssistant, entry: WTConfigEntry, add: AddEntitiesCallback) -> None:
    add(WTBinarySensor(entry.runtime_data, d) for d in DESCRIPTIONS)


class WTBinarySensor(WTEntity, BinarySensorEntity):
    entity_description: WTBinaryDesc

    def __init__(self, coordinator, desc: WTBinaryDesc) -> None:
        super().__init__(coordinator, desc.key)
        self.entity_description = desc

    @property
    def is_on(self) -> bool | None:
        s = self.status
        return self.entity_description.value(s) if s else None
