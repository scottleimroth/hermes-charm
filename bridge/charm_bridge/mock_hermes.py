"""Mock Hermes: one process pretending to be all 7 dial Hermes gateways.

Each agent lives under /<agent_id>/v1/... so a registry entry like
  base_url: http://127.0.0.1:18080/mail
behaves like a real OpenAI-style Hermes API server. Every request is recorded so
tests/e2e can assert what the "agent" received. Box/dev use only.

Run:  python -m charm_bridge.mock_hermes --port 18080 --key mock-hermes-key
"""
from __future__ import annotations

import argparse
import time

from fastapi import FastAPI, HTTPException, Request

AGENTS = ["mail", "research", "coder", "home", "notes", "writer", "ops"]


def create_mock_app(expected_key: str = "mock-hermes-key", slow_agents: dict[str, float] | None = None,
                    extra_agents: list[str] | None = None) -> FastAPI:
    app = FastAPI(title="mock hermes", docs_url=None, redoc_url=None, openapi_url=None)
    app.state.received = []

    known = set(AGENTS) | set(extra_agents or [])

    def check(agent: str, request: Request) -> None:
        if agent not in known:
            raise HTTPException(404, "unknown agent")
        if request.headers.get("authorization") != f"Bearer {expected_key}":
            raise HTTPException(401, "bad key")

    @app.get("/{agent}/v1/models")
    async def models(agent: str, request: Request):
        check(agent, request)
        return {"object": "list", "data": [{"id": "hermes-agent", "object": "model", "owned_by": "hermes"}]}

    @app.post("/{agent}/v1/chat/completions")
    async def chat(agent: str, request: Request):
        check(agent, request)
        body = await request.json()
        msgs = body.get("messages", [])
        last = next((m["content"] for m in reversed(msgs) if m.get("role") == "user"), "")
        app.state.received.append({"agent": agent, "last_user": last, "n_messages": len(msgs),
                                   "system": msgs[0]["content"] if msgs and msgs[0].get("role") == "system" else "",
                                   "time": time.time()})
        if slow_agents and agent in slow_agents:
            import asyncio
            await asyncio.sleep(slow_agents[agent])
        if last.startswith("[charm-approval]"):
            decision = "yes" if "decision=yes" in last else "no"
            reply = f"Got your {decision.upper()}. Thanks." if decision == "yes" else "OK, I won't do it."
        else:
            reply = f"[{agent} mock] You said: {last[:120]}"
        return {"id": "chatcmpl-mock", "object": "chat.completion", "model": body.get("model") or "hermes-agent",
                "choices": [{"index": 0, "finish_reason": "stop",
                             "message": {"role": "assistant", "content": reply}}]}

    @app.get("/_mock/received")
    async def received():
        return {"received": app.state.received}

    return app


def main() -> None:
    import uvicorn
    p = argparse.ArgumentParser()
    p.add_argument("--host", default="127.0.0.1")
    p.add_argument("--port", type=int, default=18080)
    p.add_argument("--key", default="mock-hermes-key")
    a = p.parse_args()
    uvicorn.run(create_mock_app(a.key), host=a.host, port=a.port, log_level="warning")


if __name__ == "__main__":
    main()
