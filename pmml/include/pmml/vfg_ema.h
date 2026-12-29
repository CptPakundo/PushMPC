// SPDX-License-Identifier: GPL-3.0-or-later
// VFG-EMA: NVIDIA's frame generation network (the FGXEMA32 weights inside its video frame generation library) as
// ONNX graphs built in memory (third_party/vfg-ema32), so it runs on any ONNX Runtime execution provider.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace pmml {

struct VfgEmaWeights;   // the weight table, read once and shared

// path: the library (.dll / .so) or a folder with it; UTF-8
std::shared_ptr<const VfgEmaWeights> vfgEmaLoadWeights(const std::string& path, std::string* err);
// where the weights are (the first file that exists; empty: none): PMML_VFG_WEIGHTS; <runtimeDir>/models/fgxema32.table
// (the extracted table); NVIDIA's frame generation library where PushMPC's installers put it: Linux the nvidia-vfx
// install (scripts/nvidia-vfx-pin.json installDir: ~/.local/share/pushmpc/nvidia-vfx, or beside runtimeDir) +
// nvvfx/libs/libnvVFXVideoFrameGeneration.so; Windows runtime\nvidia-vfg\nvVFXVideoFrameGeneration.dll of the PushMPC
// install (%LOCALAPPDATA%\PushMPC, or beside runtimeDir). tried: the paths looked at, ";"-separated.
std::string vfgEmaFindWeights(const std::string& runtimeDir, std::string* tried = nullptr);
// the weight table's byte range inside a file that holds it (the FGXEMA32 header and its tensors, as the reader walks
// them): [*begin, *end)
bool vfgEmaTableExtent(const uint8_t* data, size_t bytes, size_t* begin, size_t* end, std::string* err);
// the table cache: only the table copied from src into out (FGXEMA32 in the 2.2.3 library: 186.6 MB of the 207.3 MB file,
// the rest is NVIDIA's code; the reader takes either);
// sha256Hex of the table bytes in *sha (written beside it as out + ".sha256")
bool vfgEmaExtractTable(const std::string& src, const std::string& out, std::string* sha, size_t* tableBytes, std::string* err);
size_t vfgEmaTensorCount(const VfgEmaWeights& w);
// the table's tensor names and shapes, sorted by name (no values): a synthetic table of the same layout lets the graph
// builders be checked anywhere, without NVIDIA's weights
std::vector<std::pair<std::string, std::vector<int64_t>>> vfgEmaLayout(const VfgEmaWeights& w);

// the network size for a picture: the short side scaled to targetShort (never enlarged), padded to 32, centred
struct VfgEmaGeometry {
    int srcW = 0, srcH = 0, flowW = 0, flowH = 0, padW = 0, padH = 0, padL = 0, padR = 0, padT = 0, padB = 0;
};
VfgEmaGeometry vfgEmaGeometry(int width, int height, int targetShort);

// the all-ONNX graph pair: "backbone" (imgs_pad -> 4 feature maps) and "flowhead" (+ timestep -> flow, mask)
bool vfgEmaBuild(const VfgEmaWeights& w, const std::string& graph, int padW, int padH, std::vector<uint8_t>* out, std::string* err);

std::string sha256Hex(const void* data, size_t bytes);

}  // namespace pmml

