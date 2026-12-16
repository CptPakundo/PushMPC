set -euo pipefail
d=~/pm-gpu-deps; mkdir -p "$d"
j() { python -c "import json,sys; v=json.load(open('$PINS')); [v:=v[k] for k in sys.argv[1:]]; print(v)" "$@"; }
for n in vulkanHeaders volk; do
  f="$d/$n.tar.gz"; [ -s "$f" ] || curl -fsSL --retry 3 -o "$f" "$(j $n url)"
  echo "$(j $n sha256)  $f" | sha256sum -c -
  mkdir -p "$d/$n" && tar -xzf "$f" -C "$d/$n" --strip-components=1
done
f="$d/glslang.zip"; [ -s "$f" ] || curl -fsSL --retry 3 -o "$f" "$(j glslang windows url)"
echo "$(j glslang windows sha256)  $f" | sha256sum -c -
python -m zipfile -e "$f" "$d/glslang"   # the runner image has no unzip since 2026-12-07
g=$(find "$d/glslang" -name glslangValidator.exe | head -1); [ -n "$g" ] || g=$(find "$d/glslang" -name glslang.exe | head -1)
echo "VKH=$(cygpath -m "$d/vulkanHeaders")" >> "$GITHUB_ENV"; echo "VOLK=$(cygpath -m "$d/volk")" >> "$GITHUB_ENV"; echo "GLSLANG=$(cygpath -m "$g")" >> "$GITHUB_ENV"
