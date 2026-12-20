"""Diagnostics (key redacted)."""

from __future__ import annotations

import contextlib
from typing import Any

from homeassistant.components.diagnostics import async_redact_data
from homeassistant.core import HomeAssistant

from . import WTConfigEntry
from .const import CONF_KEY

TO_REDACT = {CONF_KEY}


def _event(r) -> dict[str, Any]:
    return r.to_dict() | {"type_name": r.type_name, "text": r.describe()} | r.details()


async def async_get_config_entry_diagnostics(hass: HomeAssistant, entry: WTConfigEntry) -> dict[str, Any]:
    coord = entry.runtime_data
    dev = coord.device
    data = dev.data
    client = dev.client
    snapshot = None
    if coord.reachable() and not coord.ota_running and data.status is not None:
        # CAN black-box state (frozen after a CAN-silent move, a stale door rule while deployed, ...)
        with contextlib.suppress(Exception):
            snapshot = (await dev.run(lambda c: c.can_snapshot_status(), retry=False)).to_dict()
    return {
        "entry": async_redact_data(dict(entry.data), TO_REDACT),
        "reachable": coord.reachable(),
        "connected": dev.connected,
        "connects": dev.connects,
        "last_error": dev.last_error,
        "last_update_success": coord.last_update_success,
        "hello": data.hello.to_dict() if data.hello else None,
        "fw_info": data.fw_info.to_dict() if data.fw_info else None,
        "status": data.status.to_dict() if data.status else None,
        "bus_health": data.bus_health.to_dict() if data.bus_health else None,
        "can_snapshot": snapshot,
        "last_wake": _event(data.last_wake) if data.last_wake else None,
        "events": [_event(r) for r in data.events],
        "link": {
            "rx_frames": client.deframer.good,
            "rx_bad_frames": client.deframer.bad,
            "rx_bad_tags": client.rx_bad_tag,
            "lost_device_frames": client.session.lost if client.session else None,
        }
        if client
        else None,
    }
