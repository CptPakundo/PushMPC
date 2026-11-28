#!/bin/sh
# judge-interlace.sh: interlaced and telecined input through PushMPC's mpv routes on Linux, judged as mpv-native.yml's
# Windows step ("Setup's entry point") judges PushMPC's mpv for Windows: the filter measures the picture,
# pushmpc-native.lua fixes the stream in front of it, the filter is added again (by the script itself, or by the hook
# with pushmpc-owner=hook) and the next instance measures progressive; after sync.lua's seek mpv sees that instance's
# output rate (Smoother 2).
#   woven        60i video (30000/1001): mpv's double-rate deinterlacer, then x2 of the 59.94 fields (~119.9)
#   telecine     24p film by 2:3 pulldown: field matching and decimation, then x2 of 23.976 (~47.95)
#   progressive  the same pan as whole frames, flagged TFF (the flag is only a prior): nothing in front, x2 of 29.97
#
#   judge-interlace.sh make <dir>                      the three clips (FFMPEG: the ffmpeg to use, default ffmpeg)
#   judge-interlace.sh judge <dir> <label> <mpv...>    plays them through <mpv...> (the route as installed, with
#                                                      Smoother 2), --vo=null at 120 Hz; exit 1 when a case fails
set -u
mode=${1:-}; T=${2:-}; [ $# -ge 2 ] && shift 2
HERE=$(cd "$(dirname "$0")" && pwd)
case $mode in
make)
    FF=${FFMPEG:-ffmpeg}
    il="nullsrc=s=320x240:r=60000/1001:d=10,format=gray,geq=lum='128+90*sin(2*PI*(X+0.5*Y-2*N)/24)',format=yuv420p"
    film="nullsrc=s=320x240:r=24000/1001:d=10,format=gray,geq=lum='128+90*sin(2*PI*(X+0.5*Y-5*N)/24)',format=yuv420p"
    mkdir -p "$T"
    "$FF" -v error -y -f lavfi -i "$il,tinterlace=mode=interleave_top,setfield=tff" -c:v ffv1 "$T/il-woven.mkv" &&
    "$FF" -v error -y -f lavfi -i "$film,telecine=first_field=t:pattern=23,setfield=tff" -c:v ffv1 "$T/il-telecine.mkv" &&
    "$FF" -v error -y -f lavfi -i "$il,fps=30000/1001,setfield=tff" -c:v ffv1 "$T/il-progressive.mkv"
    exit $?
    ;;
judge)
    label=$1; shift
    bad=0
    for c in woven telecine progressive; do
        case $c in
            woven) fix="mpv's double-rate deinterlacer on for this file"; rate='^(11[89]|120)\.'; want=2 ;;
            telecine) fix='field matching and decimation in front of the filter'; rate='^4[78]\.'; want=2 ;;
            *) fix=''; rate='^(59|60)\.'; want=1 ;;
        esac
        log=$T/judge-$label-$c.log
        "$@" --vo=null --ao=null --vo-null-fps=120 --msg-level=all=v --script="$HERE/sync.lua" "$T/il-$c.mkv" > "$log" 2>&1
        grep -E "interlaced: |telecine: |progressive \(measured\)|\[pushmpc_hook\]|pushmpc_native|after-seek" "$log" | head -12 | cut -c1-300 | sed 's/^/  /'
        # the filter set: the script's "set @pushmpc:pushmpc..." and the hook's "vf append @pushmpc:pushmpc..."
        adds=$(grep -cE "set @pushmpc:pushmpc|vf append @pushmpc:pushmpc" "$log")
        last=$(grep -oE "interlaced: interlaced input|telecine: 2:3 pulldown measured|progressive \(measured\)" "$log" | tail -n 1)
        got=$(sed -n 's/.*after-seek: estimated-vf-fps=\([^ ]*\).*/\1/p' "$log" | head -n 1)
        ok=1
        if [ -n "$fix" ]; then
            fixed=no; grep -qF "$fix" "$log" && fixed=yes
            # added again after the fix went in front (a line that sets the filter, after the fix line)
            fl=$(grep -nF "$fix" "$log" | head -n 1 | cut -d: -f1)
            al=$(grep -nE "set @pushmpc:pushmpc|vf append @pushmpc:pushmpc" "$log" | tail -n 1 | cut -d: -f1)
            again=no; [ -n "$fl" ] && [ -n "$al" ] && [ "$al" -gt "$fl" ] && again=yes
            [ "$fixed" = yes ] && [ "$again" = yes ] || ok=0
            what="fix '$fix' $fixed; filter added again after it: $again"
        else
            fixed=no; grep -qE "double-rate deinterlacer on|field matching and decimation in front" "$log" || fixed=yes
            [ "$fixed" = yes ] || ok=0
            what="fix none wanted: $fixed"
        fi
        [ "$adds" -ge "$want" ] && [ "$last" = "progressive (measured)" ] && printf '%s\n' "$got" | grep -qE "$rate" || ok=0
        echo "interlaced check ($label, $c): $what; filter set $adds times (want $want or more); last verdict: ${last:-none}; after the seek mpv sees ${got:-?} fps (want $rate)"
        if [ "$ok" = 0 ]; then echo "::error::$label, $c: the stream was not fixed in front of the filter as wanted"; tail -n 25 "$log"; bad=$((bad + 1)); fi
    done
    [ "$bad" = 0 ] && echo "interlaced checks ($label): all passed" || { echo "interlaced checks ($label): $bad case(s) failed"; exit 1; }
    ;;
*) sed -n '2,14p' "$0" >&2; exit 2 ;;
esac
