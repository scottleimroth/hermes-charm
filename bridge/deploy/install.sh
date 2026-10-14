#!/usr/bin/env bash
# Hermes charm bridge installer for the Raspberry Pi.
# Run on the machine that will host the bridge (typically a Raspberry Pi):
#   sudo CHARM_BRIDGE_IP=<BRIDGE_HOST> bash deploy/install.sh
#   sudo bash deploy/install.sh --bridge-ip <BRIDGE_HOST> --start
# CHARM_BRIDGE_IP / --bridge-ip is required (IP or hostname for the TLS cert SAN).
# Idempotent: never overwrites an existing env file, registry, or TLS key.
# Does NOT touch reverse proxies, firewalls, or unrelated services.
set -euo pipefail

START=0
BRIDGE_IP="${CHARM_BRIDGE_IP:-}"
while [[ $# -gt 0 ]]; do
  case "$1" in
    --start) START=1 ;;
    --bridge-ip) BRIDGE_IP="${2:-}"; shift ;;
    --bridge-ip=*) BRIDGE_IP="${1#*=}" ;;
    *) echo "unknown arg: $1 (want --start and/or --bridge-ip <host>)" >&2; exit 1 ;;
  esac
  shift
done
[[ $EUID -eq 0 ]] || { echo "run with sudo"; exit 1; }
if [[ -z "$BRIDGE_IP" ]]; then
  cat >&2 <<'ERR'
error: bridge host/IP unset.
  Set CHARM_BRIDGE_IP or pass --bridge-ip <ip-or-hostname>
  Example: sudo CHARM_BRIDGE_IP=192.0.2.10 bash deploy/install.sh --start
  (used as the TLS certificate SAN; hostname like bridge.local is fine)
ERR
  exit 1
fi

SRC="$(cd "$(dirname "$0")/.." && pwd)"          # .../bridge
APP=/opt/charm-bridge
ETC=/etc/charm-bridge
ENVF=$ETC/charm-bridge.env
DEVICE_MAC="${CHARM_DEVICE_MAC:-aa:bb:cc:dd:ee:ff}"  # your ESP32 STA MAC

echo "== user"
id charmbridge &>/dev/null || useradd --system --home-dir /nonexistent --no-create-home --shell /usr/sbin/nologin charmbridge

echo "== code -> $APP (root-owned, read-only for the service)"
install -d -m 0755 -o root -g root "$APP"
cp -r "$SRC/charm_bridge" "$SRC/requirements.txt" "$APP/"
find "$APP/charm_bridge" -name '__pycache__' -prune -exec rm -rf {} +
python3 -m venv "$APP/.venv"
"$APP/.venv/bin/pip" install --quiet --upgrade pip
"$APP/.venv/bin/pip" install --quiet -r "$APP/requirements.txt"
chown -R root:root "$APP"; chmod -R go-w "$APP"

echo "== config in $ETC"
install -d -m 0750 -o root -g charmbridge "$ETC" "$ETC/tls"
if [[ ! -f $ETC/agents.yaml ]]; then
  install -m 0640 -o root -g charmbridge "$SRC/agents.yaml" "$ETC/agents.yaml"
fi
if [[ ! -f $ENVF ]]; then
  gen() { python3 -c 'import secrets;print(secrets.token_urlsafe(32))'; }
  umask 077
  sed -e "s|^CHARM_CLIENT_TOKEN=.*|CHARM_CLIENT_TOKEN=$(gen)|" \
      -e "s|^CHARM_HOOK_TOKEN=.*|CHARM_HOOK_TOKEN=$(gen)|" \
      -e "s|^CHARM_DEVICE_ALLOWLIST=.*|CHARM_DEVICE_ALLOWLIST=$DEVICE_MAC|" \
      "$SRC/deploy/charm-bridge.env.example" > "$ENVF"
  chown root:root "$ENVF"; chmod 0600 "$ENVF"
  echo "   created $ENVF (root 0600) with fresh charm + hook keys"
else
  echo "   keeping existing $ENVF"
fi

echo "== firmware staging dir (OTA, bridge >= 1.1.0): root-owned, read-only for the service"
install -d -m 0750 -o root -g charmbridge /var/lib/charm-bridge-firmware

echo "== TLS (self-signed, pinned by the charm)"
if [[ ! -f $ETC/tls/bridge.key ]]; then
  openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes \
    -keyout "$ETC/tls/bridge.key" -out "$ETC/tls/bridge.crt" -days 3650 \
    -subj "/CN=charm-bridge" -addext "subjectAltName=IP:$BRIDGE_IP" 2>/dev/null
  chown root:charmbridge "$ETC/tls/bridge.key" "$ETC/tls/bridge.crt"
  chmod 0640 "$ETC/tls/bridge.key"; chmod 0644 "$ETC/tls/bridge.crt"
fi
FP=$(openssl x509 -in "$ETC/tls/bridge.crt" -noout -fingerprint -sha256 | cut -d= -f2)

echo "== systemd"
install -m 0644 "$SRC/deploy/charm-bridge.service" /etc/systemd/system/charm-bridge.service
systemctl daemon-reload
systemctl enable charm-bridge.service
if [[ $START -eq 1 ]]; then systemctl restart charm-bridge.service; fi

cat <<NOTE

Installed. Next steps:
  1. Fill HERMES_KEY_* in $ENVF and base_url/model in $ETC/agents.yaml from your live Hermes profiles.
  2. Probe: sudo systemd-run --pty --wait -p User=charmbridge -p EnvironmentFile=$ENVF \\
            $APP/.venv/bin/python -m charm_bridge.probe
  3. sudo systemctl restart charm-bridge && journalctl -u charm-bridge -n 30
  4. Charm setup page: bridge address https://$BRIDGE_IP:8443 , charm key = CHARM_CLIENT_TOKEN from $ENVF
     (keep the charm key private), fingerprint:
       SHA256 $FP
  5. LAN firewall (if any) must allow tcp/8443 from the charm only - not changed by this script.
NOTE
