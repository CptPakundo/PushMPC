// The CUDA engine of the Linux NVIDIA backend (nvl_engine.h).
#include "../../base/env.h"   // the one environment reader
#include "nvl_engine.h"
#include "nvl_os.h"
#include "../../platform/store/engine_costs.h"   // the one store
// HudSelfTestRun: the rule's golden sequence (engine/include on the include path: nvl.cmake; the other builds of this
// file go without the HUD Lock self-test)
#if __has_include("pushmpc/hud_lock_golden.h")
#include "pushmpc/hud_lock_golden.h"
#define NVL_HUD_GOLDEN 1
#endif
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

extern "C" const unsigned char nvl_kernels_fatbin[];
extern "C" const unsigned long nvl_kernels_fatbin_size;
#ifdef PMVS_NVL_HUD_EXACT
// nvl_hudlock.cu built with --fmad=false (nvl.cmake): the HUD Lock kernels with the rule's exact arithmetic
extern "C" const unsigned char nvl_hudlock_fatbin[];
#endif

namespace pmvs::nvl {

namespace {
CudaApi& Cuda() { static CudaApi api; return api; }
bool FileExists(const std::string& p) { return os::FileExists(p); }
std::string In(const std::string& dir, const char* file) { return dir + os::kSep + file; }
size_t Align(size_t v, size_t a) { return (v + a - 1) / a * a; }
// the VFX ImageEncodingMode of VideoSuperRes for RGB10A2 input/output (the wheel's nvvfx ImageEncoding enum)
constexpr unsigned kEncodingRgb10a2 = 1;

struct Ctx {   // push / pop the engine's context around every call (VapourSynth calls in on any thread)
    CudaApi& cu; bool ok;
    Ctx(CudaApi& c, CUcontext x) : cu(c), ok(c.cuCtxPushCurrent(x) == CUDA_SUCCESS) {}
    ~Ctx() { if (ok) { CUcontext p = nullptr; cu.cuCtxPopCurrent(&p); } }
};
// the module with the HUD Lock kernels: nvl_hudlock.fatbin (exact) when this build has it, else the kernels' module
// `kernels` (not owned; owned = false), else nvl_kernels.fatbin loaded anew (owned)
bool LoadHudModule(CudaApi& cu, CUmodule kernels, CUmodule& mod, bool& exact, bool& owned, std::string& why)
{
    mod = nullptr; exact = false; owned = false;
#ifdef PMVS_NVL_HUD_EXACT
    const CUresult r = cu.cuModuleLoadData(&mod, nvl_hudlock_fatbin);
    if (r == CUDA_SUCCESS) { exact = true; owned = true; return true; }
    mod = nullptr;
    why = "nvl_hudlock.fatbin: CUDA " + cu.Error(r) + "; ";
#endif
    if (kernels) { mod = kernels; return true; }
    const CUresult r2 = cu.cuModuleLoadData(&mod, nvl_kernels_fatbin);
    if (r2 != CUDA_SUCCESS) { mod = nullptr; why += "cuModuleLoadData (PushMPC kernels): CUDA " + cu.Error(r2); return false; }
    owned = true;
    return true;
}
}

GpuInfo ProbeGpu(int device, const std::string& runtimeDir)
{
    GpuInfo g;
    CudaApi& cu = Cuda();
    std::string why;
    if (device < 0) { const char* e = pm_env("PUSHMPC_CUDA_DEVICE"); device = e ? std::atoi(e) : 0; }
    g.device = device;
    g.runtimeDir = runtimeDir.empty() ? DefaultRuntimeDir() : runtimeDir;
    const std::string libs = VfxApi::LibDir(g.runtimeDir);
    g.runtime = FileExists(In(libs, os::kNames.core)) && FileExists(In(libs, os::kNames.image));
    if (!g.runtime) g.runtimeWhy = "the NVIDIA Video Effects runtime is not installed in " + g.runtimeDir + " (scripts/nvidia-vfx-fetch.sh)";
#if !defined(__x86_64__) && !defined(_M_X64) && !defined(_WIN32)
    g.runtime = false;   // NVIDIA ships no Linux aarch64 build of the runtime: never offered here
    g.runtimeWhy = "NVIDIA publishes no Linux aarch64 build of its Video Effects runtime (nvidia-vfx: Linux x86-64, Windows x64 and ARM64 only)";
#endif
    if (!cu.Load(why)) { g.why = why; return g; }
    CUresult r = cu.cuInit(0);
    if (r != CUDA_SUCCESS) { g.why = "cuInit: " + cu.Error(r); return g; }
    cu.cuDriverGetVersion(&g.driverVersion);
    int count = 0;
    if (cu.cuDeviceGetCount(&count) != CUDA_SUCCESS || count <= 0) { g.why = "no CUDA device"; return g; }
    if (device >= count) { g.why = "CUDA device " + std::to_string(device) + " does not exist (" + std::to_string(count) + " present)"; return g; }
    CUdevice d = 0;
    if (cu.cuDeviceGet(&d, device) != CUDA_SUCCESS) { g.why = "cuDeviceGet failed"; return g; }
    char name[256] = {};
    cu.cuDeviceGetName(name, sizeof(name) - 1, d);
    g.name = name;
    cu.cuDeviceGetAttribute(&g.major, CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MAJOR, d);
    cu.cuDeviceGetAttribute(&g.minor, CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MINOR, d);
    cu.cuDeviceTotalMem(&g.memBytes, d);
    g.driver = true;
    g.arch = ArchOf(g.major, g.minor, g.name);
    g.caps.family = g.arch.family;
    const bool rt = g.runtime, rtx = pm::Rtx(g.arch.family);   // RTX VSR, RTX Video HDR, NVOFA: Turing RTX and newer
    g.caps.vsr = rt && rtx && FileExists(In(libs, os::kNames.vsr));
    g.caps.hdr = rt && rtx && FileExists(In(libs, os::kNames.hdr));
    { std::string ofWhy; g.caps.nvof = rtx && OpticalFlow::LibraryPresent(ofWhy); }
    const bool vfgFile = rt && FileExists(In(libs, os::kNames.vfg));
    if (!vfgFile) g.caps.vfgWhy = rt ? "the VFG library is missing from the runtime" : g.runtimeWhy;
    else if (g.arch.vfg == pm::gpu::kVfgNative) g.caps.vfg = true;
    else if (g.arch.vfg == pm::gpu::kVfgPort) g.caps.vfgWhy = "RTX 30: the VFG compatibility self-test has not passed yet";
    else g.caps.vfgWhy = std::string(g.arch.label) + " has no VFG (NVIDIA ships it for SM89 and newer only)";
    return g;
}

Engine::~Engine()
{
    if (!m_cu || !m_ctx) return;
    {
        Ctx c(*m_cu, m_ctx);
        if (m_stream) m_cu->cuStreamSynchronize(m_stream);
        for (void* e : { m_vfg, m_hdr, m_vsrNext, m_vsr }) if (e) m_vfx.DestroyEffect(e);
        for (Image* im : { &m_packed, &m_vsrVia, &m_vsrOut, &m_hdrOut, &m_enh[0], &m_enh[1], &m_vfgOut }) FreeImage(*im);
        for (auto& p : m_srcPlane) if (p) m_cu->cuMemFree(p);
        for (auto& p : m_yuv) if (p) m_cu->cuMemFree(p);
        if (m_linear) m_cu->cuMemFree(m_linear);
        for (auto& u : m_up) { if (u.host) m_cu->cuMemFreeHost(u.host); if (u.done) m_cu->cuEventDestroy(u.done); }
        for (auto& s : m_slots) { if (s.host) m_cu->cuMemFreeHost(s.host); if (s.done) m_cu->cuEventDestroy(s.done); for (auto d : s.dev) if (d) m_cu->cuMemFree(d); }
        for (auto& p : m_devIn) if (p) m_cu->cuMemFree(p);
        m_guard.Close();
        m_of.Close();
        EndFilm();
        for (auto& [e, s] : m_spans) for (CUevent x : { s.from, s.to }) if (x) m_cu->cuEventDestroy(x);
        m_hud.Free();
        if (m_hudModule) m_cu->cuModuleUnload(m_hudModule);
        if (m_module) m_cu->cuModuleUnload(m_module);
        if (m_stream) m_cu->cuStreamDestroy(m_stream);
    }
    m_ampere.Restore();   // after the VFG effect is gone
    m_cu->cuDevicePrimaryCtxRelease(m_gpu.device);
}

bool Engine::Cu(CUresult r, const char* what, std::string& err)
{
    if (r == CUDA_SUCCESS) return true;
    err = std::string(what) + ": CUDA " + m_cu->Error(r);
    return false;
}
bool Engine::Cv(NvCV_Status s, const char* what, std::string& err)
{
    if (s == NVCV_SUCCESS) return true;
    err = std::string(what) + ": " + m_vfx.Error(s);
    return false;
}

bool Engine::MakeImage(Image& im, int w, int h, bool tenBit, std::string& err)
{
    im.w = w; im.h = h; im.tenBit = tenBit;
    if (!Cu(m_cu->cuMemAllocPitch(&im.ptr, &im.pitch, size_t(w) * 4, size_t(h), 4), "cuMemAllocPitch", err)) return false;
    const int pf = tenBit ? NVCV_RGB10A2 : NVCV_RGBA, ct = tenBit ? NVCV_P32 : NVCV_U8;
    // descriptor storage from the SDK, its own tiny pixel allocation released, then pointed at our buffer (PushFPS)
    if (!Cv(m_vfx.ImageCreate(1, 1, pf, ct, NVCV_CHUNKY, NVCV_GPU, 1, &im.desc), "NvCVImage_Create", err)) return false;
    m_vfx.ImageDealloc(im.desc);
    return Cv(m_vfx.ImageInit(im.desc, unsigned(w), unsigned(h), int(im.pitch), reinterpret_cast<void*>(im.ptr), pf, ct, NVCV_CHUNKY, NVCV_GPU), "NvCVImage_Init", err);
}
void Engine::FreeImage(Image& im)
{
    if (im.desc) { m_vfx.ImageDestroy(im.desc); im.desc = nullptr; }
    if (im.ptr) { m_cu->cuMemFree(im.ptr); im.ptr = 0; }
}

bool Engine::Launch(CUfunction f, unsigned gx, unsigned gy, void** args, std::string& err)
{
    return Cu(m_cu->cuLaunchKernel(f, (gx + 15) / 16, (gy + 15) / 16, 1, 16, 16, 1, 0, m_stream, args, nullptr), "cuLaunchKernel", err);
}

bool Engine::Open(const GpuInfo& gpu, const EngineConfig& cfg, std::string& err)
{
    m_gpu = gpu; m_cfg = cfg; m_cu = &Cuda();
    const Plan& p = cfg.plan;
    if (!gpu.driver) { err = gpu.why; return false; }
    if (!m_vfx.Load(gpu.runtimeDir, err)) return false;
    CUdevice dev = 0;
    if (!Cu(m_cu->cuDeviceGet(&dev, gpu.device), "cuDeviceGet", err) || !Cu(m_cu->cuDevicePrimaryCtxRetain(&m_ctx, dev), "cuDevicePrimaryCtxRetain", err)) { m_ctx = nullptr; return false; }
    Ctx c(*m_cu, m_ctx);
    if (!c.ok) { err = "cuCtxPushCurrent failed"; return false; }
    if (!Cu(m_cu->cuStreamCreate(&m_stream, CU_STREAM_DEFAULT), "cuStreamCreate", err)) return false;   // blocking: see nvl_engine.h
    if (!Cu(m_cu->cuModuleLoadData(&m_module, nvl_kernels_fatbin), "cuModuleLoadData (PushMPC kernels)", err)
        || !Cu(m_cu->cuModuleGetFunction(&m_toPacked8, m_module, "nvl_yuv8_to_packed"), "nvl_yuv8_to_packed", err)
        || !Cu(m_cu->cuModuleGetFunction(&m_toPacked16, m_module, "nvl_yuv16_to_packed"), "nvl_yuv16_to_packed", err)
        || !Cu(m_cu->cuModuleGetFunction(&m_toYuv, m_module, "nvl_packed_to_yuv420"), "nvl_packed_to_yuv420", err)) return false;
    // the decoder's CUDA frames (optional: a fatbin without these kernels keeps the copy route)
    if (m_cu->cuModuleGetFunction(&m_toSemiPacked, m_module, "nvl_semi_to_packed") != CUDA_SUCCESS) m_toSemiPacked = nullptr;
    if (m_cu->cuModuleGetFunction(&m_toSemiOut, m_module, "nvl_planar_to_semi") != CUDA_SUCCESS) m_toSemiOut = nullptr;
    if (cfg.deviceOut && (!m_toSemiOut || !m_cu->cuMemcpy3DPeer)) { err = "the decoder's CUDA frames cannot be written here (kernel or driver function missing)"; return false; }

    // formats: VSR takes RGBA8 (RGB10A2 with ImageEncodingMode for an HDR source); TrueHDR RGBA8 -> RGB10A2 PQ BT.2020;
    // VFG either. A 10-bit SDR source keeps 10 bits when no VSR / HDR stage needs 8.
    const bool vsr = p.vsr, hdr = p.hdr && !cfg.srcHdr;
    m_packedTenBit = cfg.srcHdr || (cfg.bits > 8 && !vsr && !hdr);
    m_enhTenBit = cfg.srcHdr || hdr || (cfg.bits > 8 && !vsr);
    m_outBits = m_enhTenBit ? 10 : 8;
    m_outHdr = cfg.srcHdr || hdr;
    m_as = cfg.as.value_or(pm::HandedOut(pm::YuvColour::kBt709, pm::YuvColour::kLimited, m_outHdr));
    const int ow = vsr ? p.outW : cfg.srcW, oh = vsr ? p.outH : cfg.srcH;

    // device buffers
    const int cw = (cfg.srcW + 1) / 2, ch = (cfg.srcH + 1) / 2, bps = cfg.bits > 8 ? 2 : 1;
    const int pw[3] = { cfg.srcW, cw, cw }, ph[3] = { cfg.srcH, ch, ch };
    for (int i = 0; i < 3; ++i) {
        if (!Cu(m_cu->cuMemAllocPitch(&m_srcPlane[i], &m_srcPitch[i], size_t(pw[i]) * bps, size_t(ph[i]), 4), "cuMemAllocPitch (source)", err)) return false;
        m_upPitch[i] = Align(size_t(pw[i]) * bps, 64); m_upPlaneBytes[i] = m_upPitch[i] * size_t(ph[i]);
    }
    for (auto& u : m_up) {
        if (!Cu(m_cu->cuMemHostAlloc(&u.host, m_upPlaneBytes[0] + m_upPlaneBytes[1] + m_upPlaneBytes[2], CU_MEMHOSTALLOC_PORTABLE), "cuMemHostAlloc (upload)", err)
            || !Cu(m_cu->cuEventCreate(&u.done, CU_EVENT_DISABLE_TIMING), "cuEventCreate", err)) return false;
    }
    if (!MakeImage(m_packed, cfg.srcW, cfg.srcH, m_packedTenBit, err)) return false;
    if (vsr && !MakeImage(m_vsrOut, ow, oh, m_packedTenBit, err)) return false;
    for (auto& e : m_enh) if (!MakeImage(e, ow, oh, m_enhTenBit, err)) return false;
    const int ocw = (ow + 1) / 2, och = (oh + 1) / 2, obps = m_outBits > 8 ? 2 : 1;
    const int opw[3] = { ow, ocw, ocw }, oph[3] = { oh, och, och };
    for (int i = 0; i < 3; ++i)
        if (!Cu(m_cu->cuMemAllocPitch(&m_yuv[i], &m_yuvPitch[i], size_t(opw[i]) * obps, size_t(oph[i]), 4), "cuMemAllocPitch (output)", err)) return false;
    const int nslots = cfg.slots > 0 ? cfg.slots : std::min(18, 2 * std::max(1, p.k) + 2);
    m_slots.resize(size_t(nslots));
    for (auto& s : m_slots) {
        if (cfg.deviceOut) {   // NV12 / P010 in device memory, copied into the caller's CUDA frame by CopyOut
            if (!Cu(m_cu->cuMemAllocPitch(&s.dev[0], &s.devPitch[0], size_t(ow) * obps, size_t(oh), 4), "cuMemAllocPitch (device output)", err)
                || !Cu(m_cu->cuMemAllocPitch(&s.dev[1], &s.devPitch[1], size_t(ocw) * 2 * obps, size_t(och), 4), "cuMemAllocPitch (device output)", err)
                || !Cu(m_cu->cuEventCreate(&s.done, CU_EVENT_DISABLE_TIMING), "cuEventCreate", err)) return false;
            continue;
        }
        size_t total = 0;
        for (int i = 0; i < 3; ++i) { s.pitch[i] = Align(size_t(opw[i]) * obps, 64); total += s.pitch[i] * size_t(oph[i]); }
        if (!Cu(m_cu->cuMemHostAlloc(&s.host, total, CU_MEMHOSTALLOC_PORTABLE), "cuMemHostAlloc (readback)", err)
            || !Cu(m_cu->cuEventCreate(&s.done, CU_EVENT_DISABLE_TIMING), "cuEventCreate", err)) return false;
        uint8_t* q = static_cast<uint8_t*>(s.host);
        for (int i = 0; i < 3; ++i) { s.planes[i] = q; q += s.pitch[i] * size_t(oph[i]); }
    }

    std::string what;
    // RTX VSR
    if (vsr && !OpenSr(what, err)) return false;
    // RTX Video HDR
    if (hdr) {
        // RGBA8 (VSR's output, or the converted source) -> RGB10A2 PQ BT.2020 into its own fixed buffer
        const Image& in = vsr ? m_vsrOut : m_packed;
        if (!MakeImage(m_hdrOut, ow, oh, true, err)) return false;
        if (!Cv(m_vfx.CreateEffect(sel::kTrueHdr, &m_hdr), "NvVFX_CreateEffect(TrueHDR)", err)
            || !Cv(m_vfx.SetImage(m_hdr, sel::kSrc0, in.desc), "TrueHDR SrcImage0", err)
            || !Cv(m_vfx.SetImage(m_hdr, sel::kDst0, m_hdrOut.desc), "TrueHDR DstImage0", err)
            || !Cv(m_vfx.SetCudaStream(m_hdr, sel::kStream, m_stream), "TrueHDR CudaStream", err)
            || !Cv(m_vfx.SetU32(m_hdr, sel::kContrast, 100), "TrueHDR Contrast", err) || !Cv(m_vfx.SetU32(m_hdr, sel::kSaturation, 100), "TrueHDR Saturation", err)
            || !Cv(m_vfx.SetU32(m_hdr, sel::kMiddleGray, 50), "TrueHDR MiddleGray", err)
            || !Cv(m_vfx.SetU32(m_hdr, sel::kLuminance, unsigned(std::clamp(cfg.hdrPeak, 400.f, 2000.f))), "TrueHDR Luminance", err)
            || !Cv(m_vfx.SetU32(m_hdr, sel::kDebandOff, 0), "TrueHDR DebandingOff", err)
            || !Cv(m_vfx.LoadEffect(m_hdr), "NvVFX_Load(TrueHDR)", err)) return false;
        what += "RTX Video HDR peak " + std::to_string(int(cfg.hdrPeak)) + " cd/m2; ";
    }
    // frame generation: VFG (Ampere: the compatibility first, before the library loads its kernels), or NVIDIA optical
    // flow + our warp (the fast tier on GPUs without VFG)
    if (p.k >= 2) {
        if (!MakeImage(m_vfgOut, ow, oh, m_enhTenBit, err)) return false;
    }
    if (p.k >= 2 && !p.nvof) {
        const std::string vfgPath = In(VfxApi::LibDir(gpu.runtimeDir), os::kNames.vfg);
        m_vfgLib = m_vfx.Open(os::kNames.vfg, err);
        if (!m_vfgLib) return false;
        if (cfg.ampere && !m_ampere.Install(m_vfgLib, vfgPath, m_cu->lib, gpu.device, err)) { err = "RTX 30 VFG compatibility: " + err; return false; }
        if (!Cv(m_vfx.CreateEffect(sel::kVfg, &m_vfg), "NvVFX_CreateEffect(VideoFrameGeneration)", err)
            || !Cv(m_vfx.SetCudaStream(m_vfg, sel::kStream, m_stream), "VFG CudaStream", err)
            || !Cv(m_vfx.SetU32(m_vfg, sel::kInW, unsigned(ow)), "VFG InputWidth", err) || !Cv(m_vfx.SetU32(m_vfg, sel::kInH, unsigned(oh)), "VFG InputHeight", err)
            || !Cv(m_vfx.SetU32(m_vfg, sel::kMode, unsigned(std::clamp(p.vfgQuality, 0, 2))), "VFG Mode", err)
            || !Cv(m_vfx.SetU32(m_vfg, sel::kAutoShot, 0), "VFG AutomaticShotChangeDetectionEnabled", err)   // PushMPC's cut guard decides
            || !Cv(m_vfx.SetImage(m_vfg, sel::kSrc0, m_enh[0].desc), "VFG SrcImage0", err) || !Cv(m_vfx.SetImage(m_vfg, sel::kSrc1, m_enh[1].desc), "VFG SrcImage1", err)
            || !Cv(m_vfx.LoadEffect(m_vfg), "NvVFX_Load(VideoFrameGeneration)", err)
            || !Cv(m_vfx.SetImage(m_vfg, sel::kDst0, m_vfgOut.desc), "VFG DstImage0", err)
            || !Cv(m_vfx.SetU32(m_vfg, sel::kMultiplier, p.k > sel::kIndexedMax ? 0u : unsigned(p.k)), "VFG FrameMultiplier", err)) return false;
        what += "VFG " + std::string(p.vfgQuality >= 2 ? "High" : p.vfgQuality <= 0 ? "Low" : "Medium") + " x" + std::to_string(p.k) + (cfg.ampere ? " (RTX 30 compatibility)" : "") + "; ";
    }
    if (p.k >= 2 && p.nvof) {
        std::string ferr;
        if (!Cu(m_cu->cuModuleGetFunction(&m_toGray, m_module, "nvl_luma_to_gray8"), "nvl_luma_to_gray8", err)
            || !Cu(m_cu->cuModuleGetFunction(&m_warp, m_module, "nvl_warp"), "nvl_warp", err)) return false;
        if (m_of.Open(*m_cu, m_ctx, m_stream, uint32_t(cfg.srcW), uint32_t(cfg.srcH), ferr)) {
            what += "optical flow + warp x" + std::to_string(p.k) + " (NVOFA grid " + std::to_string(m_of.Grid()) + "); ";
        } else { err = ferr; return false; }
    }
    if (p.k >= 2) {
        // the cut guard: Windows' HLSL on the GPU when built (PUSHMPC_CUT_GUARD=cpu keeps the CPU port)
        const char* mode = pm_env("PUSHMPC_CUT_GUARD");
        std::string gerr;
        if (mode && !std::strcmp(mode, "cpu")) what += "cut guard: CPU (PUSHMPC_CUT_GUARD=cpu); ";
        else if (m_guard.Open(*m_cu, m_stream, uint32_t(ow), uint32_t(oh), m_enhTenBit, gerr)) what += std::string("cut guard: GPU (PushMPC's HLSL via Slang") + (m_of.Ready() ? ", with optical flow" : "") + "); ";
        else what += "cut guard: CPU (" + gerr + "); ";
    }
    // HUD Lock (frame generation only): on the enhanced frames (output size, packed R'G'B'; PQ when the output is HDR)
    m_hudWhy.clear();
    if (p.k >= 2 && (p.hudLock != hud::kOff || pm::areas::Any(p.areas.boxes))) {
        CUmodule mod = nullptr; bool exact = false, owned = false;
        std::string herr;
        if (LoadHudModule(*m_cu, m_module, mod, exact, owned, herr)) {
            if (owned) m_hudModule = mod;
            if (!m_hud.Init(*m_cu, m_stream, mod, exact, p.hudLock, p.areas.boxes, ow, oh, m_enhTenBit, m_outHdr ? 2u : 0u, herr)) m_hudWhy = herr;
            else if (p.hudLock != hud::kOff)
                what += std::string("HUD Lock ") + HudModeName(p.hudLock) + (exact ? "" : " (kernels with nvcc's contraction: nvl_hudlock.fatbin not in this build)") + "; ";
        } else m_hudWhy = herr;
        if (!m_hudWhy.empty()) what += "HUD Lock off (" + m_hudWhy + "); ";
    }
    m_hudPending = false; m_hudReset = true;
    unsigned version = 0;
    m_vfx.GetVersion(&version);
    char b[160];
    snprintf(b, sizeof(b), "VFX SDK 0x%08X on %s (SM %d.%d, driver %d.%d); output %s %d-bit %dx%d; %d readback slots", version, gpu.name.c_str(), gpu.major, gpu.minor,
             gpu.driverVersion / 1000, (gpu.driverVersion % 1000) / 10, m_outHdr ? "PQ BT.2020" : "BT.709", m_outBits, ow, oh, nslots);
    m_desc = what + b;
    m_open = true;
    return true;
}

bool Engine::MakeVsr(void*& effect, const Image& in, const Image& out, std::string& err)
{
    if (!Cv(m_vfx.CreateEffect(sel::kVsr, &effect), "NvVFX_CreateEffect(VideoSuperRes)", err)
        || !Cv(m_vfx.SetImage(effect, sel::kSrc0, in.desc), "VideoSuperRes SrcImage0", err)
        || !Cv(m_vfx.SetImage(effect, sel::kDst0, out.desc), "VideoSuperRes DstImage0", err)
        || !Cv(m_vfx.SetCudaStream(effect, sel::kStream, m_stream), "VideoSuperRes CudaStream", err)
        || !Cv(m_vfx.SetU32(effect, sel::kQuality, unsigned(m_cfg.plan.vsrQuality)), "VideoSuperRes QualityLevel", err)) return false;
    if (m_packedTenBit && !Cv(m_vfx.SetU32(effect, sel::kEncoding, kEncodingRgb10a2), "VideoSuperRes ImageEncodingMode (RGB10A2)", err)) return false;
    return Cv(m_vfx.LoadEffect(effect), "NvVFX_Load(VideoSuperRes)", err);
}

bool Engine::OpenSr(std::string& what, std::string& err)
{
    Plan& p = m_cfg.plan;
    const auto size = [](const Image& i) { return std::to_string(i.w) + "x" + std::to_string(i.h); };
    if (p.way != pm::SrWay::Once) {
        std::string why;
        bool ok = MakeImage(m_vsrVia, int(p.via.w), int(p.via.h), m_packedTenBit, why) && MakeVsr(m_vsr, m_packed, m_vsrVia, why);
        if (ok && p.way == pm::SrWay::TwoSteps) ok = MakeVsr(m_vsrNext, m_vsrVia, m_vsrOut, why);
        else if (ok) {
            const std::vector<float> table = LinearTable(m_packedTenBit, m_cfg.srcHdr);
            ok = Cu(m_cu->cuModuleGetFunction(&m_shrink, m_module, "nvl_shrink"), "nvl_shrink", why) && Cu(m_cu->cuMemAlloc(&m_linear, table.size() * sizeof(float)), "cuMemAlloc (supersampling)", why)
                && Cu(m_cu->cuMemcpyHtoDAsync(m_linear, table.data(), table.size() * sizeof(float), m_stream), "cuMemcpyHtoDAsync (supersampling)", why) && Cu(m_cu->cuStreamSynchronize(m_stream), "cuStreamSynchronize", why);
        }
        if (!ok) {   // the same start without it, as the core does (too little memory, a size the driver refuses)
            for (void** e : { &m_vsrNext, &m_vsr }) if (*e) { m_vfx.DestroyEffect(*e); *e = nullptr; }
            FreeImage(m_vsrVia);
            what += pm::stored::Bytes(std::wstring(pm::SrWayName(p.way))) + " did not start (" + why + "): the same start without it; ";
            p.way = pm::SrWay::Once; p.via = {};
        }
    }
    if (p.way == pm::SrWay::Once && !MakeVsr(m_vsr, m_packed, m_vsrOut, err)) return false;
    what += "RTX VSR quality " + std::to_string(p.vsrQuality) + " " + size(m_packed) + " -> " + (p.way == pm::SrWay::Once ? std::string() : size(m_vsrVia) + " -> ") + size(m_vsrOut) + (m_packedTenBit ? " (RGB10A2)" : "") + "; ";
    return true;
}

bool Engine::RunSr(std::string& err)
{
    if (!Cv(m_vfx.Run(m_vsr, 1), "NvVFX_Run(VideoSuperRes)", err)) return false;
    if (m_cfg.plan.way == pm::SrWay::TwoSteps) return Cv(m_vfx.Run(m_vsrNext, 1), "NvVFX_Run(VideoSuperRes, the second step)", err);
    if (m_cfg.plan.way != pm::SrWay::Above) return true;
    const uint32_t* in = reinterpret_cast<const uint32_t*>(m_vsrVia.ptr);
    uint32_t* out = reinterpret_cast<uint32_t*>(m_vsrOut.ptr);
    const float* linear = reinterpret_cast<const float*>(m_linear);
    unsigned inPitch = unsigned(m_vsrVia.pitch), outPitch = unsigned(m_vsrOut.pitch);
    int iw = m_vsrVia.w, ih = m_vsrVia.h, w = m_vsrOut.w, h = m_vsrOut.h, ten = m_packedTenBit ? 1 : 0, pq = m_cfg.srcHdr ? 1 : 0;
    void* args[] = { &in, &inPitch, &iw, &ih, &ten, &pq, &linear, &out, &outPitch, &w, &h };
    return Launch(m_shrink, unsigned(w), unsigned(h), args, err);
}

int Engine::FreeSlots() const { int n = 0; for (const auto& s : m_slots) n += !s.busy; return n; }

bool Engine::Upload(const SrcView& v, int parity, std::string& err)
{
    Ctx c(*m_cu, m_ctx);
    if (!c.ok) { err = "cuCtxPushCurrent failed"; return false; }
    Up& u = m_up[m_upNext]; m_upNext ^= 1;
    if (u.used && !Cu(m_cu->cuEventSynchronize(u.done), "cuEventSynchronize (upload)", err)) return false;
    const int bps = v.bits > 8 ? 2 : 1, cw = (v.width + 1) / 2, ch = (v.height + 1) / 2;
    const int pw[3] = { v.width, cw, cw }, ph[3] = { v.height, ch, ch };
    uint8_t* host = static_cast<uint8_t*>(u.host);
    for (int i = 0; i < 3; ++i) {
        const size_t row = size_t(pw[i]) * bps;
        for (int y = 0; y < ph[i]; ++y) std::memcpy(host + m_upPitch[i] * size_t(y), v.data[i] + v.stride[i] * y, row);
        CUDA_MEMCPY2D m{};
        m.srcMemoryType = CU_MEMORYTYPE_HOST; m.srcHost = host; m.srcPitch = m_upPitch[i];
        m.dstMemoryType = CU_MEMORYTYPE_DEVICE; m.dstDevice = m_srcPlane[i]; m.dstPitch = m_srcPitch[i];
        m.WidthInBytes = row; m.Height = size_t(ph[i]);
        if (!Cu(m_cu->cuMemcpy2DAsync(&m, m_stream), "cuMemcpy2DAsync (upload)", err)) return false;
        host += m_upPlaneBytes[i];
    }
    if (!Cu(m_cu->cuEventRecord(u.done, m_stream), "cuEventRecord", err)) return false;
    u.used = true;
    return Convert(parity, m_srcPlane, m_srcPitch, false, v.bits > 8, 0, v.bits, v.fmt, err);
}

bool Engine::UploadDevice(const DevFrame& v, int parity, std::string& err)
{
    if (!CanTakeDevice()) { err = "the decoder's CUDA frames: not supported by this driver or build"; return false; }
    if (v.width != m_cfg.srcW || v.height != m_cfg.srcH) { err = "the decoder's CUDA frame has another size"; return false; }
    const bool wide = v.p010;
    const int bps = wide ? 2 : 1, cw = (v.width + 1) / 2, ch = (v.height + 1) / 2;
    // the decoder's work on its frame first (its stream, in its context), then the copy on ours
    if (v.ctx) {
        if (m_cu->cuCtxPushCurrent(v.ctx) != CUDA_SUCCESS) { err = "cuCtxPushCurrent (the decoder's context) failed"; return false; }
        const CUresult r = m_cu->cuStreamSynchronize(v.stream);
        CUcontext popped = nullptr;
        m_cu->cuCtxPopCurrent(&popped);
        if (!Cu(r, "cuStreamSynchronize (the decoder's stream)", err)) return false;
    }
    Ctx c(*m_cu, m_ctx);
    if (!c.ok) { err = "cuCtxPushCurrent failed"; return false; }
    if (!m_devIn[0]) {
        if (!Cu(m_cu->cuMemAllocPitch(&m_devIn[0], &m_devInPitch[0], size_t(v.width) * bps, size_t(v.height), 4), "cuMemAllocPitch (CUDA input)", err)
            || !Cu(m_cu->cuMemAllocPitch(&m_devIn[1], &m_devInPitch[1], size_t(cw) * 2 * bps, size_t(ch), 4), "cuMemAllocPitch (CUDA input)", err)) return false;
    }
    const CUdeviceptr src[2] = { v.y, v.uv };
    const size_t spitch[2] = { v.yPitch, v.uvPitch }, rows[2] = { size_t(v.height), size_t(ch) }, bytes[2] = { size_t(v.width) * bps, size_t(cw) * 2 * bps };
    for (int i = 0; i < 2; ++i) {
        CUDA_MEMCPY3D_PEER m{};
        m.srcMemoryType = CU_MEMORYTYPE_DEVICE; m.srcDevice = src[i]; m.srcPitch = spitch[i]; m.srcHeight = rows[i]; m.srcContext = v.ctx ? v.ctx : m_ctx;
        m.dstMemoryType = CU_MEMORYTYPE_DEVICE; m.dstDevice = m_devIn[i]; m.dstPitch = m_devInPitch[i]; m.dstHeight = rows[i]; m.dstContext = m_ctx;
        m.WidthInBytes = bytes[i]; m.Height = rows[i]; m.Depth = 1;
        if (!Cu(m_cu->cuMemcpy3DPeerAsync(&m, m_stream), "cuMemcpy3DPeerAsync (CUDA input)", err)) return false;
    }
    const CUdeviceptr planes[3] = { m_devIn[0], m_devIn[1], 0 };
    const size_t pitch[3] = { m_devInPitch[0], m_devInPitch[1], 0 };
    // P010: 10-bit codes in the top bits (shift 6)
    return Convert(parity, planes, pitch, true, wide, wide ? 6 : 0, wide ? 10 : 8, v.fmt, err);
}

bool Engine::Convert(int parity, const CUdeviceptr srcPlanes[3], const size_t srcPitch[3], bool semi, bool wide, int shift, int bits, const InFormat& fmt, std::string& err)
{
    m_flowFresh = false;
    if (m_of.Ready()) {
        // the source luma as NVOF's 8-bit input of this parity (P010's words read as 16-bit codes: >> 8)
        const uint8_t* yp = reinterpret_cast<const uint8_t*>(srcPlanes[0]);
        unsigned yPitch = unsigned(srcPitch[0]), gPitch = m_of.InputPitch();
        int bitsIn = semi && wide ? 16 : bits, gw = m_cfg.srcW, gh = m_cfg.srcH;
        uint8_t* gp = reinterpret_cast<uint8_t*>(m_of.Input(parity));
        void* gargs[] = { &yp, &yPitch, &bitsIn, &gw, &gh, &gp, &gPitch };
        if (!Launch(m_toGray, unsigned(gw), unsigned(gh), gargs, err)) return false;
    }
    // convert into the first stage's input, or straight into enhanced[parity]
    const bool stages = m_vsr || m_hdr;
    Image& dst = stages ? m_packed : m_enh[parity];
    struct { const uint8_t* p[3]; unsigned pitch[3]; } planes = { { reinterpret_cast<const uint8_t*>(srcPlanes[0]), reinterpret_cast<const uint8_t*>(srcPlanes[1]), reinterpret_cast<const uint8_t*>(srcPlanes[2]) },
                                                                   { unsigned(srcPitch[0]), unsigned(srcPitch[1]), unsigned(srcPitch[2]) } };
    int w = m_cfg.srcW, h = m_cfg.srcH, tb = dst.tenBit ? 1 : 0, wd = wide ? 1 : 0, sh = shift;
    InFormat f = fmt; f.bits = bits;
    Coeffs k = MatrixCoeffs(f.matrix);
    void* out = reinterpret_cast<void*>(dst.ptr); unsigned outPitch = unsigned(dst.pitch);
    if (semi) {
        void* args[] = { &planes, &w, &h, &f, &k, &tb, &wd, &sh, &out, &outPitch };
        if (!Launch(m_toSemiPacked, unsigned(w), unsigned(h), args, err)) return false;
    } else {
        void* args[] = { &planes, &w, &h, &f, &k, &tb, &out, &outPitch };
        if (!Launch(bits > 8 ? m_toPacked16 : m_toPacked8, unsigned(w), unsigned(h), args, err)) return false;
    }
    if (m_vsr && !Timed(pm::measure::element::Sr, err, [&] { return RunSr(err); })) return false;
    if (m_hdr && !Timed(pm::measure::element::VideoHdr, err, [&] { return Cv(m_vfx.Run(m_hdr, 1), "NvVFX_Run(TrueHDR)", err); })) return false;
    if (stages) {
        // the last stage's fixed output into enhanced[parity] (a device copy: the effects keep their bindings)
        const Image& last = m_hdr ? m_hdrOut : m_vsrOut;
        CUDA_MEMCPY2D m{};
        m.srcMemoryType = CU_MEMORYTYPE_DEVICE; m.srcDevice = last.ptr; m.srcPitch = last.pitch;
        m.dstMemoryType = CU_MEMORYTYPE_DEVICE; m.dstDevice = m_enh[parity].ptr; m.dstPitch = m_enh[parity].pitch;
        m.WidthInBytes = size_t(last.w) * 4; m.Height = size_t(last.h);
        if (!Cu(m_cu->cuMemcpy2DAsync(&m, m_stream), "cuMemcpy2DAsync (enhanced frame)", err)) return false;
    }
    if (m_hud.Ready()) {   // its HUD Lock update waits for the pair it forms (or not): HudStep from Generate / Emit
        if (m_hudPending) m_hudReset = true;   // the one before never got its update: no valid pair for this one
        m_hudPending = true; m_hudParity = parity;
    }
    return true;
}

int Engine::ToSlot(const Image& im, std::string& err, CUdeviceptr holdFlag, const Image* alt, CUdeviceptr holdFlag2, const Image* alt2)
{
    int idx = -1;
    for (size_t i = 0; i < m_slots.size(); ++i) if (!m_slots[i].busy) { idx = int(i); break; }
    if (idx < 0) { err = "no free readback slot"; return -1; }
    Slot& s = m_slots[size_t(idx)];
    const uint32_t* in = reinterpret_cast<const uint32_t*>(im.ptr);
    unsigned inPitch = unsigned(im.pitch);
    int tb = im.tenBit ? 1 : 0, w = im.w, h = im.h, bits = m_outBits;
    Coeffs k = MatrixCoeffs(m_as.matrix);
    pm::YuvCodes codes = pm::CodesOf(m_as.range, bits);
    struct { uint8_t* p[3]; unsigned pitch[3]; } out = { { reinterpret_cast<uint8_t*>(m_yuv[0]), reinterpret_cast<uint8_t*>(m_yuv[1]), reinterpret_cast<uint8_t*>(m_yuv[2]) },
                                                         { unsigned(m_yuvPitch[0]), unsigned(m_yuvPitch[1]), unsigned(m_yuvPitch[2]) } };
    const uint32_t* flag = reinterpret_cast<const uint32_t*>(holdFlag);
    const uint32_t* altPtr = alt ? reinterpret_cast<const uint32_t*>(alt->ptr) : nullptr;
    unsigned altPitch = alt ? unsigned(alt->pitch) : 0u;
    const uint32_t* flag2 = reinterpret_cast<const uint32_t*>(holdFlag2);
    const uint32_t* alt2Ptr = alt2 ? reinterpret_cast<const uint32_t*>(alt2->ptr) : nullptr;
    unsigned alt2Pitch = alt2 ? unsigned(alt2->pitch) : 0u;
    void* args[] = { &in, &inPitch, &tb, &w, &h, &k, &codes, &bits, &out, &flag, &altPtr, &altPitch, &flag2, &alt2Ptr, &alt2Pitch };
    if (!Launch(m_toYuv, unsigned((w + 1) / 2), unsigned((h + 1) / 2), args, err)) return -1;
    if (m_cfg.deviceOut) {   // NV12 / P010 in the slot's device memory
        int wide = m_outBits > 8 ? 1 : 0, shift = m_outBits > 8 ? 6 : 0;
        uint8_t* yp = reinterpret_cast<uint8_t*>(s.dev[0]);
        uint8_t* uvp = reinterpret_cast<uint8_t*>(s.dev[1]);
        unsigned yPitch = unsigned(s.devPitch[0]), uvPitch = unsigned(s.devPitch[1]);
        void* sargs[] = { &out, &w, &h, &wide, &shift, &yp, &yPitch, &uvp, &uvPitch };
        if (!Launch(m_toSemiOut, unsigned((w + 1) / 2), unsigned((h + 1) / 2), sargs, err)) return -1;
        if (!Cu(m_cu->cuEventRecord(s.done, m_stream), "cuEventRecord", err)) return -1;
        s.busy = true;
        s.w = w; s.h = h;
        return idx;
    }
    const int obps = m_outBits > 8 ? 2 : 1, cw = (w + 1) / 2, ch = (h + 1) / 2;
    const int pw[3] = { w, cw, cw }, ph[3] = { h, ch, ch };
    for (int i = 0; i < 3; ++i) {
        CUDA_MEMCPY2D m{};
        m.srcMemoryType = CU_MEMORYTYPE_DEVICE; m.srcDevice = m_yuv[i]; m.srcPitch = m_yuvPitch[i];
        m.dstMemoryType = CU_MEMORYTYPE_HOST; m.dstHost = s.planes[i]; m.dstPitch = s.pitch[i];
        m.WidthInBytes = size_t(pw[i]) * obps; m.Height = size_t(ph[i]);
        if (!Cu(m_cu->cuMemcpy2DAsync(&m, m_stream), "cuMemcpy2DAsync (readback)", err)) return -1;
    }
    if (!Cu(m_cu->cuEventRecord(s.done, m_stream), "cuEventRecord", err)) return -1;
    s.busy = true;
    return idx;
}

int Engine::Generate(int parity, int j, int k, bool newPair, std::string& err)
{
    Ctx c(*m_cu, m_ctx);
    if (!c.ok) { err = "cuCtxPushCurrent failed"; return -1; }
    if (!HudStep(true, err)) return -1;   // B's HUD Lock update before the frames between A and B are composed
    if (m_vfg) {
        // NVIDIA's sample (and PushFPS): both inputs are rebound for each NEW pair, even when the pointers are unchanged;
        // rebinding for every subframe would start a new pair inside the SDK
        if (newPair) {
            if (!Cv(m_vfx.SetImage(m_vfg, sel::kSrc0, m_enh[1 - parity].desc), "VFG SrcImage0", err) || !Cv(m_vfx.SetImage(m_vfg, sel::kSrc1, m_enh[parity].desc), "VFG SrcImage1", err)
                || !Cv(m_vfx.SetU32(m_vfg, sel::kShot, 0), "VFG ShotChange", err)) return -1;
        }
        // up to 8x the SDK multiplier mode (FrameIndex j of k), above its timestep mode (Timestep j / k; FrameMultiplier 0)
        const bool timestep = k > sel::kIndexedMax;
        if (!Cv(m_vfx.SetU32(m_vfg, sel::kMultiplier, timestep ? 0u : unsigned(k)), "VFG FrameMultiplier", err)
            || !(timestep ? Cv(m_vfx.SetF32(m_vfg, sel::kTimestep, float(j) / float(k)), "VFG Timestep", err) : Cv(m_vfx.SetU32(m_vfg, sel::kIndex, unsigned(j)), "VFG FrameIndex", err))
            || !Timed(pm::measure::element::FgNext, err, [&] { return Cv(m_vfx.Run(m_vfg, 1), "NvVFX_Run(VideoFrameGeneration)", err); })) return -1;
    } else if (m_cfg.plan.nvof && m_of.Ready() && m_flowFresh) {
        // the optical-flow tier: A and B warped to t = j / k along NVOF's two flows (nvl_kernels.cu nvl_warp)
        const uint32_t* A = reinterpret_cast<const uint32_t*>(m_enh[1 - parity].ptr);
        const uint32_t* B = reinterpret_cast<const uint32_t*>(m_enh[parity].ptr);
        unsigned pitch = unsigned(m_enh[parity].pitch), flowPitch = m_of.FlowPitch(), outPitch = unsigned(m_vfgOut.pitch);
        int tb = m_enhTenBit ? 1 : 0, w = m_vfgOut.w, h = m_vfgOut.h, gw = int(m_of.GridW()), gh = int(m_of.GridH()), grid = int(m_of.Grid());
        const int16_t* fwd = reinterpret_cast<const int16_t*>(m_of.Forward());
        const int16_t* bwd = reinterpret_cast<const int16_t*>(m_of.Backward());
        float sx = float(w) / float(m_of.Width()), sy = float(h) / float(m_of.Height()), t = float(j) / float(k);
        uint32_t* out = reinterpret_cast<uint32_t*>(m_vfgOut.ptr);
        void* args[] = { &A, &B, &pitch, &tb, &w, &h, &fwd, &bwd, &flowPitch, &gw, &gh, &grid, &sx, &sy, &t, &out, &outPitch };
        if (!Timed(pm::measure::element::FgNext, err, [&] { return Launch(m_warp, unsigned(w), unsigned(h), args, err); })) return -1;
    } else { err = m_cfg.plan.nvof ? "the optical flow of this pair is missing" : "no frame generation is loaded"; return -1; }
    if (m_hud.Composing()) {
        // HUD Lock and the areas left alone after every generation path: VFG or the warp above, and the cut guard's hold (resolved here, from the
        // same flags ToSlot would take: A up to the pair's midpoint on any cut, after it A on a hard cut, B on a soft
        // one), so the frame leaves as composed; held = A, the pair's older real frame
        const Image& A = m_enh[1 - parity];
        const Image& B = m_enh[parity];
        CUdeviceptr f1 = 0, f2 = 0;
        if (m_guard.Ready()) {
            const unsigned par = unsigned(parity);
            if (2 * j <= k) f1 = m_guard.AnyFlag(par);
            else { f1 = m_guard.HardFlag(par); f2 = m_guard.SoftOnlyFlag(par); }
        }
        if (!m_hud.Compose(m_vfgOut.ptr, m_vfgOut.pitch, A.ptr, A.pitch, m_hud.Locking(), err, f1, f1 ? A.ptr : 0, A.pitch, f2, f2 ? B.ptr : 0, B.pitch)) return -1;
        return ToSlot(m_vfgOut, err);
    }
    if (m_guard.Ready()) {
        // Windows' holdOnCut: up to the pair's midpoint A on a hard or soft cut; after it A on a hard cut, B on a soft one
        const unsigned par = unsigned(parity);
        if (2 * j <= k) return ToSlot(m_vfgOut, err, m_guard.AnyFlag(par), &m_enh[1 - parity]);
        return ToSlot(m_vfgOut, err, m_guard.HardFlag(par), &m_enh[1 - parity], m_guard.SoftOnlyFlag(par), &m_enh[parity]);
    }
    return ToSlot(m_vfgOut, err);
}

bool Engine::Flow(int parity, std::string& err)
{
    if (!m_of.Ready()) return true;
    Ctx c(*m_cu, m_ctx);
    if (!c.ok) { err = "cuCtxPushCurrent failed"; return false; }
    if (!Timed(pm::measure::element::Flow, err, [&] { return m_of.Run(parity, err); })) return false;
    m_flowFresh = true;
    return true;
}

void Engine::Read(pm::measure::Element e, Span& s)
{
    if (!s.open || m_cu->cuEventQuery(s.to) != CUDA_SUCCESS) return;
    float ms = 0;
    if (m_cu->cuEventElapsedTime(&ms, s.from, s.to) == CUDA_SUCCESS) m_film->Add(e, ms);
    s.open = false;
}

template <class Does> bool Engine::Timed(pm::measure::Element e, std::string& err, Does&& does)
{
    if (!m_film) m_film.emplace(pm::CostHomeOf(pm::measure::Side::Card), std::to_string(m_gpu.driverVersion), RowsOf(m_gpu.name, std::to_string(m_gpu.driverVersion), m_cfg.plan, m_cfg.srcW, m_cfg.srcH, m_cfg.targetH));
    Span& s = m_spans[e];
    Read(e, s);
    const auto made = [&](CUevent& x) { return x || m_cu->cuEventCreate(&x, CU_EVENT_DEFAULT) == CUDA_SUCCESS; };
    const bool time = !s.open && made(s.from) && made(s.to);   // without events: no time, the work is the same
    if (time && !Cu(m_cu->cuEventRecord(s.from, m_stream), "cuEventRecord", err)) return false;
    if (!does()) return false;
    if (time && !Cu(m_cu->cuEventRecord(s.to, m_stream), "cuEventRecord", err)) return false;
    s.open = s.open || time;
    return true;
}

void Engine::EndFilm()
{
    Ctx c(*m_cu, m_ctx);
    for (auto& [e, s] : m_spans) if (c.ok) Read(e, s);
    for (auto& [e, s] : m_spans) s.open = false;
    m_film.reset();
}

bool Engine::Guard(int parity, bool compare, std::string& err)
{
    if (!m_guard.Ready()) return true;
    Ctx c(*m_cu, m_ctx);
    if (!c.ok) { err = "cuCtxPushCurrent failed"; return false; }
    GpuGuard::Flow f;
    if (compare && m_flowFresh && m_of.Ready()) {
        // the shader's "forward" = vectors from the current frame to the previous one (our backward run), with its cost
        f.flags = 1u | 2u | 4u;
        f.forward = m_of.Backward(); f.cost = m_of.Cost(); f.backward = m_of.Forward();
        f.flowPitch = m_of.FlowPitch(); f.costPitch = m_of.CostPitch();
        f.gridW = m_of.GridW(); f.gridH = m_of.GridH(); f.extentW = m_of.Width(); f.extentH = m_of.Height();
    }
    return m_guard.Test(m_enh[1 - parity].ptr, m_enh[parity].ptr, m_enh[parity].pitch, unsigned(parity), compare, err, f);
}

int Engine::Emit(int parity, std::string& err)
{
    Ctx c(*m_cu, m_ctx);
    if (!c.ok) { err = "cuCtxPushCurrent failed"; return -1; }
    // HUD Lock: A held over a cut pair (parity is the older frame) means the pair exists; the real frame emitted with no
    // pair before it (the first, after a seek) starts the state over. A held needs no compose: lerp(A, A) is A.
    if (!HudStep(parity != m_hudParity, err)) return -1;
    return ToSlot(m_enh[parity], err);
}

int Engine::Query(int slot)
{
    if (slot < 0 || slot >= int(m_slots.size())) return -1;
    Ctx c(*m_cu, m_ctx);
    const CUresult r = m_cu->cuEventQuery(m_slots[size_t(slot)].done);
    return r == CUDA_SUCCESS ? 1 : r == CUDA_ERROR_NOT_READY ? 0 : -1;
}

bool Engine::Wait(int slot, uint32_t timeoutMs)
{
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    for (;;) {
        const int q = Query(slot);
        if (q != 0) return q == 1;
        if (std::chrono::steady_clock::now() >= until) return false;
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
}

OutView Engine::View(int slot) const
{
    OutView v;
    const Slot& s = m_slots[size_t(slot)];
    const int w = m_vfgOut.w ? m_vfgOut.w : m_enh[0].w, h = m_vfgOut.h ? m_vfgOut.h : m_enh[0].h;
    for (int i = 0; i < 3; ++i) { v.data[i] = s.planes[i]; v.pitch[i] = s.pitch[i]; }
    v.width = w; v.height = h; v.bits = m_outBits;
    return v;
}

void Engine::Release(int slot) { if (slot >= 0 && slot < int(m_slots.size())) m_slots[size_t(slot)].busy = false; }

bool Engine::ContextOnDevice(CUcontext ctx, int device, std::string& why)
{
    CudaApi& cu = Cuda();
    std::string e;
    if (!cu.Load(e)) { why = e; return false; }
    if (!cu.cuMemcpy3DPeer || !cu.cuMemcpy3DPeerAsync) { why = "the driver has no cuMemcpy3DPeer"; return false; }
    if (!ctx) { why = "no CUDA context from the decoder"; return false; }
    if (cu.cuCtxPushCurrent(ctx) != CUDA_SUCCESS) { why = "the decoder's CUDA context cannot be made current"; return false; }
    CUdevice d = -1;
    const CUresult r = cu.cuCtxGetDevice(&d);
    CUcontext popped = nullptr;
    cu.cuCtxPopCurrent(&popped);
    if (r != CUDA_SUCCESS) { why = "cuCtxGetDevice: CUDA " + cu.Error(r); return false; }
    CUdevice want = -1;
    if (cu.cuDeviceGet(&want, device) != CUDA_SUCCESS || d != want) { why = "the decoder runs on another GPU (CUDA device " + std::to_string(d) + ")"; return false; }
    return true;
}

bool Engine::CopyOut(int slot, const DevFrame& d, std::string& err)
{
    if (!CanWriteDevice() || slot < 0 || slot >= int(m_slots.size())) { err = "no device output here"; return false; }
    Slot& s = m_slots[size_t(slot)];
    Ctx c(*m_cu, m_ctx);
    if (!c.ok) { err = "cuCtxPushCurrent failed"; return false; }
    if (!Cu(m_cu->cuEventSynchronize(s.done), "cuEventSynchronize (device output)", err)) return false;
    const int bps = m_outBits > 8 ? 2 : 1, cw = (s.w + 1) / 2, ch = (s.h + 1) / 2;
    const CUdeviceptr dst[2] = { d.y, d.uv };
    const size_t dpitch[2] = { d.yPitch, d.uvPitch }, rows[2] = { size_t(s.h), size_t(ch) }, bytes[2] = { size_t(s.w) * bps, size_t(cw) * 2 * bps };
    for (int i = 0; i < 2; ++i) {
        CUDA_MEMCPY3D_PEER m{};
        m.srcMemoryType = CU_MEMORYTYPE_DEVICE; m.srcDevice = s.dev[i]; m.srcPitch = s.devPitch[i]; m.srcHeight = rows[i]; m.srcContext = m_ctx;
        m.dstMemoryType = CU_MEMORYTYPE_DEVICE; m.dstDevice = dst[i]; m.dstPitch = dpitch[i]; m.dstHeight = rows[i]; m.dstContext = d.ctx ? d.ctx : m_ctx;
        m.WidthInBytes = bytes[i]; m.Height = rows[i]; m.Depth = 1;
        // synchronous: the caller's frame is complete when this returns
        if (!Cu(m_cu->cuMemcpy3DPeer(&m), "cuMemcpy3DPeer (CUDA output)", err)) return false;
    }
    return true;
}

bool Engine::Drain(std::string& err)
{
    Ctx c(*m_cu, m_ctx);
    if (!Cu(m_cu->cuStreamSynchronize(m_stream), "cuStreamSynchronize", err)) return false;
    for (auto& s : m_slots) s.busy = false;
    m_hudPending = false; m_hudReset = true;   // a seek: the next real frame starts the HUD Lock state over (the gate stays)
    return true;
}

// ------------------------------------------------------------------------------------------------------------ HUD Lock
bool HudGpu::Init(CudaApi& cu, CUstream stream, CUmodule module, bool exact, int mode, const pm::areas::List& areas, int w, int h, bool tenBit, unsigned outputMode, std::string& err)
{
    Free();
    CUfunction fu = nullptr, fw = nullptr, fc = nullptr;
    CUresult r;
    if ((r = cu.cuModuleGetFunction(&fu, module, "nvl_hud_update")) != CUDA_SUCCESS || (r = cu.cuModuleGetFunction(&fw, module, "nvl_hud_weight")) != CUDA_SUCCESS
        || (r = cu.cuModuleGetFunction(&fc, module, "nvl_hud_compose")) != CUDA_SUCCESS) { err = "the HUD Lock kernels are not in this build's fatbin: CUDA " + cu.Error(r); return false; }
    m_cu = &cu;   // from here Free() releases what was made
    m_update = fu; m_weightFn = fw; m_compose = fc;
    m_stream = stream; m_exact = exact;
    m_w = w; m_h = h; m_ten = tenBit; m_outputMode = outputMode;
    m_areas = HudAreasOf(areas, h); m_filling = pm::areas::Any(areas);
    if (mode == hud::kOff) return true;   // the areas alone: nothing to learn, no weights kept
    auto fail = [&](CUresult rr, const char* what) { err = std::string(what) + ": CUDA " + cu.Error(rr); Free(); return false; };
    const size_t n = size_t(w) * size_t(h);
    void* host = nullptr;
    if ((r = cu.cuMemAlloc(&m_state, n * sizeof(HudCell))) != CUDA_SUCCESS) return fail(r, "cuMemAlloc (HUD Lock state)");
    if ((r = cu.cuMemAlloc(&m_weight, n * sizeof(float))) != CUDA_SUCCESS) return fail(r, "cuMemAlloc (HUD Lock weights)");
    if ((r = cu.cuMemAlloc(&m_count, 2 * sizeof(unsigned))) != CUDA_SUCCESS) return fail(r, "cuMemAlloc (HUD Lock count)");
    if ((r = cu.cuMemHostAlloc(&host, 2 * sizeof(unsigned), CU_MEMHOSTALLOC_PORTABLE)) != CUDA_SUCCESS) return fail(r, "cuMemHostAlloc (HUD Lock count)");
    m_host = static_cast<unsigned*>(host);
    m_host[0] = m_host[1] = 0;
    if ((r = cu.cuEventCreate(&m_countDone, CU_EVENT_DISABLE_TIMING)) != CUDA_SUCCESS) return fail(r, "cuEventCreate (HUD Lock count)");
    m_gate = hud::AutoGate(mode); m_mode = mode;
    m_cad.Restart();
    return true;
}

void HudGpu::Free()
{
    if (m_cu) {
        if (m_state) m_cu->cuMemFree(m_state);
        if (m_weight) m_cu->cuMemFree(m_weight);
        if (m_count) m_cu->cuMemFree(m_count);
        if (m_host) m_cu->cuMemFreeHost(m_host);
        if (m_countDone) m_cu->cuEventDestroy(m_countDone);
    }
    m_cu = nullptr; m_stream = nullptr; m_state = m_weight = m_count = 0; m_host = nullptr; m_countDone = nullptr;
    m_update = m_weightFn = m_compose = nullptr;
    m_gate = hud::AutoGate(hud::kOff); m_mode = hud::kOff; m_filling = false;
    m_cad.Restart();
}

bool HudGpu::Launch(CUfunction f, void** args, std::string& err)
{
    const CUresult r = m_cu->cuLaunchKernel(f, (unsigned(m_w) + 15) / 16, (unsigned(m_h) + 15) / 16, 1, 16, 16, 1, 0, m_stream, args, nullptr);
    if (r == CUDA_SUCCESS) return true;
    err = "cuLaunchKernel (HUD Lock): CUDA " + m_cu->Error(r);
    return false;
}

bool HudGpu::Update(CUdeviceptr cur, size_t curPitch, CUdeviceptr prev, size_t prevPitch, bool reset, std::string& err, bool allWeights)
{
    if (!m_state) return true;
    // hud::Lock::Update's order: the sample taken 4 real frames ago is summed (when the GPU has written it; nothing
    // waits: else the sample before is summed once more, as PushHudLock), the proof mode follows from it, the state is
    // updated, the weights built and this frame's count queued
    const unsigned proof = m_cad.Begin(m_w, m_h, reset, [&](unsigned& locked, unsigned& moving) {
        if (m_cu->cuEventQuery(m_countDone) == CUDA_SUCCESS) { locked = m_host[0]; moving = m_host[1]; }
    });
    const uint32_t* c = reinterpret_cast<const uint32_t*>(cur);
    const uint32_t* p = reinterpret_cast<const uint32_t*>(prev);
    unsigned cp = unsigned(curPitch), pp = unsigned(prevPitch), pr = proof;
    int tb = m_ten ? 1 : 0, w = m_w, h = m_h, rs = reset ? 1 : 0;
    HudCell* st = reinterpret_cast<HudCell*>(m_state);
    void* ua[] = { &c, &cp, &p, &pp, &tb, &w, &h, &rs, &pr, &st };
    if (!Launch(m_update, ua, err)) return false;
    const bool counted = m_cad.CountNow(reset);
    m_cad.End(counted);
    m_gate.Poll(m_cad, reset);   // pushcore's Auto gate, after every real frame's update
    // the weights depend on the state alone: built when this frame is counted or composed from
    if (!counted && !m_gate.Composing() && !allWeights) return true;
    if (counted) {
        const CUresult r = m_cu->cuMemsetD8Async(m_count, 0, 2 * sizeof(unsigned), m_stream);
        if (r != CUDA_SUCCESS) { err = "cuMemsetD8Async (HUD Lock count): CUDA " + m_cu->Error(r); return false; }
    }
    const HudCell* cst = st;
    unsigned mode = m_outputMode;
    float* wt = reinterpret_cast<float*>(m_weight);
    unsigned* cnt = counted ? reinterpret_cast<unsigned*>(m_count) : nullptr;
    void* wa[] = { &cst, &w, &h, &mode, &wt, &cnt };
    if (!Launch(m_weightFn, wa, err)) return false;
    if (counted) {
        CUresult r = m_cu->cuMemcpyDtoHAsync(m_host, m_count, 2 * sizeof(unsigned), m_stream);
        if (r == CUDA_SUCCESS) r = m_cu->cuEventRecord(m_countDone, m_stream);
        if (r != CUDA_SUCCESS) { err = "HUD Lock count readback: CUDA " + m_cu->Error(r); return false; }
    }
    return true;
}

bool HudGpu::Compose(CUdeviceptr dst, size_t dstPitch, CUdeviceptr held, size_t heldPitch, bool locked, std::string& err,
                     CUdeviceptr holdFlag, CUdeviceptr alt, size_t altPitch, CUdeviceptr holdFlag2, CUdeviceptr alt2, size_t alt2Pitch)
{
    if (!Ready()) return true;
    uint32_t* d = reinterpret_cast<uint32_t*>(dst);
    const uint32_t* a = reinterpret_cast<const uint32_t*>(held);
    const float* wt = locked ? reinterpret_cast<const float*>(m_weight) : nullptr;
    const uint32_t* f1 = reinterpret_cast<const uint32_t*>(holdFlag);
    const uint32_t* a1 = reinterpret_cast<const uint32_t*>(alt);
    const uint32_t* f2 = reinterpret_cast<const uint32_t*>(holdFlag2);
    const uint32_t* a2 = reinterpret_cast<const uint32_t*>(alt2);
    unsigned dp = unsigned(dstPitch), hp = unsigned(heldPitch), ap1 = unsigned(altPitch), ap2 = unsigned(alt2Pitch);
    int tb = m_ten ? 1 : 0, w = m_w, h = m_h;
    void* args[] = { &d, &dp, &tb, &w, &h, &wt, &a, &hp, &f1, &a1, &ap1, &f2, &a2, &ap2, &m_areas };
    return Launch(m_compose, args, err);
}

bool Engine::HudPair(bool paired, std::string& err)
{
    if (!m_hudPending) return true;
    Ctx c(*m_cu, m_ctx);
    if (!c.ok) { err = "cuCtxPushCurrent failed"; return false; }
    return HudStep(paired, err);
}

// the real frame uploaded last (m_hudParity) against the one before it; paired: the two form a pair (else it starts over)
bool Engine::HudStep(bool paired, std::string& err)
{
    if (!m_hudPending) return true;
    m_hudPending = false;
    const bool reset = !paired || m_hudReset;
    m_hudReset = false;
    const Image& b = m_enh[m_hudParity];
    const Image& a = m_enh[1 - m_hudParity];
    return m_hud.Update(b.ptr, b.pitch, a.ptr, a.pitch, reset, err);
}

#ifndef NVL_HUD_GOLDEN
int HudSelfTestRun(const GpuInfo&, std::string& report, bool& exact)
{
    exact = false;
    report = "HUD Lock self-test: not in this build (pushmpc/hud_lock_golden.h was not on the include path)";
    return -1;
}
#else
int HudSelfTestRun(const GpuInfo& g, std::string& report, bool& exact)
{
    namespace gd = pushmpc::hud::golden;
    CudaApi& cu = Cuda();
    std::string why;
    exact = false;
    if (!g.driver) { report = "no NVIDIA driver: " + g.why; return 0; }
    if (!cu.Load(why)) { report = why; return 0; }
    CUdevice dev = 0; CUcontext ctx = nullptr;
    if (cu.cuDeviceGet(&dev, g.device) != CUDA_SUCCESS || cu.cuDevicePrimaryCtxRetain(&ctx, dev) != CUDA_SUCCESS) { report = "no CUDA context"; return 0; }
    bool ok = false;
    {
        Ctx c(cu, ctx);
        CUstream stream = nullptr; CUmodule mod = nullptr;
        CUdeviceptr img[2] = {}, gen = 0;
        HudGpu hg;
        bool owned = false;
        const size_t pitch = size_t(gd::kW) * 4, bytes = pitch * size_t(gd::kH), n = size_t(gd::kW) * gd::kH;
        auto run = [&]() -> bool {
            if (!c.ok || cu.cuStreamCreate(&stream, CU_STREAM_DEFAULT) != CUDA_SUCCESS) { report = "cuStreamCreate failed"; return false; }
            if (!LoadHudModule(cu, nullptr, mod, exact, owned, why)) { report = why; return false; }
            for (auto& i : img) if (cu.cuMemAlloc(&i, bytes) != CUDA_SUCCESS) { report = "cuMemAlloc failed"; return false; }
            if (cu.cuMemAlloc(&gen, bytes) != CUDA_SUCCESS) { report = "cuMemAlloc failed"; return false; }
            if (!hg.Init(cu, stream, mod, exact, hud::kAuto, {}, gd::kW, gd::kH, false, 0, why)) { report = why; return false; }
            std::vector<uint8_t> cur, genIn, genOut(bytes);
            std::vector<HudCell> cells(n);
            std::vector<float> wts(n), lw(n);
            uint64_t hash = 1469598103934665603ull, stateBad = 0, weightBad = 0, byteBad = 0, countBad = 0, gateBad = 0, frames = 0;
            hud::AutoGate refGate(hud::kAuto);
            const auto script = gd::Script();
            std::string err;
            bool failed = false;
            // the rule runs the sequence; per frame the kernels run the same step on the GPU and everything is compared
            gd::Run([&](int k, const hud::Lock& lock, const std::vector<uint8_t>& composed, const std::vector<uint8_t>& held) {
                if (failed) return;
                const gd::Step& st = script[size_t(k)];
                gd::Picture(st.shift, st.hud, st.drift, cur);
                const int par = k & 1;
                // B into img[par], A (the frame the rule composes from: the one before, on the first frame B itself) into img[1 - par]
                if (cu.cuMemcpyHtoDAsync(img[par], cur.data(), bytes, stream) != CUDA_SUCCESS
                    || cu.cuMemcpyHtoDAsync(img[1 - par], held.data(), bytes, stream) != CUDA_SUCCESS) { failed = true; report = "upload failed"; return; }
                if (!hg.Update(img[par], pitch, img[1 - par], pitch, st.reset, err, true)) { failed = true; report = err; return; }
                gd::Generated(k, genIn);
                if (cu.cuMemcpyHtoDAsync(gen, genIn.data(), bytes, stream) != CUDA_SUCCESS) { failed = true; report = "upload failed"; return; }
                // composed always (as the rule's run does), whatever the Auto gate says
                if (!hg.Compose(gen, pitch, img[1 - par], pitch, true, err)) { failed = true; report = err; return; }
                if (cu.cuStreamSynchronize(stream) != CUDA_SUCCESS || cu.cuMemcpyDtoH(cells.data(), hg.StateBuffer(), n * sizeof(HudCell)) != CUDA_SUCCESS
                    || cu.cuMemcpyDtoH(wts.data(), hg.WeightBuffer(), n * sizeof(float)) != CUDA_SUCCESS || cu.cuMemcpyDtoH(genOut.data(), gen, bytes) != CUDA_SUCCESS) {
                    failed = true; report = "the GPU failed (CUDA error)"; return;
                }
                std::fill(lw.begin(), lw.end(), 0.f);
                for (const auto& e : lock.Weights()) lw[e.index] = e.weight;
                for (int y = 0; y < gd::kH; ++y)
                    for (int x = 0; x < gd::kW; ++x) {
                        const size_t i = size_t(y) * gd::kW + size_t(x);
                        const hud::State s = HudUnpack(cells[i]), r = lock.StateAt(x, y);
                        stateBad += std::memcmp(&s.x, &r.x, 4) || std::memcmp(&s.y, &r.y, 4) || std::memcmp(&s.w, &r.w, 4) ? 1u : 0u;
                        weightBad += std::memcmp(&wts[i], &lw[i], 4) ? 1u : 0u;
                        gd::Fnv(hash, &s.x, 4); gd::Fnv(hash, &s.y, 4); gd::Fnv(hash, &s.w, 4);
                    }
                const HudCadence& cd = hg.Cadence();
                countBad += cd.LockedPixels() != lock.LockedPixels() || cd.MovingPixels() != lock.MovingPixels() || cd.ProofMode() != lock.ProofMode() ? 1u : 0u;
                refGate.Poll(lock, st.reset);
                gateBad += refGate.State() != hg.GateState() ? 1u : 0u;
                const uint32_t counts[3] = { cd.LockedPixels(), cd.MovingPixels(), cd.ProofMode() };
                gd::Fnv(hash, counts, sizeof counts);
                for (size_t i = 0; i < bytes; ++i) byteBad += genOut[i] != composed[i] ? 1u : 0u;
                gd::Fnv(hash, genOut.data(), genOut.size());
                ++frames;
            });
            if (failed) return false;
            char b[480];
            std::snprintf(b, sizeof(b), "HUD Lock kernels (%s) vs the rule on %llu golden frames %dx%d: state mismatches %llu, weight mismatches %llu, composed byte mismatches %llu, "
                          "count/proof mismatches %llu, Auto gate mismatches %llu; GPU hash 0x%016llx (rule 0x7b0ca81d6caf3215)",
                          exact ? "exact, --fmad=false" : "nvl_kernels.fatbin's copy, nvcc's default contraction", (unsigned long long)frames, gd::kW, gd::kH,
                          (unsigned long long)stateBad, (unsigned long long)weightBad, (unsigned long long)byteBad, (unsigned long long)countBad, (unsigned long long)gateBad,
                          (unsigned long long)hash);
            report = b;
            return stateBad == 0 && weightBad == 0 && byteBad == 0 && countBad == 0 && gateBad == 0 && hash == 0x7b0ca81d6caf3215ull;
        };
        ok = run();
        if (stream) cu.cuStreamSynchronize(stream);
        hg.Free();
        for (auto& i : img) if (i) cu.cuMemFree(i);
        if (gen) cu.cuMemFree(gen);
        if (mod && owned) cu.cuModuleUnload(mod);
        if (stream) cu.cuStreamDestroy(stream);
    }
    cu.cuDevicePrimaryCtxRelease(dev);
    return ok ? 1 : 0;
}
#endif   // NVL_HUD_GOLDEN

} // namespace pmvs::nvl
