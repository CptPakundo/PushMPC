set -eu
python3 -m venv "$RUNNER_TEMP/g" && "$RUNNER_TEMP/g/bin/python" -m pip install --disable-pip-version-check -q -c scripts/ci/shared/python-pins.txt onnx numpy
"$RUNNER_TEMP/g/bin/python" -I pmml/scripts/make_graphs.py --out out/graphs >/dev/null
python3 -I pmml/scripts/fetch_runtime.py --pin scripts/ml-runtime-pin.json --platform win-arm64 --out "$RUNNER_TEMP/rt" --cache "$RUNNER_TEMP/dl" --flavors core --headers >/dev/null
cp -r "$RUNNER_TEMP/rt/ort/core/include" out/ort-include
ls out/graphs out/ort-include
