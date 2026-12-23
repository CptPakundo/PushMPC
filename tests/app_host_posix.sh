#!/bin/sh
# The settings app started hidden on Linux and macOS, in a home folder of the test's own: the page opens and reads the settings, one
# program per user, nothing stays without a player. At the end once as a user opens it, with a picture of that screen (window.png beside the
# folder) where a tool for it is there; what it shows is for a person to judge, the icon beside the clock is not in here.
#   sh tests/app_host_posix.sh <folder with the program or the bundle>      exit 0 = all pass
set -u
exe=''; for f in "$1"/*.desktop; do [ -f "$f" ] && exe=${f%.desktop}; done; for f in "$1"/*.app/Contents/MacOS/*; do [ -f "$f" ] && exe=$f; done
[ -x "$exe" ] || { echo "FAIL no program in $1"; exit 1; }
HOME=$(mktemp -d); XDG_RUNTIME_DIR=$HOME/run; TMPDIR=$HOME/tmp; export HOME XDG_RUNTIME_DIR TMPDIR PUSHMP_NO_WINDOW=1
unset XDG_CONFIG_HOME XDG_DATA_HOME
mkdir -p "$XDG_RUNTIME_DIR" "$TMPDIR"; chmod 700 "$XDG_RUNTIME_DIR"
bad=0; p=''
row() { if [ "$2" = "$3" ]; then echo "PASS $1"; else echo "FAIL $1: $2, want $3"; bad=1; fi; }
ends() {   # <seconds> <program...>: its exit code; still there after that long = 124
    n=$1; shift; "$@" >"$HOME/out" 2>&1 & q=$!
    while [ "$n" -gt 0 ] && kill -0 $q 2>/dev/null; do sleep 1; n=$((n - 1)); done
    if kill -0 $q 2>/dev/null; then kill -9 $q; wait $q 2>/dev/null; echo 124; else wait $q; echo $?; fi
}
row "the page opens and reads the settings" "$(ends 60 "$exe" --check)" 0
sed 's/^/  /' "$HOME/out"
said=$(grep '^the page' "$HOME/out")   # a number misread is a shorter one
row "the same presets on a desktop that writes numbers with a comma" "$(export LC_ALL=de_DE.UTF-8; ends 60 "$exe" --check >/dev/null; grep '^the page' "$HOME/out")" "$said"   # where the system has that language
row "started by a player that is gone already, it ends by itself" "$(ends 20 "$exe" --tray)" 0
"$exe" >"$HOME/first" 2>&1 & p=$!
n=20; while [ $n -gt 0 ] && ! find "$HOME" -type s | grep -q .; do sleep 1; n=$((n - 1)); done
row "a second start ends by itself" "$(ends 20 "$exe")" 0
row "and the first one stays" "$(kill -0 $p 2>/dev/null && echo there)" there
kill -9 $p; wait $p 2>/dev/null
row "a start after one that was killed is the one program again" "$(ends 60 "$exe" --check)" 0
unset PUSHMP_NO_WINDOW
"$exe" >"$HOME/first" 2>&1 & p=$!
sleep 10   # the page is drawn by then, or the picture shows that it is not
if command -v screencapture >/dev/null; then screencapture -x "$1/../window.png"; elif command -v import >/dev/null; then import -window root "$1/../window.png"; fi
row "the window opens and stays" "$(kill -0 $p 2>/dev/null && echo there)" there
kill -9 $p; wait $p 2>/dev/null; sed 's/^/  /' "$HOME/first"
rm -rf "$HOME"
[ $bad = 0 ] && echo "app_host_posix: all passed"; exit $bad
