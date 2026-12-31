#!/bin/sh
# test-plex-mac.sh: pushmpc-plex-mac.sh against fake Plex bundles, with stand-ins for the system's own tools (pgrep, pkill, touch, shasum, xattr, launchctl) and for
# the self-test host: nobody's player is closed, an open one is left alone by the hidden re-check and named to who installs or removes, and what the
# user wrote into Plex's mpv.conf meanwhile stays. Runs anywhere with a POSIX sh (macOS CI; also Linux and Git Bash). Exit 0 = all checks passed.
set -u
here=$(cd "$(dirname "$0")" && pwd)
T=${TMPDIR:-/tmp}/pm-plex-mac-test.$$; mkdir -p "$T/bin" "$T/from" "$T/home"
fails=0
ok() { echo "ok: $*"; }
bad() { echo "FAIL: $*"; fails=$((fails + 1)); }

printf 'proxy pushmpc_proxy_status\n' > "$T/from/libavfilter.8.dylib"
printf 'filter\n' > "$T/from/pushmpc-avfilter-8.44.dylib"; printf 'engine\n' > "$T/from/libpushmpc_engine.dylib"
printf '#!/bin/sh\necho "host: active, x2"\n' > "$T/from/pushmpc-plex-selftest"
# $T/open: the processes that run, a line each; $T/killed: who was asked to end; $T/locked: macOS refuses to write
: > "$T/open"
printf '#!/bin/sh\n[ "$1" = -x ] && grep -qxF "$2" "%s/open"\n' "$T" > "$T/bin/pgrep"
printf '#!/bin/sh\necho "$*" >> "%s/killed"\n' "$T" > "$T/bin/pkill"
printf '#!/bin/sh\ncase $1 in *write-test) [ ! -f "%s/locked" ] || exit 1 ;; esac\n: >> "$1"\n' "$T" > "$T/bin/touch"
printf '#!/bin/sh\nexit 0\n' > "$T/bin/xattr"; cp "$T/bin/xattr" "$T/bin/launchctl"
command -v shasum >/dev/null 2>&1 || printf '#!/bin/sh\nshift 2; sha256sum "$@"\n' > "$T/bin/shasum"
chmod +x "$T"/bin/* "$T/from/pushmpc-plex-selftest"
export HOME="$T/home" PATH="$T/bin:$PATH"

A="$T/Plex.app"; F="$A/Contents/Frameworks"; H="$T/Plex HTPC.app"; mkdir -p "$F" "$H/Contents/Frameworks"
stock() { printf 'plex avfilter %s\n' "$1" > "$F/libavfilter.8.dylib"; printf 'libmpv\n' > "$F/libmpv.2.dylib"; cp "$F"/lib*.dylib "$H/Contents/Frameworks/"; }
sums() { (cd "$T" && find "Plex.app" "Plex HTPC.app" home -type f | LC_ALL=C sort | while IFS= read -r f; do printf '%s %s\n' "$(cksum < "$f")" "$f"; done); }
# row <what> <state wanted> <exit wanted> <kept|changed> <action> [options]: on Plex.app; kept = not one file differs after it
row() {
    what=$1 state=$2 want=$3 keep=$4; shift 4; was=$(sums)
    out=$(sh "$here/pushmpc-plex-mac.sh" "$@" --app "${APP:-desktop}" --app-path "${AT:-$A}" --from "$T/from" --json 2>/dev/null); rc=$?
    [ "$(sums)" = "$was" ] && did=kept || did=changed
    if printf '%s' "$out" | grep -q "\"state\":\"$state\"" && [ "$rc" = "$want" ] && [ "$did" = "$keep" ]; then ok "$what"; else bad "$what: exit $rc, $did: $out"; fi
}
stock 1; conf="$HOME/Library/Application Support/Plex/mpv.conf"; mkdir -p "$(dirname "$conf")"; printf 'volume=40\n' > "$conf"
echo Plex > "$T/open"
row 'install by hand, Plex open: said, nothing changed' refused 1 kept install
APP=htpc AT=$H; row "Plex HTPC is not Plex: it goes in" installed 0 changed install; row 'and out again' uninstalled 0 changed uninstall; APP='' AT=''
: > "$T/open"
row 'install' installed 0 changed install
row 'the re-check, in place' installed 0 kept install --if-needed
stock 2   # a Plex update took the proxy out
: > "$T/locked"; row 'the re-check where macOS refuses to write' refused 1 kept install --if-needed
echo Plex > "$T/open"
row 'the re-check, Plex open: it waits' needs-reapply 0 kept install --if-needed
rm -f "$T/locked"; row 'the same where writing is allowed' needs-reapply 0 kept install --if-needed
: > "$T/open"; row 'the re-check, Plex closed: back in' installed 0 changed install --if-needed
printf 'mute=yes\n' >> "$conf"
echo Plex > "$T/open"; row 'uninstall, Plex open: said, nothing changed' refused 1 kept uninstall
: > "$T/open"; row 'uninstall' uninstalled 0 changed uninstall
[ "$(cat "$F/libavfilter.8.dylib")" = 'plex avfilter 2' ] && [ "$(ls "$F" | wc -l | tr -d ' ')" = 2 ] && ok "Plex's own files are back" || { ls "$F"; bad "Plex's own files"; }
[ "$(cat "$conf")" = 'volume=40
mute=yes' ] && ok "mpv.conf: the user's lines, those since the install too" || { cat "$conf"; bad 'mpv.conf'; }
[ ! -f "$T/killed" ] && ok 'nobody was closed' || { sort "$T/killed" | uniq -c; bad 'a player was closed'; }

[ "${KEEP:-0}" = 1 ] || rm -rf "${T:?}"
[ "$fails" = 0 ] && echo "test-plex-mac: all checks passed" || { echo "test-plex-mac: $fails failed"; exit 1; }
