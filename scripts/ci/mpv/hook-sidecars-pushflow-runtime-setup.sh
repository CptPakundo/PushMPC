set -eu
t=/tmp/su; mkdir -p "$t/pmml/graphs" "$HOME/su-home"
cp integrations/linux/setup.sh integrations/linux/parts.sh "$t/"; sh app/components/build.sh "$t/pushmpc-components"; cp pmml/scripts/fetch_runtime.py scripts/ml-runtime-pin.json scripts/runtime-pins.json pmml/scripts/pmml-models.py "$t/pmml/"
cp /tmp/pmml-graphs/*.onnx "$t/pmml/graphs/"; cp build-engine/out/pmml_cli "$t/pmml/"
python3 packaging/parts.py "$t" linux "$(uname -m)" 0   # as make-tarball.sh packs a download: each part in its own folder
HOME=$HOME/su-home XDG_DATA_HOME= sh "$t/setup.sh" pmml | tee /tmp/pmml-setup.txt
p=$HOME/su-home/.local/share/pushmpc/pmml
ls "$p" "$p/eps" 2>/dev/null
for f in graphs/synth-yuv-f32.onnx pmml_cli eps/webgpu/ep.json ncnn-models/rife-v4.25-lite_ensembleFalse/flownet.param; do [ -e "$p/$f" ] || { echo "::error::the pmml runtime lacks $f"; exit 1; }; done
echo "PMML_RT=$p" >> "$GITHUB_ENV"
"$p/pmml_cli" list --runtime "$p" | tee /tmp/pmml-list.txt || true
