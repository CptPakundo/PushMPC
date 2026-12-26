set -eu
python3 -I pmml/scripts/fetch_runtime.py --pin scripts/ml-runtime-pin.json --platform linux-x64 --out /tmp/pmml-rt --cache ~/pmml-dl --flavors core --ncnn --headers
python3 -m venv /tmp/g && /tmp/g/bin/python -m pip install --disable-pip-version-check -q -c scripts/ci/shared/python-pins.txt onnx numpy
/tmp/g/bin/python -I pmml/scripts/make_graphs.py --out /tmp/pmml-graphs
