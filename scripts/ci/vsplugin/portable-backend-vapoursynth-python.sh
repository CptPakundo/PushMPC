set -euo pipefail
export PUSHMPC_TEST_K=$K
python - <<'PY'
import os, runpy, vapoursynth as vs
k = int(os.environ["K"])
runpy.run_path("routes/vapoursynth/tests/ci/portable_clip.vpy")
clip = vs.get_output(0)
clip = clip.clip if hasattr(clip, "clip") else clip
print("frames", clip.num_frames, "fps", clip.fps)
assert clip.num_frames == 48 * k, clip.num_frames
assert clip.fps.numerator == 24000 * k and clip.fps.denominator == 1001, clip.fps
for i in range(clip.num_frames):
    f = clip.get_frame(i)
    assert "_DurationNum" in f.props and "_DurationDen" in f.props, (i, dict(f.props))
print("python API: all", clip.num_frames, "frames rendered with durations")
PY
echo "vspipe: $VSPIPE"
info=$("$VSPIPE" --info routes/vapoursynth/tests/ci/portable_clip.vpy 2>&1); echo "$info"
echo "$info" | grep -Eq "Frames:[[:space:]]+$((48 * K))\b" || { echo "::error::vspipe: expected $((48 * K)) frames"; exit 1; }
echo "$info" | grep -Eq "FPS:[[:space:]]+$((24000 * K))/1001" || { echo "::error::vspipe: expected $((24000 * K))/1001 fps"; exit 1; }
"$VSPIPE" routes/vapoursynth/tests/ci/portable_clip.vpy -- > /dev/null
# a call into an engine of ours that does not come back, in this VapourSynth: the test's own copy of the plug-in, with stand-ins for NVIDIA's engine and Apple's (a Mac has Apple's itself: not there)
if [ "$RUNNER_OS" = Linux ]; then
  cmake --build build-portable --config Release --target pushmpc_vs_stands seen_truth --parallel "$(getconf _NPROCESSORS_ONLN)"
  python -I -B scripts/run-tests.py --in build-portable --args="- $PWD/build-portable/pushmpc_vs_stands.so" vs_stands_test
  python -I -B scripts/run-tests.py --in build-portable --args="- $PWD/build-portable/pushmpc_vs_stands.so $PWD/build-portable/seen_truth" vs_seen_test   # Colour vision assist in it
fi
