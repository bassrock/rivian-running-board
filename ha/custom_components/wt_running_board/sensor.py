"""Board states, supply, temperature, fault, counters and sleep/wake diagnostics."""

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
from homeassistant.const import EntityCategory, UnitOfElectricPotential, UnitOfTemperature, UnitOfTime
from homeassistant.core import HomeAssistant
from homeassistant.helpers.entity_platform import AddEntitiesCallback

from . import WTConfigEntry
from .device import WTData
from .entity import WTEntity
from .protocol import WAKE_SOURCES, Fault, MotorState, Status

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


    WTSensorDesc(
        key="adc_restarts",
        state_class=SensorStateClass.MEASUREMENT,
        entity_category=EntityCategory.DIAGNOSTIC,
        entity_registry_enabled_default=False,
        value=lambda s: s.adc_restarts,
    ),
]


def _health(attr: str) -> Callable[[WTData], Any]:
    return lambda d: getattr(d.bus_health, attr) if d.bus_health is not None else None


def _wake_attrs(d: WTData) -> dict[str, Any]:
    w = d.last_wake
    if w is None:
        return {}
    return {
        "source": WAKE_SOURCES.get(w.a, str(w.a)),
        "first_can_frame_ms": w.wake_frame_ms,
        "seq": w.seq,
        "uptime_s": w.time_s,
    }


def _health_attrs(d: WTData) -> dict[str, Any]:
    h = d.bus_health
    if h is None or not h.has_extension:
        return {}
    return {"longest_silent_ms": h.longest_silent_ms, "stale_episodes": h.stale_episodes, "sleeps": h.sleeps}


@dataclass(frozen=True, kw_only=True)
class WTDataSensorDesc(SensorEntityDescription):
    """A sensor fed from the poll's extra reads (BUS_HEALTH, event log) rather than STATUS."""

    value: Callable[[WTData], Any]
    attrs: Callable[[WTData], dict[str, Any]] | None = None


DATA_DESCRIPTIONS = [
    # ms from the last wake to the first valid door reading (the latency that decides whether a door opened
    # right after the truck woke can deploy the board); None = no valid door reading after that wake
    WTDataSensorDesc(
        key="last_wake_latency",
        device_class=SensorDeviceClass.DURATION,
        native_unit_of_measurement=UnitOfTime.MILLISECONDS,
        entity_category=EntityCategory.DIAGNOSTIC,
        value=lambda d: d.last_wake.wake_door_ms if d.last_wake else None,
        attrs=_wake_attrs,
    ),
    WTDataSensorDesc(
        key="silent_episodes",
        state_class=SensorStateClass.TOTAL_INCREASING,
        entity_category=EntityCategory.DIAGNOSTIC,
        value=_health("silent_episodes"),
        attrs=_health_attrs,
    ),
    WTDataSensorDesc(
        key="wakes",
        state_class=SensorStateClass.TOTAL_INCREASING,
        entity_category=EntityCategory.DIAGNOSTIC,
        value=_health("wakes"),
    ),
]


async def async_setup_entry(hass: HomeAssistant, entry: WTConfigEntry, add: AddEntitiesCallback) -> None:
    coord = entry.runtime_data
    add([*(WTSensor(coord, d) for d in DESCRIPTIONS), *(WTDataSensor(coord, d) for d in DATA_DESCRIPTIONS)])


class WTSensor(WTEntity, SensorEntity):
    entity_description: WTSensorDesc

    def __init__(self, coordinator, desc: WTSensorDesc) -> None:
        super().__init__(coordinator, desc.key)
        self.entity_description = desc

    @property
    def native_value(self) -> Any:
        s = self.status
        return self.entity_description.value(s) if s else None


class WTDataSensor(WTEntity, SensorEntity):
    entity_description: WTDataSensorDesc

    def __init__(self, coordinator, desc: WTDataSensorDesc) -> None:
        super().__init__(coordinator, desc.key)
        self.entity_description = desc

    @property
    def native_value(self) -> Any:
        d = self.coordinator.data
        return self.entity_description.value(d) if d else None

    @property
    def extra_state_attributes(self) -> dict[str, Any] | None:
        d = self.coordinator.data
        if not d or self.entity_description.attrs is None:
            return None
        return self.entity_description.attrs(d) or None
