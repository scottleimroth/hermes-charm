#!/usr/bin/env python3
"""Tests for tools/set-wifi.py against a fake charm (no hardware). Secrets must never be printed."""
import base64, importlib.util, io, json, os, sys

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("set_wifi", os.path.join(HERE, "..", "tools", "set-wifi.py"))
sw = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sw)
fails = 0


def check(cond, what):
    global fails
    print(("  ok  " if cond else "FAIL ") + what)
    fails += 0 if cond else 1


SSID, PASS, KEY = "MyHomeWiFi", "s3cret-Pass!", "0123456789abcdef0123456789abcdef"


class FakeCharm:
    """Pretends to be the firmware: answers PING, decodes the payload, then 'reboots' and joins."""

    def __init__(self, mode="READY"):
        self.mode, self.rx, self.pending, self.got = mode, b"", [], None
        self.reopened = 0

    def opener(self, port):
        self.reopened += 1
        return self

    def write(self, data):
        self.rx += data
        while b"\n" in self.rx:
            line, self.rx = self.rx.split(b"\n", 1)
            line = line.decode()
            if line == "CHARM-WIFI PING":
                self.pending.append(f"CHARM-WIFI {self.mode} v1.0.3 setup-mode")
            elif line.startswith("CHARM-WIFI "):
                self.got = json.loads(base64.b64decode(line.split(" ", 1)[1]))
                if self.mode != "READY":
                    self.pending.append("CHARM-WIFI ERR not-in-setup-mode")
                    continue
                self.pending += ["CHARM-WIFI OK M***i (10 chars) restarting",
                                 "I (2100) charm: Hermes charm 1.0.3, device aa:bb:cc:dd:ee:ff",
                                 f"W (2300) wifi: leaked {SSID} {PASS}",          # must be redacted
                                 "I (3000) net: Wi-Fi trying 1/1: M***i (10 chars)",
                                 "I (4000) esp_netif_handlers: sta ip: <BRIDGE_HOST>, mask: 255.255.255.0, gw: <BRIDGE_HOST>",
                                 "I (4001) net: Wi-Fi connected, got IP *.*.*.57"]

    def flush(self):
        pass

    def read(self, n):
        if self.pending:
            return (self.pending.pop(0) + "\r\n").encode()
        return b""

    def close(self):
        pass


env = {"CHARM_WIFI_SSID": SSID, "CHARM_WIFI_PASSWORD": PASS, "CHARM_KEY": KEY}

print("pure helpers")
check(sw.mask_ssid("MyHomeWiFi") == "M***i (10 chars)", "mask_ssid matches firmware format")
check(sw.mask_ips("ip <BRIDGE_HOST> gw <BRIDGE_HOST>") == "ip *.*.*.57 gw *.*.*.1", "mask_ips keeps last octet only")
check(sw.validate("x", "short") is not None and sw.validate("x", "") is None and sw.validate("x", "12345678") is None,
      "password length rules")
check(sw.validate("a" * 33, "12345678") is not None, "ssid length rule")
line = sw.build_line(SSID, PASS, key=KEY)
doc = json.loads(base64.b64decode(line.split(b" ", 1)[1]))
check(doc == {"ssid": SSID, "password": PASS, "charm_key": KEY} and len(line) <= 640, "build_line round-trip")
try:
    sw.build_line("s", "p" * 63, key="k" * 400)
    check(False, "oversized line rejected")
except ValueError:
    check(True, "oversized line rejected")

print("full run against a fake charm")
fake, out = FakeCharm(), io.StringIO()
rc = sw.run(["--port", "COMX", "--watch", "5"], env, out, opener=fake.opener)
text = out.getvalue()
print(text)
check(rc == 0, "exit 0 after got IP")
check(fake.got == {"ssid": SSID, "password": PASS, "charm_key": KEY}, "charm received the right settings")
check(SSID not in text and PASS not in text and KEY not in text, "no secret in output")
check("192.168" not in text and "*.*.*.57" in text, "IPs masked to the last octet")

print("bridge-only update")
fake, out = FakeCharm(), io.StringIO()
benv = {"CHARM_BRIDGE_URL": "https://<BRIDGE_HOST>:8443", "CHARM_KEY": KEY, "CHARM_CERT_FP": "B8:4F"}
rc = sw.run(["--port", "COMX", "--watch", "5"], benv, out, opener=fake.opener)
check(rc == 0 and fake.got == {"bridge_url": "https://<BRIDGE_HOST>:8443", "charm_key": KEY, "cert_fp": "B8:4F"},
      "bridge-only payload has no ssid/password")
check(KEY not in out.getvalue() and "bridge settings only" in out.getvalue(), "bridge-only output clean")
out = io.StringIO()
check(sw.run(["--port", "COMX"], {"CHARM_KEY": "short"}, out, opener=FakeCharm().opener) == 1, "short key rejected")

print("probe only")
fake, out = FakeCharm(), io.StringIO()
rc = sw.run(["--probe", "--port", "COMX"], {}, out, opener=fake.opener)
check(rc == 0 and "READY" in out.getvalue() and fake.got is None, "probe sends no settings")

print("locked charm")
fake, out = FakeCharm("LOCKED"), io.StringIO()
rc = sw.run(["--port", "COMX"], env, out, opener=fake.opener)
check(rc == 2 and fake.got is None, "refuses to send when the charm is not in setup mode")

print("missing env")
out = io.StringIO()
check(sw.run(["--port", "COMX"], {}, out, opener=FakeCharm().opener) == 1, "exit 1 without env vars")

print("ALL PASS" if not fails else f"FAILURES: {fails}")
sys.exit(1 if fails else 0)
