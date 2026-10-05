#!/usr/bin/env python3
"""Compile + run firmware host tests with gcc (cJSON from the ESP-IDF tree), plus the set-wifi helper tests."""
import os, subprocess, sys, tempfile
HERE = os.path.dirname(os.path.abspath(__file__))
MAIN = os.path.join(HERE, "..", "main")
IDF = os.environ.get("IDF_PATH", "/home/box/.platformio/packages/framework-espidf")
CJSON = os.path.join(IDF, "components", "json", "cJSON")
CC = ["gcc", "-O1", "-Wall", "-Wextra", "-Wno-unused-result", "-fsanitize=address,undefined", "-I", MAIN, "-I", CJSON]
rc = 0
for test, srcs, args in [
    ("test_json_parse", ["json_parse.c"], [os.path.join(HERE, "fixtures")]),
    ("test_usb_prov", ["usb_prov_parse.c"], []),
    ("test_wifi_list", ["wifi_list.c"], []),
]:
    exe = os.path.join(HERE, test)
    subprocess.run(CC + [os.path.join(HERE, test + ".c")] + [os.path.join(MAIN, s) for s in srcs]
                   + [os.path.join(CJSON, "cJSON.c"), "-o", exe, "-lm"], check=True)
    print(f"== {test}")
    rc |= subprocess.run([exe] + args).returncode
# OTA manifest: real mbedTLS from the IDF tree, built once for the host into /workspace/.cache
MBED = os.path.join(IDF, "components", "mbedtls", "mbedtls")
MBED_LIB = os.environ.get("MBEDTLS_HOST_LIB", "/workspace/.cache/mbedtls-host/library/libmbedcrypto.a")
if not os.path.exists(MBED_LIB):
    b = os.path.dirname(os.path.dirname(MBED_LIB))
    subprocess.run(["cmake", "-G", "Ninja", "-S", MBED, "-B", b, "-DENABLE_TESTING=OFF", "-DENABLE_PROGRAMS=OFF",
                    "-DCMAKE_BUILD_TYPE=Release"], check=True, env=dict(os.environ, CC="gcc"))
    subprocess.run(["ninja", "-C", b, "mbedcrypto"], check=True)
with tempfile.TemporaryDirectory() as fx:
    subprocess.run([sys.executable, os.path.join(HERE, "make_fw_fixtures.py"), fx], check=True)
    exe = os.path.join(HERE, "test_fw_manifest")
    subprocess.run(CC + ["-I", os.path.join(MBED, "include"), os.path.join(HERE, "test_fw_manifest.c"),
                         os.path.join(MAIN, "fw_manifest.c"), os.path.join(CJSON, "cJSON.c"), MBED_LIB,
                         "-o", exe, "-lm"], check=True)
    print("== test_fw_manifest")
    rc |= subprocess.run([exe, fx]).returncode
    os.remove(exe)
print("== test_set_wifi.py")
rc |= subprocess.run([sys.executable, os.path.join(HERE, "test_set_wifi.py")]).returncode
sys.exit(rc)
