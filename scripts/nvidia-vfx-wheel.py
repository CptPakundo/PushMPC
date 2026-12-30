#!/usr/bin/env python3
# nvidia-vfx-wheel.py: CI helper for NVIDIA's `nvidia-vfx` wheels (pypi.nvidia.com). Standard library only.
# Used by .github/workflows/checks.yml, pins.yml and vsplugin.yml on GitHub's runners, and for a version bump; never run on a user's machine (the Linux installer uses
# scripts/nvidia-vfx-fetch.sh, the Windows installer the component rows of this pin).
#
#   fetch    <platform> <out-dir>          download the pinned wheel of scripts/nvidia-vfx-pin.json, check its SHA-256
#                                          against the pin AND the index's published hash, print the path
#   list     <wheel> [--json out.json]     every member: name, size, SHA-256 (the pin's per-file list is made from it)
#   extract  <wheel> <dir> [--all]         the pinned files only (or everything) into <dir>, flattened as the pin says
#   verify   <platform> <dir>              the extracted files against the pin's per-file SHA-256 / size, and the row of `known` against its library (library)
#   pe       <dir> <x64|ARM64>               every DLL's machine type and imports (the ARM64 wheel's structure check)
#   move     <version> <folder>              the pin (and the Homebrew formula's copy of the Linux wheel) to another version, whose wheels lie in
#                                          <folder>, with a row of `known` for the frame generation library after its checks (library); by hand then:
#                                          note, sdkVersion, minDriver. After it schema/gen.js, upstream-check.py --record
#   library  <file>                         those checks on one library: what its row would say, or why our patches do not fit it
import hashlib, importlib.util, json, os, re, struct, sys, urllib.request, zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
PIN = os.path.join(HERE, "nvidia-vfx-pin.json")
INDEX = "https://pypi.nvidia.com/nvidia-vfx/"


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest().upper()


def load_pin():
    with open(PIN, encoding="utf-8") as f:
        return json.load(f)


def index_hashes():
    req = urllib.request.Request(INDEX, headers={"User-Agent": "pushmpc-ci"})
    html = urllib.request.urlopen(req, timeout=60).read().decode("utf-8", "replace")
    return {m.group(1): m.group(2).upper() for m in re.finditer(r'href="([^"#]+\.whl)#sha256=([0-9a-fA-F]{64})"', html)}


def cmd_fetch(platform, out):
    pin = load_pin()
    w = pin["wheels"][platform]
    idx = index_hashes()
    if idx.get(w["wheel"]) != w["sha256"].upper():
        sys.exit(f"index hash for {w['wheel']} is {idx.get(w['wheel'])}, the pin says {w['sha256']}: refusing")
    os.makedirs(out, exist_ok=True)
    dest = os.path.join(out, w["wheel"])
    if not (os.path.exists(dest) and sha256_file(dest) == w["sha256"].upper()):
        req = urllib.request.Request(w["url"], headers={"User-Agent": "pushmpc-ci"})
        with urllib.request.urlopen(req, timeout=600) as r, open(dest + ".part", "wb") as f:
            while True:
                b = r.read(1 << 20)
                if not b:
                    break
                f.write(b)
        os.replace(dest + ".part", dest)
    got = sha256_file(dest)
    if got != w["sha256"].upper():
        os.remove(dest)
        sys.exit(f"SHA-256 mismatch for {w['wheel']}: {got}")
    print(dest)


def members(wheel):
    out = []
    with zipfile.ZipFile(wheel) as z:
        for i in z.infolist():
            if i.is_dir():
                continue
            h = hashlib.sha256()
            with z.open(i) as f:
                for b in iter(lambda: f.read(1 << 20), b""):
                    h.update(b)
            out.append({"name": i.filename, "size": i.file_size, "sha256": h.hexdigest().upper()})
    return out


def cmd_list(wheel, rest):
    m = members(wheel)
    for e in m:
        print(f"{e['sha256']} {e['size']:>12} {e['name']}")
    if "--json" in rest:
        with open(rest[rest.index("--json") + 1], "w", encoding="utf-8") as f:
            json.dump(m, f, indent=1)


