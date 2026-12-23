set -euo pipefail
t=$RUNNER_TEMP/bundle; h=$RUNNER_TEMP/home; mkdir -p "$t/pmml" "$h"
cp integrations/linux/setup.sh integrations/linux/parts.sh scripts/pins.json "$t/"; sh app/components/build.sh "$t/pushmpc-components"
cp pmml/scripts/fetch_runtime.py scripts/ml-runtime-pin.json "$t/pmml/"; python3 packaging/parts.py "$t" macos any 0
HOME=$h XDG_DATA_HOME='' PUSHMPC_NO_AUTOBENCH=1 sh "$t/setup.sh" pmml | tee "$RUNNER_TEMP/setup.txt"
rt="$h/Library/Application Support/PushMPC/pmml"
echo "RT=$rt" >> "$GITHUB_ENV"
ls -la "$rt" "$rt/ort/core" "$rt/content-model"
lib="$rt/ort/core/libonnxruntime.dylib"
test -f "$lib" || { echo "::error::setup.sh left no $lib"; exit 1; }
test -f "$rt/content-model/vision_model_fp16.onnx" || { echo "::error::setup.sh left no content model"; exit 1; }
want=$(uname -m); archs=$(lipo -archs "$lib")
echo "$archs" | grep -qw "$want" || { echo "::error::$lib is $archs, this Mac is $want"; exit 1; }
codesign -dv "$lib" 2>&1 | grep -E 'Authority|TeamIdentifier|Signature' || true
cat "$rt/fetched.json"
echo "::notice title=Mac runtime ($want)::$(jq -r '.platform + " ONNX Runtime " + .ort.core.version' "$rt/fetched.json"), content model $(stat -L -f %z "$rt/content-model/vision_model_fp16.onnx") bytes"
# a second run keeps what is there (no second download)
HOME=$h XDG_DATA_HOME='' PUSHMPC_NO_AUTOBENCH=1 sh "$t/setup.sh" pmml | tee "$RUNNER_TEMP/setup2.txt"
grep -q 'already installed' "$RUNNER_TEMP/setup2.txt" || { echo "::error::the second run fetched ONNX Runtime again"; exit 1; }
