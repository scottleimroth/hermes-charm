"""Client for Hermes gateways: OpenAI-style POST {base_url}/v1/chat/completions.

The Hermes approval API shape is NOT known yet (PLAN-FINAL RT-16). v1 forwards
the operator's decision as a structured chat message so the agent sees it; swap in a
real approval endpoint only after reading the live Hermes hook shape with
the operator's OK.
"""
from __future__ import annotations

import logging

import httpx

from .registry import Agent

log = logging.getLogger("charm_bridge.hermes")

SYSTEM_PROMPT = (
    "You are being contacted through the Hermes charm, a small round touch screen. "
    "Replies are shown as on-screen text only (no audio output). "
    "Reply in short plain text (aim for under 280 characters), no markdown tables or code blocks. "
    "If you need a decision, ask one clear yes/no question."
)


class HermesError(RuntimeError):
    pass


class HermesClient:
    def __init__(self, env: dict[str, str], timeout_s: float = 60.0,
                 transport: httpx.AsyncBaseTransport | None = None):
        self.env = env
        self.timeout_s = timeout_s
        self._client = httpx.AsyncClient(timeout=timeout_s, transport=transport)

    async def aclose(self) -> None:
        await self._client.aclose()

    def _headers(self, agent: Agent) -> dict[str, str]:
        key = self.env.get(agent.key_env, "") if agent.key_env else ""
        if not key:
            raise HermesError(f"no key configured for {agent.id} (env {agent.key_env or '?'})")
        return {"Authorization": f"Bearer {key}", "Content-Type": "application/json"}

    async def chat(self, agent: Agent, history: list[dict], user_text: str) -> str:
        if not agent.configured:
            raise HermesError(agent.refused_reason or f"{agent.name} has no Hermes URL configured yet")
        messages = [{"role": "system", "content": SYSTEM_PROMPT}] + history + [
            {"role": "user", "content": user_text}]
        body = {"messages": messages, "stream": False}
        if agent.model:
            body["model"] = agent.model
        try:
            r = await self._client.post(f"{agent.base_url}/v1/chat/completions",
                                        json=body, headers=self._headers(agent))
        except httpx.HTTPError as exc:
            raise HermesError(f"{agent.name} unreachable ({type(exc).__name__})") from None
        if r.status_code != 200:
            raise HermesError(f"{agent.name} returned HTTP {r.status_code}")
        try:
            data = r.json()
            return str(data["choices"][0]["message"]["content"]).strip()
        except Exception:
            raise HermesError(f"{agent.name} sent an unexpected reply shape") from None

    async def probe(self, agent: Agent) -> tuple[str, str]:
        """Return (status, detail): ready | failed | unconfigured."""
        if agent.refused_reason:
            return "failed", agent.refused_reason
        if not agent.base_url:
            return "unconfigured", "no base_url yet"
        try:
            r = await self._client.get(f"{agent.base_url}/v1/models", headers=self._headers(agent),
                                       timeout=10.0)
        except HermesError as exc:
            return "failed", str(exc)
        except httpx.HTTPError as exc:
            return "failed", type(exc).__name__
        if r.status_code != 200:
            return "failed", f"HTTP {r.status_code}"
        try:
            models = [m.get("id", "") for m in r.json().get("data", [])]
        except Exception:
            return "failed", "bad /v1/models body"
        owned = " ".join(str(m) for m in r.json().get("data", []))
        if "litellm" in owned.lower():
            return "failed", "looks like LiteLLM, not a Hermes gateway"
        if agent.model and agent.model not in models:
            return "failed", f"model {agent.model} not offered"
        return "ready", "ok"
