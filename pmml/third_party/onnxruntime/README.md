# onnxruntime

ONNX Runtime's C headers (Microsoft, MIT: `LICENSE`), unchanged but for their line ends: `onnxruntime_c_api.h` with what it
includes from the package `scripts/ml-runtime-pin.json` pins as `core`, and `dml_provider_factory.h` from the one it pins as
`directml`, since the core package does not carry it. `DirectML.h` comes with the Windows SDK.

Everything that links pmml is built with these, so no build can lose it by a forgotten argument. Nothing of ONNX Runtime is
linked: the library is loaded at run time. A new version is a new pin and one run of `scripts/pin-members.py`, which writes
these files and their hashes; `node schema/gen.js --check` is red while they differ.
