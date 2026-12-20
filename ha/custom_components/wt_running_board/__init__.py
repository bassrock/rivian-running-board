"""WT Running Board (open firmware) integration."""

from __future__ import annotations

from homeassistant.components import bluetooth
from homeassistant.config_entries import ConfigEntry
from homeassistant.const import CONF_ADDRESS, Platform
from homeassistant.core import HomeAssistant

from .ble_transport import HABleTransport
from .const import CONF_KEY, CONF_SERIAL
from .coordinator import WTCoordinator
from .device import WTDevice
from .protocol import parse_key

PLATFORMS = [Platform.BINARY_SENSOR, Platform.BUTTON, Platform.SELECT, Platform.SENSOR, Platform.UPDATE]

type WTConfigEntry = ConfigEntry[WTCoordinator]


def make_transport(hass: HomeAssistant, address: str, name: str | None):
    """Factory for the device transport (patched in tests)."""
    return HABleTransport(hass, address, name)


async def async_setup_entry(hass: HomeAssistant, entry: WTConfigEntry) -> bool:
    address: str = entry.data[CONF_ADDRESS]
    name = entry.data.get(CONF_SERIAL) or entry.title
    device = WTDevice(parse_key(entry.data[CONF_KEY]), lambda: make_transport(hass, address, name))
    coordinator = WTCoordinator(hass, entry, device, address)
    entry.runtime_data = coordinator
    # A sleeping truck is normal: do not fail setup, entities just stay unavailable until it wakes.
    await coordinator.async_refresh()
    entry.async_on_unload(
        bluetooth.async_register_callback(
            hass,
            coordinator.async_advertisement,
            bluetooth.BluetoothCallbackMatcher(address=address, connectable=True),
            bluetooth.BluetoothScanningMode.PASSIVE,
        )
    )
    await hass.config_entries.async_forward_entry_setups(entry, PLATFORMS)
    return True


async def async_unload_entry(hass: HomeAssistant, entry: WTConfigEntry) -> bool:
    ok = await hass.config_entries.async_unload_platforms(entry, PLATFORMS)
    if ok:
        await entry.runtime_data.device.shutdown()
    return ok
