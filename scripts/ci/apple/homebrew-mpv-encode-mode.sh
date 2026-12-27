set -euo pipefail
# on a failure, the end of the plugin's own log (its "portable (GPU): frame N: ..." lines, the instance's
# "closed after N frames"): wherever this step's runs wrote it (PUSHMPC_VS_LOG_DIR when set, else the log
# folder of the HOME in use, which the encode below moves), so a frame-count failure shows the plugin's side
# (run 45971462911: 593 of 600 frames)
plugin_log_tail() {
  [ "$1" = 0 ] && return 0
  echo "--- PushMPC VapourSynth plugin log (tail)"
  for f in "${PUSHMPC_VS_LOG_DIR:-/nonexistent}"/*.log "$RUNNER_TEMP"/home/Library/Logs/PushMPC/*.log "$HOME"/Library/Logs/PushMPC/*.log; do
    [ -f "$f" ] || continue; echo "== $f"; grep -E 'portable \(GPU\): frame [0-9]+:|closed after|error|failed' "$f" | tail -n 20 | cut -c1-400 || true; tail -n 15 "$f" | cut -c1-400 || true
  done; return 0
}
trap 'plugin_log_tail $?' EXIT
mkdir -p "$RUNNER_TEMP/clip"; clip="$RUNNER_TEMP/clip/bbb.mp4"
[ -f "$clip" ] || curl -fsSL --retry 3 --max-time 120 -o "$clip" "$CLIP_URL"
got=$(shasum -a 256 "$clip" | cut -d' ' -f1 | tr A-F a-f)   # both sides lower case (the pin is)
case "$CLIP_SHA256" in TODO*) echo "::warning::test clip not pinned yet: sha256 $got ($(wc -c < "$clip") bytes)";;
  *) [ "$got" = "$(printf '%s' "$CLIP_SHA256" | tr A-F a-f)" ] || { echo "::error::clip SHA-256 $got != $CLIP_SHA256"; exit 1; };; esac
export HOME="$RUNNER_TEMP/home"; mkdir -p "$HOME"
unset VSSCRIPT_PATH
PUSHMPC_NO_PROMPT=1 pushmpc-setup install
cat "$HOME/.config/mpv/mpv.conf"
helper="$(brew --prefix)/etc/mpv/scripts/pushmpc-vsscript.lua"
[ -f "$helper" ] || { echo "::error::the global VSScript helper $helper is missing"; exit 1; }
cat "$helper"
# LuaJIT's FFI really is there, and the helper runs before the first file opens: a probe script prints the
# variable from mpv's own environment at file-loaded (after every script's top level ran)
mkdir -p "$RUNNER_TEMP/probe"
printf '%s\n' 'local ok = pcall(require, "ffi")' \
  'mp.register_event("file-loaded", function() mp.msg.info("PUSHMPC_PROBE ffi=" .. tostring(ok) .. " VSSCRIPT_PATH=" .. tostring(os.getenv("VSSCRIPT_PATH"))); mp.command("quit") end)' \
  > "$RUNNER_TEMP/probe/probe.lua"
mpv --vo=null --ao=null --idle=no --msg-level=all=info --script="$RUNNER_TEMP/probe/probe.lua" av://lavfi:testsrc=d=1 > "$RUNNER_TEMP/probe-all.txt" 2>&1 || true
tail -25 "$RUNNER_TEMP/probe-all.txt"
grep PUSHMPC_PROBE "$RUNNER_TEMP/probe-all.txt" > "$RUNNER_TEMP/probe.txt" || true
grep -q "ffi=true VSSCRIPT_PATH=/" "$RUNNER_TEMP/probe.txt" || { echo "::error::the Lua helper did not set VSSCRIPT_PATH inside mpv"; exit 1; }
ls "$(brew --prefix pushmpc)/share/pushmpc/shaders" "$(brew --prefix pushmpc)/share/pushmpc/mpv"
src=$(ffprobe -v error -select_streams v:0 -count_frames -show_entries stream=nb_read_frames,r_frame_rate,width,height -of csv=p=0 "$clip")
echo "source: $src"
# the active filter chain is printed (PUSHMPC_VF) and must hold the block's vapoursynth filter. There is no
# VSSCRIPT_PATH in the environment: the global Lua helper provides it inside mpv.
# mpv's encode mode (--o) does not run scripts (its built-in "encoding" profile; --load-scripts=yes did not
# change that in run 45611166441), so the Lua helper cannot act here: the probe above checks it in playback
# mode, and this encode test takes the helper's own path
export VSSCRIPT_PATH=$(sed -n 's/^local lib = "\(.*\)"$/\1/p' "$helper")
echo "VSSCRIPT_PATH from the helper: $VSSCRIPT_PATH"
# x2 fixed: Auto's CPU budget can pick x1 on a slow 3-core VM (the portable fallback runs here)
mkdir -p "$HOME/.config/pushmpc"; printf 'Smoother=2\n' >> "$HOME/.config/pushmpc/settings.ini"
# mpv's encode mode does not read mpv.conf from its config folder (run 45957116784 without --include: no
# [pushmpc] line, PUSHMPC_VF empty; also run 45593276787): --include is the one read of the block here, as the
# config folder is in playback (run 45951785336's two "filter added again" were ContentDetect's two reloads)
rc=0; MPV_HOME="$HOME/.config/mpv" mpv "$clip" --include="$HOME/.config/mpv/mpv.conf" --no-audio --o="$RUNNER_TEMP/out.mkv" --ovc=ffv1 --of=matroska --term-playing-msg='PUSHMPC_VF=${vf}' --msg-level=all=info,vapoursynth=v > "$RUNNER_TEMP/encode.txt" 2>&1 || rc=$?
tail -40 "$RUNNER_TEMP/encode.txt"
echo "ContentDetect on this clip:"; grep -E 'why=|measured on the frames' "$RUNNER_TEMP/encode.txt" | cut -c1-600 || echo "  (no measurement line)"
[ "${rc:-0}" = 0 ] || { echo "::error::mpv's encode exited ${rc}"; exit 1; }
# that the filter ran: mpv's vapoursynth filter started its requests and the plugin closed an instance after some
# frames (PUSHMPC_VF= from --term-playing-msg is a snapshot: pushmpc.lua may add the filter after it, run
# 45998797243's Intel job printed it empty although the filter ran)
log=$(cat "$HOME/Library/Logs/PushMPC/"*.log 2>/dev/null || true)
grep -q '\[vapoursynth\] using [0-9]* concurrent requests' "$RUNNER_TEMP/encode.txt" && echo "$log" | grep -qE 'instance closed after [1-9]' \
  || { echo "::error::mpv's vapoursynth filter did not run PushMPC in encode mode"; exit 1; }
# the early add (pushmpc.lua, mpv 0.39+): the filter goes in before decoding, and pushmpc.MpvColour reads frame 0's
# colour from mpv's load-time dummy frame once per script load (at the input's last index, never an output), so mpv
# logs "Frame requested during init" for it by design. Required: the early-add line, a first-frame read in the
# plugin log, no more of those warnings than reads; a dummy that reached the output would break the first-frame
# luma and the exact 2x count below
grep -q 'PushMPC: filter added before decoding' "$RUNNER_TEMP/encode.txt" || { echo "::error::pushmpc.lua did not add the filter before decoding"; exit 1; }
iw=$(grep -c 'Frame requested during init' "$RUNNER_TEMP/encode.txt" || true); ird=$(echo "$log" | grep -c "colour from mpv's first-frame params: matrix" || true)
echo "frame-0 colour reads: $ird, mpv's init warnings: $iw"; echo "$log" | grep "colour from mpv's first-frame params\|colour arguments" | cut -c1-300 | head -4 || true
! grep -q "frame 0's colour not read" "$RUNNER_TEMP/encode.txt" || { echo "::error::pushmpc.MpvColour could not read frame 0's colour (pushmpc.lua fell back to a re-add)"; exit 1; }
[ "$ird" -ge 1 ] && [ "$iw" -ge 1 ] && [ "$iw" -le "$ird" ] || { echo "::error::frames requested while mpv loaded the script other than PushMPC's colour read ($iw warnings, $ird reads)"; exit 1; }
echo "$log" | grep -E "backend|apple|portable:|ml:|src_frames|failed: a source frame" | cut -c1-400 | head -24
out=$(ffprobe -v error -select_streams v:0 -count_frames -show_entries stream=nb_read_frames,width,height -of csv=p=0 "$RUNNER_TEMP/out.mkv")
echo "output: $out"
srcn=$(echo "$src" | awk -F, '{print $NF}'); outn=$(echo "$out" | awk -F, '{print $NF}')
# the first output frame is the source's first picture, not black: mpv answers a frame requested while the script
# loads with a black dummy ("Frame requested during init", the ml backend reads frame 0's colour properties)
y0() { ffprobe -v error -f lavfi "movie=$1,signalstats" -read_intervals '%+#1' -show_entries frame_tags=lavfi.signalstats.YAVG -of csv=p=0 | head -1; }
ys=$(y0 "$clip"); yo=$(y0 "$RUNNER_TEMP/out.mkv"); echo "first frame mean luma: source $ys, output $yo"
[ -n "$ys" ] && [ -n "$yo" ] && awk -v a="$ys" -v b="$yo" 'BEGIN { d = a - b; if (d < 0) d = -d; exit !(d <= 8) }' || { echo "::error::the first output frame differs from the source's first (mean luma $yo vs $ys)"; exit 1; }
# control: the same encode by mpv alone (no config, no scripts, no PushMPC filter). The x2 count is judged against
# what mpv itself puts out, so frames mpv drops on its own are not charged to PushMPC (Intel run 46011580160: the
# stream ended at source frame 298 of ffprobe's 300)
MPV_HOME="$RUNNER_TEMP/mpv-none" mpv "$clip" --no-config --load-scripts=no --no-audio --o="$RUNNER_TEMP/control.mkv" --ovc=ffv1 --of=matroska > "$RUNNER_TEMP/control.txt" 2>&1 || true
ctrln=$(ffprobe -v error -select_streams v:0 -count_frames -show_entries stream=nb_read_frames -of csv=p=0 "$RUNNER_TEMP/control.mkv" 2>/dev/null | tr -d '\r')
echo "control: mpv alone ${ctrln:-?} frames (source $srcn by ffprobe); PushMPC $outn"
[ -n "$ctrln" ] && [ "$ctrln" -gt 0 ] || { echo "::error::the control encode (mpv alone) gave no frame count"; tail -20 "$RUNNER_TEMP/control.txt"; exit 1; }
# exactly x2: the end guard (eof_guard.h) and buffered-frames 8 give an unknown-length stream the known-length count
# (N x k) on every route; the old range allowed the last frames' loss (Intel ml: 599 of 600 with buffered-frames 4)
[ "$outn" -eq $((2 * ctrln)) ] || { echo "::error::mpv output has $outn frames for $ctrln frames from mpv alone (want exactly $((2 * ctrln)))"; exit 1; }
echo "::notice title=Homebrew mpv encode::$srcn source frames -> $outn output frames ($out)"
# repetition: a first-frame race (the filter added once video runs, frame 0 passing unfiltered: Intel ml 599 of
# 600 now and then) must not pass by luck. The source's first 36 frames (stream copy) are encoded 5 times, each
# with its own plugin log and its own "mpv alone" control, and judged by the rules above: exit 0, the early-add
# line, no "colour not read", at least one frame-0 colour read and one init warning, no more warnings than reads,
# the first frame's mean luma the source's (catches mpv's black dummy), exactly 2x the control (with the early
# add, the count is what catches an unfiltered frame 0)
pre='PushMPC: filter added before decoding'
short="$RUNNER_TEMP/clip/short.mp4"; rm -f "$short"
ffmpeg -v error -i "$clip" -map 0:v:0 -frames:v 36 -c copy -an "$short"
yss=$(y0 "$short" | tr -d ',\r' || true); repfail=0
for n in 1 2 3 4 5; do
  r="$RUNNER_TEMP/rep-$n"; rm -f "$r.mkv" "$r.txt" "$r-ctl.mkv" "$r-ctl.txt"; mkdir -p "$r-log"
  rrc=0; PUSHMPC_VS_LOG_DIR="$r-log" MPV_HOME="$HOME/.config/mpv" mpv "$short" --include="$HOME/.config/mpv/mpv.conf" --no-audio --o="$r.mkv" --ovc=ffv1 --of=matroska --msg-level=all=info,vapoursynth=v > "$r.txt" 2>&1 || rrc=$?
  MPV_HOME="$RUNNER_TEMP/mpv-none" mpv "$short" --no-config --load-scripts=no --no-audio --o="$r-ctl.mkv" --ovc=ffv1 --of=matroska > "$r-ctl.txt" 2>&1 || true
  cn=$(ffprobe -v error -select_streams v:0 -count_frames -show_entries stream=nb_read_frames -of csv=p=0 "$r-ctl.mkv" 2>/dev/null | tr -d ',\r' || true)
  pn=$(ffprobe -v error -select_streams v:0 -count_frames -show_entries stream=nb_read_frames -of csv=p=0 "$r.mkv" 2>/dev/null | tr -d ',\r' || true)
  case $cn in ''|*[!0-9]*) cn='' ;; esac; case $pn in ''|*[!0-9]*) pn='' ;; esac   # ffprobe's N/A (no frames)
  yr=$( [ -f "$r.mkv" ] && y0 "$r.mkv" | tr -d ',\r' || true)
  rlog=$(cat "$r-log"/*.log 2>/dev/null || true)
  grep -qF "$pre" "$r.txt" && pl=yes || pl=no
  grep -q "frame 0's colour not read" "$r.txt" && nr=yes || nr=no
  iw=$(grep -c 'Frame requested during init' "$r.txt" || true); ird=$(printf '%s\n' "$rlog" | grep -c "colour from mpv's first-frame params: matrix" || true)
  tr0=$(printf '%s\n' "$rlog" | sed -n "s/.*colour from mpv's first-frame params: matrix [^ ]* transfer \([^ ]*\).*/\1/p" | sort -u | tr '\n' ' ' | sed 's/ $//' || true)
  echo "repeat $n: control ${cn:-?}, PushMPC ${pn:-?}, first-frame luma ${yss:-?}/${yr:-?}, preloaded $pl, colour reads $ird (transfer ${tr0:-not logged}), init warnings $iw, colour not read $nr, exit $rrc"
  ok=1
  [ "$rrc" = 0 ] || ok=0
  [ -n "$cn" ] && [ "$cn" -gt 0 ] && [ -n "$pn" ] && [ "$pn" -eq $((2 * cn)) ] || ok=0
  [ -n "$yss" ] && [ -n "$yr" ] && awk -v a="$yss" -v b="$yr" 'BEGIN { d = a - b; if (d < 0) d = -d; exit !(d <= 8) }' || ok=0
  [ "$pl" = yes ] && [ "$nr" = no ] || ok=0
  [ "${ird:-0}" -ge 1 ] && [ "${iw:-0}" -ge 1 ] && [ "${iw:-0}" -le "${ird:-0}" ] || ok=0
  if [ "$ok" = 0 ]; then
    repfail=$((repfail + 1)); echo "::error::repeat $n failed (want exit 0, exactly $((2 * ${cn:-0})) frames, luma ${yss:-?}, the early-add line, no 'colour not read', 1 <= init warnings <= colour reads)"
    grep -E 'pushmpc|vapoursynth|Disabling filter|Frame requested|rror' "$r.txt" | tail -n 15 | cut -c1-300 || true
    printf '%s\n' "$rlog" | grep -E 'colour|closed after|error|failed' | tail -n 8 | cut -c1-300 || true
  fi
done
[ "$repfail" = 0 ] || { echo "::error::$repfail of 5 repeated encodes failed"; exit 1; }
echo "::notice title=Homebrew mpv encode, 5 repeats::each exactly 2x its mpv-alone control, first frame the source's, filter added before decoding, init warnings within the colour reads"
# PushFlow through pmml (the ml backend) with Homebrew's ONNX Runtime (CoreML; the VM has no GPU for it, so the
# CPU may run it): pushmpc-setup put the runtime in ~/.local/share/pushmpc/pmml
pm="$HOME/.local/share/pushmpc/pmml"; ls -la "$pm" "$pm/ort/core" "$pm/models" | head -20
for f in ort/core/libonnxruntime.dylib graphs/synth-yuv-f32.onnx models/pushflow-fast.onnx; do [ -e "$pm/$f" ] || { echo "::error::the pmml runtime lacks $f"; exit 1; }; done
export PUSHMPC_VS_LOG_DIR="$RUNNER_TEMP/brewlogs-ml"; mkdir -p "$PUSHMPC_VS_LOG_DIR"
PUSHMPC_TEST_K=2 PUSHMPC_TEST_BACKEND=ml perl -e 'alarm 300; exec @ARGV' "$(brew --prefix vapoursynth)/bin/vspipe" routes/vapoursynth/tests/ci/apple_clip.vpy /dev/null --progress || true
grep -h -E "backend|ml: |pmml" "$PUSHMPC_VS_LOG_DIR"/*.log 2>/dev/null | cut -c1-300 | head -20 || true
echo "::notice title=ml backend on macOS (Auto's EP choice)::$(grep -h -E 'backend: |ml: ' "$PUSHMPC_VS_LOG_DIR"/*.log 2>/dev/null | head -3 | tr '\n' ' ' | cut -c1-600)"
# Auto took CoreML (Homebrew's ONNX Runtime): the ml backend must have produced frames
grep -q "ml: output YUV" "$PUSHMPC_VS_LOG_DIR"/*.log 2>/dev/null && grep -q -E "ml: instance closed after [1-9]" "$PUSHMPC_VS_LOG_DIR"/*.log || { echo "::error::the ml backend produced no frames"; exit 1; }
pushmpc-setup uninstall
[ ! -e "$HOME/.config/mpv/mpv.conf" ] || { echo "::error::mpv.conf left behind"; exit 1; }
[ ! -e "$pm" ] || { echo "::error::the pmml runtime was left behind"; exit 1; }
[ ! -e "$HOME/Library/LaunchAgents/com.pushmpc.vsscript.plist" ] || { echo "::error::a LaunchAgent is present"; exit 1; }
if launchctl getenv VSSCRIPT_PATH | grep -q .; then echo "::error::a global VSSCRIPT_PATH is set"; exit 1; fi
