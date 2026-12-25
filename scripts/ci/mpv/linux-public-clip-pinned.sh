url=$(python3 -c "import json;print(json.load(open('routes/mpv/pins.json'))['clip']['url'])")
sha=$(python3 -c "import json;print(json.load(open('routes/mpv/pins.json'))['clip']['sha256'])")
mkdir -p "$RUNNER_TEMP/t"
curl -fsSL --retry 3 -o "$RUNNER_TEMP/clip.mp4" "$url" || { echo "::warning::clip download failed"; exit 0; }
got=$(sha256sum "$RUNNER_TEMP/clip.mp4" | cut -d' ' -f1 | tr a-f A-F)
echo "clip sha256 $got"
if [ "$sha" = TODO ]; then echo "::notice::clip not pinned yet (sha256 $got): not used"; exit 0; fi
[ "$got" = "$(echo "$sha" | tr a-f A-F)" ] || { echo "::error::clip SHA-256 mismatch: $got"; exit 1; }
cp "$RUNNER_TEMP/clip.mp4" "$RUNNER_TEMP/t/public.mp4"
