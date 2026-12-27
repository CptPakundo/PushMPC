O="$RUNNER_TEMP/bundle"; mkdir -p "$RUNNER_TEMP/m"
curl -fsSL --retry 3 -o "$RUNNER_TEMP/stremio.dmg" https://dl.strem.io/stremio-shell-macos/v5.1.26/Stremio_arm64.dmg
hdiutil attach -nobrowse -readonly -mountpoint "$RUNNER_TEMP/m/s" "$RUNNER_TEMP/stremio.dmg" >/dev/null && ditto "$(find "$RUNNER_TEMP/m/s" -maxdepth 1 -name '*.app' | head -n 1)" /Applications/Stremio.app
curl -fsSL --retry 3 -o "$RUNNER_TEMP/jd.zip" https://github.com/jellyfin/jellyfin-desktop/releases/download/v2.1.0-pre2/jellyfin-desktop-v2.1.0-pre2-macos-arm64.zip
mkdir -p "$RUNNER_TEMP/jd" && (cd "$RUNNER_TEMP/jd" && unzip -q ../jd.zip)
d=$(find "$RUNNER_TEMP/jd" -name '*.dmg' | head -n 1)
if [ -n "$d" ]; then hdiutil attach -nobrowse -readonly -mountpoint "$RUNNER_TEMP/m/j" "$d" >/dev/null; a=$(find "$RUNNER_TEMP/m/j" -maxdepth 1 -name '*.app' | head -n 1)
else a=$(find "$RUNNER_TEMP/jd" -maxdepth 3 -name '*.app' | head -n 1); fi
ditto "$a" "/Applications/Jellyfin Desktop.app"
sums() { for x in /Applications/Stremio.app "/Applications/Jellyfin Desktop.app"; do (cd "$x" && find . -type f -print0 | LC_ALL=C sort -z | xargs -0 shasum -a 256); done; }
sums > "$RUNNER_TEMP/before.txt"
I="sh $O/pushmpc-apps-mac.sh"
$I install --from "$O" --bridge "$O/pushmpc-iina.so" --json 2> "$RUNNER_TEMP/install.log" | tee "$RUNNER_TEMP/install.json"; cat "$RUNNER_TEMP/install.log"
tail -n 30 ~/Library/Logs/PushMPC/apps-mac.log ~/Library/Logs/PushMPC/iina-bridge.log 2>/dev/null
bad=0
if grep '"target":"jellyfin-desktop"' "$RUNNER_TEMP/install.json" | grep -q '"state":"installed".*frames in'; then echo "ok: jellyfin-desktop"; else echo "::error::jellyfin-desktop: not installed (see the detail)"; bad=1; fi
# Stremio 5.1.26 for Mac: libmpv.2.dylib in Contents/MacOS with its own FFmpeg 7 (libavutil 59): installed with
# the bridge built for that major, frames through PushMPC (runs 45951788669 / 45964178745 found it in two steps)
st=$(grep '"target":"stremio"' "$RUNNER_TEMP/install.json" | head -n 1)
if printf '%s' "$st" | grep -q '"state":"installed".*frames in'; then echo "ok: stremio ($(printf '%s' "$st" | grep -o 'bridge pushmpc-iina[^;)]*'))"
else echo "::error::stremio: not installed with frames (see the detail)"; find /Applications/Stremio.app/Contents -maxdepth 4 \( -name 'libmpv*' -o -name 'libav*' \) | head -12; bad=1; fi
$I status --json
$I uninstall --from "$O" --json
sums > "$RUNNER_TEMP/after.txt"
if diff "$RUNNER_TEMP/before.txt" "$RUNNER_TEMP/after.txt" >/dev/null; then echo "ok: both apps as they were ($(wc -l < "$RUNNER_TEMP/before.txt") files)"; else echo "::error::an app differs after uninstall"; diff "$RUNNER_TEMP/before.txt" "$RUNNER_TEMP/after.txt" | head -20; bad=1; fi
exit $bad
