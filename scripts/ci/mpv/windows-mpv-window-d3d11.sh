R=$(cygpath -u "$RUNNER_TEMP")
stub=$(cygpath -m "$PWD/build-engine/stub"); t="$(cygpath -u "$RUNNER_TEMP")/t"
export PUSHMPC_ENGINE="$(cygpath -m "$PWD/build-engine/out/pushmpc_engine.dll")"
timeout 60 $R/PushMPC-mpv-windows/mpv.com --no-config --vo=gpu-next --gpu-api=d3d11 --d3d11-warp=yes --hwdec=no \
  "--vf=format=nv12,hwupload,pushmpc=smoother=2:core_dir=[$stub]:display_fps=48" --script="$(cygpath -m routes/mpv/tests/sync.lua)" \
  --msg-level=all=v --loop-file=inf "$t/clip.mkv" > "$t/mpv-window.log" 2>&1
grep -iE "pushmpc|pushcore|hwupload|pushmpc-ci|d3d11" "$t/mpv-window.log" | head -30
