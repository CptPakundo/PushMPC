set -eu
export PUSHMPC_VS_PLUGIN=$PWD/routes/vapoursynth/bin/pushmpc_vs.so PUSHMPC_TEST_K=4
/opt/python/cp312-cp312/bin/python - <<'PY'
import runpy, vapoursynth as vs
runpy.run_path("routes/vapoursynth/tests/ci/portable_clip.vpy")
c = vs.get_output(0); c = c.clip if hasattr(c, "clip") else c
assert c.num_frames == 192 and c.fps.numerator == 96000 and c.fps.denominator == 1001, (c.num_frames, c.fps)
for i in range(c.num_frames):
    assert "_DurationNum" in c.get_frame(i).props
print("python API:", c.num_frames, "frames at", c.fps, "rendered, version", vs.core.version_number())
PY
