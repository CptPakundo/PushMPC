#!/bin/sh
# test-hook-engines.sh <hook dir> <work dir> [--vulkan-frames | --sidecars <pmml runtime>]: which engine the engine
# module opens in the distro's own mpv through pushmpc_hook.so, read from PUSHMPC_ENGINE_LOG. Needs mpv, ffmpeg
# (ffprobe) and python3; a Vulkan driver (lavapipe on the runners) for the Vulkan engine.
#   (default)        software frames: the Vulkan engine on lavapipe (vulkan_allow_cpu=1), x2; Auto without that option
#                    stays on the CPU engine and names the reason; backend=nvidia falls back with its reason; an engine that
#                    fails in the film (needs cc)
#   --vulkan-frames  FFV1 decoded by Vulkan (FFmpeg 8+), gpu-next on Vulkan under Xvfb: the frames go into the Vulkan
#                    engine with no copy. Best effort: where this mpv / driver decodes no Vulkan frames, a note, no fail
#   --sidecars <rt>  the sidecar engines next to the module (libpushmpc_engine_ml.so / _nvl.so): PushFlow through
#                    pmml on ncnn (x2 by frames), ONNX Runtime's WebGPU EP (best effort), Auto's PushFlow-versus-Vulkan
#                    choice, and the NVIDIA engine refusing with a reason (no NVIDIA GPU on the runners)
set -u
H=$1; T=$2; shift 2
mode=software; RT=''
case ${1:-} in
    --vulkan-frames) mode=vulkan ;;
    --sidecars) mode=sidecars; RT=${2:?--sidecars needs the pmml runtime folder} ;;
    '') ;;
    *) echo "test-hook-engines.sh: unknown option $1" >&2; exit 2 ;;
esac
HERE=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$T"; fails=0
[ -f "$H/libpushmpc_engine.so" ] && export PUSHMPC_ENGINE="$H/libpushmpc_engine.so"
echo "distro: $(. /etc/os-release; echo "$PRETTY_NAME"); $(mpv --version | head -1); $(ffmpeg -version | head -1); mode $mode"
command -v vulkaninfo >/dev/null && vulkaninfo --summary 2>/dev/null | grep -E "deviceName|driverName" | head -4

fail() { echo "FAIL: $*"; fails=$((fails + 1)); }
# player <seconds> <name> <program...>: one start of mpv, its engine's log in $T/<name>.engine.log. mpv takes a filter's error for "no picture yet" and waits
# for ever, so each start has a clock, and one that is cut or killed is red by its name
player() {
    limit=$1; who=$2; shift 2
    rm -f "$T/$who.engine.log"
    PUSHMPC_ENGINE_LOG="$T/$who.engine.log" timeout -k 10 "$limit" "$@" > "$T/$who.log" 2>&1; rc=$?
    [ "$rc" -lt 124 ] || fail "$who: mpv did not end by itself in $limit s (exit $rc): $(grep -m1 -E "engine: |engine (write|submit): |error on filtering" "$T/$who.log")"
}
# run <name> <k> <pushmpc-vf options> [more mpv options]: encode mode (software frames), the engine's log in $T/<name>.engine.log
run() {
    name=$1; vf=$3; shift 3   # $2: the multiplier (frames_ok checks it)
    rm -f "$T/$name.mkv"
    player 300 "$name" mpv --no-config --script="$H/pushmpc_hook.so" --script-opts="pushmpc-vf=$vf" "$@" "$clip" \
        --o="$T/$name.mkv" --of=matroska --ovc=ffv1 --no-audio --msg-level=all=v
    echo "-- $name ($vf):"
    grep -m1 "pushmpc_hook\]" "$T/$name.log" | sed 's/^/   /'   # the vf append's own result ("error running command": options mpv could not parse)
    grep -E "^(open|open failed|software frames)" "$T/$name.engine.log" 2>/dev/null | sed 's/^/   /' | head -8
    grep -E "^the (engine failed|film goes on)" "$T/$name.engine.log" 2>/dev/null | sed 's/^/   /'   # it was given up in the film, and why
}
frames_ok() {   # frames_ok <name> <k>
    python3 "$HERE/../tests/check_frames.py" "$T/$1.mkv" $((1 + (n - 1) * $2)) "$(rate "$2")" --tolerance 3
}
rate() { echo "$((24000 * $1))/1001"; }
# given <name>: what mpv's video output got last (given.lua)
given() { sed -n 's/.*given: //p' "$T/$1.log" | tail -1; }
# counts <name> <written to a file|played>: what the engine took the film for, by the player's word: --o is the hook's to say, also beside extra words of the user's
counts() { grep -q "^the film counts as $2: the player says so" "$T/$1.engine.log" 2>/dev/null || fail "$1: not taken for $2: $(grep -m1 '^the film counts as' "$T/$1.engine.log" 2>/dev/null)"; }
opened() { grep -q "^open: $2:" "$T/$1.engine.log" 2>/dev/null; }

