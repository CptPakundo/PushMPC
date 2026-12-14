#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The one reader of any pin file for shell scripts and CI, and the player + VapourSynth runtime for this machine from
one row of scripts/vapoursynth-pin.json "providers" (keyed like the other pins' platform tables: osx-x64, osx-arm64).

  python3 -I vs-provision.py --pin FILE get KEY...        prints the value: a scalar as is, an array one element per line
  python3 -I vs-provision.py --pin FILE install [--row ROW|host] --out DIR [--home DIR] [--cache DIR]

install: a "homebrew" row installs those formulae and finds player + libvsscript in their kegs; a download row fetches each pinned part (SHA-256 checked, through
fetch_runtime.py's downloader), unpacks the Python, the runtime wheel into that Python's own site-packages (no
PYTHONPATH) and the player, then runs the pin's activation.config with that Python and HOME and checks the line it must
write. It writes DIR/provision.json (read it with get) and prints each value as "provision: <key> <value>". Run it again
after any update of the pin: it replaces what it installed.
"""
from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
import tarfile
import zipfile
from pathlib import Path


def get(doc, keys: list[str]) -> list[str]:
    for k in keys:
        doc = doc[int(k)] if isinstance(doc, list) else doc[k]
    if isinstance(doc, dict):
        raise SystemExit(f"::error::{'/'.join(keys)} is an object, not a value")
    return [str(v) for v in doc] if isinstance(doc, list) else [str(doc)]


def untar(path: Path, dest: Path) -> None:
    with tarfile.open(path) as t:   # the "data" filter (Python 3.12+) refuses members and links that leave dest
        t.extractall(dest, **({"filter": "data"} if hasattr(tarfile, "data_filter") else {}))


def unpack(path: Path, dest: Path) -> None:
    """A tar.gz, or a zip (a .whl too) whose own tar.gz members are unpacked in its place (mpv's macOS zip)."""
    dest.mkdir(parents=True, exist_ok=True)
    if not zipfile.is_zipfile(path):
        return untar(path, dest)
    with zipfile.ZipFile(path) as z:
        z.extractall(dest)
        inner = [dest / n for n in z.namelist() if n.endswith(".tar.gz")]
    for t in inner:
        untar(t, dest)
        t.unlink()


def run_py(py: Path, code: str) -> str:
    return subprocess.run([str(py), "-I", "-c", code], check=True, capture_output=True, text=True).stdout.strip()


def install(pin: dict, row_key: str, out: Path, home: Path, cache: Path) -> dict:
    sys.path[:0] = [str(Path(__file__).resolve().parent / d) for d in (".", "../pmml/scripts")]   # installed / checkout
    import fetch_runtime as fr
    row_key = fr.host_platform() if row_key == "host" else row_key
    row = pin["providers"][row_key]
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    if "homebrew" in row:   # the same provision.json from Homebrew's kegs: player and libvsscript under their prefixes
        subprocess.run(["brew", "install", *row["homebrew"]], check=True)
        pre = {f: Path(subprocess.run(["brew", "--prefix", f], check=True, capture_output=True, text=True).stdout.strip())
               for f in row["homebrew"]}
        vss = min(pre[row["runtime"]["formula"]].glob("**/libvsscript.*"), key=lambda p: len(str(p)), default=None)
        if not vss:
            raise SystemExit(f"::error::no libvsscript in {pre[row['runtime']['formula']]}")
        got = {"row": row_key, "player": str(pre[row["player"]["formula"]] / row["player"]["exe"]), "libvsscript": str(vss)}
        (out / "provision.json").write_text(json.dumps(got, indent=1) + "\n")
        return got
    cache.mkdir(parents=True, exist_ok=True)
    files = {k: fr.download(row[k]["url"], row[k]["sha256"], cache, False)[0] for k in ("python", "runtime", "player")}
    unpack(files["python"], out)
    py = out / row["python"]["exe"]
    purelib = Path(run_py(py, "import sysconfig; print(sysconfig.get_paths()['purelib'])"))
    unpack(files["runtime"], purelib)
    unpack(files["player"], out / "player")
    vss = next(iter(sorted((purelib / "vapoursynth").glob("libvsscript*"))), None)
    if not vss:
        raise SystemExit(f"::error::no libvsscript in {purelib / 'vapoursynth'}")
    env = dict(os.environ, HOME=str(home))
    subprocess.run([str(py), *pin["activation"]["config"]["args"]], check=True, env=env)
    toml = Path(env.get("XDG_CONFIG_HOME") or home / ".config") / "vapoursynth" / "vapoursynth.toml"
    line = next((ln for ln in (toml.read_text().splitlines() if toml.exists() else []) if ln.startswith(f'"{vss}" =')), "")
    if not line:   # the tool exits 0 on its own failures
        raise SystemExit(f"::error::activation.config wrote no line for {vss} in {toml}")
    shared = run_py(py, "import sysconfig as s; print(s.get_config_var('Py_ENABLE_SHARED'), s.get_config_var('LDLIBRARY'))")
    got = {"row": row_key, "player": str(out / "player" / row["player"]["exe"]), "python": str(py),
           "pythonShared": shared, "libvsscript": str(vss), "include": str(vss.parent / "include"), "activation": line}
    (out / "provision.json").write_text(json.dumps(got, indent=1) + "\n")
    return got


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--pin", required=True)
    sub = ap.add_subparsers(dest="cmd", required=True)
    g = sub.add_parser("get")
    g.add_argument("keys", nargs="+")
    i = sub.add_parser("install")
    i.add_argument("--row", default="host")
    i.add_argument("--out", required=True)
    i.add_argument("--home", default=os.path.expanduser("~"))
    i.add_argument("--cache")
    a = ap.parse_args()
    pin = json.loads(Path(a.pin).read_text(encoding="utf-8"))
    if a.cmd == "get":
        print("\n".join(get(pin, a.keys)))
        return 0
    out = Path(a.out).absolute()
    got = install(pin, a.row, out, Path(a.home).absolute(), Path(a.cache) if a.cache else out.with_name(out.name + "-download"))
    print("\n".join(f"provision: {k} {v}" for k, v in got.items()))
    return 0


if __name__ == "__main__":
    sys.exit(main())
