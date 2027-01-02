#!/bin/sh
# test-hook.sh <hook dir> <engine .so> <work dir>: the distro's own mpv through pushmpc_hook.so (run inside the distro:
# runner or container). Checks: the direct filter (x4, encode mode), a lavfi graph string naming pushmpc (x2), and
# display-resample on vo=null. Needs mpv, ffmpeg (ffprobe) and python3.
set -u
H=$1; E=$2; T=$3; HERE=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$T"; fails=0
export PUSHMPC_ENGINE="$E"
# every mpv run has 180 s (a healthy run of this whole script takes ~40 s on Ubuntu); -k: a hung mpv may ignore SIGTERM.
# A run that hits it is named at once, with the tail of its own log (the step's own timeout may come before the end)
TO="timeout -k 10 180"
timed() { case $2 in 124|137) echo "$1: no exit within 180 s (timeout exit $2); the tail of its log:"; tail -20 "$3" ;; esac; }
echo "distro: $(. /etc/os-release; echo "$PRETTY_NAME"); $(mpv --version | head -1); $(ffmpeg -version | head -1)"
ffmpeg -v error -y -f lavfi -i "testsrc2=size=640x360:rate=24000/1001:duration=4" -pix_fmt yuv420p -c:v ffv1 "$T/clip.mkv"
ffmpeg -v error -y -f lavfi -i "testsrc2=size=640x360:rate=24000/1001:duration=12" -pix_fmt yuv420p -c:v ffv1 "$T/clip12.mkv"
n=$(ffprobe -v error -count_frames -select_streams v:0 -show_entries stream=nb_read_frames -of csv=p=0 "$T/clip.mkv")
echo "clips made ($n frames); first mpv run (encode, smoother=4)"
$TO mpv --no-config --script="$H/pushmpc_hook.so" --script-opts=pushmpc-vf=smoother=4 "$T/clip.mkv" \
    --o="$T/hook.mkv" --of=matroska --ovc=ffv1 --no-audio > "$T/hook.log" 2>&1; timed "mpv encode (smoother=4)" $? "$T/hook.log"
grep -E "pushmpc_hook|filter:" "$T/hook.log" | head -4
if [ ! -s "$T/hook.mkv" ] && command -v gdb >/dev/null; then   # a crash: where
    # mpv's own frames by name: Ubuntu's debuginfod server gives gdb the symbols (the crash in mpv 0.37 showed only ???)
    DEBUGINFOD_URLS=${DEBUGINFOD_URLS:-https://debuginfod.ubuntu.com} timeout 600 gdb -batch -ex "set debuginfod enabled on" -ex run -ex bt -ex 'x/2i $pc' -ex "info sharedlibrary" --args mpv --no-config --script="$H/pushmpc_hook.so" --script-opts=pushmpc-vf=smoother=4 "$T/clip.mkv" \
        --o="$T/hook-gdb.mkv" --of=matroska --ovc=ffv1 --no-audio 2>&1 | grep -E "^#|^=>|SIGSEGV|pushmpc|avfilter|avutil" | head -50
fi
python3 "$HERE/../tests/check_frames.py" "$T/hook.mkv" $((1 + (n - 1) * 4)) 96000/1001 --tolerance 3 || fails=$((fails + 1))
if grep -q "graph strings: unavailable" "$T/hook.log"; then echo "graph strings: not hooked with this FFmpeg (as designed below 6.0)"; else
$TO mpv --no-config --script="$H/pushmpc_hook.so" --script-opts=pushmpc-enable=no "--vf=lavfi=[format=yuv420p,pushmpc=smoother=2]" "$T/clip.mkv" \
    --o="$T/hook-graph.mkv" --of=matroska --ovc=ffv1 --no-audio > "$T/hook-graph.log" 2>&1; timed "mpv graph string" $? "$T/hook-graph.log"
grep -E "pushmpc_hook|filter:|Parsed_pushmpc" "$T/hook-graph.log" | head -4
python3 "$HERE/../tests/check_frames.py" "$T/hook-graph.mkv" $((1 + (n - 1) * 2)) 48000/1001 --tolerance 3 || fails=$((fails + 1))
fi
$TO mpv --no-config --script="$H/pushmpc_hook.so" --script-opts=pushmpc-vf=smoother=4 --vo=null --vo-null-fps=95.904 \
    --video-sync=display-resample --ao=null --script="$HERE/../tests/sync.lua" "$T/clip12.mkv" > "$T/hook-sync.log" 2>&1; timed "mpv display-resample" $? "$T/hook-sync.log"
grep "pushmpc-ci" "$T/hook-sync.log" | tee "$T/sync.txt"
grep -q "after-seek: estimated-vf-fps=9[56]\." "$T/sync.txt" || fails=$((fails + 1))
# switched off it stays off until it is switched on
sh "$HERE/../tests/run-off.sh" "$T/off" hook mpv --no-config --script="$H/pushmpc_hook.so" --script="$HERE/../mpv/pushmpc-native.lua" \
    --script-opts-append=pushmpc-vf=smoother=2 --script-opts-append=pushmpc-owner=hook || fails=$((fails + 1))
# interlaced and telecined input: pushmpc-native.lua next to the hook (pushmpc-owner=hook, as pushmpc-native.sh installs
# it) puts mpv's deinterlacer or field matching + decimation in front, the hook adds its filter again
if sh "$HERE/../tests/judge-interlace.sh" make "$T/il"; then
    sh "$HERE/../tests/judge-interlace.sh" judge "$T/il" "hook-$(mpv --version | head -1 | cut -d' ' -f2)" $TO mpv --no-config --script="$H/pushmpc_hook.so" \
        --script="$HERE/../mpv/pushmpc-native.lua" --script-opts=pushmpc-vf=smoother=2,pushmpc-owner=hook --video-sync=display-resample \
        --interpolation=no --hr-seek-framedrop=no || fails=$((fails + 1))
else echo "interlaced checks: the clips could not be made"; fails=$((fails + 1)); fi
[ "$fails" = 0 ] && echo "hook: all checks passed" || { echo "hook: $fails check(s) failed"; tail -20 "$T/hook.log"; exit 1; }
