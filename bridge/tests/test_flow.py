import pytest

from charm_bridge.registry import RegistryError, parse_registry
from charm_bridge.store import Store
from conftest import charm_headers, hook_headers


async def test_agents_lists_seven_in_dial_order(bridge_env):
    r = await bridge_env["client"].get("/v1/agents", headers=charm_headers())
    agents = r.json()["agents"]
    names = [a["name"] for a in agents]
    assert names == ["Mail", "Research", "Coder", "Home", "Notes", "Writer", "Ops"]
    assert "offdial" not in [a["id"] for a in agents]
    assert not any(a["break_glass"] for a in agents)


async def test_message_roundtrip_routes_to_right_agent(bridge_env):
    c, b, mock = bridge_env["client"], bridge_env["bridge"], bridge_env["mock"]
    r = await c.post("/v1/threads/coder/message", json={"text": "status?"}, headers=charm_headers())
    assert r.status_code == 202
    await b.drain()
    rec = mock.state.received
    assert len(rec) == 1 and rec[0]["agent"] == "coder" and rec[0]["last_user"] == "status?"
    assert "on-screen text" in rec[0]["system"]  # text-only system prompt
    t = (await c.get("/v1/threads/coder", headers=charm_headers())).json()
    assert [m["direction"] for m in t["messages"]] == ["user", "agent"]
    assert t["messages"][-1]["text"].startswith("[coder mock]")
    # unread badge on coder, cleared by mark_read
    ag = {a["id"]: a for a in (await c.get("/v1/agents", headers=charm_headers())).json()["agents"]}
    assert ag["coder"]["unread"] == 1 and ag["mail"]["unread"] == 0
    await c.get("/v1/threads/coder?mark_read=1", headers=charm_headers())
    ag = {a["id"]: a for a in (await c.get("/v1/agents", headers=charm_headers())).json()["agents"]}
    assert ag["coder"]["unread"] == 0


async def test_ping_to_inbox_and_cursor(bridge_env):
    c = bridge_env["client"]
    for i in range(3):
        r = await c.post("/v1/ping", json={"agent": "notes", "text": f"note {i}"}, headers=hook_headers())
        assert r.status_code == 201
    inbox = (await c.get("/v1/inbox?since=0", headers=charm_headers())).json()
    assert [i["text"] for i in inbox["items"]] == ["note 0", "note 1", "note 2"]
    cur = inbox["cursor"]
    assert (await c.get(f"/v1/inbox?since={cur}", headers=charm_headers())).json()["items"] == []
    await c.post("/v1/ping", json={"agent": "notes", "text": "note 3"}, headers=hook_headers())
    new = (await c.get(f"/v1/inbox?since={cur}", headers=charm_headers())).json()["items"]
    assert [i["text"] for i in new] == ["note 3"]


async def test_unknown_agent(bridge_env):
    c = bridge_env["client"]
    assert (await c.post("/v1/ping", json={"agent": "unknown-agent", "text": "x"}, headers=hook_headers())).status_code == 404
    assert (await c.get("/v1/threads/unknown-agent", headers=charm_headers())).status_code == 404


async def test_low_risk_question_yes_forwarded(bridge_env):
    c, b, mock = bridge_env["client"], bridge_env["bridge"], bridge_env["mock"]
    r = await c.post("/v1/ping", json={"agent": "mail", "kind": "question", "text": "Book the 9am slot?",
                                       "approval_ref": "hermes-req-42"}, headers=hook_headers())
    aid = r.json()["approval_id"]
    ag = {a["id"]: a for a in (await c.get("/v1/agents", headers=charm_headers())).json()["agents"]}
    assert ag["mail"]["needs_you"] is True
    item = (await c.get("/v1/inbox", headers=charm_headers())).json()["items"][0]
    assert item["needs_you"] and item["approval"]["risk"] == "low" and not item["approval"]["hold_to_confirm"]
    r = await c.post(f"/v1/approvals/{aid}", json={"decision": "yes"}, headers=charm_headers())
    assert r.status_code == 200 and r.json()["status"] == "yes"
    await b.drain()
    assert mock.state.received[-1]["agent"] == "mail"
    assert "approval_id=hermes-req-42 decision=yes" in mock.state.received[-1]["last_user"]
    # single use
    r = await c.post(f"/v1/approvals/{aid}", json={"decision": "no"}, headers=charm_headers())
    assert r.status_code == 409
    ag = {a["id"]: a for a in (await c.get("/v1/agents", headers=charm_headers())).json()["agents"]}
    assert ag["mail"]["needs_you"] is False
    assert bridge_env["store"].get_approval(aid)["forwarded"] == "ok"


