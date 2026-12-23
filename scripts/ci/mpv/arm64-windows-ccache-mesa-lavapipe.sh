pacman -S --needed --noconfirm mingw-w64-clang-aarch64-ccache >/dev/null 2>&1 && echo "ccache: $(ccache --version | head -1)" || echo "::notice::no ccache package for CLANGARM64: building without it"
url=$(python3 -c "import json; print(json.load(open('routes/mpv/ci/winarm64-pins.json'))['mesa']['url'])")
sha=$(python3 -c "import json; print(json.load(open('routes/mpv/ci/winarm64-pins.json'))['mesa']['sha256'])")
f="$(cygpath -u "$RUNNER_TEMP")/$(basename "$url")"
if curl -fsSL --retry 3 -o "$f" "$url" && [ "$(sha256sum "$f" | cut -d' ' -f1)" = "$sha" ]; then
  pacman -U --needed --noconfirm "$f" > /dev/null && echo "mesa: the pinned package $(basename "$url") (SHA-256 $sha)"
else
  echo "::warning::the pinned Mesa package is not available or differs (got $(sha256sum "$f" 2>/dev/null | cut -d' ' -f1)): MSYS2's current one (signature-checked by pacman)"
  pacman -S --needed --noconfirm mingw-w64-clang-aarch64-mesa > /dev/null
fi
pacman -Q mingw-w64-clang-aarch64-mesa
ls /clangarm64/share/vulkan/icd.d/
# lavapipe's ICD file with its library as an absolute path of this MSYS2 (the packaged file's path does not
# resolve here: run 45829558170 got VK_ERROR_INCOMPATIBLE_DRIVER); the steps below point the loader at it
src=$(ls /clangarm64/share/vulkan/icd.d/lvp_icd*.json 2>/dev/null | head -1)
[ -n "$src" ] || { echo "::error::the Mesa package has no lavapipe ICD (icd.d above)"; exit 1; }
cat "$src"
lib=/clangarm64/bin/vulkan_lvp.dll; [ -f "$lib" ] || lib=$(ls /clangarm64/bin/*lvp*.dll 2>/dev/null | head -1)
[ -n "$lib" ] && [ -f "$lib" ] || { echo "::error::lavapipe's library is not in /clangarm64/bin"; exit 1; }
R=$(cygpath -u "$RUNNER_TEMP")
sed -E "s#\"library_path\"[[:space:]]*:[[:space:]]*\"[^\"]*\"#\"library_path\": \"$(cygpath -m "$lib")\"#" "$src" > "$R/lvp_icd.json"
cat "$R/lvp_icd.json"
echo "LVP_ICD=$(cygpath -w "$R/lvp_icd.json")" >> "$(cygpath -u "$GITHUB_ENV")"
