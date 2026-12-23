// pushcore: Intel XeSS super resolution in the graph's temporal upscaler slot, the runtime file checks, the SR self-test
// (PushCoreXess.h).
//
// Video use: the graph gives the slot what it gives FSR: the source-size working colour, PushFPS's refined optical flow
// as the motion (current -> previous, source pixels, "previous = current + motion" = XeSS's own convention), constant
// depth, reset on discontinuities (seek, graph reset, no valid flow) and the frame time. That is the better choice for
// video than zero motion with a reset on every cut: XeSS SR is a temporal accumulator, and zero motion on moving video
// either smears the history over the motion (ghosting) or, with a reset each frame, turns it into a spatial-only upscaler
// that throws away the multi-frame detail XeSS is built for. The flow is there anyway (the graph computes it for FSR and
// the frame generation), and its reset rule already covers cuts where the flow is invalid. The self-test measures it
// against a bilinear upscale on a moving scene with exact motion.
#include "PushCoreXess.h"
#include "PushCoreSelfTest.h"
#include "engine/src/installed_parts.h"
#include "veyra/gfx/FsrSrBackend.h"
#include "veyra/RuntimePaths.h"
#include "veyra/Log.h"
#include "platform/os/signed.h"   // SignedBy: the one signature check

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <xess/xess_d3d12.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <map>

#pragma comment(lib, "version.lib")

using Microsoft::WRL::ComPtr;

namespace pushmpc::xess {
// shared with PushCoreXefg.cpp (the self-test device)
bool selfTestDevice(uint64_t luid, bool warp, ComPtr<ID3D12Device>& device, ComPtr<ID3D12CommandQueue>& queue, std::string& adapterName, uint32_t& vendor, uint32_t& dev,
                    std::wstring& driver, std::string& why);
std::string narrowPath(const std::filesystem::path& p);

namespace {
using Clock = std::chrono::steady_clock;
double msSince(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

std::string fileVersion(const std::filesystem::path& path) {
    DWORD h = 0;
    const DWORD n = GetFileVersionInfoSizeW(path.c_str(), &h);
    if (!n) return "?";
    std::vector<uint8_t> b(n);
    if (!GetFileVersionInfoW(path.c_str(), 0, n, b.data())) return "?";
    VS_FIXEDFILEINFO* fi = nullptr; UINT len = 0;
    if (!VerQueryValueW(b.data(), L"\\", reinterpret_cast<void**>(&fi), &len) || !fi) return "?";
    return std::format("{}.{}.{}.{}", HIWORD(fi->dwFileVersionMS), LOWORD(fi->dwFileVersionMS), HIWORD(fi->dwFileVersionLS), LOWORD(fi->dwFileVersionLS));
}
std::mutex gCheckMx;
std::map<std::wstring, std::pair<uint64_t, FileCheck>> gChecks;   // path -> (last write time, what the file says of itself)
}  // namespace

std::filesystem::path runtimeFolder() { return veyra::runtime::localDataDirectory() / L"intel" / L"experimental"; }

namespace {
FileCheck readFile(const std::filesystem::path& path) {
    FileCheck c;
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a)) { c.why = narrowPath(path) + " is not installed"; return c; }
    const uint64_t stamp = (uint64_t(a.ftLastWriteTime.dwHighDateTime) << 32 | a.ftLastWriteTime.dwLowDateTime) ^ (uint64_t(a.nFileSizeHigh) << 32 | a.nFileSizeLow);
    {
        std::lock_guard l(gCheckMx);
        if (auto it = gChecks.find(path.wstring()); it != gChecks.end() && it->second.first == stamp) return it->second.second;
    }
    c.present = true;
    c.size = uint64_t(a.nFileSizeHigh) << 32 | a.nFileSizeLow;
    c.sha256 = installed::Hash(path);
    c.version = fileVersion(path);
    std::string signer;
    c.signedByIntel = pm::SignedBy(path, "Intel Corporation", signer);
    if (!c.signedByIntel) c.why = std::format("{} is not signed by Intel ({})", narrowPath(path.filename()), signer);
    std::lock_guard l(gCheckMx);
    gChecks[path.wstring()] = {stamp, c};
    return c;
}
}  // namespace
FileCheck checkFile(const std::filesystem::path& path) {
    FileCheck c = readFile(path);
    if (!c.present) return c;
    const auto v = installed::One("xess", path, installed::Look::Bytes);   // read each time: the record may change while the file stays
    c.recorded = bool(v);
    if (c.signedByIntel && !v) c.why = "XeSS: " + v.why;
    return c;
}
std::string narrowPath(const std::filesystem::path& p) {
    const std::wstring s = p.wstring();
    const int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0, nullptr, nullptr);
    std::string r(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), r.data(), n, nullptr, nullptr);
    return r;
}
bool fgFilesUsable(std::string* why) {
    for (const wchar_t* n : {L"libxess_fg.dll", L"libxell.dll"}) {
        const FileCheck c = checkFile(runtimeFolder() / n);
        if (!c.usable()) {
            if (why) *why = c.present ? c.why : "the XeSS frame generation files are not installed (runtime_local\\intel\\experimental: libxess_fg.dll, libxell.dll)";
            return false;
        }
    }
    return true;
}
bool srFileUsable(std::string* why) {
    const FileCheck c = checkFile(runtimeFolder() / L"libxess.dll");
    if (!c.usable()) {
        if (why) *why = c.present ? c.why : "Intel's XeSS SR runtime is not installed (runtime_local\\intel\\experimental\\libxess.dll)";
        return false;
    }
    return true;
}

