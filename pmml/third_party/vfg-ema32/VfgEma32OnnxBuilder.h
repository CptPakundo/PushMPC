// SPDX-License-Identifier: GPL-3.0-only
// Read-only FGXEMA32 weight reader and in-memory FP16 ONNX builder for
// AMD VFG DirectML (AMD-only 0x1002; never used on NVIDIA GPUs).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

namespace veyra::pipeline::amd_vfg_detail {

struct FgxTensor {
    std::vector<int64_t> dims;
    std::vector<uint16_t> fp16; // IEEE-754 half precision
};

struct FgxFlowGeometry {
    uint32_t srcW = 0, srcH = 0;
    uint32_t flowW = 0, flowH = 0;
    uint32_t padW = 0, padH = 0;
    uint32_t padL = 0, padR = 0, padT = 0, padB = 0;
};

FgxFlowGeometry computeFgxFlowGeometry(uint32_t srcW, uint32_t srcH, uint32_t targetShort);

// Reads the FGXEMA32 FP16 weight table in read-only mode directly from an
// untouched nvVFXVideoFrameGeneration.dll (never modifies the DLL on disk or
// in memory), skipping pre-packed CUTLASS duplicates (.__fgx_*) and unused
// unet.* tensors.
// PushMPC: a filesystem path (a std::wstring still converts), so the same code reads a .dll, a Linux .so or a
// table cache on every OS; parseFgxEma32Container is the parser on bytes already in memory (unit tests, caches).
bool loadFgxEma32Weights(const std::filesystem::path& dllOrContainerPath,
                         std::unordered_map<std::string, FgxTensor>& outWeights,
                         std::string& error);
bool parseFgxEma32Container(const uint8_t* base, size_t totalBytes,
                            std::unordered_map<std::string, FgxTensor>& outWeights,
                            std::string& error);

// PushMPC: the all-ONNX pair (monolithic backbone, opset 17 + com.microsoft; flow head with the FP32 GridSample warp,
// opset 17), defined upstream but not declared in its header.
bool buildFgxEma32BackboneOnnx(const std::unordered_map<std::string, FgxTensor>& weights,
                               uint32_t padH, uint32_t padW,
                               std::vector<uint8_t>& outBytes,
                               std::string& error);
bool buildFgxEma32FlowHeadOnnx(const std::unordered_map<std::string, FgxTensor>& weights,
                               uint32_t padH, uint32_t padW,
                               std::vector<uint8_t>& outBytes,
                               std::string& error);

// PushMPC: graph variants for execution providers that lack an op or a type. The defaults build upstream's bytes.
//   tanhGelu: GELU as 0.5 x (1 + tanh(0.79788456 (u + 0.044715 u^3))), u = clip(x, -10, 10), standard ops only (no
//             com.microsoft domain; the clip keeps u^3 inside FP16 and leaves tanh saturated exactly as without it)
struct FgxBuildOptions {
    bool tanhGelu = false;
    bool fp32 = false;   // float32 instead of float16: the backbone and flow head whole, the pack and merge graphs' network side
    bool floatPlanes = false;   // pack / merge: the 16-bit plane codes as float tensors, rounded by the host (EPs without
                                // UINT16 tensors or Round: TensorRT-RTX, WebGPU)
    bool padChannels = false;   // convolutions: input channels zero-padded to a multiple of 4 (WebGPU)
    bool headProbe = false;    // checks only: the flow head also outputs its intermediates (probe_*, FP16)
    bool gatherWarp = false;   // the warps (flow head, merge) as GatherElements + bilinear weights, no GridSample (MIGraphX)
};
bool buildFgxEma32BackboneOnnx(const std::unordered_map<std::string, FgxTensor>& weights,
                               uint32_t padH, uint32_t padW, const FgxBuildOptions& options,
                               std::vector<uint8_t>& outBytes,
                               std::string& error);
bool buildFgxEma32FlowHeadOnnx(const std::unordered_map<std::string, FgxTensor>& weights,
                               uint32_t padH, uint32_t padW, const FgxBuildOptions& options,
                               std::vector<uint8_t>& outBytes,
                               std::string& error);
bool buildFgxGeluProbeOnnx(const FgxBuildOptions& options, int64_t n, std::vector<uint8_t>& outBytes);

// PushMPC (vfg_ema32_io.inc): the graphs around the network for 16-bit planes (RGB, or YUV 4:2:0 when yuv).
//   pack:  a_*, b_* planes + colour [8] -> frame_a, frame_b [1,3,H,W] float RGB and imgs_pad [2,3,padH,padW]
bool buildFgxPackOnnx(const FgxFlowGeometry& geometry, bool yuv, const FgxBuildOptions& options, std::vector<uint8_t>& outBytes,
                      std::string& error);
//   merge: frame_a, frame_b + flow [1,8,padH,padW] + mask [1,4,padH,padW] + colour -> out_* planes
bool buildFgxMergeOnnx(const FgxFlowGeometry& geometry, bool yuv, const FgxBuildOptions& options, std::vector<uint8_t>& outBytes,
                       std::string& error);

// Pure-FP16 split flow head (no GridSample / no FP32 Cast) for 100% fused
// DirectML execution on AMD GPUs, paired with HLSL VfgAmdFlowMidWarp.hlsl.
bool buildFgxEma32FlowB0Onnx(const std::unordered_map<std::string, FgxTensor>& weights,
                             uint32_t padH, uint32_t padW,
                             std::vector<uint8_t>& outBytes,
                             std::string& error);

bool buildFgxEma32FlowB1Onnx(const std::unordered_map<std::string, FgxTensor>& weights,
                             uint32_t padH, uint32_t padW,
                             std::vector<uint8_t>& outBytes,
                             std::string& error);

// Hybrid backbone split into 9 pure-FP16 DirectML segments separated at the
// 8 7x7 window cross-attentions (executed by Flash-LDS HLSL VfgAmdWindowCrossAttn).
struct FgxHybridBackbonePlan {
    std::array<std::vector<uint8_t>, 9> segOnnx;
    uint32_t b4NW = 0, b5NW = 0;
    std::array<std::vector<uint32_t>, 2> b4MaskBits; // [0]=shift0, [1]=shift3; nW * 49 * 2 uint32
    std::array<std::vector<uint32_t>, 2> b5MaskBits;
    std::array<std::vector<uint16_t>, 4> b4CorFp16;  // [bi=0..3]; nW * 49 * 64 FP16
    std::array<std::vector<uint16_t>, 4> b5CorFp16;  // [bi=0..3]; nW * 49 * 128 FP16
};

bool buildFgxEma32HybridBackbone(const std::unordered_map<std::string, FgxTensor>& weights,
                                 uint32_t padH, uint32_t padW,
                                 FgxHybridBackbonePlan& outPlan,
                                 std::string& error);

} // namespace veyra::pipeline::amd_vfg_detail
