"""Config flow."""

import os
from unittest.mock import patch

from custom_components.wt_running_board.client import AuthFailed, ClientError
from custom_components.wt_running_board.const import CONF_KEY, CONF_SERIAL, DOMAIN
from homeassistant import config_entries
from homeassistant.const import CONF_ADDRESS
from homeassistant.data_entry_flow import FlowResultType

from .conftest import ADDRESS, SERIAL, service_info

VALIDATE = "custom_components.wt_running_board.config_flow.validate_device"


async def test_bluetooth_discovery_creates_entry(hass, enable_bluetooth):
    key = os.urandom(16)
    r = await hass.config_entries.flow.async_init(
        DOMAIN, context={"source": config_entries.SOURCE_BLUETOOTH}, data=service_info()
    )
    assert r["type"] is FlowResultType.FORM and r["step_id"] == "key"
    with patch(VALIDATE, return_value=SERIAL) as v:
        r = await hass.config_entries.flow.async_configure(r["flow_id"], {CONF_KEY: key.hex().upper()})
    assert r["type"] is FlowResultType.CREATE_ENTRY
    assert r["title"] == SERIAL
    assert r["data"] == {CONF_ADDRESS: ADDRESS, CONF_KEY: key.hex(), CONF_SERIAL: SERIAL}
    assert v.call_args.args[3] == key


async def test_discovery_errors_then_qr_text(hass, enable_bluetooth):
    key = os.urandom(16)
    r = await hass.config_entries.flow.async_init(
        DOMAIN, context={"source": config_entries.SOURCE_BLUETOOTH}, data=service_info()
    )
    r = await hass.config_entries.flow.async_configure(r["flow_id"], {CONF_KEY: "nothex"})
    assert r["errors"] == {CONF_KEY: "invalid_key"}
    with patch(VALIDATE, side_effect=AuthFailed("nope")):
        r = await hass.config_entries.flow.async_configure(r["flow_id"], {CONF_KEY: key.hex()})
    assert r["errors"] == {"base": "invalid_auth"}
    with patch(VALIDATE, side_effect=ClientError("asleep")):
        r = await hass.config_entries.flow.async_configure(r["flow_id"], {CONF_KEY: key.hex()})
    assert r["errors"] == {"base": "cannot_connect"}
    with patch(VALIDATE, return_value=SERIAL):
        r = await hass.config_entries.flow.async_configure(r["flow_id"], {CONF_KEY: f"wt1:WTTB999:{key.hex()}"})
        assert r["errors"] == {CONF_KEY: "wrong_device"}
        r = await hass.config_entries.flow.async_configure(r["flow_id"], {CONF_KEY: f"wt1:{SERIAL}:{key.hex()}"})
    assert r["type"] is FlowResultType.CREATE_ENTRY and r["data"][CONF_KEY] == key.hex()


async def test_discovery_of_other_ffe0_device_aborts(hass, enable_bluetooth):
    r = await hass.config_entries.flow.async_init(
        DOMAIN, context={"source": config_entries.SOURCE_BLUETOOTH}, data=service_info(name="HMSoft")
    )
    assert r["type"] is FlowResultType.ABORT and r["reason"] == "not_supported"


async def test_user_step(hass, enable_bluetooth):
    with patch(
        "custom_components.wt_running_board.config_flow.bluetooth.async_discovered_service_info",
        return_value=[service_info(), service_info(name="HMSoft", address="11:22:33:44:55:66")],
    ):
        r = await hass.config_entries.flow.async_init(DOMAIN, context={"source": config_entries.SOURCE_USER})
    assert r["type"] is FlowResultType.FORM and r["step_id"] == "user"
    key = os.urandom(16)
    with patch(VALIDATE, return_value=SERIAL):
        r = await hass.config_entries.flow.async_configure(r["flow_id"], {CONF_ADDRESS: ADDRESS, CONF_KEY: key.hex()})
    assert r["type"] is FlowResultType.CREATE_ENTRY and r["data"][CONF_ADDRESS] == ADDRESS


async def test_user_step_no_devices(hass, enable_bluetooth):
    with patch(
        "custom_components.wt_running_board.config_flow.bluetooth.async_discovered_service_info", return_value=[]
    ):
        r = await hass.config_entries.flow.async_init(DOMAIN, context={"source": config_entries.SOURCE_USER})
    assert r["type"] is FlowResultType.ABORT and r["reason"] == "no_devices_found"


async def test_reauth(hass, enable_bluetooth, entry):
    new = os.urandom(16)
    r = await entry.start_reauth_flow(hass)
    assert r["step_id"] == "reauth_confirm"
    with patch(VALIDATE, return_value=SERIAL), patch(
        "custom_components.wt_running_board.async_setup_entry", return_value=True
    ):
        r = await hass.config_entries.flow.async_configure(r["flow_id"], {CONF_KEY: new.hex()})
    assert r["type"] is FlowResultType.ABORT and r["reason"] == "reauth_successful"
    assert entry.data[CONF_KEY] == new.hex()
