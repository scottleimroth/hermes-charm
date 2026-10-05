"""POST /v1/stt (bridge 1.2.0): charm auth, caps, rate limit, relay to charm-stt, nothing logged."""
import logging
import os

import httpx
import pytest
from fastapi import FastAPI, Request

from charm_bridge.app import create_app
from charm_bridge.config import Settings
from charm_bridge.hermes import HermesClient
from charm_bridge.registry import load_registry
from charm_bridge.store import Store
from charm_bridge.stt import SttClient
from conftest import HERE, HOOK_KEY, MAC, charm_headers

SECRET_WORDS = "pineapple submarine"


def mock_stt(calls):
    app = FastAPI()

    @app.post("/transcribe")
    async def tr(request: Request):
        body = await request.body()
        calls.append({"len": len(body), "hints": request.headers.get("x-hints", "")})
        return {"text": SECRET_WORDS, "audio_s": len(body) / 32000, "stt_ms": 123, "model": "mock"}

    return app


@pytest.fixture
async def sttenv(env, tmp_path, mock_hermes):
    calls = []
    s = Settings.from_env(env)
    agents = load_registry(os.path.join(HERE, "agents.mock.yaml"))
    hermes = HermesClient(s.env, 5.0, transport=httpx.ASGITransport(app=mock_hermes))
    stt = SttClient(["http://stt/transcribe"], 5.0, transport=httpx.ASGITransport(app=mock_stt(calls)))
    store = Store(s.db_path)
    app = create_app(s, agents, store=store, hermes=hermes, run_probes=False, stt=stt)
    client = httpx.AsyncClient(transport=httpx.ASGITransport(app=app), base_url="http://bridge")
    yield {"client": client, "calls": calls, "agents": agents}
    await client.aclose()
    await hermes.aclose()
    await stt.aclose()
    store.close()


PCM = b"\x01\x00" * 32000          # 2 s


async def test_stt_round_trip_with_hints(sttenv, caplog):
    caplog.set_level(logging.INFO)
    first = next(iter(sttenv["agents"].values()))
    r = await sttenv["client"].post(f"/v1/stt?agent={first.id}", content=PCM, headers=charm_headers())
    assert r.status_code == 200, r.text
    j = r.json()
    assert j["text"] == SECRET_WORDS and j["audio_s"] == 2.0 and j["model"] == "mock"
    call = sttenv["calls"][0]
    assert call["len"] == len(PCM) and call["hints"].split(",")[0] == first.name
    # the transcript never reaches the log, only its length
    assert SECRET_WORDS not in caplog.text and "chars in" in caplog.text


@pytest.mark.parametrize("headers", [{}, {"Authorization": f"Bearer {HOOK_KEY}", "X-Charm-Device": MAC}])
async def test_stt_needs_charm_auth(sttenv, headers):
    r = await sttenv["client"].post("/v1/stt", content=PCM, headers=headers)
    assert r.status_code == 401 and not sttenv["calls"]


@pytest.mark.parametrize("body,code", [(b"\x00" * 1000, 400), (b"\x00" * 32001, 400), (b"\x00" * 1_000_002, 413)])
async def test_stt_size_rules(sttenv, body, code):
    r = await sttenv["client"].post("/v1/stt", content=body, headers=charm_headers())
    assert r.status_code == code and not sttenv["calls"]


async def test_other_routes_keep_16k_cap(sttenv):
    r = await sttenv["client"].post("/v1/threads/x/message", content=b"{" + b" " * 20000 + b"}",
                                    headers=dict(charm_headers(), **{"Content-Type": "application/json"}))
    assert r.status_code == 413


async def test_stt_rate_limit(sttenv):
    codes = [(await sttenv["client"].post("/v1/stt", content=PCM, headers=charm_headers())).status_code
             for _ in range(21)]
    assert codes[:20] == [200] * 20 and codes[20] == 429


async def test_stt_down_is_503(env, tmp_path, mock_hermes):
    s = Settings.from_env(env)
    agents = load_registry(os.path.join(HERE, "agents.mock.yaml"))
    hermes = HermesClient(s.env, 5.0, transport=httpx.ASGITransport(app=mock_hermes))
    stt = SttClient(["http://127.0.0.1:9/transcribe"], 1.0)
    store = Store(s.db_path)
    app = create_app(s, agents, store=store, hermes=hermes, run_probes=False, stt=stt)
    async with httpx.AsyncClient(transport=httpx.ASGITransport(app=app), base_url="http://bridge") as c:
        r = await c.post("/v1/stt", content=PCM, headers=charm_headers())
    assert r.status_code == 503
    await hermes.aclose(); await stt.aclose(); store.close()


async def test_charm_firmware_version_logged_once(sttenv, caplog):
    caplog.set_level(logging.INFO)
    h = dict(charm_headers(), **{"User-Agent": "hermes-charm/1.2.0"})
    for _ in range(3):
        await sttenv["client"].get("/v1/agents", headers=h)
    assert caplog.text.count("runs firmware 1.2.0") == 1