// ============================================================================================ the SR provider
namespace {
struct SrApi {
    HMODULE dll = nullptr;
    decltype(&xessGetVersion) getVersion = nullptr;
    decltype(&xessD3D12CreateContext) create = nullptr;
    decltype(&xessD3D12Init) init = nullptr;
    decltype(&xessD3D12Execute) execute = nullptr;
    decltype(&xessDestroyContext) destroy = nullptr;
    decltype(&xessGetOptimalInputResolution) optimal = nullptr;
    decltype(&xessIsOptimalDriver) optimalDriver = nullptr;
    std::string version;
};
std::mutex gSrMx;
SrApi gSr;
std::string gSrError;
bool loadSr(std::string& why) {
    std::lock_guard l(gSrMx);
    if (gSr.dll) return true;
    if (!gSrError.empty()) { why = gSrError; return false; }
    if (!srFileUsable(&why)) { gSrError = why; return false; }
    const auto path = runtimeFolder() / L"libxess.dll";
    SrApi a;
    a.dll = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!a.dll) { why = gSrError = std::format("libxess.dll did not load (error {})", GetLastError()); return false; }
#define L_(f, n) a.f = reinterpret_cast<decltype(a.f)>(GetProcAddress(a.dll, #n)); if (!a.f) { why = gSrError = "libxess.dll lacks " #n; FreeLibrary(a.dll); return false; }
    L_(getVersion, xessGetVersion) L_(create, xessD3D12CreateContext) L_(init, xessD3D12Init) L_(execute, xessD3D12Execute) L_(destroy, xessDestroyContext)
    L_(optimal, xessGetOptimalInputResolution)
#undef L_
    a.optimalDriver = reinterpret_cast<decltype(a.optimalDriver)>(GetProcAddress(a.dll, "xessIsOptimalDriver"));
    xess_version_t v{}; a.getVersion(&v);
    const FileCheck fc = checkFile(path);
    a.version = std::format("XeSS SR {}.{}.{} ({})", v.major, v.minor, v.patch, fc.version);
    gSr = a;
    veyra::log::info("xess-sr", "runtime " + gSr.version);
    return true;
}
const char* presetName(xess_quality_settings_t q) {
    switch (q) {
    case XESS_QUALITY_SETTING_ULTRA_PERFORMANCE: return "Ultra Performance";
    case XESS_QUALITY_SETTING_PERFORMANCE: return "Performance";
    case XESS_QUALITY_SETTING_BALANCED: return "Balanced";
    case XESS_QUALITY_SETTING_QUALITY: return "Quality";
    case XESS_QUALITY_SETTING_ULTRA_QUALITY: return "Ultra Quality";
    case XESS_QUALITY_SETTING_ULTRA_QUALITY_PLUS: return "Ultra Quality Plus";
    case XESS_QUALITY_SETTING_AA: return "Native AA";
    default: return "?";
    }
}
struct SrContext {
    xess_context_handle_t h = nullptr;
    uint32_t renderW = 0, renderH = 0, outW = 0, outH = 0;
    std::string version;
    uint64_t executes = 0, failures = 0;
};
// The preset for this scale: PushMPC's level (1 Performance .. 4 Ultra Quality) when its input range holds the source
// size, else the nearest one that does (video has one fixed scale); Native AA at 1x.
bool pickPreset(xess_context_handle_t h, uint32_t rw, uint32_t rh, uint32_t ow, uint32_t oh, uint32_t quality, xess_quality_settings_t& out, std::string& note) {
    const xess_quality_settings_t order[] = {XESS_QUALITY_SETTING_ULTRA_PERFORMANCE, XESS_QUALITY_SETTING_PERFORMANCE, XESS_QUALITY_SETTING_BALANCED,
                                             XESS_QUALITY_SETTING_QUALITY, XESS_QUALITY_SETTING_ULTRA_QUALITY, XESS_QUALITY_SETTING_ULTRA_QUALITY_PLUS, XESS_QUALITY_SETTING_AA};
    const int want = rw >= ow && rh >= oh ? 6 : std::clamp(int(quality), 1, 4);   // 1 -> Performance (index 1) .. 4 -> Ultra Quality (index 4)
    const xess_2d_t o{ow, oh};
    std::vector<int> fits;
    for (int i = 0; i < 7; ++i) {
        xess_2d_t opt{}, mn{}, mx{};
        if (gSr.optimal(h, &o, order[i], &opt, &mn, &mx) != XESS_RESULT_SUCCESS) continue;
        if (rw >= mn.x && rw <= mx.x && rh >= mn.y && rh <= mx.y) fits.push_back(i);
    }
    if (fits.empty()) { note = std::format("no XeSS preset takes {}x{} -> {}x{}", rw, rh, ow, oh); return false; }
    int best = fits[0];
    for (int i : fits) if (std::abs(i - want) < std::abs(best - want)) best = i;
    out = order[best];
    note = std::format("preset {}{}", presetName(out), best == want ? "" : std::format(" (asked {}, its range does not hold {}x{})", presetName(order[want]), rw, rh));
    return true;
}
SrContext* srCreate(const PmOpen& o) {
    const uint32_t maxRW = o.width, maxRH = o.height, maxUW = o.outWidth, maxUH = o.outHeight, quality = std::clamp(o.quality, 1u, 4u);
    const bool hdr = (o.flags & PM_OPEN_HDR) != 0;
    std::string why;
    if (!loadSr(why)) { veyra::log::error("xess-sr", why); return nullptr; }
    auto* c = new SrContext();
    c->renderW = maxRW; c->renderH = maxRH; c->outW = maxUW; c->outH = maxUH; c->version = gSr.version;
    xess_result_t r = gSr.create(o.device, &c->h);
    if (r != XESS_RESULT_SUCCESS) { veyra::log::error("xess-sr", std::format("xessD3D12CreateContext failed ({})", int(r))); delete c; return nullptr; }
    if (gSr.optimalDriver) {
        const auto d = gSr.optimalDriver(c->h);
        if (d != XESS_RESULT_SUCCESS) veyra::log::warn("xess-sr", std::format("xessIsOptimalDriver: {} (a newer GPU driver is recommended)", int(d)));
    }
    xess_d3d12_init_params_t ip{};
    ip.outputResolution = {maxUW, maxUH};
    std::string note;
    if (!pickPreset(c->h, maxRW, maxRH, maxUW, maxUH, quality, ip.qualitySetting, note)) { veyra::log::error("xess-sr", note); gSr.destroy(c->h); delete c; return nullptr; }
    ip.initFlags = hdr ? XESS_INIT_FLAG_NONE : XESS_INIT_FLAG_LDR_INPUT_COLOR;   // low-res motion + depth (render extent)
    const auto t = Clock::now();
    r = gSr.init(c->h, &ip);
    if (r != XESS_RESULT_SUCCESS) { veyra::log::error("xess-sr", std::format("xessD3D12Init failed ({}), {}", int(r), note)); gSr.destroy(c->h); delete c; return nullptr; }
    veyra::log::info("xess-sr", std::format("ready {}x{} -> {}x{}, {}, level {}, {} input, init {:.0f} ms; {}", maxRW, maxRH, maxUW, maxUH, note, quality, hdr ? "HDR (linear)" : "LDR",
                                            msSince(t), c->version));
    return c;
}
bool srEvaluate(SrContext* c, const PmStep& s) {   // no sharpening of its own: s.strength is not read
    const uint32_t rw = s.inWidth, rh = s.inHeight, uw = s.outWidth, uh = s.outHeight;
    ID3D12Resource *color = s.in[PM_IN_CURRENT], *motion = s.in[PM_IN_MOTION];
    if (!s.list || !color || !motion || !s.out || uw > c->outW || uh > c->outH) return false;
    xess_d3d12_execute_params_t e{};
    e.pColorTexture = color; e.pVelocityTexture = motion; e.pDepthTexture = s.in[PM_IN_DEPTH]; e.pOutputTexture = s.out;
    e.jitterOffsetX = e.jitterOffsetY = 0.0f; e.exposureScale = 1.0f; e.resetHistory = s.flags & PM_STEP_RESET ? 1 : 0;
    e.inputWidth = rw; e.inputHeight = rh;
    const xess_result_t r = gSr.execute(c->h, s.list, &e);
    if (r != XESS_RESULT_SUCCESS) {
        if (++c->failures <= 5) veyra::log::error("xess-sr", std::format("xessD3D12Execute failed ({}) {}x{} -> {}x{}", int(r), rw, rh, uw, uh));
        return false;
    }
    ++c->executes;
    return true;
}
void srDestroy(SrContext* c) {
    veyra::log::info("xess-sr", std::format("context destroyed after {} executes, {} failures", c->executes, c->failures));
    if (c->h) gSr.destroy(c->h);
    delete c;
}
// the method's table (method_abi.h)
SrContext* srOf(void* h) { return static_cast<SrContext*>(h); }
int32_t probe(const PmOpen* from, PmProbe* out) {   // with a device: only an open shows whether XeSS takes the card and the scale
    PmOpen o; pmTake(&o, sizeof o, from);
    PmProbe p{};
    std::string why;
    const bool files = srFileUsable(&why);
    p.flags = PM_PROBE_BUILT | (files ? PM_PROBE_RUNTIME : 0) | (files && !o.device ? PM_PROBE_RUNS : 0);
    std::snprintf(p.why, sizeof p.why, "%s", why.c_str());
    pmGive(out, &p, sizeof p);
    return PM_DONE;
}
int32_t open(const PmOpen* from, void** handle) {
    PmOpen o; pmTake(&o, sizeof o, from);
    *handle = srCreate(o);
    return *handle ? PM_DONE : PM_FAILED;
}
void close(void* h, int32_t abandon) { if (!abandon) srDestroy(srOf(h)); }
int32_t recordOut(void* h, const PmStep* from) {
    PmStep s; pmTake(&s, sizeof s, from);
    return srEvaluate(srOf(h), s) ? PM_DONE : PM_FAILED;
}
int32_t state(void* h, PmState* out) {
    PmState p{};
    p.flags = PM_STATE_READY;
    std::snprintf(p.version, sizeof p.version, "%s", srOf(h)->version.c_str());
    pmGive(out, &p, sizeof p);
    return PM_DONE;
}
constexpr PmMethod kSr = {sizeof(PmMethod), PM_METHOD_NOW, PM_METHOD_OLDEST, kSrMethod, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
    probe, open, close, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, recordOut, nullptr, nullptr, state, nullptr};
}  // namespace

