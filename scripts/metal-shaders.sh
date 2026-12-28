#!/bin/sh
# metal-shaders.sh [out folder]: every shader of ours in Metal's language, as MoltenVK makes it on a Mac, without a Mac. For the day a shader changes; no gate: it fetches and compiles SPIRV-Cross (a minute).
# On a Linux with git, curl, python3 and a C++ compiler; from the pins of engines/gpu/gpu-pins.json: glslang, and the SPIRV-Cross that the pinned MoltenVK is built with. Red: a shader SPIRV-Cross refuses, or
# one with two resources in one place. It has no Metal compiler: green means the text is whole in that respect, not that a Mac takes it
# Which shaders: every .comp of the repository, once as it is and once for each "#ifdef NAME" in it, and the checked-in SPIR-V that comes from HLSL (engines/gpu/spv/grain_spv.h)
set -eu
root=$(cd "$(dirname "$0")/.." && pwd); mkdir -p "${1:-metal-shaders}"; out=$(cd "${1:-metal-shaders}" && pwd); tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT; cd "$tmp"
pin() { python3 -c "import json,sys; v=json.load(open(sys.argv[1])); [v:=v[k] for k in sys.argv[2:]]; print(v)" "$root/engines/gpu/gpu-pins.json" "$@"; }
curl -fsSL --retry 3 -o g.tgz "$(pin glslang linux url)"; echo "$(pin glslang linux sha256)  g.tgz" | sha256sum -c - >/dev/null; mkdir g; tar -xzf g.tgz -C g; glslang=$tmp/$(find g -path '*bin/glslang*' -type f | head -1)
rev=$(curl -fsSL --retry 3 "https://raw.githubusercontent.com/KhronosGroup/MoltenVK/$(pin moltenvk version)/ExternalRevisions/SPIRV-Cross_repo_revision" | tr -d '[:space:]')
git init -q sc; git -C sc fetch -q --depth 1 https://github.com/KhronosGroup/SPIRV-Cross "$rev"; git -C sc checkout -q FETCH_HEAD
for f in cross cfg parser cross_parsed_ir glsl msl; do c++ -std=c++17 -O1 -c "sc/spirv_$f.cpp" -o "$f.o" & done; c++ -std=c++17 -O1 -Isc -c "$root/tests/support/metal_shaders.cpp" -o main.o; wait; c++ -o to-metal ./*.o
mkdir spv; nis=$root/routes/vapoursynth/third_party
(cd "$root" && find . -name '*.comp' -not -path './build/*') | while read -r f; do for d in "" $(sed -n 's/^#ifdef \([A-Za-z0-9_]*\).*/\1/p' "$root/$f" | sort -u); do
    n=$(echo "${f#./}${d:+.$d}" | tr / -); (cd "$root/$(dirname "$f")" && "$glslang" -V --quiet --target-env vulkan1.2 "-I$nis/nis" "-I$nis/fidelityfx-fsr1" ${d:+"-D$d"} --vn "kSpv" -o "$tmp/spv/$n.h" "$(basename "$f")") || { echo "BAD $n: glslang"; touch bad; }
done; done
cp "$root/engines/gpu/spv/grain_spv.h" spv/
echo "SPIRV-Cross $rev, MoltenVK $(pin moltenvk version)"; ./to-metal "$out" spv/*.h || touch bad; [ ! -e bad ]
