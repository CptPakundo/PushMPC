#!/bin/sh
# test-install.sh <folder with the hook files> <work dir>: pushmpc-native.sh in a fake HOME against the system's mpv:
# install (with an existing mpv.conf, then with none), play through the installed config (x4), status, uninstall (byte-exact restore,
# folder gone). Needs mpv, ffmpeg (ffprobe) and python3.
set -u
H=$1; T=$2; HERE=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$T"; fails=0
export HOME="$T/home" XDG_CONFIG_HOME="$T/home/.config" XDG_DATA_HOME="$T/home/.local/share"
mkdir -p "$XDG_CONFIG_HOME/mpv"
printf 'volume=50\n[myprofile]\nvolume=80\n' > "$XDG_CONFIG_HOME/mpv/mpv.conf"
cp "$XDG_CONFIG_HOME/mpv/mpv.conf" "$T/orig.conf"
ffmpeg -v error -y -f lavfi -i "testsrc2=size=640x360:rate=24000/1001:duration=4" -pix_fmt yuv420p -c:v ffv1 "$T/clip.mkv"
n=$(ffprobe -v error -count_frames -select_streams v:0 -show_entries stream=nb_read_frames -of csv=p=0 "$T/clip.mkv")

out=$(sh "$HERE/pushmpc-native.sh" install --from "$H" --target native --opts smoother=4 --json); echo "install: $out"
echo "$out" | grep -q '"state":"installed"' || fails=$((fails + 1))
echo "$out" | grep -q 'rebound avfilter_get_by_name' || fails=$((fails + 1))
head -4 "$XDG_CONFIG_HOME/mpv/mpv.conf"
# playback through the installed config (encode mode would set load-scripts=no): mpv must see the x4 rate
ffmpeg -v error -y -f lavfi -i "testsrc2=size=640x360:rate=24000/1001:duration=12" -pix_fmt yuv420p -c:v ffv1 "$T/clip12.mkv"
mpv --vo=null --ao=null --vo-null-fps=95.904 --script="$HERE/../tests/sync.lua" "$T/clip12.mkv" > "$T/installed.log" 2>&1
grep -E "pushmpc_hook|pushmpc-ci" "$T/installed.log" | head -4
grep -q "after-seek: estimated-vf-fps=9[56]." "$T/installed.log" || { fails=$((fails + 1)); tail -15 "$T/installed.log"; }
# interlaced and telecined input through the installed config: the block loads pushmpc-native.lua next to the hook
# (installed again with Smoother 2, the Windows step's judging; the backup of the first install stays)
out=$(sh "$HERE/pushmpc-native.sh" install --from "$H" --target native --opts smoother=2 --json); echo "install (smoother=2): $out"
echo "$out" | grep -q '"state":"installed"' || fails=$((fails + 1))
grep -q "^scripts-append=.*/pushmpc-native.lua$" "$XDG_CONFIG_HOME/mpv/mpv.conf" && grep -q "^script-opts-append=pushmpc-owner=hook$" "$XDG_CONFIG_HOME/mpv/mpv.conf" \
    || { echo "the block does not load pushmpc-native.lua (is it in $H?)"; fails=$((fails + 1)); }
head -6 "$XDG_CONFIG_HOME/mpv/mpv.conf"
{ sh "$HERE/../tests/judge-interlace.sh" make "$T/il" && sh "$HERE/../tests/judge-interlace.sh" judge "$T/il" installed mpv; } || fails=$((fails + 1))
st=$(sh "$HERE/pushmpc-native.sh" status --target native --json); echo "status: $st"
echo "$st" | grep -q '"state":"installed"' || fails=$((fails + 1))
un=$(sh "$HERE/pushmpc-native.sh" uninstall --target native --json); echo "uninstall: $un"
cmp -s "$T/orig.conf" "$XDG_CONFIG_HOME/mpv/mpv.conf" || { echo "mpv.conf not restored byte for byte"; fails=$((fails + 1)); }
[ ! -e "$XDG_DATA_HOME/pushmpc/mpvnative" ] || { echo "install folder left behind"; fails=$((fails + 1)); }
ls "$XDG_CONFIG_HOME/mpv/" | grep -q pushmpc-native && { echo "backup files left behind"; fails=$((fails + 1)); }
# a fresh system: no mpv.conf before install, none after uninstall
rm -f "$XDG_CONFIG_HOME/mpv/mpv.conf"
out=$(sh "$HERE/pushmpc-native.sh" install --from "$H" --target native --json); echo "install (no mpv.conf): $out"
echo "$out" | grep -q '"state":"installed"' || fails=$((fails + 1))
grep -q pushmpc "$XDG_CONFIG_HOME/mpv/mpv.conf" 2>/dev/null || { echo "no mpv.conf block written on a fresh system"; fails=$((fails + 1)); }
sh "$HERE/pushmpc-native.sh" uninstall --target native --json > /dev/null
[ ! -e "$XDG_CONFIG_HOME/mpv/mpv.conf" ] || { echo "mpv.conf left behind on a fresh system"; fails=$((fails + 1)); }
[ "$fails" = 0 ] && echo "install: all checks passed" || { echo "install: $fails check(s) failed"; exit 1; }
