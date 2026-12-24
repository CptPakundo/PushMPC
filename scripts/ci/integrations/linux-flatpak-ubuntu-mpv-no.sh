dpkg -s mpv | grep -E '^(Version|Depends)' | tee /tmp/versions.txt
mpv --no-config --vf=help | grep -q vapoursynth && echo "Ubuntu mpv: VapourSynth yes" | tee -a /tmp/versions.txt || echo "Ubuntu mpv: VapourSynth NO" | tee -a /tmp/versions.txt
curl -fsSL --retry 3 -o /tmp/clip.mp4 "$CLIP_URL"
