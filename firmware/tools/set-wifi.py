#!/usr/bin/env python3
"""Add a Wi-Fi network to the Hermes charm over the USB cable (firmware >= 1.0.3).

Secrets come ONLY from environment variables, are never printed, and are never written to disk:
    CHARM_WIFI_SSID       Wi-Fi name
    CHARM_WIFI_PASSWORD   Wi-Fi password (set it to "" for an open network)
    (leave both unset for a bridge-only update: the charm keeps its saved networks; firmware >= 1.0.4)
optional (lets one command do the whole setup instead of the phone hotspot form):
    CHARM_BRIDGE_URL      default on the charm: https://<BRIDGE_HOST>:8443
    CHARM_KEY             charm key from the bridge
    CHARM_CERT_FP         bridge cert SHA-256 fingerprint (else the charm asks the operator to trust it)

Usage (Windows, the Python that runs `python -m esptool`, which already has pyserial):
    python set-wifi.py --probe              # harmless: asks the charm if USB setup is open
    python set-wifi.py                      # send the network, wait for OK, watch for "got IP"
    python set-wifi.py --port COM8 --watch 90

The charm only accepts this in setup mode (first boot, after "Hold 5 s = start over", while the
bridge key is missing, or when it can't find any saved network and shows "Add Wi-Fi"). It ADDS the
network to its saved list (up to 5, newest first). Output shows the SSID masked (M***e) and IPs
masked to the last octet (*.*.*.42).

Exit codes: 0 ok, 1 usage/env error, 2 charm refused, 3 no answer, 4 saved but no IP seen in time.
"""
from __future__ import annotations

import argparse
import base64
import json
import os
import re
import sys
import time

PREFIX = "CHARM-WIFI"
LINE_MAX = 640          # firmware CHARM_PROV_LINE_MAX
IP_RE = re.compile(r"\b(\d{1,3})\.(\d{1,3})\.(\d{1,3})\.(\d{1,3})\b")
ANSI_RE = re.compile(r"\x1b\[[0-9;]*m")
# log lines worth showing while watching (everything is still sanitised)
SHOW_RE = re.compile(r"CHARM-WIFI|\b(net|usbprov|cfg|charm|portal):|^E \(|Guru|abort|rst:")


def mask_ssid(ssid: str) -> str:
    b = ssid.encode("utf-8")
    if not b:
        return "(none)"
    if len(b) <= 2:
        return f"** ({len(b)} chars)"
    first = chr(b[0]) if 0x20 <= b[0] <= 0x7E else "?"
    last = chr(b[-1]) if 0x20 <= b[-1] <= 0x7E else "?"
    return f"{first}***{last} ({len(b)} chars)"


def mask_ips(line: str) -> str:
    return IP_RE.sub(lambda m: f"*.*.*.{m.group(4)}", line)


class Redactor:
    def __init__(self, secrets: list[str]):
        # longest first so a password containing the SSID is fully covered
        self.secrets = sorted({s for s in secrets if s and len(s) >= 2}, key=len, reverse=True)

    def __call__(self, line: str) -> str:
        line = ANSI_RE.sub("", line)
        for s in self.secrets:
            line = line.replace(s, "<redacted>")
        return mask_ips(line)


def build_line(ssid: str, password: str, url: str = "", key: str = "", fp: str = "") -> bytes:
    doc = {"ssid": ssid, "password": password} if ssid else {}
    if url:
        doc["bridge_url"] = url
    if key:
        doc["charm_key"] = key
    if fp:
        doc["cert_fp"] = fp
    payload = base64.b64encode(json.dumps(doc, separators=(",", ":"), ensure_ascii=False).encode("utf-8"))
    line = PREFIX.encode() + b" " + payload + b"\n"
    if len(line) > LINE_MAX:
        raise ValueError("settings too long for the charm (line limit %d bytes)" % LINE_MAX)
    return line


def validate(ssid: str, password: str) -> str | None:
    if not ssid:
        return "CHARM_WIFI_SSID is empty"
    if len(ssid.encode("utf-8")) > 32:
        return "CHARM_WIFI_SSID is longer than 32 bytes"
    if any(ord(c) < 0x20 for c in ssid):
        return "CHARM_WIFI_SSID contains control characters"
    n = len(password)
    if n and not 8 <= n <= 64:
        return "CHARM_WIFI_PASSWORD must be 8-63 characters (64 = hex key), or empty for an open network"
    if any(not 0x20 <= ord(c) <= 0x7E for c in password):
        return "CHARM_WIFI_PASSWORD must be printable ASCII"
    if n == 64 and not re.fullmatch(r"[0-9a-fA-F]{64}", password):
        return "a 64-character CHARM_WIFI_PASSWORD must be hex"
    return None


