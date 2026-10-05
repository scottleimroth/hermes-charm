#!/usr/bin/env python3
"""End-to-end run on the box: mock Hermes + real bridge over pinned TLS, driven like the charm.

  ping (hook key) -> inbox (charm key + device id) -> approval (hold-to-confirm) -> mock Hermes receives it
  plus: chat round-trip, auth refusals, cert pinning, and "no secrets in bridge logs".

Also writes the real JSON responses to firmware/test/fixtures/ so the firmware's C parser is
tested against exactly what this bridge emits.  Usage:  .venv/bin/python scripts/e2e_mock.py
"""
from __future__ import annotations

import hashlib
import json
import os
import secrets
import signal
import ssl
import subprocess
import sys
import tempfile
import time

import httpx

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FIX = os.path.join(HERE, "..", "firmware", "test", "fixtures")
PY = sys.executable
MOCK_PORT, BRIDGE_PORT = 18080, 18443
MAC = "aa:bb:cc:dd:ee:ff"


def step(msg):
    print(f"\n== {msg}")


def ok(msg):
    print(f"   OK  {msg}")


def wait_http(fn, timeout=15):
    t0 = time.time()
    while time.time() - t0 < timeout:
        try:
            return fn()
        except Exception:
            time.sleep(0.2)
    raise SystemExit("timed out waiting for service")


