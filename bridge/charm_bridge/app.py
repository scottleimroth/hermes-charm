"""FastAPI app: the charm <-> Hermes JSON API.

Charm auth : Authorization: Bearer <CHARM_CLIENT_TOKEN>  +  X-Charm-Device: <MAC> (allowlisted)
Hook auth  : Authorization: Bearer <CHARM_HOOK_TOKEN>   (only for POST /v1/ping)
Voice      : POST /v1/stt?agent=<id> (charm auth; raw 16 kHz mono s16le; transcript back, audio never kept)
Firmware   : GET /v1/firmware/latest + /v1/firmware/<version>.bin (charm auth; staged by an admin, signed on the box)
"""
from __future__ import annotations

import asyncio
import contextlib
import logging
import time
from typing import Literal

from fastapi import Depends, FastAPI, HTTPException, Query, Request
from fastapi.responses import FileResponse, JSONResponse
from pydantic import BaseModel, Field

from . import __version__
from .config import Settings
from .firmware import FirmwareStore
from .stt import SttClient, SttError
from .hermes import HermesClient, HermesError
from .registry import Agent
from .security import RateLimiter, bearer_from, device_ok, install_redaction, key_ok
from .store import Store

log = logging.getLogger("charm_bridge")


# ---------------------------------------------------------------- models
class MessageIn(BaseModel):
    text: str = Field(min_length=1, max_length=500)


class ApprovalIn(BaseModel):
    decision: Literal["yes", "no"]
    hold_confirmed: bool = False
    note: str | None = Field(default=None, max_length=200)


class PingIn(BaseModel):
    agent: str = Field(min_length=1, max_length=32)
    text: str = Field(min_length=1, max_length=2000)
    kind: Literal["message", "question", "approval", "info"] = "message"
    risk: Literal["low", "high"] = "low"
    approval_ref: str | None = Field(default=None, max_length=200)  # opaque Hermes id, passed through
    needs_you: bool | None = None
    dedupe_key: str | None = Field(default=None, max_length=100)
    ttl_s: float | None = Field(default=None, ge=30, le=7 * 86400)


# ---------------------------------------------------------------- bridge core
class Bridge:
    def __init__(self, settings: Settings, agents: dict[str, Agent], store: Store, hermes: HermesClient):
        self.s = settings
        self.agents = agents
        self.store = store
        self.hermes = hermes
        self.rl = RateLimiter()
        self.health: dict[str, dict] = {
            a.id: {"status": "unconfigured" if not a.base_url else "unknown", "detail": "", "checked": 0}
            for a in agents.values()}
        for a in agents.values():
            if a.refused_reason:
                self.health[a.id] = {"status": "failed", "detail": a.refused_reason, "checked": 0}
        self.busy: dict[str, int] = {a: 0 for a in agents}
        self._tasks: set[asyncio.Task] = set()

    def spawn(self, coro) -> None:
        t = asyncio.create_task(coro)
        self._tasks.add(t)
        t.add_done_callback(self._tasks.discard)

    async def drain(self, timeout: float = 10.0) -> None:
        if self._tasks:
            await asyncio.wait_for(asyncio.gather(*list(self._tasks), return_exceptions=True), timeout)

    def agent_or_404(self, agent_id: str) -> Agent:
        a = self.agents.get(agent_id.lower())
        if not a:
            raise HTTPException(404, "unknown agent")
        return a

    def card(self, text: str) -> str:
        n = self.s.reply_card_chars * 4  # charm paginates/scrolls; keep payload small
        return text if len(text) <= n else text[: n - 1] + "\u2026"

    def item_json(self, row) -> dict:
        a = self.agents.get(row["agent"])
        out = {
            "id": row["id"], "agent": row["agent"], "agent_name": a.name if a else row["agent"],
            "direction": row["direction"], "kind": row["kind"], "text": self.card(row["text"]),
            "needs_you": bool(row["needs_you"]), "created": row["created"], "approval": None,
        }
        if row["approval_id"]:
            ap = self.store.get_approval(row["approval_id"])
            if ap:
                out["approval"] = {"id": ap["id"], "risk": ap["risk"], "status": ap["status"],
                                   "hold_to_confirm": ap["risk"] == "high"}
        return out

    # ---- upstream work (background) ----
    async def run_chat(self, agent: Agent, text: str) -> None:
        self.busy[agent.id] += 1
        try:
            hist = []
            for m in self.store.thread(agent.id, limit=11)[:-1]:
                if m["kind"] in ("info", "error"):
                    continue
                hist.append({"role": "assistant" if m["direction"] == "agent" else "user", "content": m["text"]})
            try:
                reply = await self.hermes.chat(agent, hist, text)
                self.store.add_message(agent.id, "agent", "reply", reply or "(empty reply)")
                self.health[agent.id] = {"status": "ready", "detail": "ok", "checked": time.time()}
            except HermesError as exc:
                log.warning("chat to %s failed: %s", agent.id, exc)
                self.store.add_message(agent.id, "agent", "error", f"Couldn't reach {agent.name}: {exc}")
        finally:
            self.busy[agent.id] -= 1

    async def forward_decision(self, agent: Agent, ap, question: str) -> None:
        ref = ap["upstream_ref"] or ap["id"]
        text = (f"[charm-approval] approval_id={ref} decision={ap['status']}"
                + (f" note={ap['note']}" if ap["note"] else "")
                + f"\nQuestion was: {question[:300]}")
        self.busy[agent.id] += 1
        try:
            try:
                reply = await self.hermes.chat(agent, [], text)
                self.store.set_forwarded(ap["id"], "ok")
                if reply:
                    self.store.add_message(agent.id, "agent", "reply", reply)
            except HermesError as exc:
                self.store.set_forwarded(ap["id"], "failed")
                log.warning("forward approval %s to %s failed: %s", ap["id"], agent.id, exc)
                self.store.add_message(agent.id, "agent", "error",
                                       f"Your {ap['status'].upper()} was saved but {agent.name} didn't get it yet: {exc}")
        finally:
            self.busy[agent.id] -= 1

    async def probe_all(self) -> None:
        for a in self.agents.values():
            status, detail = await self.hermes.probe(a)
            self.health[a.id] = {"status": status, "detail": detail, "checked": time.time()}