async def test_high_risk_requires_hold_confirm(bridge_env):
    c = bridge_env["client"]
    r = await c.post("/v1/ping", json={"agent": "ops", "kind": "approval", "risk": "high",
                                       "text": "Force-push main?"}, headers=hook_headers())
    aid = r.json()["approval_id"]
    assert (await c.post(f"/v1/approvals/{aid}", json={"decision": "yes"}, headers=charm_headers())).status_code == 428
    # No never needs a hold
    assert (await c.post(f"/v1/approvals/{aid}", json={"decision": "no"}, headers=charm_headers())).status_code == 200


async def test_break_glass_agent_always_high_risk(breakglass_env):
    """break_glass is a config flag on any registered agent."""
    c = breakglass_env["client"]
    ag = (await c.get("/v1/agents", headers=charm_headers())).json()["agents"]
    assert [a["id"] for a in ag][:7] == ["mail", "research", "coder", "home", "notes", "writer", "ops"]
    assert ag[-1]["id"] == "offdial" and ag[-1]["name"] == "Ops" and ag[-1]["break_glass"] is True  # extras come after the dial
    r = await c.post("/v1/ping", json={"agent": "offdial", "kind": "approval", "risk": "low",
                                       "text": "Open break-glass shell?"}, headers=hook_headers())
    aid = r.json()["approval_id"]
    t = (await c.get("/v1/threads/offdial", headers=charm_headers())).json()
    assert t["warning"] == "break-glass" and t["agent"]["break_glass"] is True
    assert t["pending_approval"]["risk"] == "high" and t["pending_approval"]["hold_to_confirm"] is True
    assert (await c.post(f"/v1/approvals/{aid}", json={"decision": "yes"}, headers=charm_headers())).status_code == 428
    r = await c.post(f"/v1/approvals/{aid}", json={"decision": "yes", "hold_confirmed": True}, headers=charm_headers())
    assert r.status_code == 200
    # a question to a break-glass agent is high risk too
    r = await c.post("/v1/ping", json={"agent": "offdial", "kind": "question", "text": "Reboot?"}, headers=hook_headers())
    qid = r.json()["approval_id"]
    assert (await c.post(f"/v1/approvals/{qid}", json={"decision": "yes"}, headers=charm_headers())).status_code == 428


async def test_dial_agents_are_not_break_glass(bridge_env):
    c = bridge_env["client"]
    r = await c.post("/v1/ping", json={"agent": "notes", "kind": "approval", "risk": "low",
                                       "text": "Archive old notes?"}, headers=hook_headers())
    aid = r.json()["approval_id"]
    t = (await c.get("/v1/threads/notes", headers=charm_headers())).json()
    assert t["warning"] is None and t["pending_approval"]["hold_to_confirm"] is False
    assert (await c.post(f"/v1/approvals/{aid}", json={"decision": "yes"}, headers=charm_headers())).status_code == 200
    r = await c.get("/v1/threads/offdial", headers=charm_headers())
    assert r.status_code == 404  # not in the default charm registry


async def test_approval_rate_limit(bridge_env):
    c = bridge_env["client"]
    codes = []
    for i in range(12):
        r = await c.post("/v1/ping", json={"agent": "home", "kind": "question", "text": f"q{i}"},
                         headers=hook_headers())
        aid = r.json()["approval_id"]
        codes.append((await c.post(f"/v1/approvals/{aid}", json={"decision": "no"}, headers=charm_headers())).status_code)
    assert codes[:10] == [200] * 10 and 429 in codes[10:]


