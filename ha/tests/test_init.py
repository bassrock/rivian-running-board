"""Integration setup, entities, commands, OTA service and diagnostics against the fake device."""

import os
from datetime import timedelta
from unittest.mock import patch

import pytest
from wtctl import protocol as wp
from wtctl.fakedev import make_test_image

from custom_components.wt_running_board.const import DOMAIN
from custom_components.wt_running_board.diagnostics import async_get_config_entry_diagnostics
from homeassistant.config_entries import ConfigEntryState
from homeassistant.core import HomeAssistant
from homeassistant.helpers import entity_registry as er
from homeassistant.util import dt as dt_util
from pytest_homeassistant_custom_component.common import async_fire_time_changed

from .conftest import ADDRESS

DEV = "running_board_wttb01234567890"


@pytest.fixture(autouse=True)
def fast_client():
    from custom_components.wt_running_board import device as devmod

    orig = devmod.WTDevice.__init__

    def init(self, key, factory, **kw):
        kw.setdefault("client_kwargs", {"reset_wait": 0.01, "timeout_scale": 0.05, "reconnect_timeout": 2})
        kw.setdefault("idle_disconnect", 0)
        orig(self, key, factory, **kw)

    with patch.object(devmod.WTDevice, "__init__", init):
        yield


async def setup(hass, entry):
    assert await hass.config_entries.async_setup(entry.entry_id)
    await hass.async_block_till_done()


async def test_setup_creates_entities(hass: HomeAssistant, enable_bluetooth, entry, transports, fake):
    await setup(hass, entry)
    assert entry.state is ConfigEntryState.LOADED
    assert hass.states.get(f"binary_sensor.{DEV}_front_left_door").state == "off"
    assert hass.states.get(f"binary_sensor.{DEV}_left_board_deployed").state == "off"
    assert hass.states.get(f"binary_sensor.{DEV}_can_bus").state == "on"
    assert hass.states.get(f"sensor.{DEV}_left_board").state == "retracted"
    assert hass.states.get(f"sensor.{DEV}_supply_voltage").state == "12.8"
    assert hass.states.get(f"sensor.{DEV}_temperature").state == "21"
    assert hass.states.get(f"sensor.{DEV}_fault").state == "none"
    assert hass.states.get(f"select.{DEV}_mode").state == "auto"
    upd = hass.states.get(f"update.{DEV}_firmware")
    assert upd.attributes["installed_version"] == "0.1.0" and upd.state == "off"
    reg = er.async_get(hass)
    assert reg.async_get(f"button.{DEV}_deploy_both").unique_id == f"{ADDRESS}_deploy_both"


async def test_door_open_state(hass, enable_bluetooth, entry, transports, fake):
    fake.status.doors = wp.Status.pack_doors(1, 2, 0, 2)
    await setup(hass, entry)
    assert hass.states.get(f"binary_sensor.{DEV}_front_left_door").state == "on"
    assert hass.states.get(f"binary_sensor.{DEV}_front_right_door").state == "off"
    assert hass.states.get(f"binary_sensor.{DEV}_rear_left_door").state == "unknown"


async def test_buttons_and_mode(hass, enable_bluetooth, entry, transports, fake):
    await setup(hass, entry)
    await hass.services.async_call("button", "press", {"entity_id": f"button.{DEV}_deploy_left"}, blocking=True)
    await hass.async_block_till_done()
    assert fake.status.state_l == wp.MotorState.DEPLOYED
    assert hass.states.get(f"sensor.{DEV}_left_board").state == "deployed"
    assert hass.states.get(f"binary_sensor.{DEV}_left_board_deployed").state == "on"
    await hass.services.async_call("button", "press", {"entity_id": f"button.{DEV}_retract_both"}, blocking=True)
    await hass.services.async_call("button", "press", {"entity_id": f"button.{DEV}_stop"}, blocking=True)
    assert fake.status.state_l == wp.MotorState.RETRACTED
    await hass.services.async_call(
        "select", "select_option", {"entity_id": f"select.{DEV}_mode", "option": "observe"}, blocking=True
    )
    await hass.async_block_till_done()
    assert fake.status.mode == wp.Mode.OBSERVE
    assert hass.states.get(f"select.{DEV}_mode").state == "observe"


async def test_unreachable_device_is_unavailable_then_recovers(hass, enable_bluetooth, entry, transports, fake):
    with patch("custom_components.wt_running_board.coordinator.bluetooth.async_address_present", return_value=False):
        await setup(hass, entry)
        assert entry.state is ConfigEntryState.LOADED  # a sleeping truck does not fail setup
        assert hass.states.get(f"sensor.{DEV}_left_board").state == "unavailable"
    async_fire_time_changed(hass, dt_util.utcnow() + timedelta(seconds=31))
    await hass.async_block_till_done(wait_background_tasks=True)
    assert hass.states.get(f"sensor.{DEV}_left_board").state == "retracted"


async def test_wrong_key_starts_reauth(hass, enable_bluetooth, transports, fake):
    from pytest_homeassistant_custom_component.common import MockConfigEntry

    from custom_components.wt_running_board.const import CONF_KEY, CONF_SERIAL
    from homeassistant.const import CONF_ADDRESS

    e = MockConfigEntry(
        domain=DOMAIN, title="x", unique_id=ADDRESS, data={CONF_ADDRESS: ADDRESS, CONF_KEY: os.urandom(16).hex(), CONF_SERIAL: "x"}
    )
    e.add_to_hass(hass)
    await hass.config_entries.async_setup(e.entry_id)
    await hass.async_block_till_done()
    flows = hass.config_entries.flow.async_progress()
    assert any(f["context"]["source"] == "reauth" for f in flows)


