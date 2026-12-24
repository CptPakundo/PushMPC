O="$RUNNER_TEMP/bundle"; S="$HOME/Library/Application Support"
mkdir -p "$S/jellyfin-mpv-shim" "$S/plex-mpv-shim"
printf '{\n    "mpv_ext": false,\n    "mpv_ext_path": null,\n    "player_name": "test",\n    "sync_max_delay_speed": 50\n}' > "$S/jellyfin-mpv-shim/conf.json"
printf '{\n    "mpv_ext": false,\n    "fullscreen": true\n}' > "$S/plex-mpv-shim/conf.json"
printf 'volume=80\n' > "$S/plex-mpv-shim/mpv.conf"
sums() { (cd "$S" && find jellyfin-mpv-shim plex-mpv-shim -type f -print0 | LC_ALL=C sort -z | xargs -0 shasum -a 256); }
sums > "$RUNNER_TEMP/b.txt"
: > "$RUNNER_TEMP/p.vpy"
I="sh $O/pushmpc-apps-mac.sh"
$I install --from "$O" --mpv "$(brew --prefix)/bin/mpv" --integration integrations/mpv/mpv-integration.sh --vpy "$RUNNER_TEMP/p.vpy" --vsscript /tmp/vs.lua --json | tee "$RUNNER_TEMP/s.json"
bad=0
for s in jellyfin-mpv-shim plex-mpv-shim; do
  grep -q "\"target\":\"$s\".*\"state\":\"installed\"" "$RUNNER_TEMP/s.json" || { echo "::error::$s not installed"; bad=1; }
  if ! grep -q '"mpv_ext": true' "$S/$s/conf.json" || ! grep -q "\"mpv_ext_path\": \"$(brew --prefix)/bin/mpv\"" "$S/$s/conf.json"; then echo "::error::$s conf.json"; cat "$S/$s/conf.json"; bad=1; fi
  grep -q 'scripts-append=/tmp/vs.lua' "$S/$s/mpv.conf" || { echo "::error::$s mpv.conf"; bad=1; }
done
$I uninstall --integration integrations/mpv/mpv-integration.sh --json
sums > "$RUNNER_TEMP/a.txt"
if diff "$RUNNER_TEMP/b.txt" "$RUNNER_TEMP/a.txt"; then echo "ok: the shims' files as they were"; else echo "::error::shim files differ after uninstall"; bad=1; fi
exit $bad
