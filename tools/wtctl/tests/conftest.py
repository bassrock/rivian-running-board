import os

import pytest

from wtctl import protocol as p
from wtctl.client import WTClient
from wtctl.fakedev import FakeDevice, LoopbackTransport, make_test_image


@pytest.fixture
def key():
    return os.urandom(16)


@pytest.fixture
def device(key):
    return FakeDevice(key, "WTTB01234567890", install={p.SLOT_A: make_test_image(p.SLOT_A, "0.1.0", seed=1)})


@pytest.fixture
def transport(device):
    return LoopbackTransport(device)


@pytest.fixture
async def client(transport, key):
    c = WTClient(transport, key, reset_wait=0.01, timeout_scale=0.05, reconnect_timeout=5)
    await c.connect()
    yield c
    await c.close()


@pytest.fixture(autouse=True)
def _isolated_config(tmp_path, monkeypatch):
    import wtctl.client as wc

    monkeypatch.setattr(wc, "CONFIG_DIR", tmp_path / "wtctl")
