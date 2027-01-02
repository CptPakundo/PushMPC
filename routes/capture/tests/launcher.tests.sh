#!/bin/sh
# launcher.tests.sh [<pushmpc-capture>]: scripts/pushmpc-capture.sh with a stand-in for the capture host and for a player, and the system's own pgrep, ps and kill: it ends capture hosts and nothing
# else, whatever an old pid file says, and what a capture that could not end left in a player's mpv.conf goes. With the built program that part is taken out by it, else by the stand-in.
# Linux or a Mac, no window. Exit 0 = all checks passed.
set -u
here=$(cd "$(dirname "$0")" && pwd); real=${1:-}; [ -z "$real" ] || real=$(cd "$(dirname "$real")" && pwd)/$(basename "$real")
T=${TMPDIR:-/tmp}/pm-launcher-test.$$; mkdir -p "$T/pm" "$T/bin" "$T/home" "$T/run"
fails=0
ok() { echo "ok: $*"; }
bad() { echo "FAIL: $*"; fails=$((fails + 1)); }
cp "$here/../../../scripts/pushmpc-capture.sh" "$here/../../../scripts/pm_names.sh" "$T/pm/"; chmod +x "$T/pm/pushmpc-capture.sh"
cat > "$T/pm/pushmpc-capture" <<EOF
#!/bin/sh
case \$1 in
--list) echo plex; exit 0 ;;
--audio-off) [ -z "$real" ] || exec "$real" "\$@"; sed '/^# >>> PushMPC capture mode/,/^# <<< PushMPC capture mode/d' "\$2" > "\$2.n" && mv "\$2.n" "\$2"; exit ;;
esac
trap 'exit 0' TERM; while [ ! -f "$T/end" ]; do sleep 0.2; done
EOF
printf '#!/bin/sh\ncp "%s" "%s/seen"; : > "%s/plays"; while [ ! -f "%s/closed" ]; do sleep 0.2; done\n' "$T/home/.var/app/tv.plex.PlexDesktop/data/plex/mpv.conf" "$T" "$T" "$T" > "$T/bin/plex-desktop"
chmod +x "$T/pm/pushmpc-capture" "$T/bin/plex-desktop"
export HOME="$T/home" XDG_RUNTIME_DIR="$T/run" PATH="$T/bin:$PATH"; unset XDG_DATA_HOME XDG_STATE_HOME WAYLAND_DISPLAY
C="sh $T/pm/pushmpc-capture.sh"
conf="$T/home/.var/app/tv.plex.PlexDesktop/data/plex/mpv.conf"; mkdir -p "$(dirname "$conf")"
hosts() { ps ax -o args= | grep -c "^/bin/sh $T/pm/pushmpc-capture\( \|\$\)"; }
waits() { n=0; until eval "$1"; do n=$((n + 1)); [ $n -lt 100 ] || return 1; sleep 0.1; done; }   # up to 10 s
left() { printf 'volume=40\n# >>> PushMPC capture mode: audio delay while capture mode runs (removed when it stops)\naudio-delay=+0.080\n# <<< PushMPC capture mode\n[film]\nmute=yes\n' > "$conf"; }
clean() { [ "$(cat "$1")" = "volume=40
[film]
mute=yes" ]; }

# an old pid file whose number is somebody else's by now
sleep 300 & other=$!
echo "$other" > "$T/run/pushmpc-capture-$(id -u).pid"
out=$($C status; $C stop); kill -0 "$other" 2>/dev/null && printf '%s' "$out" | grep -q '^capture mode is not running' && ok 'an old pid file: that program lives' || bad "an old pid file: $out"
kill "$other" 2>/dev/null; rm -f "$T/run"/*

left; $C start firefox > "$T/out" 2>&1
clean "$conf" && ok 'the next start, for another player: what a crash left is gone' || { cat "$T/out" "$conf"; bad 'the next start'; }
$C status | grep -q '^running (pid [0-9][0-9]*)$' && [ "$(hosts)" = 1 ] && ok 'it runs' || { $C status; bad 'it runs'; }
left; $C disable firefox > /dev/null; grep -q audio-delay "$conf" && ok "while one runs the part is that one's" || bad 'the part of the one that runs'
: > "$T/end"; waits '[ "$(hosts)" = 0 ]'; $C status | grep -q '^not running' && [ -z "$(ls -A "$T/run")" ] && ok 'it ended by itself: nothing says it runs, no file is left' || { $C status; ls -A "$T/run"; bad 'ended by itself'; }
rm -f "$T/end"
$C stop > /dev/null; clean "$conf" && ok 'stop after a crash' || bad 'stop after a crash'
left; $C disable --all > /dev/null; clean "$conf" && ok 'disable (an uninstall) after a crash' || bad 'disable after a crash'

# started by its own name the launcher looks like the capture host to pgrep, which knows 15 characters
left; "$T/pm/pushmpc-capture.sh" launch plex > "$T/out" 2>&1 & by=$!
waits '[ -f "$T/plays" ]'; clean "$T/seen" && ok 'launch: the player starts without what a crash left' || { cat "$T/seen"; bad 'launch after a crash'; }
waits '[ "$(hosts)" = 1 ]' && $C stop | grep -q '^capture mode stopped' && waits '[ "$(hosts)" = 0 ]' && kill -0 "$by" 2>/dev/null && ok 'stop ends the capture, not the launcher and not the player' || { cat "$T/out"; bad "stop: $(hosts) hosts"; }
: > "$T/closed"; waits '! kill -0 "$by" 2>/dev/null' && ok 'the launcher ends with the player' || bad 'the launcher stays'

: > "$T/end"
[ "${KEEP:-0}" = 1 ] || rm -rf "${T:?}"
[ "$fails" = 0 ] && echo "launcher.tests: all checks passed" || { echo "launcher.tests: $fails failed"; exit 1; }
