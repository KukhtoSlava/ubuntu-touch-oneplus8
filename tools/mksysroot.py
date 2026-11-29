#!/usr/bin/env python3
"""Build an arm64 sysroot for cross-compiling Ubuntu Touch userspace tools.

Downloads the listed .debs (and their Depends, within the -dev/lib world)
from ports.ubuntu.com noble(-updates) and repo.ubports.com 24.04-2.x,
checks each SHA256 against the index and unpacks them with dpkg-deb.

Usage: mksysroot.py SYSROOT_DIR pkg [pkg...]
Indexes are expected in SYSROOT_DIR/idx (noble-main, updates-main,
noble-universe, ubports: uncompressed Packages files).
"""
import hashlib
import os
import re
import shutil
import tempfile
import subprocess
import sys
import urllib.request

ROOT = os.path.abspath(sys.argv[1])
WANT = sys.argv[2:]
IDX = os.path.join(ROOT, "idx")
DEBS = os.path.join(ROOT, "debs")
SOURCES = [  # first match wins
    ("ubports", "http://repo.ubports.com/"),
    ("updates-main", "http://ports.ubuntu.com/ubuntu-ports/"),
    ("noble-main", "http://ports.ubuntu.com/ubuntu-ports/"),
    ("noble-universe", "http://ports.ubuntu.com/ubuntu-ports/"),
]
# Never pulled in as dependencies: runtime-only or irrelevant for linking.
SKIP = re.compile(r"^(perl|python3|dpkg|debconf|base-files|tzdata|"
                  r"libc-bin|libc-dev-bin|rpcsvc-proto|gcc-13-base|"
                  r"libgomp1|libitm1|libatomic1|libasan8|liblsan0|libtsan2|"
                  r"libubsan1|libhwasan0|libquadmath0|libcc1-0|"
                  r"libx11.*|libxcb.*|libxau.*|libxdmcp.*|x11-common|"
                  r"libwayland.*|libgbm.*|libdrm.*|mesa.*|libgl1-mesa.*|"
                  r"libglx.*|libgl1|libopengl0|libgl-dev|libglx-dev)$")

pkgs = {}
for name, base in SOURCES:
    with open(os.path.join(IDX, name), encoding="utf-8", errors="replace") as f:
        for stanza in f.read().split("\n\n"):
            d = {}
            for line in stanza.splitlines():
                if line and not line[0].isspace() and ":" in line:
                    k, v = line.split(":", 1)
                    d[k] = v.strip()
            p = d.get("Package")
            if p and p not in pkgs and "Filename" in d:
                d["_base"] = base
                pkgs[p] = d
            # Provides: let virtual names resolve to the real package.
            for prov in d.get("Provides", "").split(","):
                prov = prov.strip().split(" ")[0]
                if prov and prov not in pkgs and p and "Filename" in d:
                    pkgs[prov] = dict(d, _base=base)


def deps(d):
    out = []
    for alt in d.get("Depends", "").split(","):
        alt = alt.strip()
        if not alt:
            continue
        first = alt.split("|")[0].strip().split(" ")[0].split(":")[0]
        out.append(first)
    return out


todo, seen = list(WANT), set()
while todo:
    p = todo.pop()
    if p in seen or SKIP.match(p):
        continue
    seen.add(p)
    d = pkgs.get(p)
    if not d:
        print("missing:", p)
        continue
    for q in deps(d):
        if q.endswith("-dev") or q.startswith("lib") or q in WANT:
            todo.append(q)

os.makedirs(DEBS, exist_ok=True)
done = set()
for p in sorted(seen):
    d = pkgs.get(p)
    if not d or d["Package"] in done:
        continue
    done.add(d["Package"])
    fn = os.path.join(DEBS, os.path.basename(d["Filename"]))
    if not os.path.exists(fn):
        # curl, not urllib: the mirrors answer 403 to Python's user agent.
        subprocess.run(["curl", "-sfL", "--retry", "3", "-o", fn + ".part",
                        d["_base"] + d["Filename"]], check=True)
        os.rename(fn + ".part", fn)
    h = hashlib.sha256(open(fn, "rb").read()).hexdigest()
    if h != d["SHA256"]:
        os.remove(fn)
        sys.exit(f"SHA256 mismatch: {fn}")
    # Usrmerge: the sysroot's /lib, /bin, /sbin are symlinks into /usr;
    # dpkg-deb -x would replace them with real directories for packages
    # that still ship files there, so unpack aside and fold those in.
    tmp = tempfile.mkdtemp(dir=ROOT, prefix=".unpack-")
    try:
        subprocess.run(["dpkg-deb", "-x", fn, tmp], check=True)
        for top in ("lib", "bin", "sbin"):
            src = os.path.join(tmp, top)
            if os.path.isdir(src) and not os.path.islink(src):
                dst = os.path.join(tmp, "usr", top)
                os.makedirs(dst, exist_ok=True)
                subprocess.run(["cp", "-a", src + "/.", dst + "/"], check=True)
                shutil.rmtree(src)
        subprocess.run(["cp", "-a", tmp + "/.", ROOT + "/"], check=True)
    finally:
        shutil.rmtree(tmp)
    print("unpacked", d["Package"], d["Version"])
