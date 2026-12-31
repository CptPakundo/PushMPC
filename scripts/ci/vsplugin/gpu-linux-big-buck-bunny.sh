set -euo pipefail
c=~/.cache/pm-clips; mkdir -p "$c"
j() { python3 -c "import json,sys; v=json.load(open('$PINS')); [v:=v[k] for k in sys.argv[1:]]; print(v)" "$@"; }
# ffmpeg with libvmaf (Ubuntu's has none): BtbN's static GPL build, pinned by SHA-256
if [ ! -x "$c/ffmpeg/ffmpeg" ]; then
  curl -fsSL --retry 3 -o "$c/ffmpeg.tar.xz" "$(j ffmpegVmaf url)" && echo "$(j ffmpegVmaf sha256)  $c/ffmpeg.tar.xz" | sha256sum -c - \
    && mkdir -p "$c/ffmpeg" && tar -xJf "$c/ffmpeg.tar.xz" -C "$c/ffmpeg" --strip-components=2 --wildcards '*/bin/ffmpeg' || echo "::warning::static ffmpeg not fetched: no VMAF"
  rm -f "$c/ffmpeg.tar.xz"
fi
[ -x "$c/ffmpeg/ffmpeg" ] && "$c/ffmpeg/ffmpeg" -hide_banner -filters 2>/dev/null | grep -q libvmaf && echo "VMAF_FFMPEG=$c/ffmpeg/ffmpeg" >> "$GITHUB_ENV" || true
# Big Buck Bunny (Blender Foundation, CC-BY 3.0), the 60 fps render: 1.2 s at 720p from 1:40 (CG animation)
f="$c/bbb60.y4m"
[ -s "$f" ] || ffmpeg -hide_banner -loglevel error -ss 100 -i "http://distribution.bbb3d.renderfarming.net/video/mp4/bbb_sunflower_1080p_60fps_normal.mp4" -frames:v 72 -vf scale=1280:720 -pix_fmt yuv420p -an -f yuv4mpegpipe "$f" || { rm -f "$f"; echo "::warning::bbb not fetched"; }
ls -la "$c"