def main() -> int:
    tmp = tempfile.mkdtemp(prefix="charm-e2e-")
    cert, key = os.path.join(tmp, "bridge.crt"), os.path.join(tmp, "bridge.key")
    subprocess.run(["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1",
                    "-nodes", "-keyout", key, "-out", cert, "-days", "30", "-subj", "/CN=charm-bridge-e2e",
                    "-addext", "subjectAltName=IP:127.0.0.1"], check=True, capture_output=True)
    fp_openssl = subprocess.run(["openssl", "x509", "-in", cert, "-noout", "-fingerprint", "-sha256"],
                                check=True, capture_output=True, text=True).stdout.strip().split("=", 1)[1]
    charm_key, hook_key = secrets.token_urlsafe(32), secrets.token_urlsafe(32)
    env = dict(os.environ, CHARM_CLIENT_TOKEN=charm_key, CHARM_HOOK_TOKEN=hook_key, CHARM_DEVICE_ALLOWLIST=MAC,
               CHARM_DB_PATH=os.path.join(tmp, "inbox.sqlite3"), CHARM_REGISTRY=os.path.join(HERE, "agents.mock.yaml"),
               CHARM_BIND="127.0.0.1", CHARM_PORT=str(BRIDGE_PORT), CHARM_TLS_CERT=cert, CHARM_TLS_KEY=key,
               HERMES_KEY_MOCK="mock-hermes-key", CHARM_PROBE_INTERVAL_S="2", PYTHONPATH=HERE)
    logf = open(os.path.join(tmp, "bridge.log"), "w+")
    procs = [
        subprocess.Popen([PY, "-m", "charm_bridge.mock_hermes", "--port", str(MOCK_PORT)], cwd=HERE, env=env,
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL),
        subprocess.Popen([PY, "-m", "charm_bridge"], cwd=HERE, env=env, stdout=logf, stderr=subprocess.STDOUT),
    ]
    try:
        base = f"https://127.0.0.1:{BRIDGE_PORT}"
        step("TLS pinning (what the charm does)")
        pem = wait_http(lambda: ssl.get_server_certificate(("127.0.0.1", BRIDGE_PORT)))
        h = hashlib.sha256(ssl.PEM_cert_to_DER_cert(pem)).hexdigest().upper()
        fp_live = ":".join(h[i:i + 2] for i in range(0, 64, 2))
        assert fp_live == fp_openssl, (fp_live, fp_openssl)
        ok(f"leaf SHA-256 = {fp_live[:23]}... matches `openssl x509 -fingerprint -sha256`")
        ctx = ssl.create_default_context(cafile=cert)  # trust exactly this self-signed cert
        charm = httpx.Client(base_url=base, verify=ctx, timeout=10,
                             headers={"Authorization": f"Bearer {charm_key}", "X-Charm-Device": MAC})
        hook = httpx.Client(base_url=base, verify=ctx, timeout=10, headers={"Authorization": f"Bearer {hook_key}"})
        anon = httpx.Client(base_url=base, verify=ctx, timeout=10)
        mock = httpx.Client(base_url=f"http://127.0.0.1:{MOCK_PORT}", timeout=5)

        step("health + agents")
        r = wait_http(lambda: anon.get("/healthz").raise_for_status())
        ok(f"/healthz {r.json()}")
        time.sleep(2.5)  # let one probe round mark agents ready
        agents = charm.get("/v1/agents").json()
        names = [a["name"] for a in agents["agents"]]
        assert names == ["Mail", "Research", "Coder", "Home", "Notes", "Writer", "Ops"], names
        ok("7 agents: " + ", ".join(f"{a['name']}({a['health']})" for a in agents["agents"]))
        cursor0 = agents["cursor"]

        step("auth refusals")
        assert anon.get("/v1/agents").status_code == 401
        assert httpx.get(base + "/v1/agents", verify=ctx, headers={"Authorization": f"Bearer {charm_key}",
                         "X-Charm-Device": "de:ad:be:ef:00:01"}).status_code == 401
        assert hook.get("/v1/agents").status_code == 401
        assert charm.post("/v1/ping", json={"agent": "mail", "text": "x"}).status_code == 401
        ok("no key / unlisted device / hook-key-as-charm / charm-key-as-hook all refused (401)")

        step("Hermes hook pings the operator (POST /v1/ping)")
        p1 = hook.post("/v1/ping", json={"agent": "ops", "kind": "approval", "risk": "high",
                                         "text": "Deploy the hotfix to production now?",
                                         "approval_ref": "ops-run-7781"}).json()
        p2 = hook.post("/v1/ping", json={"agent": "home", "kind": "question",
                                         "text": "Courier offers Saturday 9-11am. Book it?"}).json()
        hook.post("/v1/ping", json={"agent": "coder", "kind": "message", "text": "Nightly backup finished \u2014 all green \u2705"})
        ok(f"approval {p1['approval_id']} (ops, high risk), question {p2['approval_id']} (home)")

        step("charm polls inbox")
        inbox = charm.get(f"/v1/inbox?since={cursor0}").json()
        for it in inbox["items"]:
            ok(f"#{it['id']} {it['agent_name']}: {it['text']!r} needs_you={it['needs_you']} approval={it['approval']}")
        assert [i["agent"] for i in inbox["items"]] == ["ops", "home", "coder"]
        assert inbox["items"][0]["approval"]["hold_to_confirm"] is True
        ag = {a["id"]: a for a in charm.get("/v1/agents").json()["agents"]}
        assert ag["ops"]["needs_you"] and ag["home"]["needs_you"] and not ag["mail"]["needs_you"]
        ok("dial badges: ops + home NEED YOU, coder unread=%d" % ag["coder"]["unread"])
        thread_ops = charm.get("/v1/threads/ops?limit=6&mark_read=true").json()
        assert thread_ops["pending_approval"]["id"] == p1["approval_id"]

        step("the operator answers (POST /v1/approvals/{id})")
        r = charm.post(f"/v1/approvals/{p1['approval_id']}", json={"decision": "yes"})
        assert r.status_code == 428, r.text
        ok("Yes on high risk WITHOUT hold -> 428 (bridge enforces hold-to-confirm)")
        r = charm.post(f"/v1/approvals/{p1['approval_id']}", json={"decision": "yes", "hold_confirmed": True})
        assert r.status_code == 200, r.text
        ok("Yes WITH 800 ms hold -> 200")
        assert charm.post(f"/v1/approvals/{p1['approval_id']}", json={"decision": "no"}).status_code == 409
        ok("second answer -> 409 (single use)")
        assert charm.post(f"/v1/approvals/{p2['approval_id']}", json={"decision": "no"}).status_code == 200
        ok("home question answered No")

        step("mock Hermes received the decisions")
        def received(pred):
            t0 = time.time()
            while time.time() - t0 < 10:
                rec = mock.get("/_mock/received").json()["received"]
                hit = [x for x in rec if pred(x)]
                if hit:
                    return hit[-1]
                time.sleep(0.2)
            raise AssertionError("mock Hermes never received it")
        got = received(lambda x: x["agent"] == "ops" and "approval_id=ops-run-7781 decision=yes" in x["last_user"])
        ok(f"ops gateway got: {got['last_user'].splitlines()[0]!r}")
        got = received(lambda x: x["agent"] == "home" and "decision=no" in x["last_user"])
        ok(f"home gateway got: {got['last_user'].splitlines()[0]!r}")
        assert "on-screen text" in got["system"]
        ok("system prompt tells agents replies are on-screen text only")

        step("chat round-trip (POST /v1/threads/coder/message)")
        assert charm.post("/v1/threads/coder/message", json={"text": "Why?"}).status_code == 202
        t0 = time.time()
        while True:
            th = charm.get("/v1/threads/coder?limit=6&mark_read=true").json()
            if not th["busy"] and th["messages"][-1]["direction"] == "agent" and th["messages"][-1]["kind"] == "reply":
                break
            assert time.time() - t0 < 10
            time.sleep(0.2)
        ok(f"coder replied: {th['messages'][-1]['text']!r}")

        step("unknown agent IDs are refused")
        assert charm.get("/v1/threads/offdial?limit=6").status_code == 404
        assert hook.post("/v1/ping", json={"agent": "offdial", "text": "x"}).status_code == 404
        ok("synthetic off-dial ID is absent from the registry (thread + ping -> 404)")

        step("save fixtures for the firmware parser test")
        os.makedirs(FIX, exist_ok=True)
        fixtures = {
            "agents.json": charm.get("/v1/agents").json(),
            "inbox.json": inbox,
            "thread_ops_pending.json": thread_ops,
            "thread_coder_reply.json": th,
        }
        for name, data in fixtures.items():
            with open(os.path.join(FIX, name), "w") as fh:
                json.dump(data, fh, indent=1)
        ok(f"{len(fixtures)} fixtures -> firmware/test/fixtures/")

        step("bridge logs contain no secrets")
        logf.flush()
        logf.seek(0)
        log = logf.read()
        for s in (charm_key, hook_key, "mock-hermes-key"):
            assert s not in log, "secret leaked into bridge log!"
        ok(f"{len(log.splitlines())} log lines checked; first: {log.splitlines()[0][:110]!r}")
        print("\nE2E PASS")
        return 0
    finally:
        for p in procs:
            p.send_signal(signal.SIGINT)
        for p in procs:
            try:
                p.wait(5)
            except subprocess.TimeoutExpired:
                p.kill()


if __name__ == "__main__":
    sys.exit(main())
