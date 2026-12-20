"""Diagnostics (key redacted)."""

from __future__ import annotations

from typing import Any

from homeassistant.components.diagnostics import async_redact_data
from homeassistant.core import HomeAssistant

from . import WTConfigEntry
from .const import CONF_KEY

TO_REDACT = {CONF_KEY}


async def async_get_config_entry_diagnostics(hass: HomeAssistant, entry: WTConfigEntry) -> dict[str, Any]:
    coord = entry.runtime_data
    dev = coord.device
    data = dev.data
    client = dev.client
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
        "link": {
            "rx_frames": client.deframer.good,
            "rx_bad_frames": client.deframer.bad,
            "rx_bad_tags": client.rx_bad_tag,
            "lost_device_frames": client.session.lost if client.session else None,
        }
        if client
        else None,
    }