def pinned_files(platform):
    return load_pin()["wheels"][platform].get("files", [])


def cmd_extract(wheel, out, rest):
    os.makedirs(out, exist_ok=True)
    with zipfile.ZipFile(wheel) as z:
        if "--all" in rest:
            z.extractall(out)
            return
        for e in pinned_files(rest[0] if rest and rest[0] != "--all" else "linux_x86_64"):
            dest = os.path.join(out, e["to"])
            os.makedirs(os.path.dirname(dest), exist_ok=True)
            with z.open(e["name"]) as s, open(dest, "wb") as d:
                while True:
                    b = s.read(1 << 20)
                    if not b:
                        break
                    d.write(b)
            print("extracted", e["to"])


def cmd_verify(platform, d):
    bad = 0
    for e in pinned_files(platform):
        p = os.path.join(d, e["to"])
        if not os.path.exists(p):
            print("MISSING", e["to"]); bad += 1; continue
        s, h = os.path.getsize(p), sha256_file(p)
        ok = s == e["size"] and h == e["sha256"].upper()
        print("OK  " if ok else "BAD ", e["to"], s, h)
        bad += 0 if ok else 1
        for x in load_pin()["known"]:
            if ok and x["platform"] == platform and x["file"] == e["name"]:
                with open(p, "rb") as f:
                    row = library(f.read())
                says = next((b for b in x["builds"] if b["sha256"] == h), {})
                wrong = [f"{k} {says.get(k)}, not {v}" for k, v in row.items() if says.get(k) != v]
                print("BAD " if wrong else "OK  ", e["to"], "its row of the known builds", *wrong)
                bad += bool(wrong)
    sys.exit(1 if bad else 0)


def library(data):
    """what our code relies on in NVIDIA's frame generation library, read from its bytes; exits where a patch of ours would not fit"""
    def no(why):
        sys.exit(f"the frame generation library: {why}. Read VfgAmpereCompat.cpp, VfgFlowScalePatch.cpp and nvl_ampere.cpp before a row says it is known")
    containers = programs = p = 0
    while (p := data.find(b"\x50\xed\x55\xba\x01\x00\x10\x00", p)) >= 0:   # a CUDA fat binary: header, then one entry per processor generation
        end, at, plain = p + 16 + struct.unpack_from("<Q", data, p + 8)[0], p + 16, 0
        while at < end:
            kind, version, header, size = struct.unpack_from("<HHIQ", data, at)
            body = data[at + header:at + header + size]
            if kind not in (1, 2) or version != 0x101 or header < 64 or not size or at + header + size > end:
                no(f"container {containers + 1} has an entry of another form")
            if struct.unpack_from("<I", data, at + 28)[0] == 89:   # what the RTX 30 patch turns into 8.6: one plain ELF
                plain += kind == 2 and header == 64 and body[:4] == b"\x7fELF" and struct.unpack_from("<I", body, 48)[0] == 0x590559
            if body[:4] == b"\x7fELF":
                table, (count, names) = struct.unpack_from("<Q", body, 40)[0], struct.unpack_from("<HH", body, 60)
                text = struct.unpack_from("<Q", body, table + 64 * names + 24)[0]
                programs += sum(body[text + struct.unpack_from("<I", body, table + 64 * i)[0]:].startswith(b".text") for i in range(count))
            at += header + size
        if plain != 1:
            no(f"container {containers + 1} has {plain} programs for compute 8.9 in the form the patch takes, not one")
        containers, p = containers + 1, end
    if not containers or any(n not in data for n in (b"cuDeviceGetAttribute\0", b"cuModuleLoadData\0")):
        no("no CUDA containers, or it does not ask the driver for the two functions the patch stands at")
    spec = importlib.util.spec_from_file_location("vfg_table", os.path.join(os.path.dirname(HERE), "packaging", "homebrew", "vfg-table.py"))
    table = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(table)
    a, z = table.extent(data)
    row = {"size": len(data), "sha256": hashlib.sha256(data).hexdigest().upper()}
    if data[:2] == b"MZ":
        at = [m.start() for m in re.finditer(re.escape(bytes.fromhex("C74424541C020000")), data)]   # mov dword ptr [rsp+54h], 540
        nt = struct.unpack_from("<I", data, 60)[0]
        first = nt + 24 + struct.unpack_from("<H", data, nt + 20)[0]
        section = [s for s in (struct.unpack_from("<IIII", data, first + 40 * i + 8) for i in range(struct.unpack_from("<H", data, nt + 6)[0])) if at and s[3] <= at[0] < s[3] + s[2]]
        if len(at) != 1 or not section:
            no(f"the instruction with the motion size stands there {len(at)} times, not once")
        weights = next(x["weights"] for x in load_pin()["known"] if "weights" in x)   # of quality Medium; that the engine reads the same ones: tests/contract/components.cpp
        medium = next((m.start() for m in re.finditer(re.escape(bytes.fromhex(weights["begins"])), data) if hashlib.sha256(data[m.start():m.start() + weights["size"]]).hexdigest().upper() == weights["sha256"]), None)
        if medium is None:
            no("the weights of quality Medium that VfgMediumOnnxBuilder.cpp reads are not in it")
        row["flowSize"] = f"0x{at[0] - section[0][3] + section[0][1]:x}"
        row["medium"] = f"0x{medium:x}"
    return {**row, "containers": containers, "programs": programs, "model": hashlib.sha256(data[a:z]).hexdigest().upper()}


