"""Deploy probe (RT-05): check every registry entry against its Hermes gateway.

  sudo systemd-run --pty --wait -p User=charmbridge \
       -p EnvironmentFile=/etc/charm-bridge/charm-bridge.env \
       /opt/charm-bridge/.venv/bin/python -m charm_bridge.probe

Prints Ready/Failed per agent. Never prints keys.
"""
from __future__ import annotations

import asyncio
import sys

from .config import Settings
from .hermes import HermesClient
from .registry import load_registry


async def run() -> int:
    s = Settings.from_env()
    agents = load_registry(s.registry_path)
    client = HermesClient(s.env, 15.0)
    bad = 0
    try:
        for a in agents.values():
            status, detail = await client.probe(a)
            bad += status != "ready"
            print(f"{a.name:<12} {status.upper():<13} {detail}")
    finally:
        await client.aclose()
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(asyncio.run(run()))
