"""Run the bridge:  python -m charm_bridge

All config from env (see deploy/charm-bridge.env.example). Refuses to start
without TLS unless CHARM_ALLOW_PLAIN_HTTP=1 (bring-up only, then rotate key: RT-02).
"""
from __future__ import annotations

import hashlib
import logging
import ssl
import sys

import uvicorn

from .app import create_app
from .config import Settings
from .registry import load_registry


def cert_fingerprint(path: str) -> str:
    pem = open(path, "r", encoding="ascii").read()
    der = ssl.PEM_cert_to_DER_cert(pem)
    h = hashlib.sha256(der).hexdigest().upper()
    return ":".join(h[i:i + 2] for i in range(0, len(h), 2))


def main() -> int:
    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(name)s: %(message)s")
    log = logging.getLogger("charm_bridge")
    s = Settings.from_env()
    if not s.charm_client_token or not s.hook_api_key:
        log.error("CHARM_CLIENT_TOKEN and CHARM_HOOK_TOKEN must be set (EnvironmentFile)")
        return 2
    if not s.device_allowlist:
        log.error("CHARM_DEVICE_ALLOWLIST is empty: refusing to start (fail closed)")
        return 2
    tls = bool(s.tls_cert and s.tls_key)
    if not tls and not s.allow_plain_http:
        log.error("No TLS cert/key. Set CHARM_TLS_CERT/CHARM_TLS_KEY (or CHARM_ALLOW_PLAIN_HTTP=1 for bring-up only)")
        return 2
    agents = load_registry(s.registry_path)
    app = create_app(s, agents)
    if tls:
        log.info("TLS on. Pin this fingerprint on the charm: SHA256 %s", cert_fingerprint(s.tls_cert))
    else:
        log.warning("PLAIN HTTP (bring-up only). Rotate CHARM_CLIENT_TOKEN after TLS is on.")
    uvicorn.run(app, host=s.bind, port=s.port, workers=1, access_log=False, log_config=None,
                ssl_certfile=s.tls_cert or None, ssl_keyfile=s.tls_key or None,
                limit_concurrency=32, timeout_keep_alive=15)
    return 0


if __name__ == "__main__":
    sys.exit(main())
