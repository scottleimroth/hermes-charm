#!/usr/bin/env python3
"""One-shot loader: read a temporary payload {"networks":[{ssid,password},...]}, send each network to
the charm with set-wifi.py's logic (in order; the last one ends up newest), then securely delete the
payload in a finally block. Prints nothing secret (set-wifi redacts/masks everything it shows).

    python load-wifi-payload.py _payload.tmp [--port COM8]
"""
import importlib.util
import json
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))


def shred(path: str) -> None:
    try:
        n = os.path.getsize(path)
        with open(path, "r+b") as fh:
            fh.write(b"\0" * n)
            fh.flush()
            os.fsync(fh.fileno())
    except OSError:
        pass
    try:
        os.remove(path)
    except OSError:
        pass
    print("payload deleted:", not os.path.exists(path), flush=True)


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 1
    path = sys.argv[1]
    port = sys.argv[sys.argv.index("--port") + 1] if "--port" in sys.argv else "COM8"
    try:
        spec = importlib.util.spec_from_file_location("set_wifi", os.path.join(HERE, "set-wifi.py"))
        sw = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(sw)
        try:
            with open(path, "r", encoding="utf-8") as fh:
                nets = json.load(fh)["networks"]
        except Exception as e:   # never print the content
            print("cannot read payload:", type(e).__name__)
            return 1
        finally:
            shred(path)          # gone before anything is sent
        results = []
        for i, n in enumerate(nets):
            last = i == len(nets) - 1
            print(f"\n=== network {i + 1}/{len(nets)}: {sw.mask_ssid(n['ssid'])} ===", flush=True)
            env = {"CHARM_WIFI_SSID": n["ssid"], "CHARM_WIFI_PASSWORD": n["password"]}
            # only the last (home) network is expected to join; earlier ones just get saved
            rc = sw.run(["--port", port, "--watch", "90" if last else "12"], env)
            env.clear()
            n["password"] = ""
            results.append(rc)
            print(f"--> exit {rc}", flush=True)
            if rc not in (0, 4):
                print("stopping: the charm refused or did not answer")
                break
            if not last:
                time.sleep(2)   # let it finish booting before the next PING
        nets.clear()
        print("\nresults:", results)
        return 0 if results and results[-1] == 0 else 2
    finally:
        if os.path.exists(path):
            shred(path)


if __name__ == "__main__":
    sys.exit(main())
