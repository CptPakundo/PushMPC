R=$(cygpath -u "$RUNNER_TEMP"); t="$R/t"; B=$R/PushMPC-mpv-windows-arm64; fails=0
export PATH="$B:$PATH" PUSHMPC_ENGINE="$(cygpath -m "$PWD/build-engine/out/pushmpc_engine.dll")"
export VK_DRIVER_FILES="$LVP_ICD" VK_ICD_FILENAMES="$LVP_ICD" VK_LOADER_DEBUG=error,warn,driver
N=$("$B/ffprobe" -v error -count_frames -select_streams v:0 -show_entries stream=nb_read_frames -of csv=p=0 "$t/clip.mkv" | tr -d '\r')
ok() { echo "check $1: PASS"; }; bad() { echo "check $1: FAIL"; fails=$((fails + 1)); }
frames() { "$B/ffprobe" -v error -count_frames -select_streams v:0 -show_entries stream=nb_read_frames -of csv=p=0 "$1" | tr -d '\r'; }
noone=$(cygpath -m "$R/no-pushcore"); mkdir -p "$R/no-pushcore"
# 1. Auto on software frames, nothing but lavapipe: NVIDIA's engine says why not (no driver), lavapipe is
#    refused as a software rasteriser, the CPU engine runs
export PUSHMPC_ENGINE_LOG="$(cygpath -m "$t")/engine-auto.log"
"$B/ffmpeg" -v info -y -i "$t/clip.mkv" -vf "pushmpc=smoother=2" -c:v ffv1 "$t/auto.mkv" > "$t/auto.log" 2>&1
cat "$t/engine-auto.log" | cut -c1-300
grep -q "software frames: nvidia not used: .*nvcuda.dll" "$t/engine-auto.log" && grep -q "open: portable-cpu" "$t/engine-auto.log" && [ "$(frames "$t/auto.mkv")" = $((1 + (N - 1) * 2)) ] && ok auto-nvidia-refuses-cpu-runs || bad auto-nvidia-refuses-cpu-runs
# 2. software frames into the portable GPU engine on its own device (lavapipe allowed for the test)
export PUSHMPC_ENGINE_LOG="$(cygpath -m "$t")/engine-host.log"
"$B/ffmpeg" -v info -y -i "$t/clip.mkv" -vf "pushmpc=smoother=2:extra=vulkan_allow_cpu\=1" -c:v ffv1 "$t/host.mkv" > "$t/host.log" 2>&1
grep -i "pushmpc" "$t/host.log" | head -3
grep -q "open: portable-vulkan" "$t/engine-host.log" && [ "$(frames "$t/host.mkv")" = $((1 + (N - 1) * 2)) ] && ok software-frames-portable-vulkan || { tail -8 "$t/host.log"; bad software-frames-portable-vulkan; }
# 3. D3D11 frames with no pushcore (as on every ARM64 PC): the copy fallback into the portable GPU engine
export PUSHMPC_ENGINE_LOG="$(cygpath -m "$t")/engine-d3d11.log"
if "$B/ffmpeg" -v info -y -init_hw_device d3d11va=dx -filter_hw_device dx -i "$t/clip.mkv" \
    -vf "format=nv12,hwupload,pushmpc=smoother=2:core_dir='$noone':extra=vulkan_allow_cpu\=1,hwdownload,format=nv12" -c:v ffv1 "$t/d3d11.mkv" > "$t/d3d11.log" 2>&1; then
  grep -i "pushmpc" "$t/d3d11.log" | head -3
  grep -q "portable-vulkan.*through the copy fallback" "$t/d3d11.log" && [ "$(frames "$t/d3d11.mkv")" = $((1 + (N - 1) * 2)) ] && ok d3d11-frames-portable-vulkan || bad d3d11-frames-portable-vulkan
elif grep -q "Device creation failed" "$t/d3d11.log"; then echo "check d3d11-frames-portable-vulkan: SKIP (no D3D11 video device on the runner)"
else tail -10 "$t/d3d11.log"; bad d3d11-frames-portable-vulkan; fi
# 4. backend=nvidia without an NVIDIA GPU: a clean refusal with the reason; the video passes through
export PUSHMPC_ENGINE_LOG="$(cygpath -m "$t")/engine-nv.log"
"$B/ffmpeg" -v info -y -i "$t/clip.mkv" -vf "pushmpc=backend=nvidia" -c:v ffv1 "$t/nv.mkv" > "$t/nv.log" 2>&1
grep -iE "pushmpc|engine" "$t/nv.log" | head -3
grep -q "backend=nvidia" "$t/nv.log" && [ "$(frames "$t/nv.mkv")" = "$N" ] && ok nvidia-refuses-cleanly || { tail -8 "$t/nv.log"; bad nvidia-refuses-cleanly; }
# 5. NVIDIA's engine with a runtime folder present but no driver: still the driver's reason
mkdir -p "$R/vfx/nvvfx/libs"; : > "$R/vfx/nvvfx/libs/NVVideoEffects.dll"; : > "$R/vfx/nvvfx/libs/NVCVImage.dll"
export PUSHMPC_ENGINE_LOG="$(cygpath -m "$t")/engine-nv2.log" PUSHMPC_NVVFX_DIR="$(cygpath -w "$R/vfx")"
"$B/ffmpeg" -v info -y -i "$t/clip.mkv" -frames:v 24 -vf "pushmpc=smoother=2" -f null - > "$t/nv2.log" 2>&1
grep -q "nvidia not used: .*nvcuda.dll" "$t/engine-nv2.log" && ok nvidia-no-driver-with-runtime || { cat "$t/engine-nv2.log"; bad nvidia-no-driver-with-runtime; }
[ $fails = 0 ] || exit 1
