#!/usr/bin/env python3
"""Assemble the SlopOS website into build/site.

usage: build.py <iso> <v86-dir> <out-dir> [<deb>]
The ports table, ISO size and checksum are generated from the repository."""
import hashlib, html, os, shutil, subprocess, sys, datetime

iso, v86, out = sys.argv[1:4]
deb = sys.argv[4] if len(sys.argv) > 4 else None
here = os.path.dirname(os.path.abspath(__file__))
root = os.path.dirname(here)


def port_info(d):
    info = {}
    with open(os.path.join(d, "SLOPBUILD")) as f:
        for line in f:
            if "=" in line and not line.startswith("#"):
                k, v = line.rstrip("\n").split("=", 1)
                info[k] = v
    return info


ports = []
pdir = os.path.join(root, "ports")
for name in sorted(os.listdir(pdir)):
    if os.path.isfile(os.path.join(pdir, name, "SLOPBUILD")):
        ports.append(port_info(os.path.join(pdir, name)))

rows = "\n".join(
    f'<tr><td><code>{html.escape(p.get("category", "misc"))}/{html.escape(p["name"])}</code></td><td>{html.escape(p.get("version", ""))}</td>'
    f'<td><span class="tag tag-{html.escape(p.get("type", "bin"))}">{html.escape(p.get("type", "bin"))}</span></td>'
    f'<td>{html.escape(p.get("depends", "") or "-")}</td><td>{html.escape(p.get("use", "") or "-")}</td>'
    f'<td>{html.escape(p.get("description", ""))}</td></tr>'
    for p in ports)

with open(iso, "rb") as f:
    data = f.read()
sha = hashlib.sha256(data).hexdigest()
size = f"{len(data) / 1048576:.1f} MB"
try:
    commit = subprocess.check_output(["git", "-C", root, "rev-parse", "--short", "HEAD"], text=True).strip()
except Exception:
    commit = "unknown"
version = "v0.2"
with open(os.path.join(root, "src", "shell.h")) as f:
    for line in f:
        if "SLOPOS_VERSION" in line and '"' in line:
            version = line.split('"')[1]

shutil.rmtree(out, ignore_errors=True)
os.makedirs(os.path.join(out, "v86"))
with open(os.path.join(here, "index.html")) as f:
    page = f.read()
subs = {
    "{{PORTS}}": rows, "{{NPORTS}}": str(len(ports)), "{{VERSION}}": version, "{{ISO_SIZE}}": size,
    "{{ISO_SHA256}}": sha, "{{COMMIT}}": commit,
    "{{DATE}}": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%d"),
}
# the Cinnamon edition is too big for Pages (~0.8 GB): it's a release asset
subs["{{CIN_ISO_NAME}}"] = f"slopos-{version.lstrip('v')}-cinnamon-amd64.iso"
subs["{{CIN_ISO_URL}}"] = ("https://github.com/NimomoRepo/SlopOS/releases/latest/download/"
                          + subs["{{CIN_ISO_NAME}}"])
if deb:
    with open(deb, "rb") as f:
        ddata = f.read()
    subs["{{DEB_NAME}}"] = os.path.basename(deb)
    subs["{{DEB_SIZE}}"] = f"{len(ddata) // 1024} KB"
    subs["{{DEB_SHA256}}"] = hashlib.sha256(ddata).hexdigest()
else:
    subs["{{DEB_NAME}}"], subs["{{DEB_SIZE}}"], subs["{{DEB_SHA256}}"] = "slopos_amd64.deb", "?", "(not built)"
for k, v in subs.items():
    page = page.replace(k, v)
with open(os.path.join(out, "index.html"), "w") as f:
    f.write(page)
for name in ("style.css", "demo.js"):
    shutil.copy(os.path.join(here, name), out)
shutil.copytree(os.path.join(here, "img"), os.path.join(out, "img"))
shutil.copy(iso, os.path.join(out, "slopos.iso"))
with open(os.path.join(out, "slopos.iso.sha256"), "w") as f:
    f.write(f"{sha}  slopos.iso\n")
if deb:
    shutil.copy(deb, os.path.join(out, os.path.basename(deb)))
    with open(os.path.join(out, os.path.basename(deb) + ".sha256"), "w") as f:
        f.write(f"{subs['{{DEB_SHA256}}']}  {os.path.basename(deb)}\n")
for name in ("libv86.js", "v86.wasm", "seabios.bin", "vgabios.bin", "LICENSE"):
    shutil.copy(os.path.join(v86, name), os.path.join(out, "v86", name))
open(os.path.join(out, ".nojekyll"), "w").close()
print(f"site: {len(ports)} ports, iso {size}, sha256 {sha[:16]}..., commit {commit} -> {out}")
