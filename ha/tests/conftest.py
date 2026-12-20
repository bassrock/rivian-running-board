"""Fixtures: a fake WT device (from tools/wtctl) behind an in-process loopback transport."""

import os
from unittest.mock import patch

import pytest
from bleak.backends.device import BLEDevice
from habluetooth.models import BluetoothServiceInfoBleak
from wtctl import protocol as wp
from wtctl.fakedev import FakeDevice, LoopbackTransport, make_test_image

from custom_components.wt_running_board.const import CONF_KEY, CONF_SERIAL, DOMAIN
from homeassistant.const import CONF_ADDRESS
from pytest_homeassistant_custom_component.common import MockConfigEntry

ADDRESS = "00:10:80:12:34:56"
SERIAL = "WTTB01234567890"


@pytest.fixture(autouse=True)
def auto_enable_custom_integrations(enable_custom_integrations):
    yield


@pytest.fixture(autouse=True, scope="session")
def _no_bluez_history():
    """phcc mocks the adapters as Linux; on non-Linux hosts BlueZ history via dbus is unavailable."""
    with patch("bluetooth_adapters.systems.linux.LinuxAdapters.history", {}):
        yield


@pytest.fixture
def key():
    return os.urandom(16)


@pytest.fixture
def fake(key):
    return FakeDevice(key, SERIAL, install={wp.SLOT_A: make_test_image(wp.SLOT_A, "0.1.0")})


@pytest.fixture
def transports(fake):
    """Patch the integration's transport factory: every connection is a loopback to `fake`."""
    made = []

    def factory(hass, address, name):
        t = LoopbackTransport(fake)
        made.append(t)
        return t

    with (
        patch("custom_components.wt_running_board.make_transport", side_effect=factory),
        patch("custom_components.wt_running_board.coordinator.bluetooth.async_address_present", return_value=True),
    ):
        yield made


@pytest.fixture
def entry(hass, key):
    e = MockConfigEntry(
        domain=DOMAIN,
        title=SERIAL,
        unique_id=ADDRESS,
        data={CONF_ADDRESS: ADDRESS, CONF_KEY: key.hex(), CONF_SERIAL: SERIAL},
    )
    e.add_to_hass(hass)
    return e


def service_info(name=SERIAL, address=ADDRESS, uuids=(wp.SERVICE_UUID,)):
    return BluetoothServiceInfoBleak(
        name=name,
        address=address,
        rssi=-60,
        manufacturer_data={},
        service_data={},
        service_uuids=list(uuids),
        source="local",
        device=BLEDevice(address, name, {}),
        advertisement=None,
        connectable=True,
        time=0,
        tx_power=None,
    )
