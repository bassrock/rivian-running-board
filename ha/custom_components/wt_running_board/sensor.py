"""Board states, supply, temperature, fault and counters."""

from __future__ import annotations

from collections.abc import Callable
from dataclasses import dataclass
from typing import Any

from homeassistant.components.sensor import (
    SensorDeviceClass,
    SensorEntity,
    SensorEntityDescription,
    SensorStateClass,
)
from homeassistant.const import EntityCategory, UnitOfElectricPotential, UnitOfTemperature
from homeassistant.core import HomeAssistant
from homeassistant.helpers.entity_platform import AddEntitiesCallback

from . import WTConfigEntry
from .entity import WTEntity
from .protocol import Fault, MotorState, Status

STATES = [m.name.lower() for m in MotorState]
FAULTS = ["none", "left_weld", "left_rate", "right_weld", "right_rate", "both"]


def _fault(s: Status) -> str:
    parts = [f"{side}_{Fault(v).name.lower()}" for side, v in (("left", s.fault_l), ("right", s.fault_r)) if v in (1, 2)]
    if not parts:
        return "none"
    return parts[0] if len(parts) == 1 else "both"


def _state(v: int) -> str | None:
    try:
        return MotorState(v).name.lower()
    except ValueError:
        return None


@dataclass(frozen=True, kw_only=True)
class WTSensorDesc(SensorEntityDescription):
    value: Callable[[Status], Any]


DESCRIPTIONS = [
    WTSensorDesc(key="state_left", device_class=SensorDeviceClass.ENUM, options=STATES, value=lambda s: _state(s.state_l)),
    WTSensorDesc(key="state_right", device_class=SensorDeviceClass.ENUM, options=STATES, value=lambda s: _state(s.state_r)),
    WTSensorDesc(key="fault", device_class=SensorDeviceClass.ENUM, options=FAULTS, value=_fault),
    WTSensorDesc(
        key="supply_voltage",
        device_class=SensorDeviceClass.VOLTAGE,
        native_unit_of_measurement=UnitOfElectricPotential.VOLT,
        state_class=SensorStateClass.MEASUREMENT,
        suggested_display_precision=1,
        value=lambda s: s.supply_v,
    ),
    WTSensorDesc(
        key="temperature",
        device_class=SensorDeviceClass.TEMPERATURE,
        native_unit_of_measurement=UnitOfTemperature.CELSIUS,
        state_class=SensorStateClass.MEASUREMENT,
        entity_category=EntityCategory.DIAGNOSTIC,
        value=lambda s: s.temp_c,
    ),
    WTSensorDesc(
        key="runs_left",
        state_class=SensorStateClass.TOTAL_INCREASING,
        entity_category=EntityCategory.DIAGNOSTIC,
        value=lambda s: s.runs_l,
    ),
    WTSensorDesc(
        key="runs_right",
        state_class=SensorStateClass.TOTAL_INCREASING,
        entity_category=EntityCategory.DIAGNOSTIC,
        value=lambda s: s.runs_r,
    ),
    WTSensorDesc(
        key="can_fps",
        native_unit_of_measurement="frames/s",
        state_class=SensorStateClass.MEASUREMENT,
        entity_category=EntityCategory.DIAGNOSTIC,
        entity_registry_enabled_default=False,
        value=lambda s: s.can_fps,
    ),
]


async def async_setup_entry(hass: HomeAssistant, entry: WTConfigEntry, add: AddEntitiesCallback) -> None:
    add(WTSensor(entry.runtime_data, d) for d in DESCRIPTIONS)


class WTSensor(WTEntity, SensorEntity):
    entity_description: WTSensorDesc

    def __init__(self, coordinator, desc: WTSensorDesc) -> None:
        super().__init__(coordinator, desc.key)
        self.entity_description = desc

    @property
    def native_value(self) -> Any:
        s = self.status
        return self.entity_description.value(s) if s else None
