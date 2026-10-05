"""Auth, rate limits and log redaction (RT-01, RT-03, RT-10)."""
from __future__ import annotations

import hmac
import logging
import re
import time
from collections import defaultdict, deque

from .config import normalize_mac

BEARER_RE = re.compile(r"(?i)(bearer\s+)[A-Za-z0-9._~+/=-]+")


class RedactFilter(logging.Filter):
    """Never let a Bearer token or a configured secret reach a log line."""

    def __init__(self, secrets_: list[str]):
        super().__init__()
        self.secrets = sorted(set(secrets_), key=len, reverse=True)

    def _clean(self, s: str) -> str:
        s = BEARER_RE.sub(r"\1***", s)
        for sec in self.secrets:
            s = s.replace(sec, "***")
        return s

    def filter(self, record: logging.LogRecord) -> bool:
        try:
            msg = record.getMessage()
        except Exception:  # pragma: no cover
            return True
        clean = self._clean(msg)
        if clean != msg:
            record.msg, record.args = clean, ()
        return True


def install_redaction(secrets_: list[str]) -> RedactFilter:
    f = RedactFilter(secrets_)
    for name in ("", "uvicorn", "uvicorn.error", "uvicorn.access", "charm_bridge", "httpx"):
        lg = logging.getLogger(name)
        lg.filters = [x for x in lg.filters if not isinstance(x, RedactFilter)]
        lg.addFilter(f)
    for h in logging.getLogger().handlers:
        h.addFilter(f)
    # httpx logs full request lines at INFO; keep it quiet
    logging.getLogger("httpx").setLevel(logging.WARNING)
    return f


def bearer_from(header: str | None) -> str:
    if not header:
        return ""
    parts = header.split(None, 1)
    if len(parts) != 2 or parts[0].lower() != "bearer":
        return ""
    return parts[1].strip()


def key_ok(presented: str, expected: str) -> bool:
    if not expected or not presented:
        return False
    return hmac.compare_digest(presented.encode(), expected.encode())


def device_ok(device_header: str | None, allowlist: set[str]) -> str:
    """Return normalized MAC if allowed, else ''. Empty allowlist = fail closed."""
    mac = normalize_mac(device_header)
    return mac if mac and mac in allowlist else ""


class RateLimiter:
    """Sliding-window limiter, in memory (single worker by design, RT-04)."""

    def __init__(self) -> None:
        self._hits: dict[str, deque[float]] = defaultdict(deque)

    def allow(self, key: str, limit: int, window_s: float = 60.0) -> bool:
        now = time.monotonic()
        q = self._hits[key]
        while q and now - q[0] > window_s:
            q.popleft()
        if len(q) >= limit:
            return False
        q.append(now)
        return True

    def count(self, key: str, window_s: float = 60.0) -> int:
        now = time.monotonic()
        q = self._hits[key]
        while q and now - q[0] > window_s:
            q.popleft()
        return len(q)
