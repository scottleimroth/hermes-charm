# AGENTS.md — PUBLIC tree

This directory is the **public** hermes-charm tree intended for GitHub.

**Never add** real agent names, LAN IPs, Wi-Fi SSIDs/passwords, API keys, hook keys,
device MACs, TLS fingerprints, signing private keys, usernames, home paths, or other
personal info.

- Example agents live in `bridge/agents.yaml` / `bridge/agents.mock.yaml` (Mail, Research, Coder, Home, Notes, Writer, Ops).
- Example bridge URL default is `https://bridge.local:8443` (set your own `<BRIDGE_HOST>` at install / setup).
- Generate your own OTA signing key with `python firmware/tools/sign_fw.py genkey` — never commit `*.pem`.
- Port changes here only after scrubbing anything private out of the private setup.
