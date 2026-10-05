#!/usr/bin/env bash
# Stage a signed charm firmware for OTA on the Pi bridge (bridge >= 1.1.0).
#   sudo bash scripts/stage-firmware.sh hermes-charm-v1.1.1.manifest.json hermes-charm-v1.1.1-app.bin
#   sudo bash scripts/stage-firmware.sh --clear        # stop offering any update
# The manifest is signed on the box (firmware/tools/sign_fw.py); no signing key ever lives on the Pi.
# The charm still asks the operator (hold Install) before installing anything.
set -euo pipefail
[[ $EUID -eq 0 ]] || { echo "run with sudo"; exit 1; }
DIR="${CHARM_FIRMWARE_DIR:-/var/lib/charm-bridge-firmware}"
install -d -m 0750 -o root -g charmbridge "$DIR"
if [[ "${1:-}" == "--clear" ]]; then
  rm -f "$DIR/manifest.json"
  echo "no update offered now (images kept in $DIR)"; exit 0
fi
MAN="${1:?manifest.json}"; BIN="${2:?app.bin}"
read -r VER SIZE SHA IMG < <(python3 - "$MAN" <<'PY'
import json, sys
m = json.load(open(sys.argv[1]))
print(m["version"], m["size"], m["sha256"], m["image"])
PY
)
[[ "$IMG" == "hermes-charm-v$VER-app.bin" ]] || { echo "manifest image name $IMG unexpected"; exit 1; }
[[ "$(stat -c %s "$BIN")" == "$SIZE" ]] || { echo "size mismatch: $BIN vs manifest $SIZE"; exit 1; }
[[ "$(sha256sum "$BIN" | cut -d' ' -f1)" == "$SHA" ]] || { echo "sha256 mismatch: $BIN vs manifest"; exit 1; }
# image first, manifest last (atomic rename), so the bridge never offers a half-copied file
install -m 0640 -o root -g charmbridge "$BIN" "$DIR/$IMG"
install -m 0640 -o root -g charmbridge "$MAN" "$DIR/.manifest.json.new"
mv -f "$DIR/.manifest.json.new" "$DIR/manifest.json"
echo "staged $VER ($SIZE bytes, sha256 $SHA) in $DIR"
echo "check: curl -sk https://127.0.0.1:8443/healthz ; journalctl -u charm-bridge -n 5"
