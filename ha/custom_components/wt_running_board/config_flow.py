"""Config flow: Bluetooth discovery (FFE0 / WTTB*) or manual pick, then the device key."""

from __future__ import annotations

import asyncio
import contextlib
import logging
from collections.abc import Mapping
from typing import Any

import voluptuous as vol

from homeassistant.components import bluetooth
from homeassistant.components.bluetooth import BluetoothServiceInfoBleak
from homeassistant.config_entries import ConfigFlow, ConfigFlowResult
from homeassistant.const import CONF_ADDRESS

from .client import AuthFailed, ClientError, LockedError, WTClient
from .const import CONF_KEY, CONF_SERIAL, CONNECT_TIMEOUT_S, DOMAIN
from .protocol import NAME_PREFIX, SERVICE_UUID, parse_key, parse_qr_payload

_LOG = logging.getLogger(__name__)


def _is_wt(info: BluetoothServiceInfoBleak) -> bool:
    name = info.name or ""
    return name.startswith(NAME_PREFIX) or (not name and SERVICE_UUID in [u.lower() for u in info.service_uuids])


def parse_key_input(text: str) -> tuple[bytes, str | None]:
    """Accept 32 hex chars or the provisioning QR text `wt1:<serial>:<hex>`."""
    text = text.strip()
    if text.startswith("wt1:"):
        serial, key = parse_qr_payload(text)
        return key, serial
    return parse_key(text), None


async def validate_device(hass, address: str, name: str, key: bytes) -> str:
    """Connect and authenticate once; returns the serial. Raises AuthFailed / ClientError."""
    from . import make_transport

    client = WTClient(make_transport(hass, address, name), key)
    try:
        hello = await asyncio.wait_for(client.connect(), CONNECT_TIMEOUT_S)
        return hello.serial
    finally:
        with contextlib.suppress(Exception):
            await client.close()


class WTConfigFlow(ConfigFlow, domain=DOMAIN):
    VERSION = 1

    def __init__(self) -> None:
        self._discovery: BluetoothServiceInfoBleak | None = None
        self._candidates: dict[str, str] = {}

    async def async_step_bluetooth(self, discovery_info: BluetoothServiceInfoBleak) -> ConfigFlowResult:
        await self.async_set_unique_id(discovery_info.address)
        self._abort_if_unique_id_configured()
        if not _is_wt(discovery_info):
            return self.async_abort(reason="not_supported")
        self._discovery = discovery_info
        self.context["title_placeholders"] = {"name": discovery_info.name or discovery_info.address}
        return await self.async_step_key()

    async def async_step_user(self, user_input: dict[str, Any] | None = None) -> ConfigFlowResult:
        if user_input is not None:
            address = user_input[CONF_ADDRESS]
            await self.async_set_unique_id(address, raise_on_progress=False)
            self._abort_if_unique_id_configured()
            self._discovery = bluetooth.async_last_service_info(self.hass, address, connectable=True)
            return await self._finish(address, self._candidates.get(address, address), user_input, "user")
        configured = self._async_current_ids(include_ignore=False)
        for info in bluetooth.async_discovered_service_info(self.hass, connectable=True):
            if info.address not in configured and _is_wt(info):
                self._candidates[info.address] = info.name or info.address
        if not self._candidates:
            return self.async_abort(reason="no_devices_found")
        schema = vol.Schema(
            {
                vol.Required(CONF_ADDRESS): vol.In({a: f"{n} ({a})" for a, n in self._candidates.items()}),
                vol.Required(CONF_KEY): str,
            }
        )
        return self.async_show_form(step_id="user", data_schema=schema)

    async def async_step_key(self, user_input: dict[str, Any] | None = None) -> ConfigFlowResult:
        assert self._discovery is not None
        if user_input is not None:
            return await self._finish(self._discovery.address, self._discovery.name, user_input, "key")
        return self._key_form("key", {})

    def _key_form(self, step_id: str, errors: dict[str, str]) -> ConfigFlowResult:
        name = self._discovery.name if self._discovery else ""
        return self.async_show_form(
            step_id=step_id,
            data_schema=vol.Schema({vol.Required(CONF_KEY): str}),
            errors=errors,
            description_placeholders={"name": name or ""},
        )

    async def _finish(self, address: str, name: str, user_input: dict[str, Any], step_id: str) -> ConfigFlowResult:
        errors: dict[str, str] = {}
        try:
            key, qr_serial = parse_key_input(user_input[CONF_KEY])
        except ValueError:
            errors[CONF_KEY] = "invalid_key"
        else:
            try:
                serial = await validate_device(self.hass, address, name, key)
            except AuthFailed:
                errors["base"] = "invalid_auth"
            except LockedError:
                errors["base"] = "locked"
            except (ClientError, asyncio.TimeoutError, OSError) as e:
                _LOG.debug("validation failed: %s", e)
                errors["base"] = "cannot_connect"
            except Exception:  # bleak backends raise many types
                _LOG.exception("unexpected error validating %s", address)
                errors["base"] = "cannot_connect"
            else:
                if qr_serial and qr_serial != serial:
                    errors[CONF_KEY] = "wrong_device"
                else:
                    return self.async_create_entry(
                        title=serial, data={CONF_ADDRESS: address, CONF_KEY: key.hex(), CONF_SERIAL: serial}
                    )
        if step_id == "user":
            schema = vol.Schema(
                {
                    vol.Required(CONF_ADDRESS, default=address): vol.In(
                        {a: f"{n} ({a})" for a, n in self._candidates.items()} or {address: address}
                    ),
                    vol.Required(CONF_KEY): str,
                }
            )
            return self.async_show_form(step_id="user", data_schema=schema, errors=errors)
        return self._key_form(step_id, errors)

    # ------------------------------------------------------------------ reauth

    async def async_step_reauth(self, entry_data: Mapping[str, Any]) -> ConfigFlowResult:
        return await self.async_step_reauth_confirm()

    async def async_step_reauth_confirm(self, user_input: dict[str, Any] | None = None) -> ConfigFlowResult:
        entry = self._get_reauth_entry()
        errors: dict[str, str] = {}
        if user_input is not None:
            try:
                key, _ = parse_key_input(user_input[CONF_KEY])
            except ValueError:
                errors[CONF_KEY] = "invalid_key"
            else:
                try:
                    await validate_device(self.hass, entry.data[CONF_ADDRESS], entry.title, key)
                except AuthFailed:
                    errors["base"] = "invalid_auth"
                except LockedError:
                    errors["base"] = "locked"
                except Exception as e:  # noqa: BLE001
                    _LOG.debug("reauth validation failed: %s", e)
                    errors["base"] = "cannot_connect"
                else:
                    return self.async_update_reload_and_abort(entry, data_updates={CONF_KEY: key.hex()})
        return self.async_show_form(
            step_id="reauth_confirm",
            data_schema=vol.Schema({vol.Required(CONF_KEY): str}),
            errors=errors,
            description_placeholders={"name": entry.title},
        )
