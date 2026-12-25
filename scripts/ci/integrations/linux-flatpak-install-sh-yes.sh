set -eu
snap() { (cd $HOME && find .config .var .local/share/flatpak/overrides -type f 2>/dev/null | LC_ALL=C sort | xargs -r sha256sum); }
had=0; flatpak info --user io.mpv.Mpv >/dev/null 2>&1 && had=1
snap > /tmp/before.txt
tar -xzf dist/pushmpc-linux-x86_64-*.tar.gz -C /tmp
sh /tmp/pushmpc-linux-x86_64-*/install.sh --flatpak yes | tee /tmp/install.txt
flatpak info --user io.mpv.Mpv | grep -E 'Version|Runtime' | tee -a /tmp/versions.txt
echo "--- extension points of io.mpv.Mpv:"; flatpak info --user --show-metadata io.mpv.Mpv | grep -A3 '^\[Extension' | tee -a /tmp/versions.txt || echo "none" | tee -a /tmp/versions.txt
flatpak override --user --show io.mpv.Mpv
# the native hook's activation probe puts its clip in the app's own cache folder (the sandbox has its own /tmp)
mkdir -p ~/.var/app/io.mpv.Mpv/cache/pushmpc-probe-ci; echo ok > ~/.var/app/io.mpv.Mpv/cache/pushmpc-probe-ci/x
flatpak run --command=cat io.mpv.Mpv "$HOME/.var/app/io.mpv.Mpv/cache/pushmpc-probe-ci/x" | grep -q ok || { echo "::error::the sandbox cannot read ~/.var/app/io.mpv.Mpv/cache"; exit 1; }
rm -r ~/.var/app/io.mpv.Mpv/cache/pushmpc-probe-ci
cat ~/.var/app/io.mpv.Mpv/config/mpv/mpv.conf | head -6
mkdir -p ~/.var/app/io.mpv.Mpv/config/pushmpc; printf 'Smoother=2\n' > ~/.var/app/io.mpv.Mpv/config/pushmpc/settings.ini
mkdir -p /tmp/fpout
echo "--- playback (vo=null) in the sandbox"
flatpak run --filesystem=/tmp --env=PUSHMPC_VS_LOG_DIR=/tmp/vslog-flatpak io.mpv.Mpv -v /tmp/clip.mp4 --vo=null --ao=null --length=3 2>&1 | grep -iE 'config file|vapoursynth|pushmpc|\[vf\]|user filter|error|VSScript' | head -30 || true
echo "--- encode mode in the sandbox"
flatpak run --filesystem=/tmp --env=PUSHMPC_VS_LOG_DIR=/tmp/vslog-flatpak io.mpv.Mpv -v /tmp/clip.mp4 --length=4 --no-audio --o=/tmp/fpout/out.mkv --of=matroska --ovc=ffv1 2>&1 | grep -iE 'config file|vapoursynth|pushmpc|\[vf\]|user filter|error' | head -30 || true
cat /tmp/vslog-flatpak/*.log 2>/dev/null | head -20 || true
n=$(grep -ho 'instance closed after [0-9]*' /tmp/vslog-flatpak/*.log 2>/dev/null | head -1 | grep -o '[0-9]*$')
echo "Flatpak mpv (vo=null, 3 s of 30 fps): ${n:-?} frames out of the plugin" | tee -a /tmp/versions.txt
rm -r ~/.var/app/io.mpv.Mpv/config/pushmpc
sh ~/.local/share/pushmpc/install.sh uninstall --keep-flatpak-mpv
snap > /tmp/after.txt
# the Flathub mpv was kept for the cache, so its own app folder (created on first run) is not compared
grep -v '\.var/app/io.mpv.Mpv/\(cache\|data\|\.local\|\.ld\.so\)' /tmp/after.txt > /tmp/after2.txt || true
grep -v '\.var/app/io.mpv.Mpv/\(cache\|data\|\.local\|\.ld\.so\)' /tmp/before.txt > /tmp/before2.txt || true
diff /tmp/before2.txt /tmp/after2.txt && echo "config and override restored byte for byte" | tee -a /tmp/versions.txt
{ echo '## linux-flatpak'; echo; echo '```'; cat /tmp/versions.txt; echo '```'; } >> "$GITHUB_STEP_SUMMARY"
grep -q 'portable: output YUV' /tmp/vslog-flatpak/*.log || { echo "::error::the plugin did not run inside the Flatpak mpv"; exit 1; }
grep -q 'portable: output YUV.*(x2)' /tmp/vslog-flatpak/*.log || { echo "::error::no x2 output"; exit 1; }
[ "${n:-0}" -ge 150 ] || { echo "::error::expected about 180 frames out (x2), got ${n:-none}"; exit 1; }