def know(text, platform, name, version, data):
    """the pin's text with this build's row, the first of its platform's; one it had already goes"""
    lists = [x for x in json.loads(text)["known"] if x["platform"] == platform and x["file"] == name]
    if not lists:
        return text
    row, old = library(data), lists[0]["builds"]
    if row["model"] != old[0]["model"]:
        sys.exit(f"{platform}: another weight table: the known answers of its graphs (VfgEma32BuilderTests.cpp, pmml) have to be made anew, and its pictures measured")
    rows = [{"version": version, **row}, *(b for b in old if b["sha256"] != row["sha256"])]
    lines = ",\n".join("      { " + ", ".join(f'"{k}": {json.dumps(v)}' for k, v in b.items()) + " }" for b in rows)
    at = re.search(f'"platform": "{platform}", "file": "{re.escape(name)}",.*"builds": \\[\n', text).end()
    print(f"{platform}: {len(rows)} known builds; {row['programs']} programs in {row['containers']} containers, before it {old[0]['programs']} in {old[0]['containers']}")
    return text[:at] + lines + text[text.index("\n    ] }", at):]


def cmd_move(version, folder):
    text = open(PIN, encoding="utf-8", newline="").read()
    pin, idx = json.loads(text), index_hashes()
    old = pin["version"]
    formula = os.path.join(os.path.dirname(HERE), "Formula", "pushmpc.rb")
    brew = open(formula, encoding="utf-8", newline="").read()
    for platform, w in pin["wheels"].items():
        name = w["wheel"].replace(old, version)
        path = os.path.join(folder, name)
        got = sha256_file(path)
        if idx.get(name) != got:
            sys.exit(f"{name}: {got} is not what the index says ({idx.get(name)}): refusing")
        has = {m["name"]: m for m in members(path)}
        row = lambda n, to, m: f'        {{ "name": "{n}", "to": "{to}", "size": {m["size"]}, "sha256": "{m["sha256"]}" }}'
        lines, known = [], set()
        for f in w["files"]:
            n = f["name"].replace(old, version)
            known.add(n)
            if n in has:
                lines.append(row(n, f["to"], has[n]))
            else:
                print(f"{platform}: {n} is gone")
        for n in sorted(set(has) - known):
            if n.startswith(("nvvfx/libs/", "nvidia_vfx.libs/")) or "/licenses/" in n:
                print(f"{platform}: {n} is new and NOT in the pin")
        block = re.compile(r'(    "' + platform + r'": \{\n.*?"files": \[\n).*?(\n      \])', re.S)
        text, n = block.subn(lambda m: m[1] + ",\n".join(lines) + m[2], text)
        if n != 1:
            sys.exit(f"{platform}: its block is not in the pin")
        text = text.replace(w["sha256"], got)
        for x in pin["known"]:
            if x["platform"] == platform:
                with zipfile.ZipFile(path) as z:
                    text = know(text, platform, x["file"], version, z.read(x["file"]))
        brew = brew.replace(w["wheel"], name).replace(w["sha256"].lower(), got.lower())
        print(f"{platform}: {len(lines)} files")
    text = text.replace(f'\n  "version": "{old}"', f'\n  "version": "{version}"').replace(f"nvidia_vfx-{old}-", f"nvidia_vfx-{version}-")
    json.loads(text)
    for p, t in ((PIN, text), (formula, brew)):
        with open(p, "w", encoding="utf-8", newline="") as f:
            f.write(t)


