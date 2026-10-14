#!/usr/bin/env python3
"""Load the bridge settings onto the charm over USB without ever displaying the charm key, then
verify end to end (the operator's PC; needs SSH to `<BRIDGE_HOST>` with passwordless sudo, pyserial, firmware >= 1.0.4).

  1. reads CHARM_CLIENT_TOKEN from /etc/charm-bridge/charm-bridge.env over ssh into memory only
  2. checks the live bridge cert against the expected SHA-256 before using the key anywhere
  3. sends a bridge-only CHARM-WIFI update (saved Wi-Fi networks are kept)
  4. streams the charm's serial log (sanitised) and, once it is online, optionally sends ONE harmless
     test message to an agent through the bridge API and waits for the text reply

    python provision-bridge.py --url https://<BRIDGE_HOST>:8443 --fp B8:4F:... [--test-agent mail]
"""
import argparse
import hashlib
import http.client
import importlib.util
import json
import os
import re
import ssl
import subprocess
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
MAC = "aa:bb:cc:dd:ee:ff"
TEST_TEXT = "Charm test - reply with one short sentence."


def norm_fp(s):
    return re.sub(r"[^0-9a-f]", "", s.lower())


def live_fp(host, port):
    pem = ssl.get_server_certificate((host, port), timeout=10)
    return hashlib.sha256(ssl.PEM_cert_to_DER_cert(pem)).hexdigest()


def fetch_key(ssh_host):
    cmd = ["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=10", ssh_host,
           "sudo -n sed -n 's/^CHARM_CLIENT_TOKEN=//p' /etc/charm-bridge/charm-bridge.env"]
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=30)
    if r.returncode != 0:
        print("ssh/sudo failed, exit", r.returncode)
        return None
    key = r.stdout.strip().splitlines()[0].strip() if r.stdout.strip() else ""
    if len(key) >= 2 and key[0] == key[-1] and key[0] in "\"'":
        key = key[1:-1]
    r = None
    return key or None


class Bridge:
    """Pinned HTTPS client: the key is only sent after the peer cert matches the expected pin."""

    def __init__(self, url, fp, key):
        m = re.match(r"https://([^:/]+):(\d+)", url)
        self.host, self.port, self.fp, self.key = m.group(1), int(m.group(2)), norm_fp(fp), key

    def req(self, method, path, body=None):
        ctx = ssl.create_default_context()
        ctx.check_hostname = False
        ctx.verify_mode = ssl.CERT_NONE   # verified by exact pin below, before any header is sent
        c = http.client.HTTPSConnection(self.host, self.port, timeout=15, context=ctx)
        c.connect()
        if hashlib.sha256(c.sock.getpeercert(binary_form=True)).hexdigest() != self.fp:
            c.close()
            raise RuntimeError("bridge cert does not match the pin")
        hdr = {"Authorization": "Bearer " + self.key, "X-Charm-Device": MAC, "Accept": "application/json"}
        data = None
        if body is not None:
            data = json.dumps(body).encode()
            hdr["Content-Type"] = "application/json"
        c.request(method, path, body=data, headers=hdr)
        r = c.getresponse()
        out = r.status, r.read().decode("utf-8", "replace")
        c.close()
        return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--url", required=True)
    ap.add_argument("--fp", required=True)
    ap.add_argument("--port", default="COM8")
    ap.add_argument("--ssh-host", default=os.environ.get("CHARM_BRIDGE_SSH_HOST", ""),
                    help="SSH host for the bridge machine (or set CHARM_BRIDGE_SSH_HOST)")
    ap.add_argument("--test-agent", default="")
    ap.add_argument("--stream", type=float, default=150.0, help="seconds of serial to keep after joining")
    ap.add_argument("--log", default="bridge-log-104.txt", help="sanitised serial log file")
    a = ap.parse_args()
    if not a.ssh_host:
        print("STOP: set --ssh-host or CHARM_BRIDGE_SSH_HOST to your <BRIDGE_HOST> (e.g. bridge.local)")
        return 1

    spec = importlib.util.spec_from_file_location("set_wifi", os.path.join(HERE, "set-wifi.py"))
    sw = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(sw)

    host, port = re.match(r"https://([^:/]+):(\d+)", a.url).groups()
    got = live_fp(host, int(port))
    if got != norm_fp(a.fp):
        print("STOP: live bridge cert does not match the expected fingerprint")
        return 2
    print("bridge cert matches the expected SHA-256")

    key = fetch_key(a.ssh_host)
    if not key or len(key) < 24:
        print("STOP: could not read a usable CHARM_CLIENT_TOKEN from the bridge host")
        return 2
    print("charm key read from the bridge host into memory (not shown)")
    clean = sw.Redactor([key])
    bridge = Bridge(a.url, a.fp, key)
    st, _ = bridge.req("GET", "/v1/agents")
    print("bridge accepts the key + device:", st == 200, f"(HTTP {st})")
    if st != 200:
        return 2

    env = {"CHARM_BRIDGE_URL": a.url, "CHARM_KEY": key, "CHARM_CERT_FP": norm_fp(a.fp)}
    # watch only 1 s here: the reader below reopens the port at once and sees the reboot + TLS
    rc = sw.run(["--port", a.port, "--watch", "1"], env)
    env.clear()
    print("--> set-wifi exit", rc)
    if rc not in (0, 4):
        return rc

    # stream the charm's log while (optionally) sending one test message
    online = threading.Event()
    stop = threading.Event()
    log_lines = []

    def reader():
        link = sw.Link(a.port)
        if not link.open(wait_s=5):
            print("cannot reopen", a.port)
            return
        try:
            for raw in link.lines(a.stream):
                safe = clean(raw)
                log_lines.append(safe)
                print("  | " + safe, flush=True)
                if "link: bridge online" in safe:
                    online.set()
                if stop.is_set():
                    break
        finally:
            link.close()

    t = threading.Thread(target=reader, daemon=True)
    t.start()
    if a.test_agent:
        if not online.wait(60):
            print("charm did not report 'bridge online' within 60 s; skipping the test message")
        else:
            time.sleep(3)
            st, body = bridge.req("POST", f"/v1/threads/{a.test_agent}/message", {"text": TEST_TEXT})
            print(f"test message to {a.test_agent}: HTTP {st}", flush=True)
            sent_at = time.time()
            reply = None
            while st == 202 and time.time() - sent_at < 120 and reply is None:
                time.sleep(3)
                s2, b2 = bridge.req("GET", f"/v1/threads/{a.test_agent}?limit=4")
                if s2 != 200:
                    continue
                msgs = json.loads(b2).get("messages", [])
                for i, m in enumerate(msgs):
                    if m.get("direction") == "user" and m.get("text") == TEST_TEXT:
                        later = [x for x in msgs[i + 1:] if x.get("direction") == "agent"]
                        if later:
                            reply = later[-1]
            if reply:
                print(f"agent reply ({reply.get('kind')}): {clean(reply.get('text', ''))!r}", flush=True)
            else:
                print("no agent reply within 120 s", flush=True)
    t.join(a.stream + 10)
    key = None
    bridge.key = None
    with open(a.log, "w", encoding="utf-8") as fh:   # sanitised (key redacted, IPs masked)
        fh.write("\n".join(log_lines) + "\n")
    print("sanitised serial log:", a.log)
    return 0


if __name__ == "__main__":
    sys.exit(main())
