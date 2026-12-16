#!/usr/bin/env python3
"""Write (or with --check, verify) the Manifest of every port in ports/.

The format and the checksum (FNV-1a, 64 bit) are the ones spm itself writes
with `spm manifest <dir>` and verifies before every build and in `spm sync`.
"""
import os, sys

def fnv64(data):
    h = 0xcbf29ce484222325
    for b in data:
        h = ((h ^ b) * 0x100000001b3) & 0xFFFFFFFFFFFFFFFF
    return h

def manifest(d):
    lines = []
    for name in sorted(os.listdir(d)):
        p = os.path.join(d, name)
        if name == "Manifest" or not os.path.isfile(p):
            continue
        data = open(p, "rb").read()
        kind = "SLOP" if name == "SLOPBUILD" else "SRC"
        lines.append(f"{kind} {name} {len(data)} FNV64 {fnv64(data):016x}\n")
    return "".join(lines)

root = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "ports")
check = "--check" in sys.argv
stale = []
for port in sorted(os.listdir(root)):
    d = os.path.join(root, port)
    if not os.path.isfile(os.path.join(d, "SLOPBUILD")):
        continue
    want = manifest(d)
    mp = os.path.join(d, "Manifest")
    have = open(mp).read() if os.path.exists(mp) else None
    if have != want:
        stale.append(port)
        if not check:
            open(mp, "w").write(want)
if check and stale:
    sys.exit("stale Manifests (run tools/manifest.py): " + " ".join(stale))
print(("checked" if check else "wrote") + f" Manifests; {'stale' if check else 'updated'}: {' '.join(stale) or 'none'}")