namespace pmml {

struct Backend;

// variants of the graphs for the execution providers that lack an op or a type (defaults: upstream's graphs)
struct VfgEmaBuildOptions {
    bool tanhGelu = false;     // GELU as the tanh formula of standard ops instead of com.microsoft FastGelu
    bool gatherWarp = false;   // the flow head's warp as Gather + bilinear weights instead of GridSample
    bool fp32 = false;         // the whole graph in float32 instead of float16 (devices without FP16 shaders; the probe
                               // takes it when WebGPU refuses FP16 with "requires f16")
    bool floatPlanes = false;  // pack / merge take and give the 16-bit plane codes as float (EPs without UINT16 tensors)
    bool padChannels = false;  // convolutions with more than 4 input channels: zero-padded to a multiple of 4 (decided by vfgEmaConvCheck on WebGPU)
    bool headProbe = false;    // checks only: the flow head also outputs its intermediates (VfgEmaFlowRunner::probes)
};
bool vfgEmaBuild(const VfgEmaWeights& w, const std::string& graph, int padW, int padH, const VfgEmaBuildOptions& opt, std::vector<uint8_t>* out,
                 std::string* err);

// one GELU node (as the backbone builds it) on the backend against the tanh formula in double precision, over x in
// [-200, 200] (FP16 inputs): the worst error, |y - ref| / max(1, |ref|)
bool vfgEmaGeluCheck(const std::string& runtimeDir, const Backend& b, bool tanhGelu, double* worst, std::string* err);

// the pack graph (planes -> frame_a, frame_b RGB float and the network input imgs_pad) for a picture size
bool vfgEmaBuildPack(int width, int height, int targetShort, bool yuv, const VfgEmaBuildOptions& opt, std::vector<uint8_t>* out, std::string* err);
// CPU reference of upstream's preprocess shader: two RGB float planar [3][h][w] frames -> imgs_pad [2][3][padH][padW]
void vfgEmaPackRef(const float* rgbA, const float* rgbB, const VfgEmaGeometry& g, float* imgsPad);
// the pack graph on a backend against the CPU references (pmml's colour conversion + vfgEmaPackRef) on a synthetic pair:
// PSNR (peak 1) of the RGB frames and of imgs_pad
bool vfgEmaPackCheck(const std::string& runtimeDir, const Backend& b, int width, int height, int targetShort, bool yuv, double* dbFrames, double* dbImgs,
                     std::string* err);

// the merge graph (frame_a, frame_b + flow + mask -> planes) for a picture size
bool vfgEmaBuildMerge(int width, int height, int targetShort, bool yuv, const VfgEmaBuildOptions& opt, std::vector<uint8_t>* out, std::string* err);
// CPU reference of upstream's final merge shader: frames RGB float planar [3][h][w], flow [8][padH][padW], mask
// [4][padH][padW] -> RGB float planar [3][h][w]
void vfgEmaMergeRef(const float* rgbA, const float* rgbB, const float* flow, const float* mask, const VfgEmaGeometry& g, float* rgbOut);
// the merge graph on a backend against the CPU reference (+ pmml's colour conversion) on synthetic frames, flow (some of it
// far past the border) and masks: PSNR of the output planes (peak: the code maximum)
bool vfgEmaMergeCheck(const std::string& runtimeDir, const Backend& b, int width, int height, int targetShort, bool yuv, double* db, std::string* err);

// the graph variant an execution provider runs (Auto's table; PMML_VFG_VARIANT overrides)
VfgEmaBuildOptions vfgEmaVariantFor(const Backend& b);
// a variant as text: "default" or a comma list of tanh-gelu, gather-warp, fp32, float-planes, pad-channels, head-probe
std::string vfgEmaVariantName(const VfgEmaBuildOptions& v);
VfgEmaBuildOptions vfgEmaVariantParse(const std::string& s);

// FP16 Conv (3x3, stride 1, 128 outputs, as the network builds it) on the backend for input channel counts that are not
// a multiple of 4 (135 = the flow head's first conv, 95, 7) against a double-precision reference on the same FP16 inputs
// and weights: the worst relative rms error over them (perCount: one value per count). WebGPU EP 0.5.0 on one adapter
// (RTX 5090, D3D12) gave wrong sums for the 135-channel conv unpadded (95 and 7 right); whether other EP versions or
// adapters do is what this check measures.
constexpr double kVfgConvLimit = 0.02;   // relative rms; FP16 rounding of the sums stays near 1e-3
bool vfgEmaConvCheck(const std::string& runtimeDir, const Backend& b, bool padChannels, double* worstRel, std::string* detail, std::string* err);
// the variant table with what this machine measures: on WebGPU padChannels is on only when vfgEmaConvCheck fails
// unpadded (and stays on when both fail: the correctness gate then rejects the candidate). note: what was measured.
// Measured once per process and backend. PMML_VFG_VARIANT overrides (no measurement).
VfgEmaBuildOptions vfgEmaVariantMeasured(const std::string& runtimeDir, const Backend& b, std::string* note);

// the pack / merge checks above with a given variant (the ones above use vfgEmaVariantFor)
bool vfgEmaPackCheck(const std::string& runtimeDir, const Backend& b, const VfgEmaBuildOptions& opt, int width, int height, int targetShort, bool yuv,
                     double* dbFrames, double* dbImgs, std::string* err);
bool vfgEmaMergeCheck(const std::string& runtimeDir, const Backend& b, const VfgEmaBuildOptions& opt, int width, int height, int targetShort, bool yuv,
                      double* db, std::string* err);

// The correctness gate: no backend is eligible for VFG-EMA before it passed this on the machine (pmml_cli probe runs it
// before any timing). On a small fixed pair (a texture moved 12 px right and 5 px down, network size 320x192, t = 0.5)
// the network in the backend's variant against the CPU EP running upstream's graphs (flow rms in px, mask rms in logits,
// every value finite), and the pack and merge graphs against their CPU references (320x180, YUV 4:2:0, PSNR).
// The 12-03 parity runs at 704x384: right backends 0.018 px total flow rms / 0.007 mask rms (WebGPU padded) and below; a
// wrong one 9.4 to 9.96 px / 1.5 to 1.7 (WebGPU unpadded); pack 79.7 dB and merge 88 dB on the CPU EP.
// The flow difference d = flow - CPU flow is split per warp and axis (warp k = channels 2k (x), 2k + 1 (y)): bias = the largest
// |mean| over the warps and axes (P722: opposite shifts in two warps do not cancel) and noise = rms of d minus its axis mean (over
// all warps, so a per-warp shift also counts in the noise: never looser than about per-warp means). A bias shifts every output pixel the same way, so its cost follows FULL-RES px
// (P703 / P711 ladders: a bias of unknown sign costs ~0.09 dB at 0.06 full-res px on anime, 0.13 dB in the worse direction;
// at equal full-res px vfg384 and vfg448 cost about the same); noise costs ~0.05 dB at 0.05 net px (anime clip). The gate pair has no
// source size, so the gate checks the bias at 1 full-res px per net px; the probe checks it again at the real scale
// (vfgEmaFullResPerNetPx: 1080/384 = 2.81 for vfg384 at 1080p, 5.63 at 2160p), so a backend can pass for 1080p and fail for 2160p.
// Mask: 0.1 logits costs <= 0.012 dB mean / 0.11 dB worst frame on every P711 arm (no split needed).
// IO: 60 dB costs ~0.04 dB on 39 dB content (independent rounding error); 70 dB is under review (WebGPU pack / merge dB not recorded).
constexpr double kVfgGateFlowBiasFullPx = 0.06, kVfgGateFlowNoise = 0.05, kVfgGateMaskRms = 0.1, kVfgGateIoDb = 60.0;
// bias (largest |mean| per warp and axis) / noise of a flow [channels][h][w] (warp k: x = channel 2k, y = 2k + 1) against a reference of the same size; NaN for a size
// mismatch, an empty tensor, an odd channel count or a non-finite value
void vfgEmaFlowSplit(const std::vector<float>& flow, const std::vector<float>& ref, int channels, double* bias, double* noise);
// full-res px per network px for a source size and tier (the larger axis scale; 1 when not scaled; 0 for an unknown tier)
double vfgEmaFullResPerNetPx(int width, int height, const std::string& tier);
// the gate's flow terms at a given scale (false for NaN)
bool vfgEmaGateFlowOk(double bias, double noise, double fullResPerNetPx);
struct VfgEmaGateResult {
    bool pass = false;
    double flowRms = -1, flowBias = -1, flowNoise = -1, maskRms = -1, framesDb = -1, imgsDb = -1, mergeDb = -1;   // flow: network px
    std::string reason;    // why it failed (empty when it passed)
    std::string summary;   // the numbers, for logs and the probe result
};
VfgEmaGateResult vfgEmaCorrectnessGate(const VfgEmaWeights& w, const std::string& runtimeDir, const Backend& b, const VfgEmaBuildOptions& opt);

// TEST ONLY (what end-to-end difference the gate limits allow): pmml_cli run --vfg-fbx / --vfg-fby / --vfg-fnoise / --vfg-mbias /
// --vfg-mnoise sets this; nothing else does (the players never set it, so their path is one null check). When set, the VFG-EMA
// interpolator's render hands it the flow head's flow [8][padH][padW] (warp k: x = channel 2k, y = 2k + 1, network pixels = the
// gate's unit) and mask [4][padH][padW] (softmax logits) as float before the merge, and writes back what it leaves in the tensor's
// own type. vfgEmaTestPerturbStats: the realized change (the written-back tensor read again, minus the original).
using VfgEmaTestPerturbFn = void (*)(std::vector<float>* flow, std::vector<float>* mask);
extern VfgEmaTestPerturbFn vfgEmaTestPerturb;
struct VfgEmaTestPerturbStats {
    double flowSq = 0, flowSum = 0, maskSq = 0, maskSum = 0;
    size_t flowN = 0, maskN = 0;
    int calls = 0;
};
extern VfgEmaTestPerturbStats vfgEmaTestPerturbStats;

// the network on one backend: setPair runs the backbone on the padded pair, flow the head for one t
class VfgEmaFlowRunner {
public:
    virtual ~VfgEmaFlowRunner() = default;
    static std::unique_ptr<VfgEmaFlowRunner> create(const VfgEmaWeights& w, const VfgEmaBuildOptions& opt, const std::string& runtimeDir, const Backend& b,
                                                    int padW, int padH, std::string* err);
    // imgsPad: [2][3][padH][padW], RGB 0..1
    virtual bool setPair(const float* imgsPad, std::string* err) = 0;
    // flow: [8][padH][padW] (4 pixel offsets x,y: prev and curr for the two warps), mask: [4][padH][padW] (softmax logits)
    virtual bool flow(float t, std::vector<float>* flow, std::vector<float>* mask, std::string* err) = 0;
    // checks: the backbone's outputs (as float) after setPair; and the head on given backbone outputs
    virtual void features(std::vector<std::pair<std::string, std::vector<float>>>* out) const = 0;
    virtual bool flowFrom(float t, const std::vector<std::pair<std::string, std::vector<float>>>& feats, std::vector<float>* flow, std::vector<float>* mask,
                          std::string* err) = 0;
    // with headProbe: the head's intermediates from the last flow / flowFrom run
    virtual void probes(std::vector<std::pair<std::string, std::vector<float>>>* out) const = 0;
    virtual std::string describe() const = 0;
    double backboneMs = 0, headMs = 0;
};

}  // namespace pmml