if [ "$mode" = software ]; then
    clip=$T/clip.mkv
    ffmpeg -v error -y -f lavfi -i "testsrc2=size=640x360:rate=24000/1001:duration=3" -pix_fmt yuv420p -c:v ffv1 "$clip"
    n=$(ffprobe -v error -count_frames -select_streams v:0 -show_entries stream=nb_read_frames -of csv=p=0 "$clip")
    # 1. the Vulkan engine on the runner's lavapipe (a CPU device: only with vulkan_allow_cpu=1)
    run vk 2 "smoother=2:extra=[vulkan_allow_cpu=1]"
    opened vk portable-vulkan || fail "Auto with vulkan_allow_cpu=1 did not open the Vulkan engine ($(grep -m1 'portable-vulkan not used' "$T/vk.engine.log" 2>/dev/null))"
    frames_ok vk 2 || fail "Vulkan engine: frames"
    counts vk "written to a file"
    # 2. Auto as users get it: lavapipe is a CPU, so the CPU engine, and the log says why the Vulkan engine was not used
    run auto 2 "smoother=2"
    opened auto portable-cpu || fail "Auto on lavapipe did not stay on the CPU engine"
    grep -q "portable-vulkan not used: " "$T/auto.engine.log" || fail "Auto: no reason for leaving the Vulkan engine out"
    frames_ok auto 2 || fail "Auto (CPU engine): frames"
    counts auto "written to a file"
    # 3. backend=nvidia here (no NVIDIA engine in this folder, or no NVIDIA GPU): a reason, then the next engine
    run nv 2 "smoother=2:backend=nvidia:extra=[vulkan_allow_cpu=1]"
    grep -q "nvidia not used: " "$T/nv.engine.log" || fail "backend=nvidia: no reason logged"
    grep -q "^open: " "$T/nv.engine.log" || fail "backend=nvidia: no engine opened after the fallback"
    frames_ok nv 2 || fail "backend=nvidia fallback: frames"
    # 4. an ordinary film in HDR on a screen that shows it: mpv gets PQ in BT.2020 with our light from the first picture on, from a film of 10 bits and of 8 (the
    #    filter makes its output for it); an HDR film, and a screen without HDR, as they were
    for c in "10 bt709 bt709 bt709" "10pq bt2020 smpte2084 bt2020nc" "8 bt709 bt709 bt709"; do
        set -- $c; pix=yuv420p10le; [ "$1" = 8 ] && pix=yuv420p
        ffmpeg -v error -y -f lavfi -i "testsrc2=size=640x360:rate=24000/1001:duration=6" -vf "format=$pix,setparams=range=tv:color_primaries=$2:color_trc=$3:colorspace=$4" -color_range tv -color_primaries "$2" -color_trc "$3" -colorspace "$4" -c:v ffv1 "$T/clip-$1.mkv"
        [ "$(ffprobe -v error -select_streams v -show_entries stream=color_transfer -of csv=p=0 "$T/clip-$1.mkv")" = "$3" ] || fail "HDR: the film $1 does not say that it is $3"   # ffmpeg 8 goes by the pictures' own words, not the options
    done
    for c in "10 1 pq" "10 0 bt.1886" "10pq 1 pq" "8 1 pq"; do
        set -- $c
        player 120 "hdr-$1-$2" mpv --no-config --script="$H/pushmpc_hook.so" --script="$HERE/../tests/given.lua" \
            --script-opts="pushmpc-vf=smoother=2:display_hdr=$2:extra=[vulkan_allow_cpu=1|display_peak=1000]" --vo=null --ao=null --msg-level=all=v "$T/clip-$1.mkv"
        [ "$(grep -c 'given: ' "$T/hdr-$1-$2.log")" = 1 ] || fail "HDR, film $1, screen $2: what mpv was given changed in the film: $(grep 'given: ' "$T/hdr-$1-$2.log" | tr '\n' ';')"
        got=$(given "hdr-$1-$2"); curve=$(grep "SDR to HDR: " "$T/hdr-$1-$2.engine.log" 2>/dev/null | tail -1 | grep -c "PushMPC's curve")   # the last word: what the film is may be known with its first picture only
        echo "-- HDR, film $1, screen $2: mpv got: $got; the curve runs: $curve"
        case "$got" in *" bt.2020-ncl limited bt.2020 pq "*) is=pq ;; *" bt.709 limited bt.709 bt.1886 "*) is=bt.1886 ;; *) is=other ;; esac
        [ "$is" = "$3" ] || fail "HDR, film $1, screen $2: mpv got '$got', not $3"
        [ "$c" = "10 1 pq" ] || [ "$c" = "8 1 pq" ] && want=1 || want=0
        [ "$curve" = "$want" ] || fail "HDR, film $1, screen $2: the curve runs: $curve"
    done
    # ... and what mpv says of its screen while one film plays holds for the next: that one leaves in HDR from its first picture on, the first stays as it is (display_fs: somebody watches it). Only an mpv that can say it (0.41): in 0.37 the second film keeps the first one's colours, also without us
    if mpv --no-config --list-options | grep -q -- --target-colorspace-hint-mode; then
        player 120 hdr-next env PUSHMPC_DATA_DIR="$T/hdr-next" mpv --no-config --script="$H/pushmpc_hook.so" --script="$HERE/../tests/given.lua" \
            --script-opts="pushmpc-vf=smoother=2:extra=[vulkan_allow_cpu=1|display_fs=0],given-say=display_hdr=1|display_peak=1000" --vo=null --ao=null --msg-level=all=v "$T/clip-10.mkv" "$T/clip-8.mkv"
        counts hdr-next played; got=$(sed -n 's/.*given: //p' "$T/hdr-next.log" | tr '\n' ';'); echo "-- HDR, two films: mpv got: $got"
        case "$got" in "yuv420p10 bt.709 limited bt.709 bt.1886 "*";yuv420p10 bt.2020-ncl limited bt.2020 pq "*";") [ "$(grep -c 'given: ' "$T/hdr-next.log")" = 2 ] || fail "HDR, two films: more than one change" ;; *) fail "HDR, two films: '$got'" ;; esac
    else echo "NOTE: this mpv cannot say what its screen is: HDR over two films not checked"; fi
    # 5. an engine that fails in the middle of a film, in the distribution's mpv: the film goes on without added pictures
    sh "$HERE/../tests/failing-engine.sh" "$T" ffmpeg ffprobe mpv --no-config --script="$H/pushmpc_hook.so" --script-opts=pushmpc-display=no || fail "an engine that fails in the film"