async def test_ota_service(hass, enable_bluetooth, entry, transports, fake, tmp_path):
    await setup(hass, entry)
    imgs = {wp.SLOT_A: make_test_image(wp.SLOT_A, "0.2.0", seed=7), wp.SLOT_B: make_test_image(wp.SLOT_B, "0.2.0", seed=8)}
    bundle = tmp_path / "wt-fw-0.2.0.zip"
    bundle.write_bytes(wp.make_bundle(imgs, "0.2.0"))
    hass.config.allowlist_external_dirs = {str(tmp_path)}
    percents = []
    hass.bus.async_listen(
        "state_changed",
        lambda ev: percents.append(ev.data["new_state"].attributes.get("update_percentage"))
        if ev.data["entity_id"] == f"update.{DEV}_firmware"
        else None,
    )
    await hass.services.async_call(
        DOMAIN, "ota", {"entity_id": f"update.{DEV}_firmware", "bundle_path": str(bundle)}, blocking=True
    )
    await hass.async_block_till_done()
    assert fake.running_slot == wp.SLOT_B and fake.slots[wp.SLOT_B].confirmed
    upd = hass.states.get(f"update.{DEV}_firmware")
    assert upd.attributes["installed_version"] == "0.2.0" and upd.state == "off"
    seen = [x for x in percents if x is not None]
    assert seen and max(seen) >= 90


async def test_ota_service_rejects_paths(hass, enable_bluetooth, entry, transports, tmp_path):
    from homeassistant.exceptions import HomeAssistantError

    await setup(hass, entry)
    hass.config.allowlist_external_dirs = set()
    with pytest.raises(HomeAssistantError, match="allowlist"):
        await hass.services.async_call(
            DOMAIN, "ota", {"entity_id": f"update.{DEV}_firmware", "bundle_path": "/etc/passwd"}, blocking=True
        )


async def test_diagnostics_redacts_key(hass, enable_bluetooth, entry, transports):
    await setup(hass, entry)
    d = await async_get_config_entry_diagnostics(hass, entry)
    assert d["entry"]["key"] == "**REDACTED**"
    assert d["status"]["doors"]["FL"] == "CLOSED"
    assert d["fw_info"]["running_slot"] == "A"


async def test_unload(hass, enable_bluetooth, entry, transports):
    await setup(hass, entry)
    assert await hass.config_entries.async_unload(entry.entry_id)
    assert entry.state is ConfigEntryState.NOT_LOADED


async def test_wake_and_bus_diagnostic_sensors(hass, enable_bluetooth, entry, transports, fake):
    fake.silent_episodes = 3
    fake.longest_silent_ms = 42000
    fake.stale_episodes = [1, 0, 0, 2]
    await setup(hass, entry)
    lat = hass.states.get(f"sensor.{DEV}_last_wake_door_latency")
    assert lat.state == "180"  # fake boot WAKE record: first valid door 180 ms, first frame 12 ms
    assert lat.attributes["source"] == "reset/boot" and lat.attributes["first_can_frame_ms"] == 12
    sil = hass.states.get(f"sensor.{DEV}_can_silent_episodes")
    assert sil.state == "3" and sil.attributes["stale_episodes"] == [1, 0, 0, 2]
    assert sil.attributes["longest_silent_ms"] == 42000
    assert hass.states.get(f"sensor.{DEV}_wakes_from_sleep").state == "1"
    reg = er.async_get(hass)
    assert reg.async_get(f"sensor.{DEV}_adc_restarts").disabled_by is not None

    # a later wake (CAN RX edge, no valid door reading) is picked up incrementally by the next poll
    fake._log(10, 0, 1, 30000)
    fake._log(11, 0, 3, (0xFFFF << 16) | 9)
    fake.wakes = 2
    coord = entry.runtime_data
    await coord.async_refresh()
    await hass.async_block_till_done()
    lat = hass.states.get(f"sensor.{DEV}_last_wake_door_latency")
    assert lat.state == "unknown" and lat.attributes["source"] == "CAN RX edge"
    assert hass.states.get(f"sensor.{DEV}_wakes_from_sleep").state == "2"
    assert [r.type for r in coord.data.events][-2:] == [10, 11]


async def test_diagnostics_new_sections(hass, enable_bluetooth, entry, transports, fake):
    await setup(hass, entry)
    fake.freeze(2, trigger_index=7)
    d = await async_get_config_entry_diagnostics(hass, entry)
    assert d["bus_health"]["wakes"] == 1 and d["bus_health"]["stale_episodes"] == [0, 0, 0, 0]
    assert d["can_snapshot"]["state"] == "frozen"
    assert d["can_snapshot"]["reason"] == "door rule timed out while deployed"
    assert d["can_snapshot"]["trigger_index"] == 7
    assert d["last_wake"]["source"] == "reset/boot" and d["last_wake"]["first_door_ms"] == 180
    assert [e["type_name"] for e in d["events"]][:2] == ["BOOT", "WAKE"]
    assert "status" in d and "adc_restarts" in d["status"]
