#!/bin/sh
# failing-engine.sh <work dir> <ffmpeg> <ffprobe> <mpv> <options that put vf_pushmpc into it...>: an engine that fails in the middle of a film (failing_engine.c), in
# the player itself. The film goes on: every picture of it once, at its own date, and the end comes, whichever call failed and whatever size the engine made; the log
# says why in one line; and the filter opens an engine again at a seek and at the next file only. CC: the C compiler (cc); PM_FAILING_ENGINE: built before.
set -u
T=$1; FF=$2; FP=$3; shift 3
HERE=$(cd "$(dirname "$0")" && pwd); fails=0
# what a run is to read goes to `env` behind it: some shells (the Mac's sh) keep an assignment in front of a function call, and the next run would have it too
tmo() { if command -v timeout >/dev/null 2>&1; then timeout "$@"; else perl -e 'alarm shift; exec @ARGV' "$@"; fi; }
say() { echo "an engine that fails, $1: $2"; [ "$2" = PASS ] || fails=$((fails + 1)); }
E=${PM_FAILING_ENGINE:-}
if [ -z "$E" ]; then
    E=$T/failing_engine.so
    ${CC:-cc} -shared -fPIC -pthread -O1 "$HERE/failing_engine.c" -o "$E" || { say "the engine does not compile" FAIL; exit 1; }
    command -v cygpath >/dev/null 2>&1 && E=$(cygpath -m "$E")
fi
export PUSHMPC_ENGINE="$E"
"$FF" -v error -y -f lavfi -i "testsrc2=size=320x180:rate=25:duration=2" -pix_fmt yuv420p -c:v ffv1 "$T/fails.mkv" || { say "no clip" FAIL; exit 1; }
# <the call> <pictures out>: 50 of the film, and the made ones that came before picture 20 (the engine holds one picture back). stuck: a call that did not come back in time, and still reads its picture;
# without: the same of the engine's end, after a submit that failed. Both come back in the film, and what was lent is given back once
# (the filter says that at FFmpeg's verbose, which is mpv's debug)
for row in "submit 68" "peek 69" "write 69" "stuck 68" "without 68"; do
    call=${row% *}; want=${row#* }; o=$T/fails-$call
    tmo 60 env PUSHMPC_TEST_FAIL="$call 20 1" "$@" --msg-level=all=v,ffmpeg=debug --o="$o.mkv" --of=matroska --ovc=ffv1 --no-audio "$T/fails.mkv" > "$o.log" 2>&1; rc=$?
    back=$(grep -c "a call of the engine came back" "$o.log"); case $call in stuck | without) left=1 ;; *) left=0 ;; esac
    why=$(grep -c "the engine failed in the film, which goes on without added pictures.*planted: $call fails at picture 20" "$o.log")
    if [ $rc = 0 ] && [ "$why" = 1 ] && [ "$back" = "$left" ] && ! grep -q "it was lent was changed" "$o.log" && python3 "$HERE/check_frames.py" "$o.mkv" "$want" 25 --ffprobe "$FP" --film 50; then say "$call, encoded" PASS
    else echo "exit $rc, the reason said $why time(s), given back $back time(s) of $left"; grep -iE "pushmpc|error" "$o.log" | tail -n 5; say "$call, encoded" FAIL; fi
