# hermes-charm firmware

ESP-IDF firmware for the [Waveshare ESP32-S3-Touch-AMOLED-1.75](https://www.waveshare.com/esp32-s3-touch-amoled-1.75.htm)
(CO5300 466×466 QSPI AMOLED, CST9217 touch, AXP2101 PMIC, dual ES7210 mics).

Text-only UI (LVGL). No audio output path.

## Build

```bash
cd firmware
# If you use the PlatformIO-bundled ESP-IDF layout on this box:
#   . tools/idf-env.sh
idf.py set-target esp32s3
idf.py build
idf.py -p PORT flash monitor
```

`CHARM_FW_VERSION` lives in `main/charm_settings.h`. Default bridge URL placeholder:
`https://bridge.local:8443` (override in the setup portal / NVS with your `<BRIDGE_HOST>`).

## First-run setup

No saved Wi-Fi → SoftAP `HermesCharm-XXXX` (last two MAC bytes) with an on-screen password + QR.
Captive portal at `192.168.4.1`: Wi-Fi SSID/password, bridge URL, charm API key, optional TLS fingerprint.
Stored in NVS only.

## Dial agents

Example dial (change ids/names in `main/model.h` **and** `bridge/agents.yaml` together):

`mail`, `research`, `coder`, `home`, `notes`, `writer`, `ops`

## USB helpers

| Tool | Purpose |
|---|---|
| `tools/set-wifi.py` | Push Wi-Fi / bridge settings over USB-Serial/JTAG |
| `tools/load-wifi-payload.py` | One-shot payload loader (shreds the temp file) |
| `tools/provision-bridge.py` | Fetch bridge cert fingerprint + push bridge URL/key |
| `tools/sign_fw.py` | `genkey` / `sign` / `verify` for OTA manifests |
| `tools/make_dist.py` | Package app + merged image + signed manifest |

Secrets never go in git. Prefer env vars + `Read-Host` / secret prompts locally.

## OTA

Dual OTA partitions + rollback bootloader. Images are signed with ECDSA P-256:

```bash
python tools/sign_fw.py genkey          # once; writes main/fw_pubkey.h + private PEM (0600)
python tools/make_dist.py --sign "notes"
# stage the -app.bin + .manifest.json on the bridge (see bridge/scripts/stage-firmware.sh)
```

The public tree’s `main/fw_pubkey.h` is an **example** key — replace it before you ship updates.

## Simulator

```bash
# needs firmware/managed_components/lvgl__lvgl from a prior idf.py build
python3 sim/build_sim.py
# PNGs land in sim/out/ — copy curated shots to docs/screenshots/
```

## Host tests

```bash
python3 test/run_host_tests.py
```