const parts::Part& srPart() {
    static const parts::Part p = [] {
        parts::Part mine{.id = "xess", .speaks = PM_METHOD_NOW, .methods = {{kSrMethod, "", kSr}}};
        parts::ask(mine, {});   // this core's install: a part without a DLL of its own is refused by the same record
        return mine;
    }();
    return p;
}

// ============================================================================================ SR self-test
// The scene, the measurement and the frame loop are the shared upscaler probe (PushCoreSelfTest.cpp
// selftest::upscaleProbe); XeSS runs in it through its provider functions, as the graph's FSR slot runs it.
XessSrSelfTestResult xessSrSelfTest(uint64_t luid, bool warp, uint32_t W, uint32_t H, uint32_t frames, int scene) {
    XessSrSelfTestResult r;
    W = std::max(64u, W) & ~1u; H = std::max(64u, H) & ~1u; frames = std::clamp(frames, 4u, 240u);
    const uint32_t w = W / 2, h = H / 2;
    std::string why;
    if (!loadSr(why)) { r.note = why; return r; }
    r.version = gSr.version;
    ComPtr<ID3D12Device> device; ComPtr<ID3D12CommandQueue> queue;
    if (!selfTestDevice(luid, warp, device, queue, r.adapter, r.vendor, r.device, r.driver, why)) { r.note = why; return r; }
    r.ran = true;
    PmOpen o = parts::openOf(device.Get(), nullptr);
    o.width = w; o.height = h; o.outWidth = W; o.outHeight = H; o.quality = 3;
    SrContext* c = srCreate(o);
    if (!c) { r.note = "XeSS SR did not start on this adapter (see the log: xessD3D12CreateContext / xessD3D12Init)"; return r; }
    const selftest::UpscaleScene sc = scene == 1 ? selftest::UpscaleScene::Static
                                    : scene == 2 ? selftest::UpscaleScene::StaticReset : selftest::UpscaleScene::Pan;
    const selftest::UpscaleRun run = selftest::upscaleProbe(device.Get(), queue.Get(), W, H, frames, sc,
        [&](ID3D12GraphicsCommandList* list, ID3D12Resource* color, ID3D12Resource* motion, ID3D12Resource* depth, ID3D12Resource* out,
            uint32_t iw, uint32_t ih, uint32_t ow, uint32_t oh, bool reset) {
            PmStep s = parts::stepOf(list);
            s.in[PM_IN_CURRENT] = color; s.in[PM_IN_MOTION] = motion; s.in[PM_IN_DEPTH] = depth; s.out = out;
            s.inWidth = iw; s.inHeight = ih; s.outWidth = ow; s.outHeight = oh; s.frameMs = selftest::kProbeFrameMs; s.flags = reset ? PM_STEP_RESET : 0;
            return srEvaluate(c, s);
        });
    srDestroy(c);
    r.summary = selftest::upscaleSummary(run, warp);
    if (!run.ok) { r.note = "XeSS SR: " + run.note; return r; }
    // the verdict as before: the median of the last 4 frames against bilinear
    std::vector<double> px, pb;
    for (size_t i = run.frames.size() >= 4 ? run.frames.size() - 4 : 0; i < run.frames.size(); ++i) { px.push_back(run.frames[i].psnr); pb.push_back(run.frames[i].bilinear); }
    std::sort(px.begin(), px.end()); std::sort(pb.begin(), pb.end());
    r.psnrXess = px[px.size() / 2]; r.psnrBilinear = pb[pb.size() / 2];
    r.msPerFrame = run.msPerFrame;
    r.passed = r.psnrXess >= r.psnrBilinear - 0.5;
    r.note = std::format("{}x{} -> {}x{}, {} frames ({}): PSNR XeSS {:.2f} dB, bilinear {:.2f} dB, {:.1f} ms per frame (submit + wait); {}; {}", w, h, W, H, frames,
                         selftest::sceneName(sc), r.psnrXess, r.psnrBilinear, r.msPerFrame, r.version, r.passed ? "PASS" : "FAIL (below bilinear)");
    return r;
}

}  // namespace pushmpc::xess
