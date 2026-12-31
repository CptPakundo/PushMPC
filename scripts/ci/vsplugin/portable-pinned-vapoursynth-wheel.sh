set -euo pipefail
key=$([ "$RUNNER_OS" = macOS ] && echo macos || echo linux)
url=$(python -c "import json; print(json.load(open('scripts/vapoursynth-pin.json'))['portableCi']['$key']['url'])")
sha=$(python -c "import json; print(json.load(open('scripts/vapoursynth-pin.json'))['portableCi']['$key']['sha256'])")
case "$url$sha" in *TODO*)
  echo "::notice::scripts/vapoursynth-pin.json: portableCi.$key is not pinned yet (TODO): plugin build and vspipe tests skipped"
  echo "VS_PINNED=0" >> "$GITHUB_ENV"; exit 0 ;;
esac
whl="$RUNNER_TEMP/$(basename "$url")"
curl -fsSL --retry 3 -o "$whl" "$url"
got=$(python -c "import hashlib,sys; print(hashlib.sha256(open(sys.argv[1],'rb').read()).hexdigest().upper())" "$whl")
[ "$got" = "$(echo "$sha" | tr a-f A-F)" ] || { echo "::error::SHA-256 mismatch for $url: $got"; exit 1; }
python -m pip install --no-deps "$whl"
pkg=$(python -c "import os, vapoursynth; print(os.path.dirname(vapoursynth.__file__))")
echo "VapourSynth package: $pkg"; ls -la "$pkg" | head -30
mkdir -p routes/vapoursynth/third_party/vapoursynth
cp "$pkg"/include/VapourSynth4.h "$pkg"/include/VSHelper4.h routes/vapoursynth/third_party/vapoursynth/
cmake -S routes/vapoursynth -B build-portable -DCMAKE_BUILD_TYPE=Release
cmake --build build-portable --config Release --target pushmpc_vs --parallel "$(getconf _NPROCESSORS_ONLN)"
ls -la routes/vapoursynth/bin
plug=$(ls routes/vapoursynth/bin/pushmpc_vs.* | head -1)
vsp=$(command -v vspipe || true); [ -n "$vsp" ] || vsp="$pkg/vspipe"
echo "VS_PINNED=1" >> "$GITHUB_ENV"; echo "PUSHMPC_VS_PLUGIN=$PWD/$plug" >> "$GITHUB_ENV"; echo "VSPIPE=$vsp" >> "$GITHUB_ENV"
