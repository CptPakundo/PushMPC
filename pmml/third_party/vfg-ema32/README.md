# vfg-ema32

The FGXEMA32 weight reader and ONNX graph builder from Veyra-NRVideo v2.2.3
(`src/pipeline/VfgEma32OnnxBuilder.h` and `.cpp`, GPL-3.0-only). It reads the frame
generation weights that ship inside NVIDIA's video frame generation library (the file
is only read, never changed) and writes them out as in-memory ONNX graphs, which
pmml then runs on any ONNX Runtime execution provider.

`pushmpc.patch` holds every change against the upstream files:

- builds on Linux and macOS (a POSIX file mapping next to the Windows one), as C++17 and with NOMINMAX;
- the reader takes a filesystem path and has an in-memory parser (`parseFgxEma32Container`);
- the header declares the all-ONNX backbone and flow head builders;
- graph variants (`FgxBuildOptions`; the defaults build the upstream bytes): `tanhGelu`, GELU in standard ops for
  execution providers without the com.microsoft domain; `floatPlanes`, plane codes as float tensors rounded by the
  host (no UINT16 tensors or Round); `padChannels`, convolution inputs zero-padded to a multiple of 4 channels;
  `headProbe`, the flow head's intermediates as extra outputs; `gatherWarp`, the warps as GatherElements and bilinear
  weights instead of GridSample (execution providers without GridSample: MIGraphX); `fp32`, the backbone and flow
  head in float32 (devices without FP16 shaders); a one-node GELU probe graph for checks;
- `vfg_ema32_io.inc` (PushMPC's own, included at the end of the .cpp): the pack and merge graphs around the network
  (16-bit planes in and out, as upstream's preprocess and final merge shaders) and a Conv probe graph for checks.

Upstream SHA-256: `.h` 5c32a35cab1a3b9d5f4713e664cdaf38ac32633557159f7e5ebd6c8fb9111d98,
`.cpp` 6d1d8b841c4944860cc4ba4fa7c4073d982f4a59214db6a22c5bf9ad0663f060.
