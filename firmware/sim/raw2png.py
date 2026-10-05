#!/usr/bin/env python3
"""Convert sim RGB565 frames to PNG with the round 1.75" glass outline (stdlib only)."""
import struct, sys, zlib, glob, os

W = H = 466

def png(path, rows):
    raw = b"".join(b"\x00" + r for r in rows)
    def chunk(t, d):
        c = struct.pack(">I", len(d)) + t + d
        return c + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 2, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))

def convert(src):
    data = open(src, "rb").read()
    px = struct.unpack("<%dH" % (W * H), data)
    rows, r2 = [], (W / 2) ** 2
    for y in range(H):
        row = bytearray()
        for x in range(W):
            dx, dy = x - W / 2 + 0.5, y - H / 2 + 0.5
            d = dx * dx + dy * dy
            if d > r2:
                row += b"\x50\x50\x58"  # outside the round panel (case colour)
                continue
            v = px[y * W + x]
            r, g, b = (v >> 11) & 31, (v >> 5) & 63, v & 31
            row += bytes(((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)))
        rows.append(bytes(row))
    out = os.path.splitext(src)[0] + ".png"
    png(out, rows)
    os.remove(src)
    print(out)

for f in sorted(glob.glob(os.path.join(sys.argv[1] if len(sys.argv) > 1 else "out", "*.rgb565"))):
    convert(f)
