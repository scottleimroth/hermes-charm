"""Firmware for over-the-air charm updates (bridge 1.1.0, docs/OTA-PLAN.md).

The bridge only *serves* what an admin staged; it holds no signing key. Staged layout
(bridge/scripts/stage-firmware.sh, root:charmbridge 0750 dir / 0640 files, read-only for the service):

    $CHARM_FIRMWARE_DIR/manifest.json              signed on the box by firmware/tools/sign_fw.py
    $CHARM_FIRMWARE_DIR/hermes-charm-v<ver>-app.bin

The charm verifies the ECDSA signature itself; the bridge additionally refuses to offer anything whose
file size or SHA-256 doesn't match the manifest, so a half-copied file is never offered.
"""
from __future__ import annotations

import hashlib
import json
import logging
import os
import re

log = logging.getLogger("charm_bridge.firmware")

VERSION_RE = re.compile(r"^[0-9]{1,3}\.[0-9]{1,3}\.[0-9]{1,3}([.-][0-9A-Za-z]{1,12})?$")
SHA_RE = re.compile(r"^[0-9a-f]{64}$")
FIELDS = ("project", "version", "size", "sha256", "notes", "image", "sig")
MAX_IMAGE = 5 * 1024 * 1024          # one OTA slot


def image_name(version: str) -> str:
    return f"hermes-charm-v{version}-app.bin"


class FirmwareStore:
    def __init__(self, directory: str):
        self.dir = directory
        self._cache: tuple | None = None   # (stat key, manifest dict)
        self._last_problem = ""

    def _problem(self, msg: str) -> None:
        if msg != self._last_problem:      # log each distinct problem once, not on every poll
            log.warning("firmware not offered: %s", msg)
            self._last_problem = msg

    def latest(self) -> tuple[dict, str] | None:
        """(manifest, image path) if a complete, consistent update is staged, else None."""
        mpath = os.path.join(self.dir, "manifest.json")
        try:
            with open(mpath, "rb") as fh:
                raw = fh.read(8192)
            m = json.loads(raw)
        except FileNotFoundError:
            self._last_problem = ""
            return None
        except (OSError, ValueError) as exc:
            self._problem(f"manifest unreadable ({type(exc).__name__})")
            return None
        if not isinstance(m, dict) or any(k not in m for k in FIELDS):
            self._problem("manifest is missing fields")
            return None
        ver, size, sha = m["version"], m["size"], m["sha256"]
        if not (isinstance(ver, str) and VERSION_RE.match(ver) and isinstance(size, int)
                and 0 < size <= MAX_IMAGE and isinstance(sha, str) and SHA_RE.match(sha)
                and m["image"] == image_name(ver) and m["project"] == "hermes_charm"
                and isinstance(m["sig"], str) and isinstance(m["notes"], str)):
            self._problem("manifest fields invalid")
            return None
        ipath = os.path.join(self.dir, image_name(ver))
        try:
            st = os.stat(ipath, follow_symlinks=False)
        except OSError:
            self._problem(f"{image_name(ver)} missing")
            return None
        if not os.path.isfile(ipath) or os.path.islink(ipath):
            self._problem(f"{image_name(ver)} is not a regular file")
            return None
        if st.st_size != size:
            self._problem(f"{image_name(ver)} is {st.st_size} bytes, manifest says {size}")
            return None
        key = (raw, st.st_ino, st.st_size, st.st_mtime_ns, st.st_ctime_ns)
        if not self._cache or self._cache[0] != key:
            h = hashlib.sha256()
            with open(ipath, "rb") as fh:
                for chunk in iter(lambda: fh.read(65536), b""):
                    h.update(chunk)
            if h.hexdigest() != sha:
                self._problem(f"{image_name(ver)} sha256 does not match the manifest")
                self._cache = None
                return None
            out = {k: m[k] for k in FIELDS}
            self._cache = (key, out)
            log.info("firmware %s staged and consistent (%d bytes)", ver, size)
        self._last_problem = ""
        return self._cache[1], ipath
