#!/bin/sh
# failing-engine.sh <work dir> <ffmpeg> <ffprobe> <mpv> <options that put vf_pushmpc into it...>: an engine that fails in the middle of a film (failing_engine.c), in
# the player itself. The film goes on: every picture of it once, at its own date, and the end comes, whichever call failed and whatever size the engine made; the log
# says why in one line; and the filter opens an engine again at a seek and at the next file only. CC: the C compiler (cc); PM_FAILING_ENGINE: built before.
set -u
T=$1; FF=$2; FP=$3; shift 3
HERE=$(cd "$(dirname "$0")" && pwd); fails=0
tmo() { if command -v timeout >/dev/null 2>&1; then timeout "$@"; else perl -e 'alarm shift; exec @ARGV' "$@"; fi; }
say() { echo "an engine that fails, $1: $2"; [ "$2" = PASS ] || fails=$((fails + 1)); }
E=${PM_FAILING_ENGINE:-}
if [ -z "$E" ]; then
    E=$T/failing_engine.so
    ${CC:-cc} -shared -fPIC -O1 "$HERE/failing_engine.c" -o "$E" || { say "the engine does not compile" FAIL; exit 1; }
    command -v cygpath >/dev/null 2>&1 && E=$(cygpath -m "$E")
fi
export PUSHMPC_ENGINE="$E"
"$FF" -v error -y -f lavfi -i "testsrc2=size=320x180:rate=25:duration=2" -pix_fmt yuv420p -c:v ffv1 "$T/fails.mkv" || { say "no clip" FAIL; exit 1; }
# <the call> <pictures out>: 50 of the film, and the made ones that came before picture 20 (the engine holds one picture back)
for row in "submit 68" "peek 69" "write 69"; do
    call=${row% *}; want=${row#* }; o=$T/fails-$call
    PUSHMPC_TEST_FAIL="$call 20 1" tmo 60 "$@" --msg-level=all=v --o="$o.mkv" --of=matroska --ovc=ffv1 --no-audio "$T/fails.mkv" > "$o.log" 2>&1; rc=$?
    why=$(grep -c "the engine failed in the film, which goes on without added pictures.*planted: $call fails at picture 20" "$o.log")
    if [ $rc = 0 ] && [ "$why" = 1 ] && python3 "$HERE/check_frames.py" "$o.mkv" "$want" 25 --ffprobe "$FP" --film 50; then say "$call, encoded" PASS
    else echo "exit $rc, the reason said $why time(s)"; grep -iE "pushmpc|error" "$o.log" | tail -n 5; say "$call, encoded" FAIL; fi
done
# an engine that made the picture twice as large: from there on the film's own size, in the same play; and two files with a seek in each: four opens, none by itself
o=$T/fails-larger
PUSHMPC_TEST_FAIL="peek 20 2" tmo 60 "$@" --msg-level=all=v --vo=null --ao=null --untimed "$T/fails.mkv" > "$o.log" 2>&1; rc=$?
if [ $rc = 0 ] && grep -q "VO: \[null\] 640x360" "$o.log" && grep -q "VO: \[null\] 320x180" "$o.log"; then say "a larger picture, played" PASS
else echo "exit $rc"; grep -E "VO: |pushmpc|rror" "$o.log" | tail -n 6; say "a larger picture, played" FAIL; fi
o=$T/fails-opens
PUSHMPC_TEST_FAIL="peek 5 1" tmo 120 "$@" --msg-level=all=v --vo=null --ao=null --untimed --script="$HERE/files.lua" "$T/fails.mkv" "$T/fails.mkv" > "$o.log" 2>&1; rc=$?
n=$(grep -c "failing engine: opened" "$o.log"); s=$(grep -c "pushmpc-ci files: seek in" "$o.log")
if [ $rc = 0 ] && [ "$s" = 2 ] && [ "$n" = 4 ]; then say "two files, a seek in each" PASS; else echo "exit $rc, $n opens (want 4), $s seeks"; say "two files, a seek in each" FAIL; fi
[ "$fails" = 0 ]