fi

if [ "$mode" = vulkan ]; then
    # FFV1 is the codec FFmpeg decodes with Vulkan compute (no video queue): lavapipe can do it
    clip=$T/clip-vk.mkv
    # a software driver counts for mpv only where it is asked for by name
    dev=$(xvfb-run -a -s "-screen 0 1280x720x24" mpv --no-config --gpu-context=x11vk --vulkan-device=help 2>/dev/null | sed -n "s/^ *'\(.*\)' (GPU 0.*/\1/p" | head -1)
    ffmpeg -v error -y -f lavfi -i "testsrc2=size=640x360:rate=24000/1001:duration=3" -pix_fmt yuv420p -c:v ffv1 "$clip"
    player 300 vkframes xvfb-run -a -s "-screen 0 1280x720x24" mpv --no-config \
        --script="$H/pushmpc_hook.so" --script-opts="pushmpc-vf=smoother=2:extra=[vulkan_allow_cpu=1]" \
        --vo=gpu-next --gpu-api=vulkan --vulkan-device="$dev" --hwdec=vulkan --hwdec-codecs=all --ao=null --untimed --frames=60 \
        --msg-level=all=v "$clip"
    echo "-- Vulkan frames:"
    grep -E "Using hardware decoding|Could not create device|hwdec|pushmpc" "$T/vkframes.log" | grep -viE "^\[.*\] *(Option|Setting)" | head -12 | sed 's/^/   /'
    grep -E "^(open|open failed|software frames)" "$T/vkframes.engine.log" 2>/dev/null | sed 's/^/   /' | head -6
    if grep -q "on vulkan frames (zero copy)" "$T/vkframes.log"; then
        echo "Vulkan frames went into the engine with no copy"
        grep -q "^open: portable-vulkan:" "$T/vkframes.engine.log" || fail "zero copy reported, but the engine log has no Vulkan engine"
    elif grep -qE "Using hardware decoding \(vulkan\)" "$T/vkframes.log" && grep -q "on vulkan frames" "$T/vkframes.log"; then
        fail "Vulkan frames reached the filter but took the copy fallback: $(grep -m1 'on vulkan frames' "$T/vkframes.log")"
    else
        echo "NOTE: this mpv / driver decoded no Vulkan frames here (see vkframes.log): zero copy not checked"
    fi
    # an ordinary film in HDR: 8 bits and 10 in, 10 bits of PQ out, still on the card; and through the copy fallback (backend=nvidia with no such card: an engine that takes frames in
    # host memory alone), whose output is made for 10 bits too
    ffmpeg -v error -y -f lavfi -i "testsrc2=size=640x360:rate=24000/1001:duration=3" -pix_fmt yuv420p10le -c:v ffv1 "$T/clip-vk10.mkv"
    for c in "8 auto (zero" "10 auto (zero" "8 nvidia through"; do
        set -- $c; film=$clip; [ "$1" = 10 ] && film=$T/clip-vk10.mkv; n=vkhdr-$1-$2
        player 300 "$n" xvfb-run -a -s "-screen 0 1280x720x24" mpv --no-config --script="$H/pushmpc_hook.so" --script="$HERE/../tests/given.lua" \
            --script-opts="pushmpc-vf=smoother=2:backend=$2:display_hdr=1:extra=[vulkan_allow_cpu=1|display_peak=1000]" \
            --vo=gpu-next --gpu-api=vulkan --vulkan-device="$dev" --hwdec=vulkan --hwdec-codecs=all --ao=null --untimed --frames=60 --msg-level=all=v "$film"
        echo "-- Vulkan frames of $1 bits in HDR, $2: mpv got: $(given "$n")"
        grep -q "Using hardware decoding (vulkan)" "$T/$n.log" || { echo "NOTE: no Vulkan frames of $1 bits here: not checked"; continue; }
        grep -q "on vulkan frames $3" "$T/$n.log" || fail "Vulkan frames of $1 bits, $2: not '$3': $(grep -m1 'on vulkan frames' "$T/$n.log")"
        case "$(given "$n")" in "yuv420p10 bt.2020-ncl limited bt.2020 pq "*) ;; *) fail "Vulkan frames of $1 bits in HDR, $2: mpv got '$(given "$n")'" ;; esac
    done