done
# one that hangs, busy and without an error: the film goes on as soon as it is over what the engine itself says it may take (and not after wait_ms); one that hangs before its
# first picture may be starting: the filter's longest wait stands, 10 s
# <the picture> <given up after so many ms, and before> <pictures out> (it gives nothing any more once it has taken that many: 17 made ones came before)
for row in "20 300 9000 67" "0 10000 30000 50"; do
    left=$row; at=${left%% *}; left=${left#* }; ms=${left%% *}; left=${left#* }; most=${left% *}; want=${left#* }; o=$T/fails-hang-$at
    tmo 60 env PUSHMPC_TEST_FAIL="hang $at 1" "$@" --msg-level=all=v --o="$o.mkv" --of=matroska --ovc=ffv1 --no-audio "$T/fails.mkv" > "$o.log" 2>&1; rc=$?
    took=$(sed -n 's/.*stayed busy and gave no picture for \([0-9]*\) ms.*/\1/p' "$o.log" | head -n 1)
    if [ $rc = 0 ] && [ "${took:-0}" -ge "$ms" ] && [ "$took" -lt "$most" ] && python3 "$HERE/check_frames.py" "$o.mkv" "$want" 25 --ffprobe "$FP" --film 50; then say "it hangs at picture $at, encoded" PASS
    else echo "exit $rc, given up after ${took:-no} ms (from $ms)"; grep -iE "pushmpc|error" "$o.log" | tail -n 5; say "it hangs at picture $at, encoded" FAIL; fi
done
# a film that is written to a file has no seek: after a while the filter opens an engine again by itself, and pictures are added again
o=$T/fails-again
tmo 60 env PUSHMPC_TEST_AGAIN=1 PUSHMPC_TEST_FAIL="submit 20 1" "$@" --msg-level=all=v --o="$o.mkv" --of=matroska --ovc=ffv1 --no-audio "$T/fails.mkv" > "$o.log" 2>&1; rc=$?
if [ $rc = 0 ] && [ "$(grep -c "failing engine: opened" "$o.log")" = 2 ] && python3 "$HERE/check_frames.py" "$o.mkv" 87 25 --ffprobe "$FP" --film 50; then say "a second try in a file" PASS
else echo "exit $rc"; grep -iE "pushmpc|error" "$o.log" | tail -n 5; say "a second try in a file" FAIL; fi
# it fails while the last picture is drained, and the filter behind it cannot take the film's own: who writes a file hears that it is short, a player comes to its end
if "$FF" -hide_banner -filters 2>/dev/null | grep -q " pushmpc "; then
    tmo 60 env PUSHMPC_TEST_FAIL="never 0 2" "$FF" -v error -y -i "$T/fails.mkv" -vf pushmpc,null -c:v ffv1 "$T/fails-end.mkv" > "$T/fails-end.log" 2>&1; good=$?
    tmo 60 env PUSHMPC_TEST_FAIL="peek 49 2" "$FF" -v error -y -i "$T/fails.mkv" -vf pushmpc,null -c:v ffv1 "$T/fails-end.mkv" > "$T/fails-end.log" 2>&1; rc=$?
    # ffmpeg's own end with an error, in its words (7.0 on, before that): a crash, a clock or a program that is not there says none of them. The number is an errno below zero: 251 on Linux, 127 in a shell on Windows
    if [ $good = 0 ] && [ $rc != 0 ] && [ $rc != 124 ] && grep -qE "Task finished with error|Error while filtering|Conversion failed" "$T/fails-end.log"; then say "at the very end, ffmpeg (exit $rc)" PASS; else echo "exit $good without a failure, $rc with it"; tail -n 3 "$T/fails-end.log"; say "at the very end, ffmpeg" FAIL; fi
fi
case " $* " in *" --vf=pushmpc "*)
    tmo 60 env PUSHMPC_TEST_FAIL="peek 49 2" "$@" "--vf=lavfi=[pushmpc,null]" --msg-level=all=v --vo=null --ao=null --untimed "$T/fails.mkv" > "$T/fails-end-mpv.log" 2>&1; rc=$?
    if [ $rc = 0 ] && grep -q "pictures are missing here" "$T/fails-end-mpv.log"; then say "at the very end, played" PASS; else echo "exit $rc"; grep -iE "pushmpc|rror" "$T/fails-end-mpv.log" | tail -n 5; say "at the very end, played" FAIL; fi;;
esac
# one whose pictures leave in 10 bits: the filter's formats stand by the engine module's answer, and the film's own go on in their 8
o=$T/fails-ten
tmo 60 env PUSHMPC_TEST_TEN=1 PUSHMPC_TEST_FAIL="peek 20 1" "$@" --msg-level=all=v --vo=null --ao=null --untimed "$T/fails.mkv" > "$o.log" 2>&1; rc=$?
if [ $rc = 0 ] && [ "$(sed -n 's/.*VO: \[null\] 320x180.* \(yuv420p[0-9]*\).*/\1/p' "$o.log" | tr '\n' ' ')" = "yuv420p10 yuv420p " ]; then say "10 bits for a film of 8, played" PASS
else echo "exit $rc"; grep -E "VO: |pushmpc|rror" "$o.log" | tail -n 6; say "10 bits for a film of 8, played" FAIL; fi
# a module from before that question opens an engine at it: every one is closed again
o=$T/fails-old
tmo 60 env PUSHMPC_TEST_OLD=1 PUSHMPC_TEST_FAIL="never 0 1" "$@" --msg-level=all=v --vo=null --ao=null --untimed "$T/fails.mkv" > "$o.log" 2>&1; rc=$?
is=$(grep -c "failing engine: opened" "$o.log"); no=$(grep -c "failing engine: closed" "$o.log")
if [ $rc = 0 ] && [ "$is" -ge 2 ] && [ "$is" = "$no" ]; then say "a module from before the question for formats" PASS; else echo "exit $rc, opened $is, closed $no"; say "a module from before the question for formats" FAIL; fi
# an engine that made the picture twice as large: from there on the film's own size, in the same play; and two files with a seek in each: four opens, none by itself
o=$T/fails-larger
tmo 60 env PUSHMPC_TEST_FAIL="peek 20 2" "$@" --msg-level=all=v --vo=null --ao=null --untimed "$T/fails.mkv" > "$o.log" 2>&1; rc=$?
if [ $rc = 0 ] && grep -q "VO: \[null\] 640x360" "$o.log" && grep -q "VO: \[null\] 320x180" "$o.log"; then say "a larger picture, played" PASS
else echo "exit $rc"; grep -E "VO: |pushmpc|rror" "$o.log" | tail -n 6; say "a larger picture, played" FAIL; fi
o=$T/fails-opens
tmo 120 env PUSHMPC_TEST_FAIL="peek 5 1" "$@" --msg-level=all=v --vo=null --ao=null --untimed --script="$HERE/files.lua" "$T/fails.mkv" "$T/fails.mkv" > "$o.log" 2>&1; rc=$?
n=$(grep -c "failing engine: opened" "$o.log"); s=$(grep -c "pushmpc-ci files: seek in" "$o.log")
if [ $rc = 0 ] && [ "$s" = 2 ] && [ "$n" = 4 ]; then say "two files, a seek in each" PASS; else echo "exit $rc, $n opens (want 4), $s seeks"; grep -E "failing engine: opened|pushmpc-ci files|in the film" "$o.log"; say "two files, a seek in each" FAIL; fi
[ "$fails" = 0 ]
