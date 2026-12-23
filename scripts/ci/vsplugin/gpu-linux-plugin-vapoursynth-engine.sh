set -euo pipefail
export PUSHMPC_VS_PLUGIN=$PWD/routes/vapoursynth/bin/pushmpc_vs.so PUSHMPC_VS_LOG_DIR=$RUNNER_TEMP/vslog
python - <<'PY'
import os, runpy, vapoursynth as vs
k = int(os.environ["PUSHMPC_TEST_K"])
runpy.run_path("routes/vapoursynth/tests/ci/portable_clip.vpy")
clip = vs.get_output(0)
clip = clip.clip if hasattr(clip, "clip") else clip
print("frames", clip.num_frames, "fps", clip.fps)
assert clip.num_frames == 48 * k, clip.num_frames
kinds = {}
for i in range(clip.num_frames):
    f = clip.get_frame(i)
    assert f.props["PushMPCEngine"] in (b"gpu", "gpu"), dict(f.props)
    assert "_DurationNum" in f.props
    kinds[f.props["PushMPCFrameKind"]] = kinds.get(f.props["PushMPCFrameKind"], 0) + 1
print("python API: all frames from the GPU engine; kinds", kinds)
PY
vsp=$(command -v vspipe || echo "$(python -c 'import os, vapoursynth; print(os.path.dirname(vapoursynth.__file__))')/vspipe")
"$vsp" routes/vapoursynth/tests/ci/portable_clip.vpy -- > /dev/null
cat $RUNNER_TEMP/vslog/*.log | tail -20
