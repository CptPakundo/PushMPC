echo keepcache=True >> /etc/dnf/dnf.conf
dnf -y -q install mpv ffmpeg-free tar gzip findutils >/dev/null || dnf -y -q install mpv tar gzip findutils
rpm -q mpv libmpv 2>&1 | tee /tmp/versions.txt
if mpv --no-config --vf=help 2>/dev/null | grep -q vapoursynth; then echo "FEDORA_VS=1" >> "$GITHUB_ENV"; echo "Fedora mpv: VapourSynth yes" | tee -a /tmp/versions.txt
else echo "FEDORA_VS=0" >> "$GITHUB_ENV"; echo "Fedora mpv: VapourSynth NO" | tee -a /tmp/versions.txt; fi
curl -fsSL --retry 3 -o /tmp/clip.mp4 "$CLIP_URL"
