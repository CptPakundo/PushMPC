# brew info --json=v2 on stdin -> "name version[_revision] keg-only" per formula: the one resolver of the keg cache (action.yml)
import json, sys
for f in json.load(sys.stdin)["formulae"]:
    print(f["name"], f["versions"]["stable"] + ("_%d" % f["revision"] if f["revision"] else ""), str(f["keg_only"]).lower())
