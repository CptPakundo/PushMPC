set -uo pipefail
# GitHub runs this with bash -e: a failing unguarded command ends the step, so it names itself (Intel run
# 46083183579 stopped without a word when VLC's log had no CVPX line and the grep below found nothing)
trap 'echo "::error::IINA and VLC step: line $LINENO exited $?: $BASH_COMMAND"' ERR
fails=0
# the official apps: IINA's release DMG (github.com/iina/iina), VLC.app through Homebrew's cask (VideoLAN's DMG)
mkdir -p "$RUNNER_TEMP/iina-dmg"
gh release download --repo iina/iina --pattern '*.dmg' --dir "$RUNNER_TEMP/iina-dmg"
dmg=$(ls "$RUNNER_TEMP"/iina-dmg/*.dmg | head -1); echo "IINA DMG: ${dmg##*/}"
hdiutil attach -nobrowse -readonly -mountpoint "$RUNNER_TEMP/iina-mnt" "$dmg" > /dev/null
ditto "$RUNNER_TEMP/iina-mnt/IINA.app" /Applications/IINA.app; hdiutil detach "$RUNNER_TEMP/iina-mnt" > /dev/null
[ -d /Applications/VLC.app ] || brew install --cask vlc > /dev/null
/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' /Applications/IINA.app/Contents/Info.plist
/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' /Applications/VLC.app/Contents/Info.plist
snap() { (cd "$1" && find . -type f -print0 | sort -z | xargs -0 shasum -a 256 | shasum -a 256); }
iina0=$(snap /Applications/IINA.app); vlc0=$(snap /Applications/VLC.app)
# IINA's PluginEnabled for PushMPC as a value, or "absent" (defaults' error text carries a timestamp and pid)
iina_enabled() { defaults read com.colliderli.iina PluginEnabled.com.pushmpc.iina 2>/dev/null || echo absent; }
enabled0=$(iina_enabled)
export HOME="$RUNNER_TEMP/home-players"; mkdir -p "$HOME"
# a user's own VLC settings before install: VLC's post-processing filter and an output of their choice; both
# must come back after uninstall, also when VLC rewrote vlcrc in between (it does when it runs below)
mkdir -p "$HOME/Library/Preferences/org.videolan.vlc"
printf '[core]\nvout=caopengllayer\nvideo-filter=postproc\n' > "$HOME/Library/Preferences/org.videolan.vlc/vlcrc"
PUSHMPC_NO_PROMPT=1 pushmpc-setup install --no-pmml --no-artcnn 2>&1 | tee "$RUNNER_TEMP/setup-players.txt" | sed -n '/IINA and VLC:/,$p' | cut -c1-400
iina=$(grep -o 'IINA: self-test: .*' "$RUNNER_TEMP/setup-players.txt" | head -1 || true)   # none: judged below
vlc=$(grep -o 'self-test (macos): .*' "$RUNNER_TEMP/setup-players.txt" | head -1 || true)
echo "::notice title=IINA::$iina"; echo "::notice title=VLC::$vlc"
echo "$iina" | grep -qE '[0-9]+ frames in, [0-9]+ out \(engine: ' || { echo "::error::IINA: no frames generated through the bridge"; tail -20 "$HOME/Library/Logs/PushMPC/iina-bridge.log" 2>/dev/null; fails=$((fails + 1)); }
echo "$vlc" | grep -qE 'generated [0-9]+ frames' || { echo "::error::VLC: no frames generated"; tail -30 "$HOME/Library/Application Support/PushMPC/vlc/pushmpc-selftest.log" 2>/dev/null | grep -i pushmpc; fails=$((fails + 1)); }
plug="$HOME/Library/Application Support/com.colliderli.iina/plugins/com.pushmpc.iina.iinaplugin"
[ -f "$plug/Info.json" ] && [ "$(defaults read com.colliderli.iina PluginEnabled.com.pushmpc.iina)" = 1 ] || { echo "::error::the IINA plugin is not installed and on"; fails=$((fails + 1)); }
rc="$HOME/Library/Preferences/org.videolan.vlc/vlcrc"
grep -E '^(video-filter|vout|pushmpc-smoother)=' "$rc" || { echo "::error::vlcrc has no PushMPC settings"; fails=$((fails + 1)); }
ls "$HOME/Library/Application Support/PushMPC/vlc"
# VLC with VideoToolbox decoding: which path ran for CVPX pictures (zero copy into the apple engine, or the
# one-copy path and why); reported, not required (the hosted VMs cannot run VideoToolbox interpolation)
ffmpeg -v error -y -f lavfi -i testsrc2=size=640x360:rate=24:duration=3 -c:v h264_videotoolbox -b:v 2M "$RUNNER_TEMP/vt.mp4" 2>/dev/null \
  || ffmpeg -v error -y -f lavfi -i testsrc2=size=640x360:rate=24:duration=3 -c:v libx264 -pix_fmt yuv420p "$RUNNER_TEMP/vt.mp4"
env VLC_PLUGIN_PATH="$HOME/Library/Application Support/PushMPC/vlc" perl -e 'alarm 60; exec @ARGV' /Applications/VLC.app/Contents/MacOS/VLC \
  -I dummy --vout=dummy --no-audio --play-and-exit --codec=videotoolbox,avcodec --video-filter=postproc:pushmpc_out --pushmpc-smoother=2 \
  --file-logging --logfile="$RUNNER_TEMP/vlc-vt.log" --log-verbose=2 "$RUNNER_TEMP/vt.mp4" > /dev/null 2>&1 || true
