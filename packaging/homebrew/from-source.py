"""from-source.py: what of an install set Homebrew builds from source on this runner, with the first set member (then
formula) that pulls each one in. stdin: brew info --json=v2 of the set's closure and the set; argv: the bottle tag
(Utils::Bottles.tag) and the set. Prints "from source on <tag>: N", then "  <name>  <- <first requester>" per formula.
Used by apple.yml (homebrew-dry, intel-probe)."""
import json
import sys

tag, req, fs = sys.argv[1], sys.argv[2].split(), json.load(sys.stdin)["formulae"]
deps = {f["name"]: f.get("dependencies", []) + f.get("build_dependencies", []) for f in fs}
first = {}
for r in req:   # breadth-first: the first set member (then formula) that pulls each one
    q = [r]
    while q:
        n = q.pop(0)
        for d in deps.get(n, []):
            if d not in first and d not in req:
                first[d] = n
                q.append(d)
src = sorted(f["name"] for f in fs if not f["installed"]
             and not set(f["bottle"].get("stable", {}).get("files", {})) & {tag, "all"})
print(f"from source on {tag}: {len(src)}")
for n in src:
    print("  " + n + "  <- " + first.get(n, "(set)"))
