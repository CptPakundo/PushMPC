# onnxruntime-directml

`dml_provider_factory.h` of ONNX Runtime's DirectML package (Microsoft.ML.OnnxRuntime.DirectML 1.24.4 on nuget.org, the
version `scripts/ml-runtime-pin.json` pins; MIT, `LICENSE`), unchanged but for its line ends. The core package, whose
headers pmml is built with, does not carry it. With it here every Windows build of pmml has DirectML; `DirectML.h` comes
with the Windows SDK. Nothing of ONNX Runtime is linked: it is loaded at run time.