PE_MACHINES = {0x8664: "x64", 0xAA64: "ARM64", 0xA641: "ARM64EC", 0x14C: "x86"}


def pe_info(path):
    """machine and imported DLLs (with the CUDA driver functions) of a PE file, from its headers only"""
    b = open(path, "rb").read()
    if b[:2] != b"MZ":
        return None
    nt = struct.unpack_from("<I", b, 0x3C)[0]
    if b[nt:nt + 4] != b"PE\0\0":
        return None
    machine, nsec = struct.unpack_from("<HH", b, nt + 4)
    optsize = struct.unpack_from("<H", b, nt + 20)[0]
    opt = nt + 24
    magic = struct.unpack_from("<H", b, opt)[0]
    ddir = opt + (112 if magic == 0x20B else 96)
    imp_rva = struct.unpack_from("<I", b, ddir + 8)[0]
    secs = [struct.unpack_from("<8sIIII", b, opt + optsize + 40 * i) for i in range(nsec)]

    def off(rva):
        for _, vsize, va, rsize, raw in secs:
            if va <= rva < va + max(vsize, rsize):
                return rva - va + raw
        return None

    def cstr(o):
        return b[o:b.index(b"\0", o)].decode("ascii", "replace")
    dlls, cuda = [], []
    o = off(imp_rva) if imp_rva else None
    while o is not None:
        oft, _, _, name, ft = struct.unpack_from("<IIIII", b, o)
        if not name:
            break
        dll = cstr(off(name))
        dlls.append(dll)
        if dll.lower() == "nvcuda.dll":
            t = off(oft or ft)
            while t is not None:
                v = struct.unpack_from("<Q" if magic == 0x20B else "<I", b, t)[0]
                if not v:
                    break
                if not v >> 63:
                    cuda.append(cstr(off(v & 0x7FFFFFFF) + 2))
                t += 8 if magic == 0x20B else 4
        o += 20
    return PE_MACHINES.get(machine, hex(machine)), dlls, cuda


def cmd_pe(d, want):
    bad = 0
    for root, _, fs in os.walk(d):
        for f in sorted(fs):
            if not f.lower().endswith((".dll", ".pyd")):
                continue
            info = pe_info(os.path.join(root, f))
            if not info:
                continue
            m, dlls, cuda = info
            ok = m == want
            bad += 0 if ok else 1
            print(f"{'OK ' if ok else 'BAD'} {m:6} {f}: imports {', '.join(dlls)}")
            if cuda:
                print(f"        nvcuda.dll: {len(cuda)} functions; cuModuleLoadData {'yes' if 'cuModuleLoadData' in cuda else 'no'}, cuDeviceGetAttribute {'yes' if 'cuDeviceGetAttribute' in cuda else 'no'}")
    sys.exit(1 if bad else 0)


def main(a):
    if len(a) < 2:
        sys.exit(__doc__ or "see the header")
    c = a[1]
    if c == "fetch": cmd_fetch(a[2], a[3])
    elif c == "list": cmd_list(a[2], a[3:])
    elif c == "extract": cmd_extract(a[2], a[3], a[4:])
    elif c == "verify": cmd_verify(a[2], a[3])
    elif c == "pe": cmd_pe(a[2], a[3])
    elif c == "move": cmd_move(a[2], a[3])
    elif c == "library": print(json.dumps(library(open(a[2], "rb").read())))
    else: sys.exit("unknown command " + c)


if __name__ == "__main__":
    main(sys.argv)
