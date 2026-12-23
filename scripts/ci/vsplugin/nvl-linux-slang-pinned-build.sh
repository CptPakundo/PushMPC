set -eux
url=$(python -c "import json; print(json.load(open('scripts/slang-pin.json'))['linux_x86_64']['url'])")
sha=$(python -c "import json; print(json.load(open('scripts/slang-pin.json'))['linux_x86_64']['sha256'])")
curl -fsSL --retry 3 -o "$RUNNER_TEMP/slang.tgz" "$url"
[ "$(sha256sum "$RUNNER_TEMP/slang.tgz" | cut -d' ' -f1 | tr a-f A-F)" = "$sha" ]
mkdir -p "$RUNNER_TEMP/slang" && tar -xzf "$RUNNER_TEMP/slang.tgz" -C "$RUNNER_TEMP/slang"
echo "SLANG_DIR=$RUNNER_TEMP/slang" >> "$GITHUB_ENV"
"$RUNNER_TEMP/slang/bin/slangc" -v || true
grep -nE "struct (RW)?ByteAddressBuffer" -A4 "$RUNNER_TEMP/slang/include/slang-cuda-prelude.h" | head -20
# provenance of the vendored HLSL: PushFPS's shot-change shader at the PushFPS layer's pinned tag (scripts/engine-pin.json
# pushfpsLayer) + the cut-guard shader patch (patches/nvidia-linux, made against the pinned tag: on a tag move that changes VfgShotChange.hlsl it is regenerated so that tag + patch = the vendored bytes). The engine
# (Veyra + patches/engine) carries the same shader with one atomic per wave instead of one per thread (same integer totals);
# the Linux copy keeps the per-thread form that this Slang/CUDA build was proven with.
tag=$(python -c "import json; print(json.load(open('scripts/engine-pin.json'))['pushfpsLayer']['tag'])")
repo=$(python -c "import json; print(json.load(open('scripts/engine-pin.json'))['pushfpsLayer']['repository'])")
up="$RUNNER_TEMP/upstream"; mkdir -p "$up/shaders"
for f in VfgShotChange.hlsl; do curl -fsSL --retry 3 -o "$up/shaders/$f" "https://raw.githubusercontent.com/$repo/$tag/shaders/$f"; done
patch=patches/nvidia-linux/cut-guard-shaders.patch
(cd "$up" && git init -q && git apply --include='shaders/VfgShotChange.hlsl' --include='shaders/VfgFourierMellin.hlsl' "$GITHUB_WORKSPACE/$patch")
for f in VfgShotChange.hlsl VfgFourierMellin.hlsl; do cmp "$up/shaders/$f" "engines/nvidia-linux/shaders/$f"; done
echo "vendored HLSL = PushFPS $tag + the cut-guard shader patch"
