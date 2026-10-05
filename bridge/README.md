# hermes-charm bridge

Small FastAPI + SQLite service. The charm talks only to this; this holds Hermes API keys and
talks to your Hermes gateways (`POST {base_url}/v1/chat/completions`).

## Tests

```bash
cd bridge
python3 -m venv .venv && .venv/bin/pip install -r requirements-dev.txt
.venv/bin/python -m pytest -q
.venv/bin/python scripts/e2e_mock.py
```

Mock Hermes: `.venv/bin/python -m charm_bridge.mock_hermes --port 18080` with `agents.mock.yaml`.

## Run

**Docker (example):** see `Dockerfile` + `docker-compose.example.yml`.

**systemd:** `sudo bash deploy/install.sh --start` then fill `/etc/charm-bridge/charm-bridge.env`
from `deploy/charm-bridge.env.example` (mode `0600`). Optional STT:
`sudo bash deploy/install-stt.sh --start`.

## Config

| Needed | Where |
|---|---|
| Example agents (`mail` … `ops`) | `agents.yaml` → usually `/etc/charm-bridge/agents.yaml` |
| `HERMES_KEY_MAIL` … `HERMES_KEY_OPS` | EnvironmentFile (`charm-bridge.env`) |
| `CHARM_CLIENT_TOKEN`, `CHARM_HOOK_TOKEN`, `CHARM_DEVICE_ALLOWLIST` | same env file |
| TLS cert/key | `/etc/charm-bridge/tls/` (install script can self-sign) |

## API (summary)

Charm auth: `Authorization: Bearer $CHARM_CLIENT_TOKEN` + `X-Charm-Device: <MAC on allowlist>`.
Hook auth (only `/v1/ping`): `Authorization: Bearer $CHARM_HOOK_TOKEN`.

| Method | Path | Notes |
|---|---|---|
| GET | `/healthz` | no auth |
| GET | `/v1/agents` | dial order, badges, health |
| GET | `/v1/inbox` | agent→user items |
| GET/POST | `/v1/threads/{agent}` | thread + message |
| POST | `/v1/approvals/{id}` | yes/no (+ hold for high risk) |
| POST | `/v1/ping` | Hermes hooks |
| GET | `/v1/firmware/latest` | signed OTA manifest |
| POST | `/v1/stt?agent=` | raw PCM → text (forwards to charm-stt) |

Keys stay in the env file; logs redact Bearer tokens and configured secrets. No `/docs` UI in production mode.
