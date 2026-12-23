mkdir -p "$RUNNER_TEMP/apps"
for n in 6 7; do
  u=$(curl -fsSL "https://plex.tv/api/downloads/$n.json" | python3 -c "
import json, sys
def walk(o):
    if isinstance(o, dict):
        for k, v in o.items():
            if k.lower() in ('macos', 'mac') and isinstance(v, dict):
                for r in v.get('releases', []):
                    if r.get('url', '').endswith('.zip'): print(r['url']); return True
            if walk(v): return True
    return False
walk(json.load(sys.stdin))")
  echo "downloads/$n.json: $u"
  curl -fsSL -o "$RUNNER_TEMP/p$n.zip" "$u" && ditto -x -k "$RUNNER_TEMP/p$n.zip" "$RUNNER_TEMP/apps"
done
ls "$RUNNER_TEMP/apps"
