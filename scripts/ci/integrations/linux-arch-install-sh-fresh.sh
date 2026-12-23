set -eu
export HOME=/tmp/home-arch; mkdir -p $HOME/.config/mpv; printf 'volume=70\n' > $HOME/.config/mpv/mpv.conf
# dconf's cache (written when gsettings runs without a session bus) is not a setting: left out
snap() { (cd $HOME && find . -type f ! -path './.cache/dconf/*' | LC_ALL=C sort | xargs -r sha256sum); }
snap > /tmp/before.txt
tar -xzf dist/pushmpc-linux-x86_64-*.tar.gz -C /tmp
sh /tmp/pushmpc-linux-x86_64-*/install.sh --flatpak no | tee /tmp/install.txt
head -n 8 $HOME/.config/mpv/mpv.conf || true
echo "::notice title=arch VSScript::$(grep -i vapoursynth /tmp/install.txt | tr '\n' ' ') libs: $(find /usr/lib -maxdepth 4 \( -name 'libvsscript.so*' -o -name 'libvapoursynth-script.so*' \) 2>/dev/null | tr '\n' ' ') toml: $(head -c 600 $HOME/.config/vapoursynth/vapoursynth.toml 2>/dev/null | tr '\n' ' ')"
mkdir -p $HOME/.config/pushmpc; printf 'Smoother=2\n' > $HOME/.config/pushmpc/settings.ini
export PUSHMPC_VS_LOG_DIR=/tmp/vslog-arch
echo "--- VSScript's Python link"
cat $HOME/.config/vapoursynth/vapoursynth.toml 2>&1 || true
python -c "import vapoursynth._utils as u; print('get_vsscript:', u.get_vsscript())" 2>&1 || true
ldconfig -p | grep -i 'vapoursynth\|vsscript' || true
pacman -Ql vapoursynth | grep -E '\.so|bin/' | head || true
mpv -v /tmp/clip.mp4 --vo=null --ao=null --length=3 2>&1 | grep -iE 'config file|vapoursynth|pushmpc|\[vf\]|user filter|error' | head -30
ls /tmp/vslog-arch/ 2>/dev/null || true; grep -h 'backend: \|portable: output\|portable: x' /tmp/vslog-arch/*.log 2>/dev/null | head -5
echo "--- encode mode"
# mpv applies no mpv.conf in encoding mode (player/configfiles.c: diverted into "playback-default"), so the block
# is included by hand, as apple.yml does; without it this encode never ran PushMPC (the frame check below read
# the playback instance)
# the 4 s are cut beforehand (as apple.yml does): with --length mpv cuts on pts, and the filter's output pts are a
# running sum of 1/60 s durations (vf_vapoursynth.c out_pts += pkt_duration), so output 240 lands just under
# 4.0 and stays while the control's frame 120 at exactly 4.0 goes (run 46092420973: 241 vs 120; the plugin
# itself made 244 for the 122 frames mpv fed it, exactly 2 each)
rm -f /tmp/out.mkv /tmp/ctl.mkv
ffmpeg -v error -y -i /tmp/clip.mp4 -frames:v 120 -an -c:v ffv1 /tmp/clip4.mkv || true
mpv -v /tmp/clip4.mkv --include=$HOME/.config/mpv/mpv.conf --no-audio --o=/tmp/out.mkv --of=matroska --ovc=ffv1 2>&1 | grep -iE 'config file|vapoursynth|pushmpc|\[vf\]|user filter|error' | head -30 || true
mpv --no-config /tmp/clip4.mkv --no-audio --o=/tmp/ctl.mkv --of=matroska --ovc=ffv1 > /dev/null 2>&1 || true
cat /tmp/vslog-arch/*.log | head -20
eo=$(ffprobe -v error -count_frames -select_streams v:0 -show_entries stream=nb_read_frames -of csv=p=0 /tmp/out.mkv 2>/dev/null || true)
ec=$(ffprobe -v error -count_frames -select_streams v:0 -show_entries stream=nb_read_frames -of csv=p=0 /tmp/ctl.mkv 2>/dev/null || true)
echo "encode through the block: ${eo:-none} frames, mpv alone ${ec:-none}"
[ -n "$eo" ] && [ -n "$ec" ] && [ "$eo" = "$(( ec * 2 ))" ] || { echo "::error::the encode through the block gave ${eo:-no} frames, want 2x mpv alone (${ec:-?})"; exit 1; }
echo "::notice title=arch mpv + plugin::$(grep -h 'backend: \|portable: output\|instance closed' /tmp/vslog-arch/*.log 2>/dev/null | head -3 | tr '\n' ' ') $(mpv -v /tmp/clip.mp4 --vo=null --ao=null --frames=1 2>&1 | grep -i 'vapoursynth\]' | tail -1)"
grep -q 'portable: output YUV.*(x2)' /tmp/vslog-arch/*.log
n=$(grep -ho 'instance closed after [0-9]*' /tmp/vslog-arch/*.log | head -1 | grep -o '[0-9]*$')
echo "frames out of the plugin in 3 s of a 30 fps clip: ${n:-?}"; [ "${n:-0}" -ge 150 ] || { echo "::error::expected about 180 frames out (x2), got ${n:-none}"; exit 1; }
echo "ARCH_FRAMES=90 -> $n" >> "$GITHUB_ENV"
rm $HOME/.config/pushmpc/settings.ini; rmdir $HOME/.config/pushmpc
sh $HOME/.local/share/pushmpc/install.sh uninstall
snap > /tmp/after.txt
d=$(diff /tmp/before.txt /tmp/after.txt | tr '\n' ' '); [ -z "$d" ] || { echo "::error title=arch HOME not restored::$d"; exit 1; }
echo "HOME restored byte for byte"
