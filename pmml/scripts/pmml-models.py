#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""PushFlow's RIFE models for pmml (the ml backend), out of PushFPS's release zip (its pin: runtime-pins.json PushFlow.zip,
the one home; asset and URL derived from repository + tag), each model checked against its row in PushFlow.files
(models/pushflow-<role>.onnx, also the one home). Used by Homebrew's pushmpc-setup and the Linux setup.sh.

    pmml-models.py <models dir> <runtime-pins.json> <download cache>
"""
import hashlib
import json
import pathlib
import sys
import urllib.request
import zipfile


def sha(p: pathlib.Path) -> str:
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()


def main() -> int:
    dest, cache = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[3])
    pf = json.load(open(sys.argv[2]))["PushFlow"]
    zp = pf["zip"]
    asset = "PushFPS-%s-win64.zip" % zp["tag"][zp["tag"].startswith("v"):]
    zip_url = "https://github.com/%s/releases/download/%s/%s" % (zp["repository"], zp["tag"], asset)
    zip_sha = zp["sha256"].lower()
    dest.mkdir(parents=True, exist_ok=True)
    cache.mkdir(parents=True, exist_ok=True)
    need = {"pushflow-%s.onnx" % r: pf["files"]["models/pushflow-%s.onnx" % r].split()[0].lower() for r in ("fast", "quality")}
    if all((dest / f).exists() and sha(dest / f) == s for f, s in need.items()):
        print("PushFlow's models are in place")
        return 0
    z = cache / asset
    if not (z.exists() and sha(z) == zip_sha):
        req = urllib.request.Request(zip_url, headers={"User-Agent": "pushmpc-setup/1"})
        with urllib.request.urlopen(req, timeout=600) as r, open(z, "wb") as f:
            while True:
                b = r.read(1 << 20)
                if not b:
                    break
                f.write(b)
    if sha(z) != zip_sha:
        print("PushFPS's release zip does not match its pinned SHA-256", file=sys.stderr)
        return 1
    keep = set(need) | {"models.json", "RIFE_LICENSE.txt"} | {f + ".txt" for f in need}
    with zipfile.ZipFile(z) as a:
        for n in a.namelist():
            base = n.replace("\\", "/").rsplit("/", 1)[-1]
            if "/runtime/experimental/pushflow/" in n.replace("\\", "/") and base in keep:
                (dest / base).write_bytes(a.read(n))
    bad = [f for f, s in need.items() if not (dest / f).exists() or sha(dest / f) != s]
    if bad:
        print("missing or not the pinned model: " + ", ".join(bad), file=sys.stderr)
        return 1
    print("PushFlow's models: " + ", ".join(sorted(need)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
