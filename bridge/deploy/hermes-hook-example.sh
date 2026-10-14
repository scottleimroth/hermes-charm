#!/usr/bin/env bash
# Example: how a Hermes agent hook tells the charm "the operator, I need you".
# CHARM_HOOK_TOKEN comes from the agent's own secret store (NOT the charm key).
# The approval API shape on the Hermes side is still unknown (PLAN-FINAL RT-16): approval_ref is
# passed through untouched and comes back in the decision message the bridge sends to the agent:
#   "[charm-approval] approval_id=<approval_ref> decision=yes|no"
set -euo pipefail
BRIDGE="${CHARM_BRIDGE_URL:?set CHARM_BRIDGE_URL e.g. https://<BRIDGE_HOST>:8443}"
curl --fail --silent --show-error \
  --cacert /etc/charm-bridge/tls/bridge.crt \
  -H "Authorization: Bearer ${CHARM_HOOK_TOKEN:?set CHARM_HOOK_TOKEN}" \
  -H "Content-Type: application/json" \
  -d '{"agent":"mail","kind":"approval","risk":"high","text":"Delete 312 old photos from the NAS?","approval_ref":"mail-run-123","dedupe_key":"nas-cleanup"}' \
  "$BRIDGE/v1/ping"
