set -euo pipefail
d=~/.cache/pm-gpu-deps; mkdir -p "$d"
j() { python3 -c "import json,sys; v=json.load(open('$PINS')); [v:=v[k] for k in sys.argv[1:]]; print(v)" "$@"; }
for n in vulkanHeaders volk; do
  url=$(j $n url); f="$d/$n.tar.gz"
  [ -s "$f" ] || curl -fsSL --retry 3 -o "$f" "$url"
  echo "$(j $n sha256)  $f" | sha256sum -c -
  mkdir -p "$d/$n" && tar -xzf "$f" -C "$d/$n" --strip-components=1
done
url=$(j glslang linux url); sha=$(j glslang linux sha256); f="$d/glslang.tar.gz"
[ -s "$f" ] || curl -fsSL --retry 3 -o "$f" "$url"
echo "$sha  $f" | sha256sum -c -
mkdir -p "$d/glslang" && tar -xzf "$f" -C "$d/glslang"
g=$(find "$d/glslang" -path "*bin/glslangValidator" | head -1); [ -n "$g" ] || g=$(find "$d/glslang" -path "*bin/glslang" | head -1); chmod +x "$g" || true; "$g" --version | head -1
echo "VKH=$d/vulkanHeaders" >> "$GITHUB_ENV"; echo "VOLK=$d/volk" >> "$GITHUB_ENV"; echo "GLSLANG=$g" >> "$GITHUB_ENV"
