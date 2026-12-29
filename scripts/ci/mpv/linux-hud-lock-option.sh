set -u
lvp=$(ls /usr/share/vulkan/icd.d/lvp_icd*.json 2>/dev/null | head -1); [ -n "$lvp" ] && export VK_DRIVER_FILES="$lvp" VK_ICD_FILENAMES="$lvp"
export PUSHMPC_ENGINE="$PWD/build-engine/out/libpushmpc_engine.so" LD_LIBRARY_PATH="$PREFIX/lib"
t="$RUNNER_TEMP/t"; FF="$PREFIX/bin/ffmpeg"; rc=0; mkdir -p "$t"
[ -f "$t/clip.mkv" ] || "$FF" -v error -y -f lavfi -i "testsrc2=size=640x360:rate=24000/1001:duration=2" -pix_fmt yuv420p -c:v ffv1 "$t/clip.mkv"
for m in 1 0; do
  want=on; [ $m = 0 ] && want=off
  PUSHMPC_ENGINE_LOG="$t/engine-hud$m.log" "$FF" -v info -y -init_hw_device vulkan=vk -filter_hw_device vk -i "$t/clip.mkv" -frames:v 24 \
    -vf "format=nv12,hwupload,pushmpc=smoother=2:extra=hud_lock\=$m,hwdownload,format=nv12" -f null - > "$t/hud$m.log" 2>&1 || { tail -15 "$t/hud$m.log"; rc=1; }
  line=$(grep -h "HUD Lock:" "$t/engine-hud$m.log" 2>/dev/null | head -1)
  echo "extra=hud_lock=$m: ${line:-no HUD Lock line in the engine log}"
  grep -q "vulkan: HUD Lock: $want" "$t/engine-hud$m.log" 2>/dev/null || { echo "::error::extra=hud_lock=$m: the Vulkan engine did not log 'HUD Lock: $want'"; grep -iE "engine|vulkan" "$t/engine-hud$m.log" 2>/dev/null | head -8; rc=1; }
done
exit $rc
