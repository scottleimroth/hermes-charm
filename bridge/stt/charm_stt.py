"""charm-stt: local speech-to-text for the Hermes charm (faster-whisper, CPU, loopback only).

POST /transcribe   body = raw PCM s16le, 16 kHz, mono (<= 31 s)
                   header X-Hints: comma-separated names (agent names) used as the initial prompt
                -> {"text": str, "audio_s": float, "stt_ms": int, "model": str}
GET  /healthz   -> {"ok": true, "model": ...}

Audio is decoded from memory and never written anywhere. Logs carry sizes, durations and text length only.
One request at a time (plain HTTPServer). Bind 127.0.0.1 only: the bridge is the only client.
"""
from __future__ import annotations

import json
import logging
import os
import re
import time
from http.server import BaseHTTPRequestHandler, HTTPServer

import numpy as np
from faster_whisper import WhisperModel

log = logging.getLogger("charm_stt")
RATE = 16000
MAX_BYTES = 1_000_000
MODEL_DIR = os.environ.get("CHARM_STT_MODEL", "/opt/charm-stt/models/base")
MODEL_NAME = os.environ.get("CHARM_STT_MODEL_NAME", os.path.basename(MODEL_DIR.rstrip("/")))
THREADS = int(os.environ.get("CHARM_STT_THREADS", "3"))
BEAM = int(os.environ.get("CHARM_STT_BEAM", "3"))
BIND = os.environ.get("CHARM_STT_BIND", "127.0.0.1")
PORT = int(os.environ.get("CHARM_STT_PORT", "8766"))
NO_SPEECH = 0.6
# Whisper's well-known inventions on silence/noise (lowercased, punctuation stripped)
HALLUCINATIONS = {
    "thank you", "thanks for watching", "thank you for watching", "subtitles by the amaraorg community",
    "you", "bye", "please subscribe", "thank you very much", "so", "okay", "uh", "um",
}

model: WhisperModel | None = None


def norm(s: str) -> str:
    return re.sub(r"[^a-z0-9 ]+", "", s.lower()).strip()


def transcribe(pcm: bytes, hints: list[str]) -> dict:
    t0 = time.monotonic()
    audio = np.frombuffer(pcm, dtype="<i2").astype(np.float32) / 32768.0
    peak = float(np.max(np.abs(audio))) if audio.size else 0.0
    if 0 < peak < 0.5:                       # quiet charm mic: bring the peak up to ~0.9, at most 20x
        audio *= min(0.9 / peak, 20.0)
    prompt = ("Names: " + ", ".join(hints) + ".") if hints else None
    segs, _info = model.transcribe(audio, language="en", beam_size=BEAM, vad_filter=True,
                                   vad_parameters={"min_silence_duration_ms": 500},
                                   condition_on_previous_text=False, initial_prompt=prompt,
                                   without_timestamps=True)
    parts = []
    for s in segs:
        txt = s.text.strip()
        if not txt or s.no_speech_prob > NO_SPEECH:
            continue
        parts.append(txt)
    text = " ".join(parts).strip()
    if norm(text) in HALLUCINATIONS:
        text = ""
    return {"text": text, "audio_s": round(len(pcm) / 2 / RATE, 2),
            "stt_ms": int((time.monotonic() - t0) * 1000), "model": MODEL_NAME}


class Handler(BaseHTTPRequestHandler):
    server_version = "charm-stt"
    sys_version = ""

    def log_message(self, fmt, *args):   # no default access log (it would carry nothing secret, but keep quiet)
        pass

    def reply(self, code: int, obj: dict) -> None:
        body = json.dumps(obj).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.path == "/healthz":
            return self.reply(200, {"ok": model is not None, "model": MODEL_NAME})
        self.reply(404, {"detail": "not found"})

    def do_POST(self):
        if self.path != "/transcribe":
            return self.reply(404, {"detail": "not found"})
        try:
            n = int(self.headers.get("Content-Length", "0"))
        except ValueError:
            n = -1
        if n <= 0 or n > MAX_BYTES or n % 2:
            return self.reply(400, {"detail": "bad length"})
        pcm = self.rfile.read(n)
        if len(pcm) != n:
            return self.reply(400, {"detail": "short body"})
        hints = [h.strip()[:32] for h in self.headers.get("X-Hints", "").split(",") if h.strip()][:12]
        try:
            out = transcribe(pcm, hints)
        except Exception as exc:  # pragma: no cover
            log.error("transcribe failed: %s", type(exc).__name__)
            return self.reply(500, {"detail": "stt failed"})
        finally:
            pcm = None
        log.info("%.1f s audio -> %d chars in %d ms", out["audio_s"], len(out["text"]), out["stt_ms"])
        self.reply(200, out)


def main() -> None:
    global model
    logging.basicConfig(level=logging.INFO, format="%(levelname)s %(name)s: %(message)s")
    t0 = time.monotonic()
    model = WhisperModel(MODEL_DIR, device="cpu", compute_type="int8", cpu_threads=THREADS)
    # warm up so the first real clip isn't slow
    transcribe(np.zeros(RATE, dtype="<i2").tobytes(), [])
    log.info("model %s ready in %.1f s (threads %d, beam %d); listening on %s:%d",
             MODEL_NAME, time.monotonic() - t0, THREADS, BEAM, BIND, PORT)
    HTTPServer((BIND, PORT), Handler).serve_forever()


if __name__ == "__main__":
    main()
