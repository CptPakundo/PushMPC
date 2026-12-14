#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The one reader of any pin file for shell scripts and CI.

  python3 -I vs-provision.py --pin FILE get KEY...        prints the value: a scalar as is, an array one element per line
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path


def get(doc, keys: list[str]) -> list[str]:
    for k in keys:
        doc = doc[int(k)] if isinstance(doc, list) else doc[k]
    if isinstance(doc, dict):
        raise SystemExit(f"::error::{'/'.join(keys)} is an object, not a value")
    return [str(v) for v in doc] if isinstance(doc, list) else [str(doc)]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--pin", required=True)
    sub = ap.add_subparsers(dest="cmd", required=True)
    g = sub.add_parser("get")
    g.add_argument("keys", nargs="+")
    a = ap.parse_args()
    pin = json.loads(Path(a.pin).read_text(encoding="utf-8"))
    print("\n".join(get(pin, a.keys)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
