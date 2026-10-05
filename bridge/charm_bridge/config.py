"""Settings come only from the environment (systemd EnvironmentFile on the Pi).

Nothing secret has a default. Missing keys = the bridge refuses to serve that path.
"""
from __future__ import annotations

import os
import re
from dataclasses import dataclass, field

MAC_RE = re.compile(r"^[0-9a-f]{2}(:[0-9a-f]{2}){5}$")


def normalize_mac(value: str | None) -> str:
    if not value:
        return ""
    v = value.strip().lower().replace("-", ":")
    if re.fullmatch(r"[0-9a-f]{12}", v):
        v = ":".join(v[i:i + 2] for i in range(0, 12, 2))
    return v if MAC_RE.match(v) else ""


def _bool(v: str | None, default: bool = False) -> bool:
    if v is None:
        return default
    return v.strip().lower() in {"1", "true", "yes", "on"}


@dataclass
class Settings:
    charm_client_token: str = ""
    hook_api_key: str = ""
    device_allowlist: set[str] = field(default_factory=set)
    db_path: str = "charm-bridge.sqlite3"
    registry_path: str = "agents.yaml"
    bind: str = "0.0.0.0"
    port: int = 8443
    tls_cert: str = ""
    tls_key: str = ""
    allow_plain_http: bool = False
    hermes_timeout_s: float = 60.0
    probe_interval_s: float = 120.0
    max_body_bytes: int = 16 * 1024
    max_text_chars: int = 500
    reply_card_chars: int = 280
    # rate limits (events per 60 s)
    rl_charm_per_min: int = 240
    rl_approvals_per_min: int = 10
    rl_messages_per_min: int = 20
    rl_ping_per_min: int = 60
    rl_ping_per_agent_per_min: int = 20
    rl_auth_fail_per_min: int = 10
    rl_firmware_per_hour: int = 6
    firmware_dir: str = "/var/lib/charm-bridge-firmware"
    stt_url: str = "http://127.0.0.1:8766/transcribe"
    stt_fallback_url: str = ""
    stt_max_bytes: int = 1_000_000          # 31 s of 16 kHz mono s16le
    stt_timeout_s: float = 60.0
    rl_stt_per_10min: int = 20
    env: dict[str, str] = field(default_factory=dict)

    @classmethod
    def from_env(cls, env: dict[str, str] | None = None) -> "Settings":
        e = dict(os.environ if env is None else env)
        allow = {normalize_mac(x) for x in e.get("CHARM_DEVICE_ALLOWLIST", "").split(",")}
        allow.discard("")
        s = cls(
            charm_client_token=e.get("CHARM_CLIENT_TOKEN", ""),
            hook_api_key=e.get("CHARM_HOOK_TOKEN", ""),
            device_allowlist=allow,
            db_path=e.get("CHARM_DB_PATH", "charm-bridge.sqlite3"),
            registry_path=e.get("CHARM_REGISTRY", "agents.yaml"),
            bind=e.get("CHARM_BIND", "0.0.0.0"),
            port=int(e.get("CHARM_PORT", "8443")),
            tls_cert=e.get("CHARM_TLS_CERT", ""),
            tls_key=e.get("CHARM_TLS_KEY", ""),
            allow_plain_http=_bool(e.get("CHARM_ALLOW_PLAIN_HTTP")),
            hermes_timeout_s=float(e.get("CHARM_HERMES_TIMEOUT_S", "60")),
            probe_interval_s=float(e.get("CHARM_PROBE_INTERVAL_S", "120")),
            firmware_dir=e.get("CHARM_FIRMWARE_DIR", "/var/lib/charm-bridge-firmware"),
            stt_url=e.get("CHARM_STT_URL", "http://127.0.0.1:8766/transcribe"),
            stt_fallback_url=e.get("CHARM_STT_FALLBACK_URL", ""),
            env=e,
        )
        if s.charm_client_token and len(s.charm_client_token) < 24:
            raise ValueError("CHARM_CLIENT_TOKEN must be at least 24 characters")
        if s.hook_api_key and len(s.hook_api_key) < 24:
            raise ValueError("CHARM_HOOK_TOKEN must be at least 24 characters")
        if s.charm_client_token and s.charm_client_token == s.hook_api_key:
            raise ValueError("CHARM_HOOK_TOKEN must differ from CHARM_CLIENT_TOKEN")
        return s

    def secret_values(self) -> list[str]:
        """Every value we must never log (used by the redaction filter)."""
        out = [self.charm_client_token, self.hook_api_key]
        out += [v for k, v in self.env.items() if k.startswith("HERMES_KEY_")]
        return [v for v in out if v and len(v) >= 8]
