import logging

import pytest

from charm_bridge.config import Settings, normalize_mac
from charm_bridge.security import RedactFilter
from conftest import CHARM_KEY, HOOK_KEY, MAC, charm_headers, hook_headers


async def test_healthz_no_auth(bridge_env):
    r = await bridge_env["client"].get("/healthz")
    assert r.status_code == 200 and r.json()["ok"] is True
    assert "key" not in r.text.lower()


@pytest.mark.parametrize("headers", [
    {},
    {"Authorization": "Bearer wrong-key-xxxxxxxxxxxxxxxxxxxx", "X-Charm-Device": MAC},
    {"Authorization": f"Bearer {CHARM_KEY}"},                                   # no device id
    {"Authorization": f"Bearer {CHARM_KEY}", "X-Charm-Device": "11:22:33:44:55:66"},  # not allowlisted
    {"Authorization": f"Bearer {HOOK_KEY}", "X-Charm-Device": MAC},              # hook key can't act as charm
    {"Authorization": f"Basic {CHARM_KEY}", "X-Charm-Device": MAC},
])
async def test_charm_auth_rejects(bridge_env, headers):
    r = await bridge_env["client"].get("/v1/agents", headers=headers)
    assert r.status_code == 401


async def test_charm_auth_accepts_mac_variants(bridge_env):
    c = bridge_env["client"]
    for mac in (MAC, MAC.upper(), MAC.replace(":", "-"), MAC.replace(":", "")):
        r = await c.get("/v1/agents", headers=charm_headers(mac=mac))
        assert r.status_code == 200, mac
    # legacy header name from PLAN-FINAL also accepted
    r = await c.get("/v1/agents", headers={"Authorization": f"Bearer {CHARM_KEY}", "X-Charm-Device-Id": MAC})
    assert r.status_code == 200


async def test_ping_requires_hook_key_not_charm_key(bridge_env):
    c = bridge_env["client"]
    body = {"agent": "mail", "text": "hi"}
    assert (await c.post("/v1/ping", json=body)).status_code == 401
    assert (await c.post("/v1/ping", json=body, headers=hook_headers(CHARM_KEY))).status_code == 401
    assert (await c.post("/v1/ping", json=body, headers=hook_headers())).status_code == 201


async def test_auth_failure_lockout(bridge_env):
    c = bridge_env["client"]
    for _ in range(10):
        await c.get("/v1/agents", headers=charm_headers(key="nope-nope-nope-nope-nope-nope"))
    r = await c.get("/v1/agents", headers=charm_headers())
    assert r.status_code == 429  # even the right key waits out the lockout from that IP


def test_settings_validation():
    with pytest.raises(ValueError):
        Settings.from_env({"CHARM_CLIENT_TOKEN": "short"})
    with pytest.raises(ValueError):
        Settings.from_env({"CHARM_CLIENT_TOKEN": "x" * 30, "CHARM_HOOK_TOKEN": "x" * 30})
    s = Settings.from_env({"CHARM_DEVICE_ALLOWLIST": " AA-BB-CC-DD-EE-FF , bogus"})
    assert s.device_allowlist == {MAC}
    assert normalize_mac("aabbccddeeff") == MAC
    assert Settings.from_env({}).device_allowlist == set()  # empty = fail closed


def test_redaction_filter():
    f = RedactFilter(["super-secret-hermes-key"])
    rec = logging.LogRecord("x", logging.INFO, __file__, 1,
                            "hdr Authorization: Bearer abc.def-123 and %s", ("super-secret-hermes-key",), None)
    f.filter(rec)
    msg = rec.getMessage()
    assert "abc.def-123" not in msg and "super-secret-hermes-key" not in msg and "***" in msg


async def test_tokens_never_logged(bridge_env, caplog):
    caplog.set_level(logging.DEBUG)
    c = bridge_env["client"]
    await c.get("/v1/agents", headers=charm_headers())
    await c.get("/v1/agents", headers=charm_headers(key="wrong-key-but-still-secret-xx"))
    await c.post("/v1/ping", json={"agent": "mail", "text": "x"}, headers=hook_headers())
    await c.post("/v1/threads/mail/message", json={"text": "hello"}, headers=charm_headers())
    await bridge_env["bridge"].drain()
    text = caplog.text
    for secret in (CHARM_KEY, HOOK_KEY, "mock-hermes-key", "wrong-key-but-still-secret-xx"):
        assert secret not in text


async def test_body_size_limit(bridge_env):
    r = await bridge_env["client"].post("/v1/threads/mail/message", content=b"x" * 20000,
                                        headers={**charm_headers(), "content-type": "application/json"})
    assert r.status_code == 413


async def test_no_docs_endpoints(bridge_env):
    for p in ("/docs", "/openapi.json", "/redoc"):
        assert (await bridge_env["client"].get(p)).status_code == 404
