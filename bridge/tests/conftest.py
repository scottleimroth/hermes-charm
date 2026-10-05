import os
import sys

import httpx
import pytest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from charm_bridge.app import create_app  # noqa: E402
from charm_bridge.config import Settings  # noqa: E402
from charm_bridge.hermes import HermesClient  # noqa: E402
from charm_bridge.mock_hermes import create_mock_app  # noqa: E402
from charm_bridge.registry import load_registry, parse_registry  # noqa: E402
import yaml  # noqa: E402
from charm_bridge.store import Store  # noqa: E402

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CHARM_KEY = "charm-test-key-NOTASECRET-0001"
HOOK_KEY = "hook-test-key-NOTASECRET-0002"
MAC = "aa:bb:cc:dd:ee:ff"


@pytest.fixture
def env(tmp_path):
    return {
        "CHARM_CLIENT_TOKEN": CHARM_KEY,
        "CHARM_HOOK_TOKEN": HOOK_KEY,
        "CHARM_DEVICE_ALLOWLIST": MAC,
        "CHARM_DB_PATH": str(tmp_path / "inbox.sqlite3"),
        "HERMES_KEY_MOCK": "mock-hermes-key",
    }


@pytest.fixture
def mock_hermes():
    return create_mock_app("mock-hermes-key")


@pytest.fixture
async def bridge_env(env, mock_hermes):
    """Bridge app wired to the in-process mock Hermes (no sockets)."""
    s = Settings.from_env(env)
    agents = load_registry(os.path.join(HERE, "agents.mock.yaml"))
    hermes = HermesClient(s.env, 5.0, transport=httpx.ASGITransport(app=mock_hermes))
    store = Store(s.db_path)
    app = create_app(s, agents, store=store, hermes=hermes, run_probes=False)
    client = httpx.AsyncClient(transport=httpx.ASGITransport(app=app), base_url="http://bridge")
    yield {"app": app, "client": client, "bridge": app.state.bridge, "mock": mock_hermes, "settings": s,
           "store": store}
    await client.aclose()
    await hermes.aclose()
    store.close()


@pytest.fixture
async def breakglass_env(env):
    """Mock registry plus an off-dial break_glass fixture added through config."""
    s = Settings.from_env(env)
    with open(os.path.join(HERE, "agents.mock.yaml")) as fh:
        data = yaml.safe_load(fh)
    data["agents"].append({"id": "offdial", "name": "Ops", "kind": "hermes_gateway",
                           "base_url": "http://127.0.0.1:18080/offdial", "key_env": "HERMES_KEY_MOCK",
                           "break_glass": True})
    agents = parse_registry(data)
    mock = create_mock_app("mock-hermes-key", extra_agents=["offdial"])
    hermes = HermesClient(s.env, 5.0, transport=httpx.ASGITransport(app=mock))
    store = Store(s.db_path)
    app = create_app(s, agents, store=store, hermes=hermes, run_probes=False)
    client = httpx.AsyncClient(transport=httpx.ASGITransport(app=app), base_url="http://bridge")
    yield {"app": app, "client": client, "bridge": app.state.bridge, "mock": mock, "store": store}
    await client.aclose()
    await hermes.aclose()
    store.close()


def charm_headers(key=CHARM_KEY, mac=MAC):
    return {"Authorization": f"Bearer {key}", "X-Charm-Device": mac}


def hook_headers(key=HOOK_KEY):
    return {"Authorization": f"Bearer {key}"}
