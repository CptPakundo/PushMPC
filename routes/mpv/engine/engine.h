// The PushMPC engine module (pmeng.h) inside: one Backend per open instance.
//   CpuBackend    PushFPS's portable engine on the CPU (engines/portable), every OS; YUV 4:2:0 8 / 10 bit,
//                 planar or NV12 / P010. Also the engine behind the filter's copy fallback for hardware frames.
//   D3D11Backend  pushcore (Windows): the decoder's D3D11 texture goes straight into pushcore's ingress, the output is
//                 copied (GPU) into the filter's own texture, so pushcore's leases return at once. One warm pushcore per
//                 process (mpv rebuilds its filter graph on every seek).
//   AppleBackend  (macOS, libpushmpc_engine_apple.dylib next to this module, an engine module of its own) VideoToolbox frame interpolation / frame-rate
//                 conversion on software frames; Auto's first choice there.
//   VulkanHostBackend the portable GPU engine on its own device for software frames (macOS: MoltenVK, bundled).
//   NvlBackend    (Linux, libpushmpc_engine_nvl.so next to this module) NVIDIA's RTX VSR, RTX Video HDR and VFG (or
//                 NVIDIA optical flow) through CUDA and the Video Effects runtime on frames in host memory; Auto's first
//                 choice on an RTX card with NVIDIA's files installed.
//   MlBackend     (Linux, libpushmpc_engine_ml.so) PushFlow (RIFE) through pmml on the GPU; Auto measures it against the
//                 Vulkan engine and keeps the one that reaches the higher multiplier (RIFE on a tie).
//   VulkanBackend the portable GPU engine (engines/gpu) on the decoder's own Vulkan device: FFmpeg's Vulkan
//                 frames in and out with no copy through host memory (builds without its dependencies: open() fails
//                 with the reason and the filter uses its copy fallback through the CPU engine).
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include "pmeng.h"
#include "../../../logic/auto/portable_costs.h"

namespace pm { struct PortableAsk; }   // logic/auto/portable_k.h
namespace pmvs { struct PortableSettings; }   // routes/vapoursynth/src/platform.h

namespace pme {

using Options = std::map<std::string, std::string>;   // lower-case keys
Options ParseOptions(const char* text);
std::string Opt(const Options& o, const char* key, const std::string& def = std::string());
// The facts Auto plans a portable engine of this module from (portable_k.h DecidePortable): the settings, the player's
// display from the options (display_fs, pushmpc-native.lua: VRR by vrr_probe.h, 1 = full screen, no composition) and the
// engine's costs, measured only when the plan reads them (gpu: the GPU engine's budget), with the user's Auto preset.
// cpu_backend.cpp; every CPU and Vulkan backend calls it.
pm::PortableAsk DecideFacts(const pmvs::PortableSettings& s, const Options& o, double srcFps, double displayHz, int h, bool gpu, const std::function<pm::PortableCosts()>& costs);
// the Vulkan backends' costs from the GPU seed (SeedGpu); a failed trial plans with 1 ms each (unmeasured; Kodi and VLC plan with 0)
template <class Cal> pm::PortableCosts GpuCostsOr1(const Cal& c) { return { c.ok ? c.meMs : 1.0, c.ok ? c.genMs : 1.0 }; }

void Log(const std::string& line);   // PUSHMPC_ENGINE_LOG (a file) when set, else nothing

class ContentTap;   // content_tap.h

// an output for Peek: inside the module the structs of pmeng.h are whole, their size is set where they cross (pmeng_module.cpp)
inline pmeng_out_info OutOf(uint64_t source, uint32_t subframe, int multiplier, uint32_t generated) { return { 0, subframe, uint32_t(multiplier), generated, source }; }

class Backend {
public:
    virtual ~Backend() = default;
    // ContentDetect (content_tap.h): set by the module before the first Submit (null: not measured). Backends with frames
    // on the GPU record its cells themselves; frames in host memory are measured by the module. OnContent: the measured
    // class changed (Submit's thread, before the next Submit).
    ContentTap* content = nullptr;
    virtual void OnContent(int cls, bool cg, float conf) { (void)cls; (void)cg; (void)conf; }
    virtual int Submit(const pmeng_image& src, int64_t ptsUs, uint32_t flags) = 0;
    virtual int Peek(pmeng_out_info& info, uint32_t timeoutMs) = 0;
    virtual int Write(const pmeng_image& dst) = 0;
    virtual int Skip() = 0;
    virtual uint32_t Pending() = 0;
    virtual int Flush() = 0;
    virtual std::string Stats() = 0;
    virtual int Finish() { return PMENG_OK; }   // end of stream (engines that hold outputs back)
    virtual int Describe(pmeng_output& out) { (void)out; return 0; }   // pmeng.h describe: 0 = the open-time description stands
    std::string err;
};

// nullptr + why on failure
Backend* OpenCpu(const pmeng_stream& st, const Options& o, pmeng_output& out, std::string& why);
#ifdef PME_VULKAN
// software frames on the engine's own Vulkan device (MoltenVK on macOS): Auto's GPU choice for frames in host memory
Backend* OpenVulkanHost(const pmeng_stream& st, const Options& o, pmeng_output& out, std::string& why);
Backend* OpenVulkan(const pmeng_device& dev, const pmeng_stream& st, const Options& o, pmeng_output& out, std::string& why);
#endif
#ifdef PME_NVL
// Windows on Arm (RTX Spark): the CUDA / Video Effects engine for frames in host memory (nvl_pme_backend.cpp);
// explicitChoice = backend=nvidia (also upscaling alone), else Auto (only when it generates frames)
Backend* OpenNvl(const pmeng_stream& st, const Options& o, pmeng_output& out, bool explicitChoice, std::string& why);
#endif
#ifdef PME_ML
// PushFlow through pmml for frames in host memory (ml_pme_backend.cpp; Windows on Arm: the QNN EP on the Hexagon NPU or the
// Adreno GPU); explicitChoice = backend=ml (runs unmeasured too), else Auto (only with a measurement that fits)
Backend* OpenMl(const pmeng_stream& st, const Options& o, pmeng_output& out, bool explicitChoice, std::string& why);
#endif
#ifdef PME_SIDECAR
// a sidecar module (libpushmpc_engine_nvl.so, libpushmpc_engine_ml.so, libpushmpc_engine_apple.dylib): its one engine for frames in host memory, and a
// cheap check whether it would run here (pmeng_sidecar_probe)
Backend* OpenSidecar(const pmeng_stream& st, const Options& o, pmeng_output& out, std::string& why);
// hardware frames the sidecar takes itself (the NVIDIA engine: the decoder's CUDA frames, PMENG_MEM_CUDA)
Backend* OpenSidecarDevice(const pmeng_device& dev, const pmeng_stream& st, const Options& o, pmeng_output& out, std::string& why);
bool ProbeSidecar(const Options& o, std::string& why);
#endif
#ifdef _WIN32
Backend* OpenD3D11(const pmeng_device& dev, const pmeng_stream& st, const Options& o, pmeng_output& out, std::string& why);
#endif

} // namespace pme
