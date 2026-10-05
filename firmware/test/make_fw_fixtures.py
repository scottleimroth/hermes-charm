#!/usr/bin/env python3
"""Throwaway-key fixtures for test_fw_manifest.c (never uses the real signing key)."""
import base64, hashlib, json, os, struct, sys
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec

out = sys.argv[1]
os.makedirs(out, exist_ok=True)
k = ec.generate_private_key(ec.SECP256R1())
open(os.path.join(out, "pub.der"), "wb").write(k.public_key().public_bytes(
    serialization.Encoding.DER, serialization.PublicFormat.SubjectPublicKeyInfo))
other = ec.generate_private_key(ec.SECP256R1())


def image(project, version, size=4096):
    b = bytearray(size)
    b[0] = 0xE9
    struct.pack_into("<I", b, 32, 0xABCD5432)
    b[48:48 + len(version)] = version.encode()
    b[80:80 + len(project)] = project.encode()
    return bytes(b)


def manifest(name, project, version, notes="Test build", key=k, img=None, tweak=None):
    img = img or image(project, version)
    sha = hashlib.sha256(img).hexdigest()
    msg = f"hermes-charm-fw|1|{project}|{version}|{len(img)}|{sha}|{notes}".encode()
    sig = key.sign(msg, ec.ECDSA(hashes.SHA256()))
    m = {"project": project, "version": version, "size": len(img), "sha256": sha, "notes": notes,
         "image": f"hermes-charm-v{version}-app.bin", "sig": base64.b64encode(sig).decode()}
    if tweak:
        tweak(m)
    open(os.path.join(out, name + ".json"), "w").write(json.dumps(m))
    open(os.path.join(out, name + ".img"), "wb").write(img)


manifest("good", "hermes_charm", "1.1.1")
manifest("old", "hermes_charm", "1.0.9")
manifest("same", "hermes_charm", "1.1.0")
manifest("other_project", "other_fw", "2.0.0")
manifest("wrong_key", "hermes_charm", "1.1.1", key=other)
manifest("tampered_notes", "hermes_charm", "1.1.1", tweak=lambda m: m.update(notes="Install now!"))
manifest("tampered_size", "hermes_charm", "1.1.1", tweak=lambda m: m.update(size=m["size"] + 16))
manifest("tampered_version", "hermes_charm", "1.1.1", tweak=lambda m: m.update(version="1.2.0"))
manifest("big", "hermes_charm", "1.1.2", img=image("hermes_charm", "1.1.2", 8192))
manifest("bar_notes", "hermes_charm", "1.1.1", tweak=lambda m: m.update(notes="a|b"))
open(os.path.join(out, "notjson.json"), "w").write("{nope")