vtpath=$(grep -oE 'zero copy on CVPX|CVPX zero copy (not used|stopped) \([^)]*\)|[A-Za-z0-9]{4} converted to [A-Za-z0-9]{4} in front of the engine' "$RUNNER_TEMP/vlc-vt.log" | head -2 | tr '\n' ' ' || true)   # none (Intel: no CVPX pictures) is reported, not fatal
echo "::notice title=VLC with VideoToolbox decoding::${vtpath:-no CVPX pictures reached PushMPC}; $(grep -o 'PushMPC: close, in=[0-9]* out=[0-9]* generated=[0-9]*' "$RUNNER_TEMP/vlc-vt.log" | tail -1)"
pushmpc-setup uninstall 2>&1 | sed -n '/IINA and VLC:/,$p' | cut -c1-300
[ "$(snap /Applications/IINA.app)" = "$iina0" ] && echo "IINA.app bit for bit as installed" || { echo "::error::IINA.app changed"; fails=$((fails + 1)); }
[ "$(snap /Applications/VLC.app)" = "$vlc0" ] && echo "VLC.app bit for bit as installed" || { echo "::error::VLC.app changed"; fails=$((fails + 1)); }
[ ! -e "$plug" ] || { echo "::error::the IINA plugin is left behind"; fails=$((fails + 1)); }
enabled1=$(iina_enabled)
[ "$enabled1" = "$enabled0" ] && echo "IINA's settings as they were" || { echo "::error::IINA's PluginEnabled setting not restored"; echo "  before: $enabled0"; echo "  after:  $enabled1"; defaults read com.colliderli.iina 2>&1 | head -n 12 | sed 's/^/  domain now: /'; fails=$((fails + 1)); }
[ ! -e "$HOME/Library/LaunchAgents/io.github.pushmpc.vlc-env.plist" ] && [ ! -e "$HOME/Library/Application Support/PushMPC/vlc" ] \
  && echo "VLC: the LaunchAgent and the plugin folder gone" || { echo "::error::VLC: the LaunchAgent or the plugin folder is left behind"; fails=$((fails + 1)); }
# vlcrc (the user's, seeded above): their vout and video-filter back, no active PushMPC key left (VLC may have
# rewritten the file as its whole configuration; a leading BOM and "[core] # ..." headers handled)
# The BOM goes in as a string (-v bom, index / length): this awk did not strip it as sub(/^\357\273\277/, ...)
# (run 46086126359 printed "<BOM>###" as active); the key check also allows a BOM in front of a key. Two
# canaries prove both on this runner's awk and grep.
bom=$(printf '\357\273\277')
active_of() { awk -v bom="$bom" '{ l = $0; if (NR == 1 && bom != "" && index(l, bom) == 1) l = substr(l, length(bom) + 1) } l !~ /^[ \t]*(#|;|\[|$)/ { print l }' "$1"; }
has_pushmpc_key() { grep -qE "^($bom)?(pushmpc-|vout=.*pushmpc|video-filter=.*pushmpc_out)"; }
printf '%s###\n#vout=\n' "$bom" > "$RUNNER_TEMP/bom-banner"; printf '%spushmpc-smoother=4\n' "$bom" > "$RUNNER_TEMP/bom-key"
old=$(awk '{ sub(/^\357\273\277/, ""); print; exit }' "$RUNNER_TEMP/bom-key" || true)
echo "awk: $(awk --version 2>/dev/null | head -n 1 || true); BOM length $(awk -v b="$bom" 'BEGIN { print length(b) }' || true); the old regex strip $( [ "$old" = pushmpc-smoother=4 ] && echo works || echo 'does not work' ) here"
[ -z "$(active_of "$RUNNER_TEMP/bom-banner")" ] && active_of "$RUNNER_TEMP/bom-key" | has_pushmpc_key && has_pushmpc_key < "$RUNNER_TEMP/bom-key" \
  && echo "BOM canaries: BOM + ### no active line; BOM + key flagged (stripped and unstripped)" \
  || { echo "::error::BOM canaries failed: this runner's awk or grep mishandles a BOM before a vlcrc line"; fails=$((fails + 1)); }
if [ -f "$rc" ]; then
  act=$(active_of "$rc")
  printf '%s\n' "$act" | sed '/^$/d; s/^/  vlcrc after uninstall, active line: /'
  if printf '%s\n' "$act" | has_pushmpc_key; then
    echo "::error::VLC: vlcrc still holds PushMPC settings after uninstall"; fails=$((fails + 1))
  fi
  printf '%s\n' "$act" | grep -qx 'vout=caopengllayer' && printf '%s\n' "$act" | grep -qx 'video-filter=postproc' \
    && echo "VLC: the user's own vout and video-filter are back" \
    || { echo "::error::VLC: the user's own vout=caopengllayer / video-filter=postproc did not come back"; fails=$((fails + 1)); }
else
  echo "::error::VLC: the user's vlcrc is gone after uninstall"; fails=$((fails + 1))
fi
[ -z "$(launchctl getenv VLC_PLUGIN_PATH)" ] || { echo "::error::VLC_PLUGIN_PATH is still set"; fails=$((fails + 1)); }
[ "$fails" = 0 ] || exit 1
