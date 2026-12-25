#!/usr/bin/env python3
# pin-members.py <folder with the pinned archives>: writes the "windows" section of ml-runtime-pin.json, the files of each component row
# (schema/components.json) with their SHA-256 and size, from the archives the pin names and by the pin's own patterns (extract, library,
# keepDirs; pmml/scripts/fetch_runtime.py reads the same ones on Linux, macOS and CI). Run it after a version bump, then schema/gen.js.
# An archive that is not the pinned one, or a pattern that names no file, stops it. A processor that has an archive of its own: <row>@arm64.
# pin-members.py <folder> vapoursynth: the files of vapoursynth-pin.json's two archives, Python and the VapourSynth wheel, the same way.
import fnmatch, hashlib, io, json, os, re, sys, zipfile
from pathlib import Path, PurePosixPath

PIN = Path(__file__).resolve().with_name("ml-runtime-pin.json")


def fits(name, patterns):
    return any(fnmatch.fnmatch(name, q) for p in patterns for q in (p, p.replace("**/", "")))


def row(folder, entry, spec, patterns, keep=(), ep=None):
    arc = Path(folder) / spec["url"].rsplit("/", 1)[1]
    data = arc.read_bytes()
    if hashlib.sha256(data).hexdigest().upper() != spec["sha256"].upper():
        sys.exit(f"{arc.name} is not the pinned archive")
    stem, files = re.split(r"[-.]\d", arc.name)[0], {}
    with zipfile.ZipFile(arc) as z:
        for m in z.infolist():
            p = PurePosixPath(m.filename)
            is_licence = p.name.lower().startswith(("license", "notice")) or "thirdpartynotices" in p.name.lower()
            if m.is_dir() or not (is_licence or fits(m.filename, patterns)):
                continue
            to = f"licenses/{stem}-{p.name}" if is_licence else "/".join(p.parts[-2:]) if p.parent.name in keep else p.name
            body = z.read(m)
            got = {"name": m.filename, "to": to, "sha256": hashlib.sha256(body).hexdigest().upper(), "size": len(body)}
            if files.setdefault(to, got)["sha256"] != got["sha256"]:
                sys.exit(f"{arc.name}: two different files {to}")
    libs = [f for f in files if not f.startswith("licenses/")]
    if not libs:
        sys.exit(f"{arc.name}: no file fits {patterns}")
    out = sorted(files.values(), key=lambda f: f["to"].lower())
    if ep:   # what pmml reads beside the provider: the first pattern that names a library decides
        lib = next(f for p in entry["library"] for f in libs if f.endswith(".dll") and fnmatch.fnmatch(f.lower(), p.lower()))
        text = json.dumps({"name": ep, "epName": entry["epName"], "library": lib, "version": entry["version"]})
        out.append({"name": "ep.json", "to": "ep.json", "text": text, "sha256": hashlib.sha256(text.encode()).hexdigest().upper(), "size": len(text)})
    return {"url": spec["url"], "sha256": spec["sha256"], "files": out}


def main(folder):
    text = PIN.read_bytes().decode("utf-8")
    pin = json.loads(text)
    ort, rows, named = pin["onnxruntime"], {}, {r for u in pin["upstream"] for r in u.get("rows", [])}
    for platform, suffix in (("win-x64", ""), ("win-arm64", "@arm64")):
        for name, e in {"winml": pin["winmlCatalog"], "directml": ort["directmlRuntime"], "onnxruntime": ort["core"], "onnxruntime-directml": ort["directml"]}.items():
            rows[name + suffix] = row(folder, e, e, [e["platforms"][platform]])
        for name, e in pin["eps"].items():
            if platform in e["platforms"] and "pmml-" + name in named:   # a provider without a row is not for Windows' Setup
                s = e["platforms"][platform]
                rows[name + suffix] = row(folder, e, s, s.get("extract", e["extract"]), s.get("keepDirs", ()), name)
    one = lambda r: "{" + f'"url": {json.dumps(r["url"])}, "sha256": "{r["sha256"]}", "files": [\n      ' + ",\n      ".join(map(json.dumps, r["files"])) + "\n    ]}"
    section = '  "windows": {\n' + ",\n".join(f"    {json.dumps(n)}: {one(r)}" for n, r in rows.items()) + "\n  },\n"
    text = re.sub(r'  "windows": \{\n.*?\n  \},\n', "", text, flags=re.S).replace('  "upstream": [', section + '  "upstream": [', 1)
    json.loads(text)
    PIN.write_bytes(text.encode("utf-8"))
    print(f"{len(rows)} rows, {sum(len(r['files']) for r in rows.values())} files")



def vapoursynth(folder):
    path = PIN.with_name("vapoursynth-pin.json")
    text = path.read_bytes().decode("utf-8")
    pin = json.loads(text)
    for spec, pad in ((pin["python"], "    "), (pin["vapoursynth"]["runtime"], "      ")):
        data = (Path(folder) / spec["url"].rsplit("/", 1)[1]).read_bytes()
        if hashlib.sha256(data).hexdigest().upper() != spec["sha256"].upper():
            sys.exit(f"{spec['url']} is not the pinned archive")
        lines = []
        with zipfile.ZipFile(io.BytesIO(data)) as z:
            for m in z.infolist():
                if m.is_dir() or m.filename.endswith(".pdb"):   # debug symbols
                    continue
                body, words = z.read(m), []
                if m.filename.endswith("._pth"):   # the embeddable Python looks only where this file says: the wheel's folder too
                    body += b"lib\\site-packages\r\n"
                    words = [body.decode("ascii")]
                lines.append(f"{pad}  {json.dumps(m.filename)}: {json.dumps([m.filename, f'{hashlib.sha256(body).hexdigest().upper()} {len(body)}', *words])}")
        head = f'"sha256": "{spec["sha256"]}",\n{pad}"files": '
        text = re.sub(re.escape(head) + r"\{.*?\}", lambda _: head + "{\n" + ",\n".join(lines) + f"\n{pad}}}", text, count=1, flags=re.S)
    json.loads(text)
    path.write_bytes(text.encode("utf-8"))


vapoursynth(sys.argv[1]) if sys.argv[2:] == ["vapoursynth"] else main(sys.argv[1])
