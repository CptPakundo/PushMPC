set -eu
url=$(python3 -c "import json; print(json.load(open('engines/gpu/gpu-pins.json'))['vulkanHeaders']['url'])")
sha=$(python3 -c "import json; print(json.load(open('engines/gpu/gpu-pins.json'))['vulkanHeaders']['sha256'])")
curl -fsSL --retry 3 -o "$RUNNER_TEMP/vh.tgz" "$url"
echo "$sha  $RUNNER_TEMP/vh.tgz" | sha256sum -c -
mkdir -p "$RUNNER_TEMP/vh" && tar -xzf "$RUNNER_TEMP/vh.tgz" -C "$RUNNER_TEMP/vh" --strip-components=1
echo "PUSHMPC_VULKAN_HEADERS=$RUNNER_TEMP/vh" >> "$GITHUB_ENV"
