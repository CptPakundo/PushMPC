set -eux
export PUSHMPC_NVVFX_DIR="$NVVFX" PUSHMPC_VS_LOG_DIR="$RUNNER_TEMP/logs" LD_LIBRARY_PATH="$RUNNER_TEMP/cudastub"
python - <<'PY'
import vapoursynth as vs
core = vs.core
core.std.LoadPlugin("routes/vapoursynth/bin/pushmpc_vs.so")
sel = core.pushmpc.SelectBackend()
why = sel["why"].decode() if isinstance(sel["why"], bytes) else sel["why"]
backend = sel["backend"].decode() if isinstance(sel["backend"], bytes) else sel["backend"]
print("SelectBackend:", backend, "|", why)
assert backend == "portable" and "not present" in why, (backend, why)
clip = core.std.BlankClip(format=vs.YUV420P8, width=640, height=360, length=24, fpsnum=24000, fpsden=1001)
try:
    core.pushmpc.Enhance(clip, backend="nvidia")
    raise SystemExit("backend=nvidia without a GPU must fail")
except vs.Error as e:
    print("backend=nvidia without a GPU:", e)
    assert "nvidia" in str(e)
out = core.pushmpc.Enhance(clip, smoother="2", backend="auto")
assert out.num_frames == 48, out.num_frames
for i in range(out.num_frames): out.get_frame(i)
print("Auto (portable) rendered", out.num_frames, "frames")
PY
cat "$RUNNER_TEMP"/logs/* | tail -20
