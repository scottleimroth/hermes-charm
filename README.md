# hermes-charm

A round touch **charm** for your own [Nous Hermes](https://github.com/NousResearch) agents.

Hardware is a [Waveshare ESP32-S3-Touch-AMOLED-1.75](https://www.waveshare.com/esp32-s3-touch-amoled-1.75.htm) (466×466 AMOLED, capacitive touch). Optional LiPo on the board’s battery connector.

Talk to your agents from a dial on your wrist or desk: **text replies on screen**, **tap to talk** (on-device mics → local STT), and fat **Yes / No** approvals. Handy in public or quiet places where you want the answer as text, not audio.

![Dial](docs/screenshots/xpost-dial.png)

## Features

- **Agent dial** — up to 7 agents on a ring (example names: Mail, Research, Coder, Home, Notes, Writer, Ops). Unread / needs-you badges.
- **Threads** — short text cards, quick replies, tap-to-talk voice → text via the Pi `charm-stt` (faster-whisper) service.
- **Approvals** — Yes/No for normal questions; hold-to-confirm for high-risk actions; optional break-glass agents.
- **Setup hotspot** — first boot raises `HermesCharm-XXXX` SoftAP + captive portal for Wi-Fi, bridge URL, and charm key.
- **Signed Wi-Fi OTA** — ECDSA P-256 manifests, dual OTA slots, bootloader rollback; generate your own signing key.
- **Pinned TLS** — charm ↔ bridge over HTTPS with optional cert fingerprint pinning.

## Architecture

```mermaid
flowchart LR
  subgraph Charm["ESP32-S3 charm"]
    UI[LVGL dial / thread / Yes-No]
    MIC[ES7210 mics]
    OTA[Signed OTA + rollback]
  end
  subgraph BridgeHost["Bridge host (Pi or Docker)"]
    BR[charm-bridge HTTPS]
    STT[charm-stt faster-whisper]
    DB[(SQLite inbox)]
  end
  subgraph Agents["Your Hermes gateways"]
    A1[Mail]
    A2[Research]
    A3[Coder]
    A4["…"]
  end
  UI -->|HTTPS + charm key + device MAC| BR
  MIC -->|PCM /v1/stt| BR --> STT
  BR --> DB
  BR -->|Bearer per agent| A1 & A2 & A3 & A4
  A1 & A2 & A3 -.->|hooks POST /v1/ping| BR
  BR -->|signed firmware| OTA
```

| Path | What |
|---|---|
| `firmware/` | ESP-IDF firmware (see `firmware/README.md`) |
| `bridge/` | FastAPI + SQLite bridge, systemd units, optional Docker |
| `bridge/stt/` | `charm-stt` faster-whisper microservice |
| `firmware/sim/` | Headless LVGL simulator → PNG screenshots |
| `docs/screenshots/` | UI renders with example agent names |

## Quick start

### 1. Flash the firmware

Needs [ESP-IDF](https://docs.espressif.com/projects/esp-idf/) 5.x (this tree was built against 5.5.x).

```bash
cd firmware
# optional: . tools/idf-env.sh   # if you use the PlatformIO-bundled IDF layout
idf.py set-target esp32s3
idf.py build
idf.py -p /dev/ttyACM0 flash monitor   # or COMx on Windows
```

On first boot, join the on-screen SoftAP, open the captive page, and enter your Wi-Fi plus bridge URL (default placeholder `https://bridge.local:8443` — change it to your `<BRIDGE_HOST>`).

### 2. Configure example agents

Copy and edit the example registry:

```bash
cp bridge/agents.yaml /etc/charm-bridge/agents.yaml   # or mount it for Docker
```

Ids must match the firmware dial in `firmware/main/model.h`. Point each `base_url` at your Hermes API root (no `/v1`) and set the matching `HERMES_KEY_*` env vars. Keys never go in the YAML.

### 3. Run the bridge

**Docker (bring-up):**

```bash
cd bridge
# put real CHARM_CLIENT_TOKEN / CHARM_HOOK_TOKEN / HERMES_KEY_* in your shell or a local env file
docker compose -f docker-compose.example.yml up --build
```

**systemd on a Pi:**

```bash
sudo bash bridge/deploy/install.sh --start
sudo bash bridge/deploy/install-stt.sh --start   # local STT on 127.0.0.1:8766
```

Fill `/etc/charm-bridge/charm-bridge.env` (mode `0600`) from `bridge/deploy/charm-bridge.env.example`. Set `CHARM_DEVICE_ALLOWLIST` to your ESP32 STA MAC.

### 4. Generate an OTA signing key

```bash
python firmware/tools/sign_fw.py genkey
# writes ~/.config/hermes-charm/fw-signing-p256.pem (0600) and firmware/main/fw_pubkey.h
# rebuild + USB-flash once so the charm trusts your public key
python firmware/tools/sign_fw.py sign firmware/dist/hermes-charm-vX.Y.Z-app.bin --notes "my build"
```

Never commit `*.pem`. The public tree ships only an **example** `fw_pubkey.h` — replace it with yours.

### 5. Add Wi-Fi later

Use the hotspot page again (hold to reset setup), or the USB provisioning helpers in `firmware/tools/set-wifi.py` / `load-wifi-payload.py`.

## Screenshots

Placeholder agents only: Mail, Research, Coder, Home, Notes, Writer, Ops.

| Agent dial | Tap to talk | Yes / No |
|---|---|---|
| ![Agent dial](docs/screenshots/xpost-dial.png) | ![Voice recording](docs/screenshots/20_thread_recording.png) | ![Yes and No approvals](docs/screenshots/06_thread_question_yes_no.png) |

## Development

```bash
# Bridge tests
cd bridge
python3 -m venv .venv && .venv/bin/pip install -r requirements-dev.txt
.venv/bin/python -m pytest -q
.venv/bin/python scripts/e2e_mock.py

# LVGL simulator screenshots
python firmware/sim/build_sim.py   # see script header / firmware/sim/
```

## Credits

- [Nous Research](https://nousresearch.com/) — Hermes agents.
- [Hermes Gadget SDK](https://github.com/Adolanium/hermes-gadget-sdk) by [@adolandev](https://github.com/adolandev) — OTA rollback and ES7210 mic bring-up adapted under MIT (see `NOTICE`).
- [Waveshare](https://www.waveshare.com/) — ESP32-S3-Touch-AMOLED-1.75 board.
- LVGL, ESP-IDF, faster-whisper, FastAPI — upstream projects as used in-tree.

## License

MIT — see `LICENSE`. Third-party notices in `NOTICE`.