class Link:
    """Line-oriented serial wrapper that survives the charm re-enumerating after its restart."""

    def __init__(self, port: str, opener=None):
        self.port = port
        self.opener = opener or self._open_serial
        self.ser = None
        self.buf = b""

    @staticmethod
    def _open_serial(port: str):
        import serial  # pyserial (installed with esptool)
        s = serial.Serial()
        s.port, s.baudrate, s.timeout = port, 115200, 0.2
        s.dtr = False   # never toggle reset/boot lines: opening must not reboot the charm
        s.rts = False
        s.open()
        return s

    def open(self, wait_s: float = 0.0) -> bool:
        end = time.time() + wait_s
        while True:
            try:
                self.ser = self.opener(self.port)
                return True
            except Exception:
                self.ser = None
                if time.time() >= end:
                    return False
                time.sleep(0.5)

    def write(self, data: bytes) -> None:
        self.ser.write(data)
        self.ser.flush()

    def lines(self, seconds: float):
        """yield decoded lines for up to `seconds`, reopening the port if it disappears."""
        end = time.time() + seconds
        while time.time() < end:
            try:
                chunk = self.ser.read(256) if self.ser else b""
            except Exception:
                try:
                    self.ser.close()
                except Exception:
                    pass
                self.ser = None
                chunk = b""
            if self.ser is None:
                self.open(wait_s=min(2.0, max(0.0, end - time.time())))
                continue
            if not chunk:
                continue
            self.buf += chunk
            while b"\n" in self.buf:
                raw, self.buf = self.buf.split(b"\n", 1)
                yield raw.decode("utf-8", "replace").rstrip("\r")

    def close(self) -> None:
        try:
            if self.ser:
                self.ser.close()
        except Exception:
            pass


def ping(link: Link, out, attempts: int = 3) -> str | None:
    for _ in range(attempts):
        link.write(f"{PREFIX} PING\n".encode())
        for line in link.lines(2.0):
            if line.startswith(PREFIX + " ") and "PING" not in line:
                return line
    return None


def run(argv, env, out=sys.stdout, opener=None) -> int:
    ap = argparse.ArgumentParser(description="Add a Wi-Fi network to the Hermes charm over USB.")
    ap.add_argument("--port", default="COM8")
    ap.add_argument("--probe", action="store_true", help="only ask whether USB setup is open (no secrets)")
    ap.add_argument("--watch", type=float, default=90.0, help="seconds to wait for 'got IP' after OK")
    args = ap.parse_args(argv)

    def say(msg: str) -> None:
        print(msg, file=out, flush=True)

    ssid = password = url = key = fp = ""
    if not args.probe:
        url, key, fp = env.get("CHARM_BRIDGE_URL", ""), env.get("CHARM_KEY", ""), env.get("CHARM_CERT_FP", "")
        bridge_only = "CHARM_WIFI_SSID" not in env and "CHARM_WIFI_PASSWORD" not in env and (url or key or fp)
        if not bridge_only and ("CHARM_WIFI_SSID" not in env or "CHARM_WIFI_PASSWORD" not in env):
            say("set CHARM_WIFI_SSID and CHARM_WIFI_PASSWORD (or only bridge settings) in the environment first (see --help)")
            return 1
        ssid, password = ("", "") if bridge_only else (env["CHARM_WIFI_SSID"], env["CHARM_WIFI_PASSWORD"])
        if key and len(key.strip()) < 24:
            say("error: CHARM_KEY looks too short")
            return 1
        err = None if bridge_only else validate(ssid, password)
        if err:
            say("error: " + err)
            return 1
    clean = Redactor([ssid, password, key, fp])

    link = Link(args.port, opener)
    if not link.open(wait_s=3.0):
        say(f"cannot open {args.port} (is the charm plugged in and no serial monitor open?)")
        return 3
    try:
        reply = ping(link, out)
        if reply is None:
            say(f"no answer from the charm on {args.port} (firmware 1.0.3+ needed)")
            return 3
        say(clean(reply))
        if args.probe:
            return 0 if " READY " in reply + " " else 2
        if " READY " not in reply + " ":
            say("the charm is not in setup mode: hold the screen 5 s to start over, then run this again")
            return 2

        say((f"sending Wi-Fi {mask_ssid(ssid)}" if ssid else "sending bridge settings only (saved Wi-Fi kept)")
            + (" + bridge settings" if ssid and (url or key or fp) else ""))
        line = build_line(ssid, password, url, key, fp)
        link.write(line)
        line = b"\0" * len(line)
        del line
        answer = None
        for raw in link.lines(8.0):
            if raw.startswith(PREFIX + " OK") or raw.startswith(PREFIX + " ERR"):
                answer = raw
                break
        if answer is None:
            say("no OK/ERR from the charm")
            return 3
        say(clean(answer))
        if not answer.startswith(PREFIX + " OK"):
            return 2

        say(f"charm restarting; watching {args.port} for up to {int(args.watch)} s ...")
        for raw in link.lines(args.watch):
            safe = clean(raw)
            if SHOW_RE.search(safe):
                say("  " + safe)
            if "got IP" in safe:
                say("Wi-Fi joined.")
                return 0
        say("saved, but no 'got IP' seen yet (check the charm's screen)")
        return 4
    finally:
        link.close()


if __name__ == "__main__":
    sys.exit(run(sys.argv[1:], dict(os.environ)))
