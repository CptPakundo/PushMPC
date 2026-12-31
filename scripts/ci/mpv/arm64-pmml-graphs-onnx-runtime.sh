set -eu
python3 -m venv "$RUNNER_TEMP/g" && "$RUNNER_TEMP/g/bin/python" -m pip install --disable-pip-version-check -q -c scripts/ci/shared/python-pins.txt onnx numpy
"$RUNNER_TEMP/g/bin/python" -I pmml/scripts/make_graphs.py --out out/graphs >/dev/null
ls out/graphs
