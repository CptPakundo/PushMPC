#!/bin/sh
# test-hook-layout.sh: the hook's choice of private libavfilter build by link layout (pushmpc_hook.c, the layout probe),
# judged inside the distro (runner or container) after test-hook.sh has written <work dir>/hook.log.
#   test-hook-layout.sh --ffmpeg "<allowed FFmpeg releases>"   this system's FFmpeg (the libavfilter package's upstream
#                                                              version) must be one of them, e.g. "7.1.4 7.1.5"
#   test-hook-layout.sh <hook dir> <work dir> <build|any> [<wrong build>]
#       <build>: hook.log must say "<build>: link layout matches" ("any": some build matched);
#       <wrong build>: a folder with ONLY pushmpc_hook.so and that build (this FFmpeg's libavfilter version, the other
#       layout): the hook must refuse it with its clear line, no "could not pass frame", and mpv still plays (unfiltered).
set -u
if [ "${1:-}" = --ffmpeg ]; then
    if command -v dpkg-query >/dev/null; then
        v=$(dpkg-query -W -f '${Version}\n' 'libavfilter[0-9]*' 2>/dev/null | head -1)
    else
        v=$(ffmpeg -version | head -1 | cut -d' ' -f3)
    fi
    u=${v#*:}; u=${u%%-*}
    echo "FFmpeg here: $u (package $v)"
    for a in $2; do [ "$u" = "$a" ] && exit 0; done
    echo "::error::this system's FFmpeg is $u, not one of: $2"; exit 1
fi
H=$1; T=$2; want=$3; wrong=${4:-}; fails=0
if [ "$want" = any ]; then
    grep -q "link layout matches" "$T/hook.log" && echo "layout: a build matched ($(grep -o 'libpushmpc-avfilter-[^ ]*: link layout matches' "$T/hook.log" | head -1))" \
        || { echo "layout: no build matched; the hook said: $(grep -m1 pushmpc_hook "$T/hook.log")"; fails=$((fails + 1)); }
else
    grep -qF "$want: link layout matches" "$T/hook.log" && echo "layout: $want matched" \
        || { echo "layout: $want did not match; the hook said: $(grep -m1 pushmpc_hook "$T/hook.log")"; fails=$((fails + 1)); }
fi
if [ -n "$wrong" ]; then
    N="$T/wrong-layout"; rm -rf "$N"; mkdir -p "$N"
    if [ -f "$H/$wrong" ]; then
        cp "$H/pushmpc_hook.so" "$H/$wrong" "$N/"
        ffmpeg -v error -y -f lavfi -i "testsrc2=size=320x180:rate=24:duration=1" -pix_fmt yuv420p -c:v ffv1 "$N/clip.mkv"
        timeout -k 10 120 mpv --no-config --script="$N/pushmpc_hook.so" --script-opts=pushmpc-vf=smoother=2 "$N/clip.mkv" \
            --o="$N/out.mkv" --of=matroska --ovc=ffv1 --no-audio > "$T/wrong-layout.log" 2>&1
        grep -m2 pushmpc_hook "$T/wrong-layout.log"
        c=$(grep -c "could not pass frame" "$T/wrong-layout.log")
        if grep -q "matches this FFmpeg's link layout: not loading a mismatched build" "$T/wrong-layout.log" && [ "$c" = 0 ] && [ -s "$N/out.mkv" ]; then
            echo "layout: $wrong alone is refused, mpv plays without the filter"
        else
            echo "layout: $wrong alone: refusal line $(grep -c "not loading a mismatched build" "$T/wrong-layout.log"), 'could not pass frame' $c, output $([ -s "$N/out.mkv" ] && echo yes || echo no)"
            fails=$((fails + 1))
        fi
    else
        echo "layout: $wrong is not in $H"; fails=$((fails + 1))
    fi
fi
[ "$fails" = 0 ] && echo "layout: all checks passed" || { echo "layout: $fails check(s) failed"; exit 1; }
