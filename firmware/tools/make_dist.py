#!/usr/bin/env python3
"""Package a finished build into firmware/dist/: separate parts, a merged image (fresh boards only),
the app image for OTA, SHA-256 sums and FLASH.md with the exact esptool commands. Does NOT flash.

Layout since 1.1.0 (partitions.csv): bootloader 0x0, partition table 0x8000, nvs 0x9000 (24K, kept),
otadata 0xf000 (8K), phy_init 0x11000, ota_0 0x20000 (5M), ota_1 0x520000 (5M), storage 0xa20000.

Optional: --sign "release notes" also writes the signed OTA manifest (key on the box only)."""
import argparse, hashlib, os, re, shutil, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
FW = os.path.dirname(HERE)
B = os.path.join(FW, "build")
D = os.path.join(FW, "dist")
ap = argparse.ArgumentParser()
ap.add_argument("--sign", metavar="NOTES", help="also sign the app image for OTA with these notes")
args = ap.parse_args()
ver = re.search(r'CHARM_FW_VERSION\s+"([^"]+)"', open(os.path.join(FW, "main", "charm_settings.h")).read()).group(1)
parts = [("0x0", "bootloader/bootloader.bin", "bootloader.bin"),
         ("0x8000", "partition_table/partition-table.bin", "partition-table.bin"),
         ("0xf000", "ota_data_initial.bin", "ota_data_initial.bin"),
         ("0x20000", "hermes_charm.bin", "hermes_charm.bin")]
os.makedirs(D, exist_ok=True)
for _, src, dst in parts:
    shutil.copy2(os.path.join(B, src), os.path.join(D, dst))
merged = f"hermes-charm-v{ver}-merged.bin"
cmd = [sys.executable, "-m", "esptool", "--chip", "esp32s3", "merge-bin", "-o", os.path.join(D, merged),
       "--flash-mode", "dio", "--flash-size", "16MB", "--flash-freq", "80m"]
for off, _, dst in parts:
    cmd += [off, os.path.join(D, dst)]
subprocess.run(cmd, check=True)
app = f"hermes-charm-v{ver}-app.bin"   # what the bridge serves for OTA
shutil.copy2(os.path.join(D, "hermes_charm.bin"), os.path.join(D, app))
manifest = None
if args.sign is not None:
    subprocess.run([sys.executable, os.path.join(HERE, "sign_fw.py"), "sign", os.path.join(D, app), "--notes", args.sign],
                   check=True)
    manifest = f"hermes-charm-v{ver}.manifest.json"


def sha(p):
    return hashlib.sha256(open(p, "rb").read()).hexdigest()


files = [merged, app] + [p[2] for p in parts] + ([manifest] if manifest else [])
with open(os.path.join(D, "SHA256SUMS"), "w") as fh:
    for f in files:
        fh.write(f"{sha(os.path.join(D, f))}  {f}\n")
size = os.path.getsize(os.path.join(D, merged))
ESPT = "python -m esptool --chip esp32s3 --port COM8 --baud 460800"
FL = "--flash-mode dio --flash-size 16MB --flash-freq 80m"
flash_md = f"""# Hermes charm firmware v{ver} - flashing (agent-run, the operator only plugs in USB)

Target: Waveshare ESP32-S3-Touch-AMOLED-1.75 on the operator's Windows PC, port **COM8**.
**Only flash after the operator says "flash now".**

Since 1.1.0 the charm has two app slots and updates itself **over Wi-Fi from the Pi bridge**
(signed manifest + SHA-256, installs only after the operator holds *Install* on the About screen, rolls back by
itself if the new version can't reach the bridge within 5 minutes). USB is only needed for a brand-new
board or a rescue.

Flash map: bootloader 0x0 | partition table 0x8000 | **nvs 0x9000 (24K, never written here)** |
otadata 0xf000 | phy_init 0x11000 | ota_0 0x20000 | ota_1 0x520000 | storage 0xa20000

## 0. Back up first

```powershell
{ESPT} read-flash 0 0x1000000 charm-backup-full.bin
{ESPT} read-flash 0x9000 0x6000 charm-nvs-backup.bin
```
Both files contain the Wi-Fi passwords and bridge key: keep them on the PC only.

## A. Move a set-up 1.0.x charm to the OTA layout (keeps Wi-Fi list, bridge key and pin)

Separate parts, NVS untouched. `ota_data_initial.bin` is blank, so the bootloader starts ota_0.

```powershell
{ESPT} --before default-reset --after hard-reset write-flash {FL} 0x0 bootloader.bin 0x8000 partition-table.bin 0xf000 ota_data_initial.bin 0x20000 hermes_charm.bin
```
Afterwards read 0x9000 0x6000 again and compare its SHA-256 with `charm-nvs-backup.bin`.

## B. Brand-new board: merged image (one file, offset 0x0)

```powershell
{ESPT} --before default-reset --after hard-reset write-flash {FL} 0x0 {merged}
```
`{merged}` = {size} bytes, sha256 `{sha(os.path.join(D, merged))}`.
**It blanks the NVS area (saved Wi-Fi + bridge key are lost)**, so the charm boots into setup mode.
Never use it on a set-up charm.

## C. Updates after 1.1.0: over the air, not USB

`{app}` ({os.path.getsize(os.path.join(D, app))} bytes, sha256 `{sha(os.path.join(D, app))}`) is the image the bridge serves.
Sign on the box (`python tools/make_dist.py --sign "notes"` or `tools/sign_fw.py sign`), copy the `.manifest.json` and the
`-app.bin` to the Pi, then `sudo bash bridge/scripts/stage-firmware.sh <manifest> <app.bin>`.
USB rescue for an app only: `{ESPT} write-flash {FL} 0x20000 {app}` plus `0xf000 ota_data_initial.bin` (boot ota_0).

## If the port won't open / board not detected
Hold **BOOT**, tap **RESET** (or re-plug USB while holding BOOT), release BOOT, run the command again.
Native USB: after flashing the port may re-enumerate; unplug/replug if COM8 disappears.

## Restore
Flash `charm-backup-full.bin` at 0x0 (puts back the old layout, bootloader and NVS exactly as saved).
"""
open(os.path.join(D, "FLASH.md"), "w").write(flash_md)
print(open(os.path.join(D, "SHA256SUMS")).read())
print(f"merged: {os.path.join(D, merged)} ({size} bytes)")
