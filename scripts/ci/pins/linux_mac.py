#!/usr/bin/env python3
"""What Setup on Linux and on a Mac fetches with its own programs, against the pins (pins.yml, verify); the parts its component engine brings there: parts.js.

    linux_mac.py <empty folder> [--pin <ml-runtime-pin.json>] [--pushflow <runtime-pins.json>]

Each program runs as integrations/linux/setup.sh and install.sh start it, for every system and processor the pins name (none of them looks at the one
it runs on, but NVIDIA's package: for x86_64 alone, and left out where no NVIDIA driver is unless it is forced): pmml/scripts/fetch_runtime.py (ONNX Runtime, its plug-ins, RIFE for ncnn),
pmml/scripts/pmml-models.py (PushFlow's models), scripts/nvidia-vfx-fetch.sh. They check what they load against its SHA-256. Here it is asked that each
ended well and brought what it was asked for. Every one that did not is named; exit 0 = all did."""
import argparse
import json
import os
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
bad, total = [], [0, 0, 0]


def run(what, args, folder, lacks=lambda: "", **env):
    """One program; what it brought lies in folder; lacks: what of it is missing, "" = nothing"""
    began = time.monotonic()
    p = subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding="utf-8", errors="replace", env={**os.environ, **env})
    files = [f for f in Path(folder).rglob("*") if f.is_file()] if Path(folder).is_dir() else []
    why = f"exit {p.returncode}: {' | '.join(p.stdout.strip().splitlines()[-3:])}" if p.returncode else lacks() or ("" if files else "it brought no file")
    if why:
        bad.append(what)
        print(f"::error::{what}: {why}", flush=True)
        return
    size = sum(f.stat().st_size for f in files)
    for i, n in enumerate((1, len(files), size)):
        total[i] += n
    print(f"ok  {what}: {len(files)} files, {size / 1e6:.1f} MB, {time.monotonic() - began:.0f} s", flush=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("to")
    ap.add_argument("--pin", default=str(ROOT / "scripts/ml-runtime-pin.json"))
    ap.add_argument("--pushflow", default=str(ROOT / "scripts/runtime-pins.json"))
    a = ap.parse_args()
    to = Path(a.to).resolve()
    if to.is_dir() and any(to.iterdir()):
        sys.exit(f"{to} is not empty: what lies there would count as fetched")
    cache = to / "cache"
    cache.mkdir(parents=True, exist_ok=True)
    pin = json.loads(Path(a.pin).read_text(encoding="utf-8"))
    have = {part: {k: v["platforms"] for k, v in pin[part].items() if isinstance(v, dict) and "platforms" in v} for part in ("onnxruntime", "eps")}
    for system in sorted({p for part in have.values() for platforms in part.values() for p in platforms if not p.startswith("win-")}):   # Windows': parts.js
        flavors, eps = ([k for k, platforms in have[part].items() if system in platforms] for part in ("onnxruntime", "eps"))
        models = [] if system.startswith("osx-") else ["--ncnn-models"]
        out = to / system

        def lacks():
            got = json.loads((out / "fetched.json").read_text(encoding="utf-8"))
            none = [f"ort/{f}" for f in flavors if not got["ort"].get(f, {}).get("files")] + [f"eps/{e}" for e in eps if not got["eps"].get(e, {}).get("library")]
            none += ["ncnn-models"] if models and not any((out / "ncnn-models").rglob("*.bin")) else []
            return "not there: " + ", ".join(none) if none else ""
        run(f"{system}: {', '.join(flavors + eps + [m[2:] for m in models])}", [sys.executable, "-I", str(ROOT / "pmml/scripts/fetch_runtime.py"), "--pin", a.pin, "--platform", system,
            "--out", str(out), "--cache", str(cache), "--flavors", ",".join(flavors), "--eps", ",".join(eps), *models], out, lacks)
    run("PushFlow's models", [sys.executable, "-I", str(ROOT / "pmml/scripts/pmml-models.py"), str(to / "models"), a.pushflow, str(cache)], to / "models")
    run("NVIDIA's Video Effects, Linux", ["sh", (ROOT / "scripts/nvidia-vfx-fetch.sh").as_posix(), "--dest", (to / "nvidia").as_posix(), "--accept-nvidia-license", "--force", "--quiet"], to / "nvidia", XDG_CACHE_HOME=cache.as_posix())
    print(f"fetches that are as pinned: {total[0]}; files: {total[1]}; {total[2] / 1e6:.1f} MB; wrong: {len(bad)}{' (' + '; '.join(bad) + ')' if bad else ''}")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