fi

if [ "$mode" = sidecars ]; then
    clip=$T/clip-s.mkv
    # small and short: PushFlow on lavapipe is slow
    ffmpeg -v error -y -f lavfi -i "testsrc2=size=320x180:rate=24000/1001:duration=1" -pix_fmt yuv420p -c:v ffv1 "$clip"
    n=$(ffprobe -v error -count_frames -select_streams v:0 -show_entries stream=nb_read_frames -of csv=p=0 "$clip")
    for f in libpushmpc_engine_ml.so libpushmpc_engine_nvl.so; do [ -f "$H/$f" ] || fail "$f is not in $H"; done
    # 1. PushFlow through pmml on ncnn (Vulkan, lavapipe)
    run ml-ncnn 2 "smoother=2:backend=ml:extra=[ml_runtime=$RT|ml_backend=ncnn]"
    counts ml-ncnn "written to a file"
    if opened ml-ncnn ml; then frames_ok ml-ncnn 2 || fail "PushFlow (ncnn): frames"
    else fail "backend=ml with ncnn did not open PushFlow: $(grep -m1 'ml not used' "$T/ml-ncnn.engine.log" 2>/dev/null)"; fi
    # 2. ONNX Runtime's WebGPU EP (Dawn on Vulkan): best effort, Dawn may refuse a CPU adapter
    run ml-webgpu 2 "smoother=2:backend=ml:extra=[ml_runtime=$RT|ml_backend=webgpu]"
    if opened ml-webgpu ml; then frames_ok ml-webgpu 2 || fail "PushFlow (WebGPU EP): frames"
    else echo "NOTE: the WebGPU EP did not run here: $(grep -m1 'ml not used' "$T/ml-webgpu.engine.log" 2>/dev/null)"; fi
    # 3. Auto: PushFlow measured against the Vulkan engine (or the reason PushFlow was left out)
    run auto-ml 2 "smoother=2:extra=[ml_runtime=$RT|vulkan_allow_cpu=1]"
    if grep -q "PushFlow reaches" "$T/auto-ml.engine.log"; then grep -m1 "PushFlow reaches" "$T/auto-ml.engine.log"
    elif grep -q "ml not used: " "$T/auto-ml.engine.log"; then echo "Auto left PushFlow out: $(grep -m1 'ml not used: ' "$T/auto-ml.engine.log")"
    else fail "Auto: neither a PushFlow-versus-Vulkan choice nor a reason in the log"; fi
    grep -q "^open: " "$T/auto-ml.engine.log" && frames_ok auto-ml 2 || fail "Auto (sidecars present): no engine or wrong frames"
    # 4. the NVIDIA sidecar without an NVIDIA GPU: refuses with the reason, the next engine runs
    run nv-sc 2 "smoother=2:backend=nvidia:extra=[vulkan_allow_cpu=1]"
    grep -q "nvidia not used: " "$T/nv-sc.engine.log" || fail "backend=nvidia: no reason logged"
    grep -m1 "nvidia not used: " "$T/nv-sc.engine.log"
    frames_ok nv-sc 2 || fail "backend=nvidia fallback: frames"
fi

[ "$fails" = 0 ] && echo "engines ($mode): all checks passed" || { echo "engines ($mode): $fails check(s) failed"; exit 1; }
