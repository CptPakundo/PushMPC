set -uo pipefail
u=$(curl -fsSL "https://plex.tv/api/downloads/6.json" | python3 -c "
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
echo "Plex for Mac: $u"
curl -fsSL -o "$RUNNER_TEMP/plex.zip" "$u" && ditto -x -k "$RUNNER_TEMP/plex.zip" /Applications
app=/Applications/Plex.app; fw="$app/Contents/Frameworks"
snap() { (cd "$app" && find . -type f -print0 | sort -z | xargs -0 shasum -a 256 | shasum -a 256); }
before=$(snap); fails=0
export HOME="$RUNNER_TEMP/home-plex"; mkdir -p "$HOME"
PUSHMPC_NO_PROMPT=1 pushmpc-setup install --no-pmml --no-artcnn 2>&1 | tee "$RUNNER_TEMP/setup-plex.txt" | grep -A3 "Plex for Mac" | cut -c1-400
grep -q '^desktop: installed' "$RUNNER_TEMP/setup-plex.txt" && grep -q ', x2' "$RUNNER_TEMP/setup-plex.txt" || { echo "::error::pushmpc-setup did not put PushMPC into Plex for Mac"; fails=$((fails + 1)); }
grep -aq pushmpc_proxy_status "$fw/libavfilter.8.dylib" || { echo "::error::no proxy in Plex.app"; fails=$((fails + 1)); }
# no LaunchAgent (nothing runs without an open PushMPC player): the re-check runs when a PushMPC player starts
agent="$HOME/Library/LaunchAgents/com.pushmpc.plex-reapply.plist"
[ ! -e "$agent" ] || { echo "::error::a reapply LaunchAgent was installed"; fails=$((fails + 1)); }
pushmpc-setup status 2>&1 | grep -iE "plex|desktop" | cut -c1-300
# a Plex update: the app's own libavfilter.8.dylib comes back; the re-check (what pushmpc.lua starts with a player) puts it back
cp "$HOME/Library/Application Support/PushMPC/plex-native/desktop/libavfilter.8.dylib" "$fw/libavfilter.8.dylib"
/bin/sh "$HOME/.local/share/pushmpc/plex-mac/pushmpc-plex-mac.sh" install --from "$HOME/.local/share/pushmpc/plex-mac" --if-needed --json 2>&1 | tail -3 | cut -c1-300
if grep -aq pushmpc_proxy_status "$fw/libavfilter.8.dylib"; then echo "re-check: the proxy is back after the simulated update"
else echo "::error::the re-check did not put the proxy back"; fails=$((fails + 1)); fi
pushmpc-setup uninstall 2>&1 | grep -A2 "Plex for Mac" | cut -c1-300
[ "$(snap)" = "$before" ] && echo "Plex.app bit for bit stock after pushmpc-setup uninstall" || { echo "::error::Plex.app differs after uninstall"; fails=$((fails + 1)); }
[ ! -e "$agent" ] || { echo "::error::the reapply agent is left behind"; fails=$((fails + 1)); }
[ ! -e "$HOME/.local/share/pushmpc/plex-mac" ] || { echo "::error::the unpacked Plex bundle is left behind"; fails=$((fails + 1)); }
[ "$fails" = 0 ] || exit 1