# ---------------------------------------------------------------- app factory
def create_app(settings: Settings, agents: dict[str, Agent], store: Store | None = None,
               hermes: HermesClient | None = None, run_probes: bool = True,
               stt: SttClient | None = None) -> FastAPI:
    store = store or Store(settings.db_path)
    hermes = hermes or HermesClient(settings.env, settings.hermes_timeout_s)
    bridge = Bridge(settings, agents, store, hermes)
    stt = stt or SttClient([settings.stt_url, settings.stt_fallback_url], settings.stt_timeout_s)
    install_redaction(settings.secret_values())

    @contextlib.asynccontextmanager
    async def lifespan(app: FastAPI):
        task = None
        if run_probes and settings.probe_interval_s > 0:
            async def loop():
                while True:
                    with contextlib.suppress(Exception):
                        await bridge.probe_all()
                    await asyncio.sleep(settings.probe_interval_s)
            task = asyncio.create_task(loop())
        yield
        if task:
            task.cancel()
        with contextlib.suppress(Exception):
            await bridge.drain(5)
        await hermes.aclose()
        await stt.aclose()

    app = FastAPI(title="Hermes charm bridge", version=__version__, lifespan=lifespan,
                  docs_url=None, redoc_url=None, openapi_url=None)  # no debug endpoints (RT-01)
    app.state.bridge = bridge
    firmware = FirmwareStore(settings.firmware_dir)

    @app.middleware("http")
    async def guard(request: Request, call_next):
        cl = request.headers.get("content-length")
        cap = settings.stt_max_bytes if request.url.path == "/v1/stt" else settings.max_body_bytes
        if cl and cl.isdigit() and int(cl) > cap:
            return JSONResponse({"detail": "body too large"}, status_code=413)
        t0 = time.monotonic()
        resp = await call_next(request)
        # access log without headers / tokens / query strings
        log.info("%s %s -> %s (%.0f ms)", request.method, request.url.path, resp.status_code,
                 (time.monotonic() - t0) * 1000)
        return resp

    def client_ip(request: Request) -> str:
        return request.client.host if request.client else "?"

    def auth_fail(request: Request, msg: str) -> HTTPException:
        bridge.rl.allow("authfail:" + client_ip(request), 10_000)
        log.warning("auth failed from %s: %s", client_ip(request), msg)
        return HTTPException(401, "unauthorized")

    def lockout_check(request: Request) -> None:
        if bridge.rl.count("authfail:" + client_ip(request)) >= settings.rl_auth_fail_per_min:
            raise HTTPException(429, "too many failed attempts, wait a minute")

    charm_fw: dict[str, str] = {}

    async def charm_auth(request: Request) -> str:
        lockout_check(request)
        if not key_ok(bearer_from(request.headers.get("authorization")), settings.charm_client_token):
            raise auth_fail(request, "bad charm key")
        dev = request.headers.get("x-charm-device") or request.headers.get("x-charm-device-id")
        mac = device_ok(dev, settings.device_allowlist)
        if not mac:
            raise auth_fail(request, "device not on allowlist")
        if not bridge.rl.allow("charm:" + mac, settings.rl_charm_per_min):
            raise HTTPException(429, "slow down")
        ua = request.headers.get("user-agent", "")
        if ua.startswith("hermes-charm/"):
            ver = ua.split("/", 1)[1][:24]
            if charm_fw.get(mac) != ver:
                log.info("charm %s runs firmware %s%s", mac, ver,
                         f" (was {charm_fw[mac]})" if mac in charm_fw else "")
                charm_fw[mac] = ver
        return mac

    async def hook_auth(request: Request) -> str:
        lockout_check(request)
        if not key_ok(bearer_from(request.headers.get("authorization")), settings.hook_api_key):
            raise auth_fail(request, "bad hook key")
        if not bridge.rl.allow("ping", settings.rl_ping_per_min):
            raise HTTPException(429, "ping rate limit")
        return "hook"

    # ------------------------------------------------------------ routes
    @app.get("/healthz")
    async def healthz():
        ready = sum(1 for h in bridge.health.values() if h["status"] == "ready")
        return {"ok": True, "version": __version__, "agents_ready": ready, "agents_total": len(agents),
                "time": time.time()}

    # ------------------------------------------------------------ voice -> text
    @app.post("/v1/stt")
    async def speech_to_text(request: Request, agent: str | None = Query(default=None, max_length=32),
                             mac: str = Depends(charm_auth)):
        if not bridge.rl.allow("stt:" + mac, settings.rl_stt_per_10min, 600):
            raise HTTPException(429, "too many voice clips, wait a few minutes")
        buf = bytearray()
        async for chunk in request.stream():
            buf += chunk
            if len(buf) > settings.stt_max_bytes:
                raise HTTPException(413, "clip too long")
        if len(buf) < 16000 or len(buf) % 2:          # < 0.5 s, or not 16-bit samples
            raise HTTPException(400, "clip too short or malformed")
        sel = agents.get((agent or "").lower())
        names = [a.name for a in agents.values() if not a.refused_reason]
        if sel:
            names = [sel.name] + [n for n in names if n != sel.name]
        audio_s = len(buf) / 32000
        t0 = time.monotonic()
        try:
            out = await stt.transcribe(bytes(buf), names)
        except SttError as exc:
            log.warning("stt: failed (%s)", exc)
            raise HTTPException(503, "speech-to-text unavailable")
        finally:
            buf = None
        ms = int((time.monotonic() - t0) * 1000)
        log.info("stt: %.1f s audio -> %d chars in %d ms (%s)", audio_s, len(out["text"]), ms, out["model"])
        return {"text": out["text"], "audio_s": round(audio_s, 2), "stt_ms": ms, "model": out["model"]}

    # ------------------------------------------------------------ firmware (OTA)
    @app.get("/v1/firmware/latest")
    async def firmware_latest(mac: str = Depends(charm_auth)):
        got = await asyncio.to_thread(firmware.latest)
        if not got:
            raise HTTPException(404, "no firmware staged")
        return got[0]

    @app.get("/v1/firmware/{name}")
    async def firmware_image(name: str, mac: str = Depends(charm_auth)):
        got = await asyncio.to_thread(firmware.latest)
        if not got or name != got[0]["version"] + ".bin":
            raise HTTPException(404, "not staged")
        if not bridge.rl.allow("fw:" + mac, settings.rl_firmware_per_hour, 3600):
            raise HTTPException(429, "too many firmware downloads, try later")
        log.info("serving firmware %s to %s", got[0]["version"], mac)
        return FileResponse(got[1], media_type="application/octet-stream",
                            headers={"Cache-Control": "no-store"})

    @app.get("/v1/agents")
    async def list_agents(mac: str = Depends(charm_auth)):
        c = store.counts()
        out = []
        for a in agents.values():
            pend = store.pending_approval_for(a.id)
            out.append({
                "id": a.id, "name": a.name,
                "unread": c.get(a.id, {}).get("unread", 0),
                "needs_you": c.get(a.id, {}).get("needs_you", 0) > 0 or pend is not None,
                "health": bridge.health[a.id]["status"],
                "break_glass": a.break_glass,
                "busy": bridge.busy.get(a.id, 0) > 0,
            })
        return {"agents": out, "cursor": store.max_id(), "time": time.time()}

    @app.get("/v1/inbox")
    async def inbox(since: int = Query(0, ge=0), limit: int = Query(20, ge=1, le=50),
                    mac: str = Depends(charm_auth)):
        rows = store.inbox(since, limit)
        items = [bridge.item_json(r) for r in rows]
        cursor = rows[-1]["id"] if rows else max(since, 0)
        return {"items": items, "cursor": cursor, "more": len(rows) == limit}

    @app.post("/v1/inbox/{item_id}/ack")
    async def ack(item_id: int, mac: str = Depends(charm_auth)):
        if not store.dismiss(item_id):
            raise HTTPException(404, "no such item")
        return {"ok": True}

    @app.get("/v1/threads/{agent_id}")
    async def thread(agent_id: str, limit: int = Query(10, ge=1, le=50), mark_read: bool = False,
                     mac: str = Depends(charm_auth)):
        a = bridge.agent_or_404(agent_id)
        rows = store.thread(a.id, limit)
        if mark_read:
            store.mark_read(a.id)
        pend = store.pending_approval_for(a.id)
        pend_json = None
        if pend:
            m = store.get_message(pend["message_id"])
            pend_json = {"id": pend["id"], "risk": pend["risk"], "hold_to_confirm": pend["risk"] == "high",
                         "text": bridge.card(m["text"]) if m else ""}
        return {
            "agent": {"id": a.id, "name": a.name, "break_glass": a.break_glass,
                      "health": bridge.health[a.id]["status"]},
            "messages": [bridge.item_json(r) for r in rows],
            "pending_approval": pend_json,
            "busy": bridge.busy.get(a.id, 0) > 0,
            "warning": "break-glass" if a.break_glass else None,
        }

    @app.post("/v1/threads/{agent_id}/read")
    async def read(agent_id: str, mac: str = Depends(charm_auth)):
        a = bridge.agent_or_404(agent_id)
        store.mark_read(a.id)
        return {"ok": True}

    @app.post("/v1/threads/{agent_id}/message", status_code=202)
    async def send_message(agent_id: str, body: MessageIn, mac: str = Depends(charm_auth)):
        a = bridge.agent_or_404(agent_id)
        if not bridge.rl.allow("msg:" + mac, settings.rl_messages_per_min):
            raise HTTPException(429, "too many messages")
        text = body.text.strip()
        if not text:
            raise HTTPException(422, "empty text")
        mid = store.add_message(a.id, "user", "message", text)
        store.mark_read(a.id)
        bridge.spawn(bridge.run_chat(a, text))
        return {"message_id": mid, "status": "queued"}

    @app.post("/v1/approvals/{approval_id}")
    async def approve(approval_id: str, body: ApprovalIn, mac: str = Depends(charm_auth)):
        if not bridge.rl.allow("approve:" + mac, settings.rl_approvals_per_min):
            raise HTTPException(429, "too many approvals, wait a minute")
        ap = store.get_approval(approval_id)
        if not ap:
            raise HTTPException(404, "no such approval")
        a = bridge.agent_or_404(ap["agent"])
        # bridge enforces risk policy (RT-10/RT-11): high-risk YES needs hold-to-confirm
        if body.decision == "yes" and ap["risk"] == "high" and not body.hold_confirmed:
            raise HTTPException(428, "hold to confirm required for high-risk approval")
        if not store.decide(approval_id, body.decision, body.note):
            cur = store.get_approval(approval_id)
            raise HTTPException(409, f"already {cur['status'] if cur else 'gone'}")
        ap = store.get_approval(approval_id)
        msg = store.get_message(ap["message_id"])
        store.add_message(a.id, "user", "message", "Yes" if body.decision == "yes" else "No")
        store.mark_read(a.id)
        bridge.spawn(bridge.forward_decision(a, ap, msg["text"] if msg else ""))
        return {"ok": True, "status": ap["status"]}

    @app.post("/v1/ping", status_code=201)
    async def ping(body: PingIn, who: str = Depends(hook_auth)):
        a = bridge.agent_or_404(body.agent)
        if not bridge.rl.allow("ping:" + a.id, settings.rl_ping_per_agent_per_min):
            raise HTTPException(429, "ping rate limit for agent")
        if body.dedupe_key:  # coalesce ping storms
            prev = store.find_recent_dedupe(a.id, body.dedupe_key)
            if prev:
                return JSONResponse({"item_id": prev["id"], "approval_id": prev["approval_id"],
                                     "coalesced": True}, status_code=200)
        risk = "high" if a.break_glass else body.risk  # break_glass agents (config flag): always high risk
        needs_you = body.needs_you if body.needs_you is not None else body.kind in ("question", "approval")
        mid = store.add_message(a.id, "agent", body.kind, body.text, needs_you=needs_you,
                                dedupe_key=body.dedupe_key)
        aid = None
        if body.kind in ("question", "approval"):
            aid = store.add_approval(a.id, mid, risk if body.kind == "approval" else
                                     ("high" if a.break_glass else "low"), body.approval_ref, body.ttl_s)
        return {"item_id": mid, "approval_id": aid, "coalesced": False}

    return app
