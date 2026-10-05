#!/usr/bin/env bash
# Install charm-stt on the Pi: faster-whisper on 127.0.0.1:8766, used only by the charm bridge.
#   sudo bash deploy/install-stt.sh [--start]
# Needs the Systran faster-whisper-base model in a HuggingFace cache (MODEL_SRC) or downloads it.
# Touches nothing else: own user, /opt/charm-stt, one systemd unit.
set -euo pipefail
START=0; [[ "${1:-}" == "--start" ]] && START=1
[[ $EUID -eq 0 ]] || { echo "run with sudo"; exit 1; }
SRC="$(cd "$(dirname "$0")/.." && pwd)"
APP=/opt/charm-stt
FW_VER="${FW_VER:-1.2.1}"
MODEL_SRC="${MODEL_SRC:-/home/user/.cache/huggingface/hub/models--Systran--faster-whisper-base}"

id charmstt &>/dev/null || useradd --system --home-dir /nonexistent --no-create-home --shell /usr/sbin/nologin charmstt
install -d -m 0755 -o root -g root "$APP" "$APP/models"
install -m 0644 "$SRC/stt/charm_stt.py" "$APP/charm_stt.py"
if [[ ! -x $APP/.venv/bin/python ]] || ! "$APP/.venv/bin/python" -c "import faster_whisper" 2>/dev/null; then
  python3 -m venv "$APP/.venv"
  "$APP/.venv/bin/pip" install --quiet --upgrade pip
  "$APP/.venv/bin/pip" install --quiet "faster-whisper==$FW_VER"
fi
if [[ ! -f $APP/models/base/model.bin ]]; then
  snap=$(ls -d "$MODEL_SRC"/snapshots/*/ 2>/dev/null | head -1)
  [[ -n $snap ]] || { echo "model not found in $MODEL_SRC"; exit 1; }
  install -d -m 0755 "$APP/models/base"
  cp -L "$snap"/* "$APP/models/base/"
fi
chown -R root:root "$APP"; chmod -R go-w "$APP"; chmod -R a+rX "$APP"
install -m 0644 "$SRC/deploy/charm-stt.service" /etc/systemd/system/charm-stt.service
systemctl daemon-reload
systemctl enable charm-stt.service
[[ $START -eq 1 ]] && systemctl restart charm-stt.service
echo "charm-stt installed ($APP, model $(du -sh $APP/models/base | cut -f1)); check: curl -s 127.0.0.1:8766/healthz"
