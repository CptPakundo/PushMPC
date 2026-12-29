set -eu
python3 integrations/mpv/make-shaders.py /tmp/shaders
ls -la /tmp/shaders
cat > /tmp/passes.lua <<'LUA'
mp.register_event("playback-restart", function()
  mp.add_timeout(2.0, function()
    local p = mp.get_property_native("vo-passes") or {}
    local seen = {}
    for _, e in ipairs(p.fresh or {}) do seen[#seen + 1] = e.desc end
    print("vo-passes: " .. table.concat(seen, " | "))
    mp.command("quit")
  end)
end)
LUA
export HOME=/tmp/home-sh; mkdir -p $HOME
export LIBGL_ALWAYS_SOFTWARE=1
# the first video output that opens under Xvfb: OpenGL through EGL or GLX, then libplacebo (gpu-next)
for vo in "--vo=gpu --gpu-api=opengl --gpu-context=x11egl" "--vo=gpu --gpu-api=opengl --gpu-context=x11" "--vo=gpu-next --gpu-api=opengl" "--vo=gpu-next --gpu-api=vulkan"; do
  timeout 90 xvfb-run -a -s '-screen 0 1920x1080x24' mpv --no-config $vo --ao=null --geometry=1920x1080 --border=no \
    --scripts=integrations/mpv/pushmpc.lua --script=/tmp/passes.lua --msg-level=vo=v \
    "--script-opts=pushmpc-vpy=/nonexistent/pushmpc.vpy,pushmpc-shaders=/tmp/shaders/ArtCNN_C4F16_fragment.glsl,pushmpc-shaders-when=always" \
    /tmp/clip.mp4 > /tmp/shaders.txt 2>&1 || true
  if grep -q 'vo-passes:' /tmp/shaders.txt; then echo "video output: $vo"; break; fi
  echo "--- $vo did not open:"; grep -iE 'error|fail|could not' /tmp/shaders.txt | head -5
done
grep -E 'pushmpc|vo-passes|shader|Error' /tmp/shaders.txt | head -20
echo "::notice title=ArtCNN fallback in mpv::$(grep -E 'upscaling shaders added|vo-passes' /tmp/shaders.txt | tr '\n' ' ' | cut -c1-700)"
grep -q 'ArtCNN C4F16 (fragment)' /tmp/shaders.txt || { echo "::error::mpv did not run the ArtCNN passes"; exit 1; }
