set -eu
export HOME=/tmp/home-ux; mkdir -p $HOME/.config/mpv $HOME/.kodi/userdata; printf 'volume=70\n' > $HOME/.config/mpv/mpv.conf
snap() { (cd $HOME && find . -type f ! -path './.cache/dconf/*' | LC_ALL=C sort | xargs -r sha256sum); }
snap > /tmp/before.txt
tar -xzf dist/pushmpc-linux-x86_64-*.tar.gz -C /tmp
sh /tmp/pushmpc-linux-x86_64-*/setup.sh --flatpak no --nvidia-vfx no | tee /tmp/setup.txt
for want in 'Graphics card: AMD' 'Players found: mpv' 'vlc' 'kodi' 'PushFlow runtime installed' 'Auto starts with: ml' 'Capture mode: available for players with no other route'; do
  grep -q "$want" /tmp/setup.txt || { echo "::error::setup.sh output lacks '$want'"; exit 1; }
done
cat $HOME/.local/share/pushmpc/auto-plan.txt
grep -q '^mpv=ml' $HOME/.local/share/pushmpc/auto-plan.txt
p=$HOME/.local/share/pushmpc/pmml; ls -R $p | head -40
for f in graphs/synth-yuv-f32.onnx ncnn-models/rife-v4.25-lite_ensembleFalse/flownet.param ncnn-models/rife-v4.26_ensembleFalse/flownet.bin; do [ -f "$p/$f" ] || { echo "::error::the pmml runtime lacks $f"; exit 1; }; done
# one route in mpv.conf, never both: the native hook's block when it activated, else the VapourSynth block
native=0; grep -q '"native": {"status": "installed"' $HOME/.local/share/pushmpc/components-state.json && native=1
vsb=0; grep -q 'PushMPC managed' $HOME/.config/mpv/mpv.conf && vsb=1
nb=0; grep -q 'PushMPC native' $HOME/.config/mpv/mpv.conf && nb=1
echo "route: native hook $native (block $nb), VapourSynth block $vsb"; echo "::notice title=Arch mpv route::native hook $native, VapourSynth block $vsb"
[ "$((vsb + nb))" = 1 ] || { echo '::error::mpv.conf must hold exactly one PushMPC route'; exit 1; }
[ "$native" = "$nb" ] || { echo '::error::setup.sh and mpv.conf disagree on the route'; exit 1; }
# Kodi: the PushMPC add-on when this download has it (no mpv external player then), else mpv as its player
kmark=$HOME/.config/pushmpc/kodi-addon.installed
if grep -q '"kodi-addon": {"status": "installed"' $HOME/.local/share/pushmpc/components-state.json; then
  echo "Kodi add-on installed: $(cat "$kmark" 2>/dev/null)"; echo "::notice title=Kodi::the PushMPC add-on is installed ($(cat "$kmark" 2>/dev/null | tr '\t\n' ' '))"
  [ -f "$kmark" ] || { echo '::error::the Kodi add-on has no marker'; exit 1; }
  ! grep -q 'PushMPC mpv' $HOME/.kodi/userdata/playercorefactory.xml 2>/dev/null || { echo '::error::Kodi has both the add-on and the mpv external player'; exit 1; }
else
  grep -q 'PushMPC mpv' $HOME/.kodi/userdata/playercorefactory.xml || { echo '::error::Kodi has no PushMPC external player'; exit 1; }
fi
# the ml backend through the installed runtime: ncnn on lavapipe (Vulkan on the CPU)
vulkaninfo --summary 2>/dev/null | grep -E 'deviceName|driverName' | head -4 || true
mkdir -p $HOME/.config/pushmpc
export PUSHMPC_VS_LOG_DIR=/tmp/vslog-ml
ffmpeg -v error -i /tmp/clip.mp4 -frames:v 9 -vf scale=640:360 -pix_fmt yuv420p -y /tmp/ml.y4m
# VSScript writes its Python registration (vapoursynth.toml) on first use: kept out of the checked HOME
XDG_CONFIG_HOME=/tmp/vs-cfg PUSHMPC_VS_PLUGIN=$PWD/routes/vapoursynth/bin/pushmpc_vs.so PMML_RUNTIME=$p PMML_TEST_CLIP=/tmp/ml.y4m PMML_TEST_W=640 PMML_TEST_H=360 PMML_TEST_BACKEND=ncnn:ncnn:vulkan:0 PUSHMPC_TEST_K=2 \
  timeout 300 vspipe routes/vapoursynth/tests/ci/ml_clip.vpy /dev/null > /tmp/vspipe-ml.txt 2>&1 || true
tail -5 /tmp/vspipe-ml.txt
echo "--- ml backend:"; grep -h 'backend: \|ml: \|pmml' /tmp/vslog-ml/*.log 2>/dev/null | head -12 || true
echo "::notice title=ml backend on the runner::$(grep -h 'backend: \|ml: ' /tmp/vslog-ml/*.log 2>/dev/null | head -4 | tr '\n' ' ')"
grep -qi 'ml: .*ncnn' /tmp/vslog-ml/*.log || { echo '::error::the ml backend did not run on ncnn'; exit 1; }
grep -q 'ml: output YUV' /tmp/vslog-ml/*.log || { echo '::error::the ml backend produced no output'; exit 1; }
printf '[PushMPC]\nSmoother=2\nBackend=portable\n' > $HOME/.config/pushmpc/settings.ini
export PUSHMPC_VS_LOG_DIR=/tmp/vslog-ux
mpv -v /tmp/clip.mp4 --vo=null --ao=null --length=3 > /tmp/mpv.txt 2>&1 || true
grep -iE "config file|vapoursynth|pushmpc|user filter|error" /tmp/mpv.txt | head -30
if [ "$native" = 1 ]; then
  grep -qi 'pushmpc' /tmp/mpv.txt || { echo '::error::mpv did not load the native hook'; exit 1; }
else
  grep -h 'backend: ' /tmp/vslog-ux/*.log 2>/dev/null | head -2 || true
  grep -q 'portable: output YUV.*(x2)' /tmp/vslog-ux/*.log || { echo '::error::mpv did not run the plugin'; exit 1; }
fi
rm -r $HOME/.config/pushmpc
sh $HOME/.local/share/pushmpc/setup.sh uninstall | tee /tmp/uninstall.txt
snap > /tmp/after.txt
d=$(diff /tmp/before.txt /tmp/after.txt | tr '\n' ' '); [ -z "$d" ] || { echo "::error title=HOME not restored::$d"; exit 1; }
echo "HOME restored byte for byte"
{ echo '## linux-setup'; echo; echo '```'; cat /tmp/versions.txt; cat /tmp/setup.txt | grep -E 'Graphics|Vulkan|Engine|Players|No PushMPC|Capture|VLC|Kodi|Auto starts'; echo 'uninstall: HOME restored byte for byte'; echo '```'; } >> "$GITHUB_STEP_SUMMARY"