async def test_ping_dedupe_coalesces(bridge_env):
    c = bridge_env["client"]
    body = {"agent": "research", "text": "disk 90%", "dedupe_key": "disk"}
    a = (await c.post("/v1/ping", json=body, headers=hook_headers())).json()
    b = await c.post("/v1/ping", json=body, headers=hook_headers())
    assert b.status_code == 200 and b.json()["coalesced"] and b.json()["item_id"] == a["item_id"]


async def test_ping_rate_limit_per_agent(bridge_env):
    c = bridge_env["client"]
    codes = [(await c.post("/v1/ping", json={"agent": "writer", "text": f"{i}"}, headers=hook_headers())).status_code
             for i in range(22)]
    assert codes.count(201) == 20 and codes[-1] == 429


async def test_ack_dismisses(bridge_env):
    c = bridge_env["client"]
    mid = (await c.post("/v1/ping", json={"agent": "coder", "text": "fyi"}, headers=hook_headers())).json()["item_id"]
    assert (await c.post(f"/v1/inbox/{mid}/ack", headers=charm_headers())).status_code == 200
    assert (await c.get("/v1/inbox", headers=charm_headers())).json()["items"] == []


async def test_inbox_survives_restart(env):
    s1 = Store(env["CHARM_DB_PATH"])
    mid = s1.add_message("mail", "agent", "question", "still there?", needs_you=True)
    aid = s1.add_approval("mail", mid, "low", None, None)
    s1.close()
    s2 = Store(env["CHARM_DB_PATH"])
    assert [r["text"] for r in s2.inbox(0)] == ["still there?"]
    assert s2.get_approval(aid)["status"] == "pending"
    assert s2.decide(aid, "yes", None) and not s2.decide(aid, "no", None)
    s2.close()


async def test_upstream_failure_is_visible_text(bridge_env, mock_hermes):
    c, b = bridge_env["client"], bridge_env["bridge"]
    b.agents["research"].key_env = "HERMES_KEY_MISSING"
    await c.post("/v1/threads/research/message", json={"text": "hi"}, headers=charm_headers())
    await b.drain()
    t = (await c.get("/v1/threads/research", headers=charm_headers())).json()
    assert t["messages"][-1]["kind"] == "error" and "Couldn't reach Research" in t["messages"][-1]["text"]


async def test_probes(bridge_env):
    b = bridge_env["bridge"]
    await b.probe_all()
    assert all(h["status"] == "ready" for h in b.health.values())


def test_registry_rules():
    base = [{"id": name.lower(), "name": name} for name in ["Mail", "Research", "Coder", "Home", "Notes", "Writer", "Ops"]]
    reg = parse_registry({"agents": base})  # exactly the 7 dial agents is valid
    assert list(reg) == ["mail", "research", "coder", "home", "notes", "writer", "ops"]
    with pytest.raises(RegistryError):
        parse_registry({"agents": base[:-1]})  # missing a required dial agent
    with pytest.raises(RegistryError):
        parse_registry({"agents": base + [{"id": "ops", "name": "Ops"}]})
    # extras are allowed (re-adding a break-glass agent through config), ordered after the dial
    reg = parse_registry({"agents": [{"id": "offdial", "name": "Ops", "break_glass": True}] + base})
    assert list(reg)[-1] == "offdial" and reg["offdial"].break_glass
    assert not any(reg[i].break_glass for i in list(reg)[:7])
    reg = parse_registry({"agents": base + [{"id": "x", "name": "Ops", "base_url": "http://litellm.local:4000"}]})
    assert reg["x"].refused_reason and not reg["x"].configured
    reg = parse_registry({"agents": base + [{"id": "x", "name": "Ops", "kind": "litellm"}]})
    assert "refused" in reg["x"].refused_reason


def test_real_registry_has_no_urls_or_keys():
    import os
    from charm_bridge.registry import load_registry
    here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    reg = load_registry(os.path.join(here, "agents.yaml"))
    assert list(reg) == ["mail", "research", "coder", "home", "notes", "writer", "ops"]  # default dial only
    assert not any(a.break_glass for a in reg.values())
    assert len(load_registry(os.path.join(here, "agents.mock.yaml"))) == 7
    assert all(a.base_url == "" for a in reg.values())  # placeholders until deploy
    assert all(a.key_env.startswith("HERMES_KEY_") for a in reg.values())
