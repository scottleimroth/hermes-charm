"""Speech-to-text relay (bridge 1.2.0): charm PCM -> local charm-stt (faster-whisper) -> text.

Audio stays in memory: received, forwarded, dropped. Never logged, never written. The transcript is
returned to the charm only (the operator confirms it on screen before anything is sent to an agent)."""
from __future__ import annotations

import logging

import httpx

log = logging.getLogger("charm_bridge.stt")


class SttError(Exception):
    pass


class SttClient:
    def __init__(self, urls: list[str], timeout_s: float = 60.0, transport: httpx.AsyncBaseTransport | None = None):
        self.urls = [u for u in urls if u]
        self._client = httpx.AsyncClient(timeout=timeout_s, transport=transport)

    async def aclose(self) -> None:
        await self._client.aclose()

    async def transcribe(self, pcm: bytes, hints: list[str]) -> dict:
        if not self.urls:
            raise SttError("no STT service configured")
        last = "unreachable"
        for url in self.urls:
            try:
                r = await self._client.post(url, content=pcm, headers={
                    "Content-Type": "application/octet-stream", "X-Hints": ",".join(hints)})
                if r.status_code == 200:
                    out = r.json()
                    text = out.get("text", "")
                    if not isinstance(text, str):
                        raise SttError("bad STT reply")
                    return {"text": text[:2000], "stt_ms": int(out.get("stt_ms", 0)),
                            "model": str(out.get("model", ""))[:32]}
                last = f"HTTP {r.status_code}"
            except (httpx.HTTPError, ValueError) as exc:
                last = type(exc).__name__
            log.warning("STT service %s failed: %s", url.split("//")[-1].split("/")[0], last)
        raise SttError(last)
