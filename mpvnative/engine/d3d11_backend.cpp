// D3D11Backend: pushcore on the decoder's own D3D11 device, zero copy in.
//   in:  the decoder texture (array slice) -> pushcore_submit2 (pushcore copies it into its ingress ring on the GPU)
//   out: pushcore's output texture -> one GPU draw / copy into the filter's texture (BGRA, X2BGR10 or RGBAF16, the
//        formats FFmpeg's D3D11 frames and mpv's d3d11 interop both know; pushcore's SDR RGBA8 lands in BGRA through
//        the view formats) -> pushcore_presented at once. mpv may hold many frames; pushcore's ring never waits on it.
//        The draw has its own pipeline state (a deferred context's command list, run with mpv's state restored): mpv's
//        renderer shares the immediate context and leaves its scissor rectangle bound (Draw).
// Settings: PushMPC's Auto (filter/src/PushMpcAuto.h through vsplugin/src/autopick.h, as the VapourSynth route), the
// HKCU\Software\PushMPC values, then the filter's options. One pushcore per process stays warm across instances
// (mpv rebuilds the filter on every seek): same device + stream + settings -> flush, settings only -> setSettings +
// reload, else reopen.
#include <windows.h>
#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <tuple>
#include <format>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "autopick.h"
#include "PushMpcRouteCost.h"   // the route's measured work, read as the MPC-HC filter reads it
#include "engine.h"
#include "pushmpc/pushcore_abi.h"
#include "pushmpc/pushcore_outinfo.h"   // the hosts' one re-read of the output info by generation
#include "../../logic/hdr/side_trace.h"    // pm::OutputSideRule: what the output frames keep of the source's HDR side data
#include "pushmpc/pm_data_root.h"   // registry root and the data root from the names table
#include "d3d11_content.h"
#include "core_out_map.h"

using Microsoft::WRL::ComPtr;

namespace pme {
namespace {

std::wstring Widen(const std::string& s)
{
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), w.data(), n);
    return w;
}
std::string Narrow(const std::wstring& w)
{
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}
bool DirExists(const std::wstring& d) { const DWORD a = GetFileAttributesW(d.c_str()); return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY); }
std::wstring RegFilterStr(const wchar_t* name)
{
    wchar_t buf[1024] = {}; DWORD size = sizeof(buf) - sizeof(wchar_t), type = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, pm::RegKey(pm::names::kRegSubFilter).c_str(), name, RRF_RT_REG_SZ, &type, buf, &size) != ERROR_SUCCESS) return {};
    return buf;
}
// pushcore's own log on this route (as the filter's and the VapourSynth route's): PUSHMPC_CORE_LOG, else
// %LOCALAPPDATA%\PushMPC\logs\pushcore-engine-mpv.log
std::wstring CoreLogPath()
{
    wchar_t b[1024] = {};
    const DWORD n = GetEnvironmentVariableW(L"PUSHMPC_CORE_LOG", b, 1024);
    if (n && n < 1024) return std::wstring(b, n);
    std::wstring d = pm::DataRoot();
    if (d.empty()) return {};
    CreateDirectoryW(d.c_str(), nullptr);
    d += L"\\logs"; CreateDirectoryW(d.c_str(), nullptr);
    return d + L"\\pushcore-engine-mpv.log";
}
bool IsHdr(int32_t t) { return t == 16 || t == 18; }

// ------------------------------------------------------------------------------------------------ the warm core
struct Warm {
    std::mutex lock;
    HMODULE dll = nullptr;
    const PushCoreApi* api = nullptr;
    PushCoreCapabilitiesFn caps = nullptr;
    std::wstring dllPath;
    PushCore* core = nullptr;
    ID3D11Device* device = nullptr;        // weak: identity only (the core holds its own reference)
    std::vector<uint8_t> key;              // stream info + settings bytes
    std::vector<uint8_t> settings;
    PushCoreOutputInfo out{};
    bool owned = false;
    std::map<std::tuple<uint32_t, uint32_t, uint32_t, int32_t, int32_t>, std::pair<std::array<int32_t, 4>, std::array<float, 3>>> colours;   // last seen per stream: colour, HDR10 static metadata
    // fast start (as the MPC-HC filter): on a cold open "core" is first a quick graph (NVIDIA Image Scaling for RTX VSR,
    // no NGX: ~0.5 s); the full graph opens on a worker thread (pushcore's GPU-only warm-up: no use of mpv's immediate
    // context, so no decoder lock) and takes over at a submit (Handover)
    bool quick = false;              // core is the quick graph and the full one is on its way
    uint64_t gen = 0;                // open generation: a worker of an older one closes what it opened
    bool nextDone = false;
    PushCore* next = nullptr;        // the full graph, ready (nextDone) and not handed over yet
    std::string nextErr;
    PushCore* old = nullptr;         // after the handover: the quick graph until its last frame was taken
    int64_t handoverPts = 0, discardUpTo = INT64_MIN;   // 100 ns
    PushCore* retired = nullptr;     // the quick graph after its last frame: closed at the next seek or close
    bool fullOpened = false;         // a full graph opened in this process (its NGX core may still be warm: no quick start)
    uint32_t features = 0;           // pushcore_features() of the loaded core
    uint32_t features2 = 0;          // pushcore_features2() (0 = an older core without it)
    PushCoreDrainFn drain = nullptr; // pushcore_drain (PUSHCORE_FEATURE_DRAIN): the frames inside out first, no new submit
    // pushcore_routeHandover (PUSHCORE_FEATURE_QUICK_GRAPH, round 8): the quick graph opens with PUSHCORE_FLAG_QUICK_GRAPH
    // (the held-frame route never arms there), the full graph takes its gate at the handover; none in older cores
    PushCoreRouteHandoverFn routeHandover = nullptr;
    // round 8b (PUSHCORE_FEATURE_ROUTE_STATE): the gate across a reopen for the same file (the content re-decide reopens
    // the quick graph: the old one is closed before the new one opens) and a new file's reset. file = the player's file
    // number of the last Acquire (the file option: the mpv scripts' side file, player_file.h; "" = not given: as before)
    PushCoreRouteStateFn routeState = nullptr;
    PushCoreRouteAdoptFn routeAdopt = nullptr;
    PushCoreRouteResetFn routeReset = nullptr;
    std::string file; bool fileSeen = false;
    ULONGLONG quickTick = 0;
    // W4g: Neural Rendering Auto's cut hold (pm::NrCutHost) across backend instances of the same file: a new instance in the
    // same file with the same settings and display keeps it; a new or unknown file number, other settings or another display
    // start it again (an input change)
    pm::NrCutHost nrCut;
    std::string nrFile; pm::Settings nrSettings; pm::Display nrDisp; bool nrSeen = false;
    // round 10 ("Count the cost"): the held-frame route's measured work as Auto counts it (pm::RouteWatch, as the filter),
    // read from the running full graph once a second at a submit; kept here with the core's gate (it survives mpv's
    // filter rebuild at every seek and the warm reload), from zero with a new file number as the gate is
    pm::RouteWatch route;
    ULONGLONG routeTick = 0;
};
Warm& W() { static Warm* w = new Warm(); return *w; }   // never destroyed: the core may outlive every instance
// a core closed on its own thread (a close waits for any graph build in the process; mpv's threads never do)
void CloseAsync(const PushCoreApi* api, PushCore* core, const char* what)
{
    if (!api || !core) return;
    std::thread([api, core, what] { const ULONGLONG t0 = GetTickCount64(); api->close(core); Log(std::format("d3d11: {} closed in {} ms (own thread)", what, GetTickCount64() - t0)); }).detach();
}
// the quick-start state dropped (a reopen, another stream): what is open closes; a worker still opening closes its own core
void DropQuick(Warm& w)
{
    ++w.gen;
    w.quick = false; w.nextDone = false;
    if (w.next) { CloseAsync(w.api, w.next, "the full graph (not taken over)"); w.next = nullptr; }
    if (w.old) { CloseAsync(w.api, w.old, "the quick graph"); w.old = nullptr; }
    if (w.retired) { CloseAsync(w.api, w.retired, "the quick graph"); w.retired = nullptr; }
    w.discardUpTo = INT64_MIN;
}

bool LoadCore(const Options& o, std::wstring& coreDir, std::string& why)
{
    Warm& w = W();
    coreDir = Widen(Opt(o, "core_dir"));
    if (coreDir.empty()) coreDir = RegFilterStr(L"CoreFolder");
    if (coreDir.empty()) coreDir = pm::DataPath(L"core");
    if (w.api) return true;
    const std::wstring dll = coreDir + L"\\pushcore.dll";
    HMODULE h = LoadLibraryExW(dll.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!h) { why = "pushcore.dll not found in " + Narrow(coreDir); return false; }
    HMODULE pinned = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(h), &pinned);
    auto getApi = reinterpret_cast<PushCoreGetApiFn>(GetProcAddress(h, "pushcore_getApi"));
    const PushCoreApi* api = getApi ? getApi(PUSHCORE_ABI_VERSION) : nullptr;
    if (!api) { why = "pushcore.dll has no ABI " + std::to_string(PUSHCORE_ABI_VERSION) + " table"; return false; }
    w.dll = h; w.api = api; w.dllPath = dll;
    // VFG above 8x only with a core that has it (PUSHCORE_FEATURE_VFG16)
    const auto feat = reinterpret_cast<uint32_t (*)(void)>(GetProcAddress(h, "pushcore_features"));
    pm::VfgCeiling() = feat && (feat() & PUSHCORE_FEATURE_VFG16) ? int(PUSHCORE_MAX_MULTIPLIER) : 8;
    pm::PushFlowCeiling() = feat && (feat() & PUSHCORE_FEATURE_PUSHFLOW16) ? int(PUSHCORE_MAX_MULTIPLIER) : 4;   // PushFlow above 4x (flow once) the same
    w.caps = reinterpret_cast<PushCoreCapabilitiesFn>(GetProcAddress(h, "pushcore_capabilities"));
    if (auto feat = reinterpret_cast<uint32_t (*)(void)>(GetProcAddress(h, "pushcore_features"))) w.features = feat();
    if (auto feat2 = reinterpret_cast<uint32_t (*)(void)>(GetProcAddress(h, "pushcore_features2"))) w.features2 = feat2();
    if (w.features & PUSHCORE_FEATURE_DRAIN) w.drain = reinterpret_cast<PushCoreDrainFn>(GetProcAddress(h, "pushcore_drain"));
    if (w.features & PUSHCORE_FEATURE_QUICK_GRAPH) w.routeHandover = reinterpret_cast<PushCoreRouteHandoverFn>(GetProcAddress(h, "pushcore_routeHandover"));
    if (w.features & PUSHCORE_FEATURE_ROUTE_STATE) {
        w.routeState = reinterpret_cast<PushCoreRouteStateFn>(GetProcAddress(h, "pushcore_routeState"));
        w.routeAdopt = reinterpret_cast<PushCoreRouteAdoptFn>(GetProcAddress(h, "pushcore_routeAdopt"));
        w.routeReset = reinterpret_cast<PushCoreRouteResetFn>(GetProcAddress(h, "pushcore_routeReset"));
    }
    return true;
}

// The runtime root, as the filter and the VapourSynth route pass it to pushcore_capabilities and pushcore_open (the
// VFG / VSR / FidelityFX files live there, not in the core folder)
std::wstring RuntimeRoot(const Options& o, const std::wstring& coreDir)
{
    std::wstring r = Widen(Opt(o, "runtime_dir"));
    if (r.empty()) r = RegFilterStr(L"RuntimeRoot");
    if (r.empty()) r = pm::DataPath(L"runtime");
    return DirExists(r) ? r : coreDir;
}

// pushcore calls that may raise (an NVIDIA stack failure): SEH, in a function without C++ unwinding
int SehCaps(PushCoreCapabilitiesFn fn, uint64_t luid, const wchar_t* root, PushCoreCaps* c)
{
    __try { return fn(luid, root, c); } __except (EXCEPTION_EXECUTE_HANDLER) { return PUSHCORE_ERROR; }
}

// The adapter behind mpv's D3D11 device (the decoder's): the one Auto must judge, not DXGI's first adapter
bool AdapterOf(ID3D11Device* dev, DXGI_ADAPTER_DESC& d)
{
    ComPtr<IDXGIDevice> dx; ComPtr<IDXGIAdapter> ad;
    return dev && SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&dx))) && SUCCEEDED(dx->GetAdapter(&ad)) && SUCCEEDED(ad->GetDesc(&d));
}

// pushcore's family rule (PushCoreGpu.cpp familyOf), for when pushcore_capabilities cannot answer
uint32_t FamilyOfAdapter(uint32_t vendor, const std::wstring& name)
{
    std::wstring a = name; for (auto& c : a) c = wchar_t(towupper(c));
    auto has = [&](const wchar_t* s) { return a.find(s) != std::wstring::npos; };
    if (vendor == 0x10DE) {
        if (has(L"RTX 50") || has(L"BLACKWELL") || has(L"RTX PRO")) return pm::kRtx50;
        if (has(L"RTX 40") || has(L"ADA")) return pm::kRtx40;
        if (has(L"RTX 30") || has(L"RTX A")) return pm::kRtx30;
        if (has(L"RTX 20") || has(L"TITAN RTX") || has(L"QUADRO RTX")) return pm::kRtx20;
        return has(L"RTX") ? pm::kRtx40 : pm::kGtx;
    }
    if (vendor == 0x1002) {
        for (size_t i = 0; i + 3 < a.size(); ++i) {
            if (a[i] != L'R' || a[i + 1] != L'X') continue;
            size_t n = i + 2;
            while (n < a.size() && a[n] == L' ') ++n;
            if (n >= a.size() || !iswdigit(a[n])) continue;
            switch (a[n]) { case L'9': return pm::kRdna4; case L'7': return pm::kRdna3; case L'6': return pm::kRdna2; case L'5': return pm::kRdna1; default: break; }
        }
        return pm::kAmdOther;
    }
    if (vendor == 0x8086) return pm::kIntel;
    return pm::kOtherGpu;
}

// What Auto assumes when pushcore_capabilities fails: what the GPU class can run with the files Setup installs, so
// frame generation stays on (an open that then fails is retried once without frame generation, see Init)
uint32_t AssumedCaps(uint32_t fam)
{
    uint32_t c = (1u << pm::kCapPushFlow) | (1u << pm::kCapFsrFg) | (1u << pm::kCapFsrSr) | (1u << pm::kCapNis);
    if (fam == pm::kRtx50 || fam == pm::kRtx40 || fam == pm::kRtx30) c |= (1u << pm::kCapVfg) | (1u << pm::kCapDlssg);
    if (fam >= pm::kRtx50 && fam <= pm::kRtx20) c |= (1u << pm::kCapRtxVsr) | (1u << pm::kCapVsrFamilies) | (1u << pm::kCapRtxHdr);
    return c;
}

// ------------------------------------------------------------------------------------------------ the copy pass
const char kShader[] = R"(
Texture2D<float4> src : register(t0);
float4 vs(uint id : SV_VertexID) : SV_Position { float2 p = float2((id << 1) & 2, id & 2); return float4(p * float2(2, -2) + float2(-1, 1), 0, 1); }
float4 ps(float4 pos : SV_Position) : SV_Target { return src.Load(int3(pos.xy, 0)); }
)";

uint32_t PmFmtOfDxgi(uint32_t f)
{
    switch (f) {
    case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM: return PMENG_FMT_BGRA;
    case DXGI_FORMAT_R10G10B10A2_UNORM: return PMENG_FMT_X2BGR10;
    case DXGI_FORMAT_R16G16B16A16_FLOAT: return PMENG_FMT_RGBAF16;
    default: return PMENG_FMT_NONE;
    }
}

class D3D11Backend : public Backend {
public:
    ~D3D11Backend() override
    {
        Warm& w = W();
        std::lock_guard<std::mutex> lk(w.lock);
        if (!m_owns) return;
        Lock();
        ReturnAll();
        Unlock();
        if (w.retired) { CloseAsync(w.api, w.retired, "the quick graph"); w.retired = nullptr; }
        w.owned = false;   // the core stays warm for the next instance
    }

    bool Init(const pmeng_device& dev, const pmeng_stream& st, const Options& o, pmeng_output& out, std::string& why)
    {
        if (!dev.d3d11_device) { why = "no D3D11 device"; return false; }
        if (st.fmt != PMENG_FMT_NV12 && st.fmt != PMENG_FMT_P010) { why = "pushcore takes NV12 / P010 textures"; return false; }
        m_dev = static_cast<ID3D11Device*>(dev.d3d11_device);
        m_dev->GetImmediateContext(&m_ctx);
        m_ctx.As(&m_ctx4);
        m_lock = dev.lock; m_unlock = dev.unlock; m_lockCtx = dev.lock_ctx;
        m_st = st;

        Warm& w = W();
        std::lock_guard<std::mutex> lk(w.lock);
        if (w.owned) { why = "pushcore is in use by another instance in this process"; return false; }
        std::wstring coreDir;
        if (!LoadCore(o, coreDir, why)) return false;

        // settings: registry, then the options (same words as the VapourSynth route's arguments)
        pm::Settings s = pm::LoadSettings();
        static const char* keys[] = { "enable", "auto_preset", "smoother", "sharper", "cleanup", "sdr_to_hdr", "deband", "fg_quality", "fg_method", "vrr", "upscaler", "target", "vsr_style", "cleanup_strength", "on_battery", "subtitle_hold", "hud_lock",
                                      "neural_rendering", "neural_rendering_preset", "neural_rendering_strength", "neural_rendering_tone", "neural_rendering_structure", "flash_protection", "popin_protection" };
        std::string overrides;
        for (const char* k : keys)
            if (const std::string v = Opt(o, k); !v.empty() && pmvs::ApplyOverride(s, Widen(k), Widen(v))) overrides += std::format(" {}={}", k, v);
        if (!s.enable) { why = "PushMPC is off (Enable = 0)"; return false; }

        // colour: the frame's when known (first frame), else the last instance of this stream, else a guess
        const bool ten = st.fmt == PMENG_FMT_P010;
        auto ck = std::make_tuple(st.width, st.height, st.fmt, st.fps_num, st.fps_den);
        std::array<int32_t, 4> col = { st.range, st.matrix, st.primaries, st.transfer };
        std::array<float, 3> meta = { st.mastering_peak_nits, st.max_cll_nits, st.max_fall_nits };
        if (auto it = w.colours.find(ck); it != w.colours.end()) { col = it->second.first; meta = it->second.second; }
        else {
            if (col[1] == 2 || col[1] == 0) col[1] = ten && (st.width >= 3200 || st.height >= 1800) ? 9 : st.width < 1024 && st.height < 600 ? 6 : 1;
            if (col[3] == 2 || col[3] == 0) col[3] = col[1] == 9 && ten ? 16 : 1;
            if (col[2] == 2 || col[2] == 0) col[2] = col[1] == 9 ? 9 : 1;
            if (col[0] == 0) col[0] = 1;
        }
        m_col = col;
        m_st.mastering_peak_nits = meta[0]; m_st.max_cll_nits = meta[1]; m_st.max_fall_nits = meta[2];

        // the GPU and the display as Auto sees them
        // R-MN1: the query once ran with structSize 0 and the core folder as the root, so it always failed and Auto
        // fell to x1 with frame generation off. Now: the right struct, the runtime root, mpv's own adapter.
        pm::Gpu g; g.available = 0; g.hardware = 0; g.family = pm::kFamUnknown;
        DXGI_ADAPTER_DESC ad{};
        const bool haveAdapter = AdapterOf(m_dev.Get(), ad);
        const uint64_t luid = haveAdapter ? (uint64_t(uint32_t(ad.AdapterLuid.HighPart)) << 32) | ad.AdapterLuid.LowPart : 0;
        const std::wstring runtimeRoot = RuntimeRoot(o, coreDir);
        PushCoreCaps caps{};
        caps.structSize = sizeof(caps);
        int cr = w.caps ? SehCaps(w.caps, luid, runtimeRoot.c_str(), &caps) : PUSHCORE_ERROR;
        if (cr != PUSHCORE_OK && luid && w.caps) {   // an adapter pushcore does not list (a software device): its first one
            caps = {}; caps.structSize = sizeof(caps);
            cr = SehCaps(w.caps, 0, runtimeRoot.c_str(), &caps);
        }
        m_assumedCaps = false;
        if (cr == PUSHCORE_OK) {
            g.family = caps.family; g.available = caps.available; g.hardware = caps.hardware; g.name = Widen(caps.adapter);
            for (uint32_t i = 0; i < pm::kCapCount && i < PUSHCORE_CAP_COUNT; ++i) g.reason[i] = Widen(caps.reason[i]);
            pm::ReadMeasured(g);   // the Intel methods' self-test numbers
            Log(std::format("d3d11: capabilities: {} ({}, vendor {:04X} device {:04X}), available 0x{:X}", caps.adapter,
                Narrow(pm::FamilyName(g.family)), caps.vendorId, caps.deviceId, g.available));
        } else {
            // no answer: judge mpv's adapter by its name and vendor, assume what that class runs with Setup's files
            g.name = haveAdapter ? std::wstring(ad.Description) : L"";
            g.family = haveAdapter ? FamilyOfAdapter(ad.VendorId, g.name) : uint32_t(pm::kOtherGpu);
            g.hardware = g.available = AssumedCaps(g.family);
            for (uint32_t i = 0; i < pm::kCapCount; ++i) if (!g.has(i)) g.reason[i] = L"capabilities unknown (pushcore did not answer)";
            m_assumedCaps = true;
            Log(std::format("d3d11: capabilities: pushcore_capabilities {} ({}); judged by the adapter: {} ({}, vendor {:04X}), assumed 0x{:X}",
                w.caps ? "failed" : "missing", caps.reason[0][0] ? caps.reason[0] : "no reason given", Narrow(g.name),
                Narrow(pm::FamilyName(g.family)), haveAdapter ? uint32_t(ad.VendorId) : 0u, g.available));
        }
        g.nrDials = (w.features2 & PUSHCORE_FEATURE2_NR_DIALS) != 0;   // W3d: an older core runs an NR Auto preset at the engine's default look
        pm::Costs costs;
        costs.card = pm::CardFactor(g.name, g.family);
        pmvs::LoadLearned(costs, g.name);
        m_src.w = st.width; m_src.h = st.height;
        m_src.fps = st.fps_num > 0 && st.fps_den > 0 ? double(st.fps_num) / st.fps_den : 23.976;
        m_src.hdr = IsHdr(col[3]); m_src.tenBit = ten; m_src.bppEq = -1;
        const HWND wnd = pmvs::MpvWindow();
        const double displayFps = std::atof(Opt(o, "display_fps", "0").c_str());
        const int displayHdr = Opt(o, "display_hdr").empty() ? -1 : std::atoi(Opt(o, "display_hdr").c_str());
        m_file = Opt(o, "file");   // round 8b: the player's file number (a new one: the route's gate starts from zero)
        // round 10: the route's counted cost of this file (a new file number: from zero, as Acquire resets the gate)
        if (!m_file.empty() && w.fileSeen && m_file != w.file) w.route.Reset();
        m_src.route = w.route.Term(); m_routeSeen.Take(w.route);
        m_disp = pmvs::ResolveDisplay(pm::QueryDisplay(wnd, s.vrr, g.nvidia()), wnd != nullptr, s.vrr, displayFps, displayHdr);
        // W4g: the NR cut hold of this file (Warm: a new instance in the same file keeps a switch-off made at a cut)
        if (m_file.empty() || !w.nrSeen || m_file != w.nrFile || !(s == w.nrSettings) || !(m_disp == w.nrDisp)) w.nrCut.NewFile();
        w.nrFile = m_file; w.nrSettings = s; w.nrDisp = m_disp; w.nrSeen = true;
        m_src.nrCut = w.nrCut.hold.state;
        m_choice = pm::Decide(pmvs::WithToneMapBy(s, true), m_src, m_disp, costs, g);   // pushcore tone-maps for an SDR display (displayHdr 0)
        m_settings = s; m_costs = costs; m_gpu = g;
        m_limited = col[0] != 2;
        std::wstring note;
        m_ps = pmvs::ToCore(s, m_choice, m_disp, m_src.w, m_src.h, m_src.hdr, m_disp.hdr, &note);
        // tests: a fixed multiplier whatever Auto says
        m_forceK = std::clamp(std::atoi(Opt(o, "force_multiplier", "0").c_str()), 0, pm::CoreCeiling());
        // tests: every written output compared with pushcore's frame it came from (Verify; a CPU readback per frame)
        { wchar_t v[4] = {}; m_verify = GetEnvironmentVariableW(L"PUSHMPC_ENGINE_VERIFY", v, 4) && v[0] == L'1' && !v[1]; }
        if (m_forceK) m_ps.multiplier = uint32_t(m_forceK);
        Log(std::format("d3d11: {}x{} {}, colour {}/{}/{}/{}; display {:.3f} Hz HDR {}; GPU {} ({}); Auto x{} SR {} -> {}x{}{}{}; Neural Rendering: {}",
            st.width, st.height, ten ? "P010" : "NV12", col[0], col[1], col[2], col[3], m_disp.refreshHz, m_disp.hdr ? "on" : "off", Narrow(g.name),
            Narrow(pm::FamilyName(g.family)), m_choice.multiplier, m_choice.sr ? "on" : "off", m_choice.outW, m_choice.outH,
            overrides.empty() ? "" : "; overridden:", overrides, Narrow(m_choice.cleanNote)));   // W4a: the NR note (incl. an older core's default look)

        m_runtimeRoot = runtimeRoot;
        if (!Acquire(coreDir, why)) {
            if (!m_assumedCaps || m_forceK || m_ps.multiplier <= 1) return false;
            // the assumed capabilities were wrong (files missing): play without frame generation rather than not at all
            Log("d3d11: open with the assumed frame generation failed (" + why + "): retrying without it");
            m_choice.multiplier = 1;
            m_ps = pmvs::ToCore(s, m_choice, m_disp, m_src.w, m_src.h, m_src.hdr, m_disp.hdr, nullptr);
            m_ps.multiplier = 1;
            why.clear();
            if (!Acquire(coreDir, why)) return false;
        }
        w.owned = true;
        m_owns = true;
        Fill(out);
        return true;
    }

    // ContentDetect's class (measured on the frames, content_tap.h): Auto decides again with it at the next submit
    void OnContent(int cls, bool cg, float conf) override { m_cdCls = cls; m_cdCg = cg; m_cdConf = conf; m_cdPending = true; }

    int Submit(const pmeng_image& src, int64_t ptsUs, uint32_t flags) override
    {
        Warm& w = W();
        std::lock_guard<std::mutex> lk(w.lock);
        if (src.mem != PMENG_MEM_D3D11 || !src.d3d11_texture) { err = "pushcore: expected a D3D11 texture"; return PMENG_ERROR; }
        if (w.core && !w.quick && GetTickCount64() - w.routeTick >= kRoutePollMs) {
            // round 10 ("Count the cost"): the route's state and measured work of the running full graph (never the quick
            // graph: it never arms), once a second as the filter's Auto tick (pm::RouteWatch: counted one share window
            // after the arm, only higher while armed, gone at the gate's disarm). The warm reload below runs inside this
            // submit, so a read never sees its warm-up.
            w.routeTick = GetTickCount64();
            PushCoreStats rs{}; rs.structSize = sizeof(rs);
            const bool statsOk = w.api->stats(w.core, &rs) == PUSHCORE_OK;
            const bool valid = statsOk && rs.structSize >= PUSHCORE_STATS_SIZE_ROUTE_COST;
            // W4g: NR Auto's hand-drawn switch-off waits for the next scene cut: pushcore's cut guard count (frame generation
            // only; NR at 1x: none, the hold lasts until a new file or an input change), stepped with the class the running
            // choice was made with; a release asks for one re-decide at once (below)
            if (statsOk && (w.features & PUSHCORE_FEATURE_CUT_COUNT)) w.nrCut.FeedCore(rs.cutGuardCuts);
            {
                const int was = w.nrCut.hold.state;
                const int now = w.nrCut.Step(m_settings.cleanUp == pm::kNrAuto && m_gpu.has(pm::kCapNr), m_settings.nrPreset, m_src.contentClass, m_src.contentCg, m_ps.nr != 0);
                if (now != was) Log(now == 2 ? std::format("d3d11: Neural Rendering Auto: scene cut ({} counted): switched off now (hand-drawn animation; until a settings change or the next file)", w.nrCut.cuts)
                                             : now == 1 ? std::format("d3d11: Neural Rendering Auto: held on until the next scene cut (hand-drawn animation measured; {} cuts counted so far)", w.nrCut.cuts)
                                             : std::format("d3d11: Neural Rendering Auto: the hold ended before a cut (the class changed, Neural Rendering stopped or Auto is off): no switch-off"));
            }
            const pm::RouteCost rc = pm::RouteCostFromStats(rs, valid);   // the filter's reader too (PushMpcRouteCost.h)
            const pm::RouteWatch::Event ev = w.route.Observe(valid, valid && rs.routeArmed != 0, rc, double(w.routeTick) / 1000.0);
            // round 15a: an arm again in this file counts the term an earlier arm measured at once (RouteWatch::Remembered)
            const bool remembered = ev == pm::RouteWatch::Event::Counted && w.route.Remembered();
            const pm::RouteCost shown = remembered ? w.route.Term() : rc;
            if (ev == pm::RouteWatch::Event::Counted) Log(std::format("d3d11: the held-frame route is armed and measured ({:.1f} ms per source frame{}: test {:.2f}, repair {:.2f} x {:.0f} %, hold compose {:.2f} x {:.0f} %{}): Auto decides again with it",
                                                                     pm::RouteMeanMs(shown), remembered ? ", the highest an earlier arm of this file measured (this arm's readings replace it when higher)" : "",
                                                                     std::max(0.0, shown.testMs), std::max(0.0, shown.repairMs), 100.0 * shown.repairShare, std::max(0.0, shown.composeMs), 100.0 * shown.composeShare, shown.lineInCompose ? ", line art in it" : ""));
            else if (ev == pm::RouteWatch::Event::Gone) Log("d3d11: the held-frame route disarmed (no held drawings now): its cost is no longer counted; nothing applies at once");
            else if (ev == pm::RouteWatch::Event::Grew) Log(std::format("d3d11: the held-frame route's measured work grew to {:.1f} ms per source frame (test {:.2f}, repair {:.2f} x {:.0f} %, hold compose {:.2f} x {:.0f} %{}): Auto decides again with it (a lower multiplier applies at once)",
                                                                        pm::RouteMeanMs(rc), std::max(0.0, rc.testMs), std::max(0.0, rc.repairMs), 100.0 * rc.repairShare, std::max(0.0, rc.composeMs), 100.0 * rc.composeShare, rc.lineInCompose ? ", line art in it" : ""));
        }
        // the route counted or gone since this instance's last decision: Auto again now (not paced by kRedecideMs: the
        // gate's own arm / disarm is the hysteresis); a new multiplier is a warm setSettings + reload below.
        // Round 12: the counted term grew since: Auto again now too, but only a lower frame generation multiplier is
        // applied (pm::RouteGrowthApplies, then the whole new choice); anything else waits for the next re-decide here (a
        // content change, the route's switch or a step-down; mpv has no paced cost re-decide as the filter's Auto loop).
        // A fixed Smoother or a forced multiplier stays: no growth path.
        const pm::RouteSeen::Due routeKind = m_routeSeen.Check(w.route);
        const bool routeDue = routeKind == pm::RouteSeen::Due::Switch;
        const bool routeGrew = routeKind == pm::RouteSeen::Due::Grew && m_settings.smoother == pm::kAuto && !m_forceK;
        if (routeKind == pm::RouteSeen::Due::Grew && !routeGrew) m_routeSeen.Take(w.route);
        // round 15a: the route disarmed and stayed so for one re-decide pace (kRedecideMs, this host's own): Auto again
        // without its cost (the filter's paced measured-cost path does this there); an arm again before it cancels it
        if (m_goneTick && (w.route.Counted() || w.route.Armed())) m_goneTick = 0;
        if (m_goneTick && GetTickCount64() - m_goneTick >= kRedecideMs) {
            m_goneTick = 0; m_cdPending = true;
            Log(std::format("d3d11: the held-frame route stayed disarmed for {} s: Auto decides again without its cost", kRedecideMs / 1000));
        }
        // P23: as the filter (m_quickPhase until RetireOld): while the quick graph plays or still delivers up to the
        // handover frame, a content change waits. Applied then on the full graph (live, or one warm reload), so the full
        // graph is built once and never thrown away for a re-decide; the quick graph keeps its own settings meanwhile.
        const bool quickPhase = w.quick || w.old;
        if (quickPhase && m_cdPending && !m_cdHeld) { m_cdHeld = true; Log(std::format("d3d11: content {} measured during the quick start: Auto decides again after the handover", m_cdCls)); }
        const bool cdDue = !quickPhase && m_cdPending && (m_cdApplied == 0 || GetTickCount64() - m_cdApplied >= kRedecideMs);
        // round 15a: the route disarmed since this instance's last decision: the running choice stays (a disarm applies
        // nothing at once; RouteWatch keeps the term for an arm again in this file). A higher multiplier comes with the next
        // re-decide here (a content change, the route staying disarmed for kRedecideMs above, or the route's own switch).
        // Named in the route's re-decide line (the harness reads it).
        if (routeKind == pm::RouteSeen::Due::Gone && !cdDue) {
            Log(std::format("d3d11: Auto again (held-frame route disarmed: its cost no longer counted): x{} -> x{} [stopped at: {}]; predicted {:.1f} ms of {:.1f} ms budget; the choice stays (a disarm applies nothing at once)",
                            m_ps.multiplier, m_ps.multiplier, Narrow(m_choice.stoppedAt), m_choice.predictedMs, m_choice.budgetMs));
            m_routeSeen.Take(w.route);
            m_goneTick = std::max<ULONGLONG>(1, GetTickCount64());
        }
        // W4g: the NR hold released at a cut: one re-decide now (not paced; never in the quick phase: it waits for the handover)
        const bool nrRelease = !quickPhase && w.nrCut.release;
        const bool growOnly = routeGrew && !cdDue && !nrRelease;   // entered for the grown term alone: only a step-down applies
        if (routeDue || routeGrew || cdDue || nrRelease) {
            // a measured class change: Auto again with it; a different core setting (animation, its extras, the anime
            // upscaler) is applied warm (setSettings + reload), at most once per kRedecideMs, never with a source frame
            // still inside: the reload drops pushcore's queue (the held-frame route's look-ahead, up to a dozen frames).
            // nativefix NF1/NF2 (mpv-native 46289431872): the re-decide at 2.0 s closed a just-armed quick graph with 6
            // sources inside, 480 in, 4722 out = 6 real and 63 generated frames short. So: no new submit (BUSY; the
            // filter keeps taking outputs) until they are out (pushcore's own no-ingest flush), bounded (core_out_map.h)
            m_src.contentClass = m_cdCls; m_src.contentConf = m_cdConf; m_src.contentCg = m_cdCg;
            // the armed held-frame route's measured work as Decide's own term (round 10: counted, as the filter does)
            m_src.route = w.route.Term();
            const bool routeCounted = w.route.Counted();
            // W4g: the NR cut hold with the class this Decide sees (a measured hand-drawn class while NR runs: held on until the
            // next cut; released: off); at the release no frame generation raise rides it (pm::NrDueRouteMultiplier)
            m_src.nrCut = w.nrCut.Step(m_settings.cleanUp == pm::kNrAuto && m_gpu.has(pm::kCapNr), m_settings.nrPreset, m_src.contentClass, m_src.contentCg, m_ps.nr != 0);
            const bool nrDue = pm::NrCutDue(m_src.nrCut, m_ps.nr != 0);
            pm::Choice c = pm::Decide(pmvs::WithToneMapBy(m_settings, true), m_src, m_disp, m_costs, m_gpu);
            if (nrDue) c.multiplier = int(pm::NrDueRouteMultiplier(true, uint32_t(m_choice.multiplier), uint32_t(c.multiplier)));
            PushCoreSettings ps = pmvs::ToCore(m_settings, c, m_disp, m_src.w, m_src.h, m_src.hdr, m_disp.hdr, nullptr);
            if (m_forceK) ps.multiplier = uint32_t(m_forceK);
            // round 12: for a grown term alone, only a lower multiplier changes anything (then the whole new choice)
            const bool change = std::memcmp(&ps, &m_ps, sizeof(ps)) != 0 && c.outW == m_choice.outW && c.outH == m_choice.outH
                                && (!growOnly || [&] {
                                    pm::Choice r = m_choice, n = c; if (m_forceK) r.multiplier = n.multiplier = m_forceK;
                                    return pm::RouteGrowthApplies(r, n);   // round 12d: any FG step-down Decide now asks for
                                }());
            bool losing = false;   // round 15a: frames of the old multiplier still inside: the reload drops them (no live apply)
            if (change) {
                const uint64_t inside = uint64_t(m_pending.size()) + (m_submitted > m_map.Done() ? m_submitted - m_map.Done() : 0);
                const ULONGLONG now = GetTickCount64();
                if (inside && !m_cdDrainTick) { m_cdDrainTick = now; m_cdDrainFrom = inside; }
                const pmeng_core::Redecide g = pmeng_core::RedecideGate(inside, m_cdDrainTick ? now - m_cdDrainTick : 0, pmeng_core::kRedecideDrainMs);
                losing = g == pmeng_core::Redecide::ApplyLosing;
                if (g == pmeng_core::Redecide::Wait) {
                    // round 5: pushcore sends its queue now (pushcore_drain; it takes no submit until the reload, the
                    // reopen's close or drain 0) instead of after its 250 ms no-ingest flush; the bound stays as backstop
                    if (w.drain && w.core) { Lock(); (void)w.drain(w.core, 1); Unlock(); }
                    return PMENG_BUSY;   // w.lock is released; the decoder lock was not taken
                }
                if (m_cdDrainTick)
                    Log(g == pmeng_core::Redecide::Apply ? std::format("d3d11: content change: the {} source frame(s) inside pushcore came out first ({} ms without a new submit)", m_cdDrainFrom, now - m_cdDrainTick)
                                                         : std::format("d3d11: content change: {} of {} source frame(s) still inside pushcore after {} ms: applied anyway (they are dropped)", inside, m_cdDrainFrom, now - m_cdDrainTick));
                m_cdDrainTick = 0;
            } else {
                // the class went back while waiting: a later re-decide waits afresh, and pushcore takes source frames again
                if (m_cdDrainTick && w.drain && w.core) { Lock(); (void)w.drain(w.core, 0); Unlock(); }
                m_cdDrainTick = 0;
            }
            if (!growOnly || change) m_cdPending = false;   // a content change still waiting keeps its own (paced) re-decide
            (void)w.nrCut.TakeRelease();                    // W4g: one-shot (a choice that cannot apply now does not loop)
            if (m_cdHeld && cdDue && !change) { m_cdHeld = false; Log(std::format("d3d11: content {}: Auto decided again after the handover: the choice stays", m_cdCls)); }
            const double routeWasMs = m_routeSeen.ms;
            m_routeSeen.Take(w.route);
            // the route's own re-decide: the line names its measured cost and where Auto stopped (the harness reads it)
            const std::string routeLine = !routeDue ? std::string()
                : std::format("d3d11: Auto again ({}): x{} -> x{} [stopped at: {}]; predicted {:.1f} ms of {:.1f} ms budget{}", routeCounted
                                  ? std::format("held-frame route armed: its measured {:.1f} ms counted", pm::RouteMeanMs(m_src.route)) : std::string("held-frame route disarmed: its cost no longer counted"),
                              m_ps.multiplier, ps.multiplier, Narrow(c.stoppedAt), c.predictedMs, c.budgetMs, c.routeMs > 0 ? std::format(" (with the armed held-frame route's measured {:.1f} ms)", c.routeMs) : std::string());
            if (routeDue && !change) Log(routeLine + "; the choice stays");
            // round 12: a grown term's re-decide, the same way
            const std::string growLine = !growOnly ? std::string()
                : std::format("d3d11: the held-frame route's measured work grew to {:.1f} ms (counted before: {:.1f} ms): frame generation {} [stopped at: {}]; predicted {:.1f} ms of {:.1f} ms budget",
                              pm::RouteMeanMs(m_src.route), routeWasMs, change ? std::format("steps down to {}x q{} (was {}x q{})", ps.multiplier, c.fgQuality, m_ps.multiplier, m_choice.fgQuality) : std::format("still fits {}x", m_ps.multiplier),
                              Narrow(c.stoppedAt), c.predictedMs, c.budgetMs);
            if (growOnly && !change) {
                // what the new choice would change besides the multiplier (it waits: named so a log shows what runs)
                std::string rest;
                auto diff = [&](const char* n, auto a, auto b) { if (a != b) rest += std::format("{}{} {} -> {}", rest.empty() ? "" : ", ", n, a, b); };
                diff("method", m_ps.fgBackend, ps.fgBackend); diff("quality", m_ps.vfgQuality, ps.vfgQuality); diff("tier", m_ps.fgTier, ps.fgTier);
                diff("lite", m_ps.fgLite, ps.fgLite); diff("cut guard", m_ps.cutGuard, ps.cutGuard); diff("upscaler", m_ps.sr, ps.sr);
                diff("upscaler level", m_ps.srQuality, ps.srQuality); diff("held frames", m_ps.heldFrames, ps.heldFrames); diff("holds", m_ps.holdFlags, ps.holdFlags);
                diff("animation mode", m_ps.animationMode, ps.animationMode); diff("Neural Rendering", m_ps.nr, ps.nr); diff("deband", m_ps.deband, ps.deband);
                if (rest.empty() && std::memcmp(&ps, &m_ps, sizeof(ps)) != 0) rest = "other settings";
                Log(growLine + (rest.empty() ? std::string() : "; not applied now (" + rest + "): it waits for the next re-decide here (a content change or the route's switch)"));
            }
            if (change) {
                const PushCoreSettings old = m_ps; const pm::Choice oldC = m_choice;
                m_ps = ps; m_choice = c; m_cdApplied = GetTickCount64();
                W().route.Hold(double(GetTickCount64()) / 1000.0);   // round 12c: the new graph's route shares refill first
                std::string why;
                // round 15a: pushcore's live path first (a multiplier no higher than the graph's own: no reload, the
                // upscaler and the rest stay); anything it refuses is the warm setSettings + reload as before (Acquire)
                if ((!losing && ApplyLive()) || Acquire(W().dllPath.substr(0, W().dllPath.find_last_of(L'\\')), why)) {
                    if (routeDue) Log(routeLine);
                    if (growOnly) Log(growLine);
                    Log(std::format("d3d11: content {} -> Auto again: animation {}, x{}{}; Neural Rendering: {}", m_cdCls, c.animation ? (c.drawnCg ? "on (rendered CG)" : "on") : "off", c.multiplier,
                                    m_cdHeld ? " (held until after the handover)" : "", Narrow(c.cleanNote)));
                    m_cdHeld = false;
                }
                else { Log("d3d11: content change not applied (" + why + "): keeping the open settings"); m_ps = old; m_choice = oldC; if (!Acquire(W().dllPath.substr(0, W().dllPath.find_last_of(L'\\')), why)) { err = why; return PMENG_ERROR; } }
            }
        }
        // the frame's own colour and HDR10 static metadata: reopen once if the guess was wrong (format of the pool stays;
        // tags follow the core). Unlike colour, a frame without static metadata means none (0), never the cached stream's.
        const std::array<float, 3> fm = { src.mastering_peak_nits, src.max_cll_nits, src.max_fall_nits };
        m_dv = pm::DvOfRpu(src.dovi, src.dovi_rpu_profile, src.dovi_bl_full_range != 0);   // the newest frame's Dolby Vision (Fill)
        const std::array<float, 3> om = { m_st.mastering_peak_nits, m_st.max_cll_nits, m_st.max_fall_nits };
        const std::array<int32_t, 4> fc = { src.range ? src.range : m_col[0], src.matrix != 2 && src.matrix ? src.matrix : m_col[1],
                                            src.primaries != 2 && src.primaries ? src.primaries : m_col[2], src.transfer != 2 && src.transfer ? src.transfer : m_col[3] };
        w.colours[std::make_tuple(m_st.width, m_st.height, m_st.fmt, m_st.fps_num, m_st.fps_den)] = { fc, fm };
        if (fc != m_col || fm != om) {
            if (!m_pending.empty() || m_sinceOpen > 0) { /* mid-stream colour change: keep going with the open core */ }
            else {
                Log(std::format("d3d11: colour {}/{}/{}/{} (mastering peak {} MaxCLL {} MaxFALL {}) differs from the guess: reopening", fc[0], fc[1], fc[2], fc[3], fm[0], fm[1], fm[2]));
                m_col = fc; m_st.mastering_peak_nits = fm[0]; m_st.max_cll_nits = fm[1]; m_st.max_fall_nits = fm[2]; m_src.hdr = IsHdr(fc[3]);
                m_ps = pmvs::ToCore(m_settings, m_choice, m_disp, m_src.w, m_src.h, m_src.hdr, m_disp.hdr, nullptr);
                if (m_forceK) m_ps.multiplier = uint32_t(m_forceK);
                std::string why;
                if (!Acquire(W().dllPath.substr(0, W().dllPath.find_last_of(L'\\')), why)) { err = why; return PMENG_ERROR; }
            }
        }
        Lock();
        const int can = w.api->canSubmit(w.core);
        if (!can) { Unlock(); return PMENG_BUSY; }
        PushCoreSubmitTiming t = {};
        t.structSize = PUSHCORE_SUBMIT_TIMING_SIZE_V2;
        t.streamNow100ns = INT64_MIN;   // no presentation clock: the full group, always
        const bool disc = (flags & PMENG_SUBMIT_DISCONTINUITY) || m_sinceOpen == 0;
        const int r = w.api->submit2(w.core, static_cast<ID3D11Texture2D*>(src.d3d11_texture), src.d3d11_slice, ptsUs * 10,
                                     disc ? PUSHCORE_SUBMIT_DISCONTINUITY : 0u, &t);
        if (r == PUSHCORE_OK && w.quick) Handover(w, src, ptsUs * 10);
        if (r == PUSHCORE_OK && content && m_cdState >= 0) {
            // ContentDetect: the cell grid (+ the thumbnail about once a second) of this decoder texture on the GPU
            if (m_cdState == 0) {
                std::string why;
                m_cdState = m_cd.Init(m_dev.Get(), m_st.width, m_st.height, m_st.fmt == PMENG_FMT_P010, m_limited, why) ? 1 : -1;
                if (m_cdState < 0) Log("d3d11: content not measured on the GPU: " + why);
            }
            if (m_cdState > 0) m_cd.Record(m_ctx.Get(), static_cast<ID3D11Texture2D*>(src.d3d11_texture), src.d3d11_slice, double(ptsUs) / 1e6, disc, *content);
        }
        Unlock();
        if (r == PUSHCORE_BUSY) return PMENG_BUSY;
        if (r != PUSHCORE_OK) { err = std::format("pushcore_submit2 -> {}: {}", r, w.api->lastError(w.core)); return r == PUSHCORE_DEVICE_LOST ? PMENG_DEVICE_LOST : PMENG_ERROR; }
        m_map.Submitted(m_submitted, ptsUs * 10);   // what pushcore was given (w.lock is held)
        ++m_submitted; ++m_sinceOpen;
        return PMENG_OK;
    }

    int Peek(pmeng_out_info& info, uint32_t timeoutMs) override
    {
        Warm& w = W();
        const ULONGLONG until = GetTickCount64() + timeoutMs;
        for (;;) {
            {
                std::lock_guard<std::mutex> lk(w.lock);
                if (m_pending.empty()) {
                    PushCoreFrame fr[16]; uint32_t n = 0;
                    PushCore* src = w.old ? w.old : w.core;   // fast start: the quick graph until its last frame
                    Lock();
                    const int r = w.api->poll(src, fr, 16, &n, 0);   // never wait while holding the decoder's lock
                    PushCoreStats ps{}; ps.structSize = sizeof(ps);
                    if (r == PUSHCORE_OK && !n && src == w.old && w.api->stats(src, &ps) == PUSHCORE_OK && ps.pendingFrames == 0) RetireOld(w, "drained");
                    Unlock();
                    if (r != PUSHCORE_OK && r != PUSHCORE_BUSY) { err = std::format("pushcore_poll -> {}: {}", r, w.api->lastError(src)); return PMENG_ERROR; }
                    if (src == w.core && n) SyncOutputInfo(w.api, w.core, w.out, [](const std::string& l) { Log("d3d11: " + l); });   // describe() then hands it on
                    for (uint32_t i = 0; i < n; ++i) {
                        if (src == w.core && w.discardUpTo != INT64_MIN) {
                            if (fr[i].pts100ns <= w.discardUpTo) { Lock(); w.api->presented(src, fr[i].lease, nullptr); Unlock(); continue; }
                            w.discardUpTo = INT64_MIN;
                        }
                        Item it; it.fr = fr[i]; it.core = src;
                        // by its timestamp (core_out_map.h): a held-frame span's outputs land on their own sources
                        uint64_t so = 0; uint32_t sub = 0, mul = 0;
                        if (!m_map.Map(fr[i].pts100ns, std::max<uint32_t>(w.out.multiplier, 1), so, sub, mul)) { Lock(); w.api->presented(src, fr[i].lease, nullptr); Unlock(); continue; }
                        it.info.source = so; it.info.subframe = sub; it.info.multiplier = mul;
                        it.info.generated = fr[i].kind == PUSHCORE_FRAME_REAL ? 0 : 1;
                        if (fr[i].kind == PUSHCORE_FRAME_REAL) ++m_realOut;
                        m_pending.push_back(it);
                        if (src == w.old && fr[i].kind == PUSHCORE_FRAME_REAL && fr[i].pts100ns >= w.handoverPts) RetireOld(w, "after its last frame");
                    }
                }
                if (!m_pending.empty()) { info = m_pending.front().info; return 1; }
            }
            if (timeoutMs == 0 || GetTickCount64() >= until) return 0;
            Sleep(1);
        }
    }

    int Write(const pmeng_image& dst) override
    {
        Warm& w = W();
        std::lock_guard<std::mutex> lk(w.lock);
        if (m_pending.empty()) { err = "write without an output"; return PMENG_ERROR; }
        Item it = m_pending.front();
        m_pending.pop_front();
        if (dst.mem != PMENG_MEM_D3D11 || !dst.d3d11_texture) { w.api->presented(it.core, it.fr.lease, nullptr); err = "pushcore: expected a D3D11 output texture"; return PMENG_ERROR; }
        auto* out = static_cast<ID3D11Texture2D*>(dst.d3d11_texture);
        Lock();
        if (it.fr.readyFence && m_ctx4) m_ctx4->Wait(it.fr.readyFence, it.fr.readyValue);
        D3D11_TEXTURE2D_DESC sd = {}, dd = {};
        it.fr.texture->GetDesc(&sd);
        out->GetDesc(&dd);
        const UINT ow = std::min<UINT>(dst.width, it.fr.width ? it.fr.width : w.out.width), oh = std::min<UINT>(dst.height, it.fr.height ? it.fr.height : w.out.height);
        std::string e;
        bool ok;
        if (sd.Format == dd.Format) {
            D3D11_BOX box = { 0, 0, 0, ow, oh, 1 };
            m_ctx->CopySubresourceRegion(out, D3D11CalcSubresource(0, dst.d3d11_slice, dd.MipLevels), 0, 0, 0, it.fr.texture, 0, &box);
            ok = true;
        } else {
            ok = Draw(it.fr.texture, sd.Format, out, dd, dst.d3d11_slice, ow, oh, e);
        }
        if (ok && m_verify) Verify(it, sd, out, dd, dst.d3d11_slice, ow, oh);
        w.api->presented(it.core, it.fr.lease, m_ctx.Get());
        Unlock();
        if (!ok) { err = e; return PMENG_ERROR; }
        ++m_written;
        if (it.info.generated) ++m_generated;
        return PMENG_OK;
    }

    int Skip() override
    {
        Warm& w = W();
        std::lock_guard<std::mutex> lk(w.lock);
        if (m_pending.empty()) return PMENG_OK;
        Lock();
        w.api->presented(m_pending.front().core, m_pending.front().fr.lease, nullptr);
        Unlock();
        m_pending.pop_front();
        return PMENG_OK;
    }
    uint32_t Pending() override
    {
        std::lock_guard<std::mutex> lk(W().lock);
        // the sources whose own slot has not come out (pushcore's look-ahead holds up to a dozen with held-frame re-timing)
        return uint32_t(m_pending.size()) + uint32_t(m_submitted > m_map.Done() ? m_submitted - m_map.Done() : 0);
    }
    int Flush() override
    {
        Warm& w = W();
        std::lock_guard<std::mutex> lk(w.lock);
        Lock();
        ReturnAll();
        if (w.old) {
            PushCoreFrame of[16]; uint32_t on = 0;
            while (w.api->poll(w.old, of, 16, &on, 0) == PUSHCORE_OK && on) { for (uint32_t i = 0; i < on; ++i) w.api->presented(w.old, of[i].lease, nullptr); on = 0; }
            RetireOld(w, "seek");
        }
        w.discardUpTo = INT64_MIN;
        if (w.retired) { CloseAsync(w.api, w.retired, "the quick graph"); w.retired = nullptr; }   // a seek: a quiet moment
        const int r = w.api->flush(w.core);
        Unlock();
        m_realOut = m_submitted; m_map.Reset(m_submitted);
        m_sinceOpen = 0; m_cdDrainTick = 0;   // a seek: nothing is inside any more (a waiting re-decide applies now)
        if (r != PUSHCORE_OK) { err = std::format("pushcore_flush -> {}: {}", r, w.api->lastError(w.core)); return PMENG_ERROR; }
        return PMENG_OK;
    }
    std::string Stats() override
    {
        Warm& w = W();
        std::lock_guard<std::mutex> lk(w.lock);
        PushCoreStats s{}; s.structSize = sizeof(s);
        std::string extra;
        if (w.core && w.api->stats(w.core, &s) == PUSHCORE_OK)
            extra = std::format("; pushcore: {} submitted, {} generated, {} skipped, {} busy, cut guard {} ({} cuts)", s.submitted, s.generated, s.skippedGenerated, s.busy,
                                s.cutGuardActive ? "on" : "off", s.cutGuardCuts);
        if (m_verify) extra += std::format("; verify: {} of {} written frames differ from pushcore's frame ({} not compared)", m_verifyBad, m_verifyN, m_verifySkip);
        return std::format("pushcore d3d11: {} sources, {} outputs ({} generated){}", m_submitted, m_written, m_generated, extra);
    }

private:
    struct Item { PushCoreFrame fr{}; pmeng_out_info info{}; PushCore* core = nullptr; };

    void Lock() { if (m_lock) m_lock(m_lockCtx); }
    void Unlock() { if (m_unlock) m_unlock(m_lockCtx); }
    void ReturnAll()
    {
        Warm& w = W();
        for (auto& it : m_pending) w.api->presented(it.core, it.fr.lease, nullptr);
        m_pending.clear();
    }

    // Round 15a: a re-decide's new settings through pushcore's live path (pushcore_applySettings), under w.lock: a frame
    // generation multiplier no higher than the running graph's own changes on that graph (PushCoreGpu.cpp
    // setLiveMultiplier), as do the parameters PushFPS applies live; no reload, so mpv's Submit does not wait for a rebuild.
    // Called after the re-decide's drain (nothing inside: the output map's multiplier changes between sources). false =
    // refused (another method, upscaler, holds, a higher multiplier, the quick graph): the warm reload (Acquire) follows.
    bool ApplyLive()
    {
        Warm& w = W();
        if (!w.core || w.quick || w.old || !w.api || !w.api->applySettings || w.device != m_dev.Get()) return false;
        pmvs::FitCore(m_ps, w.features);   // P40: Animation Off's flash test only with a core that has it
        const ULONGLONG t0 = GetTickCount64();
        Lock();
        int r = w.api->setSettings(w.core, &m_ps);
        if (r == PUSHCORE_OK) r = w.api->applySettings(w.core);
        PushCoreOutputInfo oi{};
        if (r == PUSHCORE_OK) w.api->outputInfo(w.core, &oi);
        Unlock();
        if (r != PUSHCORE_OK) return false;
        w.settings.assign(reinterpret_cast<const uint8_t*>(&m_ps), reinterpret_cast<const uint8_t*>(&m_ps) + sizeof(m_ps));
        w.out = oi;
        Log(std::format("d3d11: core settings applied live (source frame {}) in {} ms: {}", m_submitted, GetTickCount64() - t0, w.out.description));
        return true;
    }

    bool Acquire(const std::wstring& coreDir, std::string& why)
    {
        Warm& w = W();
        PushCoreStreamInfo si = {};
        si.structSize = sizeof(si);
        si.width = m_st.width; si.height = m_st.height;
        si.format = m_st.fmt == PMENG_FMT_P010 ? PUSHCORE_INPUT_P010 : PUSHCORE_INPUT_NV12;
        si.fpsNum = m_st.fps_num; si.fpsDen = m_st.fps_den;
        si.range = m_col[0]; si.matrix = m_col[1]; si.primaries = m_col[2]; si.transfer = m_col[3];
        si.masteringPeakNits = m_st.mastering_peak_nits; si.maxCllNits = m_st.max_cll_nits; si.maxFallNits = m_st.max_fall_nits;
        si.displayHdr = m_disp.hdr ? 1u : 0u;
        pmvs::FitCore(m_ps, w.features);   // P40: Animation Off's flash test only with a core that has it
        std::vector<uint8_t> settings(reinterpret_cast<const uint8_t*>(&m_ps), reinterpret_cast<const uint8_t*>(&m_ps) + sizeof(m_ps));
        std::vector<uint8_t> key(reinterpret_cast<const uint8_t*>(&si), reinterpret_cast<const uint8_t*>(&si) + sizeof(si));
        const ULONGLONG t0 = GetTickCount64();
        const char* how = "open (cold)";
        Lock();
        // round 8b: the player's file number (the file option; mpv re-creates this filter on every seek with the same one): a
        // new number = a new file, and a reused core's route gate starts from zero (every decision from THIS video); the
        // same file with a core closed and opened again (the content re-decide's quick graph reopen, a failed reload)
        // hands the gate on through the host (pushcore_routeState before the close, pushcore_routeAdopt after the open:
        // one core alive at a time, the close order unchanged). No number (a user's own --vf): as before.
        const bool newFile = !m_file.empty() && w.fileSeen && m_file != w.file;
        w.file = m_file; w.fileSeen = true;
        std::vector<uint8_t> gate;
        auto keepGate = [&] {
            if (!w.routeState || !w.core || newFile || !(w.device == m_dev.Get() && w.key == key)) return;
            uint8_t b[PUSHCORE_ROUTE_STATE_MAX]; uint32_t n = 0;
            if (w.routeState(w.core, b, sizeof(b), &n) == PUSHCORE_OK) gate.assign(b, b + n);
        };
        if (w.core && w.quick && !(w.device == m_dev.Get() && w.key == key && w.settings == settings)) {
            // the quick graph cannot take other settings (a reload there would start NGX inline): open again
            keepGate();
            DropQuick(w); w.api->close(w.core); w.core = nullptr; how = "reopen (quick start dropped)";
        }
        if (w.core && w.device == m_dev.Get() && w.key == key) {
            if (w.settings == settings) { w.api->flush(w.core); how = w.quick ? "flush (quick graph reused, the full graph follows)" : "flush (warm core reused)"; }
            else if (w.api->setSettings(w.core, &m_ps) == PUSHCORE_OK && w.api->reload(w.core) == PUSHCORE_OK) { how = "setSettings + reload (warm)"; }
            else { keepGate(); w.api->close(w.core); w.core = nullptr; }
            if (w.core && newFile && w.routeReset) { w.routeReset(w.core); Log("d3d11: a new file: the route's gate starts from zero"); }
        } else if (w.core) {
            DropQuick(w);
            w.api->close(w.core); w.core = nullptr; how = "reopen (stream or device changed)";
        }
        if (!w.core) {
            // as the filter and the VapourSynth route open it: the runtime root is PushFPS's folder for pushcore (its
            // runtime\ and runtime_local\ hold the VFG, VSR and FidelityFX files); the core folder only gives the shaders.
            // (R-MN1: with the core folder as that root, every frame generation backend failed to start.)
            const std::wstring root = m_runtimeRoot.empty() ? coreDir : m_runtimeRoot;
            const std::wstring shaders = coreDir + L"\\shaders";
            PushCoreConfig cfg = {};
            cfg.structSize = sizeof(cfg); cfg.abiVersion = PUSHCORE_ABI_VERSION;
            cfg.pushfpsDir = root.c_str(); cfg.dataDir = L""; cfg.runtimeDir = nullptr;
            cfg.sr = -1; cfg.fg = -1; cfg.multiplier = -1; cfg.vfgQuality = -1;
            cfg.shaderDir = DirExists(shaders) ? shaders.c_str() : nullptr;
            cfg.settings = &m_ps;
            const std::wstring coreLog = CoreLogPath();   // pushcore's own lines (the held-frame route, the cut guard ...)
            cfg.logFile = coreLog.empty() ? nullptr : coreLog.c_str();
            char eb[1024] = {};
            std::string qwhy;
            if (QuickWanted(w, qwhy)) {
                PushCoreSettings qs = m_ps;
                qs.srMethod = PUSHCORE_SR_METHOD_NIS; qs.nr = 0; if (qs.cutGuard & 2) qs.cutGuard &= ~2;
                cfg.settings = &qs;
                cfg.flags = PUSHCORE_FLAG_NO_WARM_CACHE;   // the quick graph has no NGX stage; the full graph keeps the cache
                // NVIDIA Image Scaling (round 10, the user's "Use NIS", as the filter); Route B (the driver's RTX VSR through
                // the D3D11 video processor where it answers) only with PUSHMPC_FILTER_QuickVsr=1, for A/B runs
                wchar_t qv[8] = {};
                const bool quickVsr = (w.features & PUSHCORE_FEATURE_QUICK_VSR) && GetEnvironmentVariableW(L"PUSHMPC_FILTER_QuickVsr", qv, 8) && qv[0] == L'1';
                if (quickVsr) cfg.flags |= PUSHCORE_FLAG_QUICK_VSR;
                // round 8 ("Wait for the full setup."): the held-frame route waits for the full graph (Handover)
                if (w.routeHandover) cfg.flags |= PUSHCORE_FLAG_QUICK_GRAPH;
                w.core = w.api->open(&cfg, &si, m_dev.Get(), eb, sizeof(eb));
                cfg.settings = &m_ps; cfg.flags = 0;
                if (w.core && quickVsr) {
                    PushCoreStats qs = {}; qs.structSize = sizeof(qs);
                    if (w.api->stats(w.core, &qs) == PUSHCORE_OK) Log(std::string("d3d11: quick graph upscales with ") + (qs.quickVsr ? "the driver's RTX VSR (D3D11 video processor; PUSHMPC_FILTER_QuickVsr 1)" : "NVIDIA Image Scaling (driver RTX VSR did not answer)"));
                } else if (w.core) Log("d3d11: quick graph upscales with NVIDIA Image Scaling (the driver's RTX VSR only with PUSHMPC_FILTER_QuickVsr 1)");
                if (w.core) { how = "open (cold): quick graph, the full graph follows"; StartFull(w, root, shaders, si); }
                else Log(std::string("d3d11: quick graph did not open (") + (eb[0] ? eb : "failed") + "): the full graph opens now");
            } else Log("d3d11: quick start not used (" + qwhy + ")");
            if (!w.core) {
                eb[0] = 0;
                w.core = w.api->open(&cfg, &si, m_dev.Get(), eb, sizeof(eb));
                if (w.core) w.fullOpened = true;
            }
            if (!w.core) { Unlock(); why = std::string("pushcore_open: ") + (eb[0] ? eb : "failed"); return false; }
            // round 8b: the gate of the core closed above for this same file, before the new core's first frame
            if (!gate.empty() && w.routeAdopt) {
                const int ar = w.routeAdopt(w.core, gate.data(), uint32_t(gate.size()));
                Log(ar == PUSHCORE_OK ? std::string("d3d11: the route's gate of the core before (the same file) handed to the reopened core") : std::format("d3d11: pushcore_routeAdopt -> {}: the reopened core measures afresh", ar));
            }
        }
        w.device = m_dev.Get(); w.key = key; w.settings = settings;
        w.out = {};
        w.api->outputInfo(w.core, &w.out);
        Unlock();
        m_sinceOpen = 0; m_realOut = m_submitted; m_map.Reset(m_submitted);
        // round 10: the source frames submitted before this core (re)start, so a judge can count the generated frames per
        // multiplier when Auto changes it mid-stream (the held-frame route counted / gone)
        Log(std::format("d3d11: core {} (source frame {}) in {} ms: {}", how, m_submitted, GetTickCount64() - t0, w.out.description));
        return true;
    }

    // as the filter's QuickStartWanted: NVIDIA, frame generation that starts without NGX, an NGX stage in the full graph
    // (RTX VSR / Neural Rendering), no RTX Video HDR, and no full graph opened before in this process (its NGX core is warm)
    bool QuickWanted(const Warm& w, std::string& why) const
    {
        wchar_t v[8] = {};
        if (GetEnvironmentVariableW(L"PUSHMPC_FILTER_QuickStart", v, 8) && v[0] == L'0') { why = "switched off (QuickStart 0)"; return false; }
        // PUSHMPC_TEST_QUICK_ANY_GPU=1 (tests only: the stub core on WARP): no GPU and no warm-core condition
        wchar_t anyGpu[8] = {};
        const bool test = GetEnvironmentVariableW(L"PUSHMPC_TEST_QUICK_ANY_GPU", anyGpu, 8) && anyGpu[0] == L'1';
        DXGI_ADAPTER_DESC ad{};
        if (!test && (!AdapterOf(m_dev.Get(), ad) || ad.VendorId != 0x10DE)) { why = "not an NVIDIA GPU"; return false; }
        if (m_ps.multiplier < 2) { why = "no frame generation"; return false; }
        if (m_ps.fgBackend != PUSHCORE_FG_VFG && m_ps.fgBackend != PUSHCORE_FG_NVOF && m_ps.fgBackend != PUSHCORE_FG_FSR) { why = "the frame generation method needs NGX"; return false; }
        if (m_ps.videoHdr) { why = "RTX Video HDR sets the output signal"; return false; }
        if (!((m_ps.sr && m_ps.srMethod == PUSHCORE_SR_METHOD_RTX) || m_ps.nr)) { why = "no NGX stage: the full graph opens fast"; return false; }
        if (w.fullOpened && !test) { why = "a full graph opened before in this mpv: its NGX core is warm"; return false; }
        return true;
    }
    // the full graph on a worker: pushcore_open with the GPU-only warm-up, no decoder lock; handed to Submit through Warm
    void StartFull(Warm& w, const std::wstring& root, const std::wstring& shaders, const PushCoreStreamInfo& si)
    {
        w.quick = true; w.nextDone = false; w.next = nullptr; w.nextErr.clear(); w.quickTick = GetTickCount64();
        const uint64_t gen = ++w.gen;
        const PushCoreApi* api = w.api;
        ComPtr<ID3D11Device> dev = m_dev;
        const PushCoreSettings ps = m_ps;
        const bool shaderDir = DirExists(shaders);
        std::thread([api, dev, ps, si, root, shaders, shaderDir, gen] {
            { Warm& w0 = W(); std::lock_guard<std::mutex> lk(w0.lock); if (w0.gen != gen) return; }
            PushCoreConfig cfg = {};
            cfg.structSize = sizeof(cfg); cfg.abiVersion = PUSHCORE_ABI_VERSION;
            cfg.pushfpsDir = root.c_str(); cfg.dataDir = L""; cfg.runtimeDir = nullptr;
            cfg.sr = -1; cfg.fg = -1; cfg.multiplier = -1; cfg.vfgQuality = -1;
            cfg.shaderDir = shaderDir ? shaders.c_str() : nullptr;
            cfg.settings = &ps;
            const std::wstring coreLog = CoreLogPath();
            cfg.logFile = coreLog.empty() ? nullptr : coreLog.c_str();
            cfg.flags = PUSHCORE_FLAG_WARMUP_GPU_ONLY;
            char eb[1024] = {};
            const ULONGLONG t0 = GetTickCount64();
            PushCore* core = api->open(&cfg, &si, dev.Get(), eb, sizeof(eb));
            Log(std::format("d3d11: quick start: the full graph {} in {} ms{}", core ? "opened" : "did not open", GetTickCount64() - t0, core ? std::string() : std::string(": ") + eb));
            Warm& w = W();
            std::lock_guard<std::mutex> lk(w.lock);
            if (w.gen != gen || !w.quick) { if (core) CloseAsync(api, core, "the full graph (no longer wanted)"); return; }
            w.next = core; w.nextErr = eb; w.nextDone = true;
            if (core) w.fullOpened = true;
        }).detach();
    }
    // at a submit (w.lock and the decoder lock held; source frame pts just went into the quick graph): the full graph gets the
    // same frame as its first one (its own output for it is dropped), the quick graph delivers up to and including it
    void Handover(Warm& w, const pmeng_image& src, int64_t pts100ns)
    {
        if (!w.quick || w.old || !w.nextDone) return;
        PushCore* next = w.next; w.next = nullptr; w.quick = false;
        // round 8: the quick graph that stays is the graph from here (its route arms by its own evidence)
        auto stays = [&] { if (w.routeHandover) w.routeHandover(w.core, nullptr); };
        if (!next) { stays(); Log("d3d11: quick start: the full graph did not open (" + w.nextErr + "): the quick graph stays"); return; }
        // round 8: the full graph takes the quick graph's route gate before its first frame (re-timing from that frame
        // when the evidence already says so; the quick graph never armed the route)
        const int hr = w.routeHandover ? w.routeHandover(w.core, next) : PUSHCORE_ERROR;
        PushCoreSubmitTiming t = {};
        t.structSize = PUSHCORE_SUBMIT_TIMING_SIZE_V2;
        t.streamNow100ns = INT64_MIN;
        const int r = w.api->submit2(next, static_cast<ID3D11Texture2D*>(src.d3d11_texture), src.d3d11_slice, pts100ns, PUSHCORE_SUBMIT_DISCONTINUITY, &t);
        if (r != PUSHCORE_OK) { Log(std::format("d3d11: quick start: the full graph refused its first frame ({}): the quick graph stays", r)); CloseAsync(w.api, next, "the full graph"); stays(); return; }
        if (w.routeHandover) Log(hr == PUSHCORE_OK ? std::string("d3d11: quick start: the held-frame route's gate goes from the quick graph to the full graph") : std::format("d3d11: quick start: pushcore_routeHandover -> {}: the full graph measures afresh", hr));
        w.old = w.core; w.core = next;
        w.handoverPts = pts100ns; w.discardUpTo = pts100ns;
        PushCoreOutputInfo oi{}; w.api->outputInfo(next, &oi);
        Log(std::format("d3d11: quick start: handover at {:.3f} s, {} ms after the quick graph opened: {} ({}x{} x{}; quick graph {}x{} x{})", pts100ns / 1e7,
            GetTickCount64() - w.quickTick, oi.description, oi.width, oi.height, oi.multiplier, w.out.width, w.out.height, w.out.multiplier));
        w.out = oi;
    }
    void RetireOld(Warm& w, const char* why)
    {
        if (!w.old) return;
        if (w.retired) CloseAsync(w.api, w.retired, "the quick graph");
        w.retired = w.old; w.old = nullptr;
        Log(std::format("d3d11: quick start: the quick graph retired ({}); it closes at the next seek or close", why));
    }

    int Describe(pmeng_output& out) override { std::lock_guard<std::mutex> lk(W().lock); Fill(out); return 1; }
    void Fill(pmeng_output& out)   // w.lock held
    {
        const PushCoreOutputInfo& oi = W().out;
        out.mem = PMENG_MEM_D3D11;
        out.fmt = PmFmtOfDxgi(oi.dxgiFormat);
        if (out.fmt == PMENG_FMT_NONE) out.fmt = oi.hdrOutput ? PMENG_FMT_X2BGR10 : PMENG_FMT_BGRA;
        // a guessed SDR stream that might turn out HDR at the first frame keeps the 10-bit pool (the copy pass converts)
        out.width = oi.width ? oi.width : m_st.width;
        out.height = oi.height ? oi.height : m_st.height;
        out.multiplier = std::clamp<uint32_t>(oi.multiplier ? oi.multiplier : m_ps.multiplier, 1, PUSHCORE_MAX_MULTIPLIER);
        const bool hdr = oi.hdrOutput != 0;
        out.hdr_output = hdr ? 1 : 0;
        out.range = 2;                    // AVCOL_RANGE_JPEG (full)
        out.matrix = 0;                   // AVCOL_SPC_RGB
        out.primaries = hdr ? 9 : 1;      // BT.2020 / BT.709
        out.transfer = hdr ? 16 : 13;     // SMPTE 2084 / IEC 61966-2-1 (sRGB)
        // the source's HDR side data per the hosts' one rule (side_trace.h): an HLG source turned PQ, a curved picture or a
        // Dolby Vision profile not known (before the first frame, an older filter) drops the per-frame metadata; curved:
        // the core's static block replaces the source's (vf_pushmpc.c)
        const pm::OutputSide rule = pm::OutputSideRule(m_dv, hdr && m_col[3] == 18, hdr && oi.hdrMetaRewritten);
        out.keep_dynamic_hdr = hdr && rule.dv == pm::DvRpu::Keep && !rule.rewritten ? 1 : 0;
        out.replace_static_hdr = rule.rewritten ? 1 : 0;
        if (hdr) {
            out.mastering_peak_nits = float(oi.hdr10Metadata.maxMasteringLuminance);
            out.mastering_min_nits = float(oi.hdr10Metadata.minMasteringLuminance) / 10000.0f;
            out.max_cll_nits = oi.hdr10Metadata.maxContentLightLevel;
            out.max_fall_nits = oi.hdr10Metadata.maxFrameAverageLightLevel;
        }
        std::snprintf(out.engine, sizeof(out.engine), "pushcore");
        std::snprintf(out.description, sizeof(out.description), "%s", oi.description);
    }

    bool Draw(ID3D11Texture2D* src, DXGI_FORMAT srcFmt, ID3D11Texture2D* dst, const D3D11_TEXTURE2D_DESC& dd, UINT slice, UINT w, UINT h, std::string& e)
    {
        if (!m_vs) {
            ComPtr<ID3DBlob> vsb, psb, eb;
            if (FAILED(D3DCompile(kShader, sizeof(kShader) - 1, "pushmpc_copy", nullptr, nullptr, "vs", "vs_5_0", 0, 0, &vsb, &eb)) ||
                FAILED(D3DCompile(kShader, sizeof(kShader) - 1, "pushmpc_copy", nullptr, nullptr, "ps", "ps_5_0", 0, 0, &psb, &eb)) ||
                FAILED(m_dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &m_vs)) ||
                FAILED(m_dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &m_ps5))) {
                e = std::string("copy shader: ") + (eb ? static_cast<const char*>(eb->GetBufferPointer()) : "compile failed");
                m_vs.Reset();
                return false;
            }
        }
        ComPtr<ID3D11ShaderResourceView>& srv = m_srv[src];
        if (!srv) {
            D3D11_SHADER_RESOURCE_VIEW_DESC d = {};
            d.Format = srcFmt; d.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; d.Texture2D.MipLevels = 1;
            if (FAILED(m_dev->CreateShaderResourceView(src, &d, &srv))) { e = "SRV on pushcore's output failed"; m_srv.erase(src); return false; }
        }
        ComPtr<ID3D11RenderTargetView> rtv;
        D3D11_RENDER_TARGET_VIEW_DESC r = {};
        r.Format = dd.Format;
        if (dd.ArraySize > 1) { r.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY; r.Texture2DArray.FirstArraySlice = slice; r.Texture2DArray.ArraySize = 1; }
        else r.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        if (FAILED(m_dev->CreateRenderTargetView(dst, &r, &rtv))) { e = "RTV on the output texture failed (needs D3D11_BIND_RENDER_TARGET)"; return false; }
        // The pass gets its own complete pipeline state, recorded on a deferred context (which starts from the default
        // state) and run with the immediate context's state restored, as the MPC-HC filter's Draw: mpv's renderer
        // (libplacebo) shares this immediate context and leaves its own state bound, among it a rasterizer state with
        // the scissor test on and a scissor rectangle of the window's size. A draw that inherited it wrote only that
        // corner of the frame: the rest kept an older frame, or black in a pool texture never written whole (the
        // flicker in PushMPC's own mpv). Nothing of mpv's state changes either.
        if (!m_def && !m_noDef && FAILED(m_dev->CreateDeferredContext(0, &m_def))) {
            m_noDef = true;
            Log("d3d11: no deferred context on this device: the copy pass sets its whole state on the immediate context");
        }
        ID3D11DeviceContext* c = m_def ? m_def.Get() : m_ctx.Get();
        D3D11_VIEWPORT vp = { 0, 0, float(w), float(h), 0, 1 };
        ID3D11RenderTargetView* rt = rtv.Get();
        ID3D11ShaderResourceView* sr = srv.Get();
        c->OMSetRenderTargets(1, &rt, nullptr);
        c->RSSetViewports(1, &vp);
        c->RSSetState(nullptr);                                  // solid, no scissor test
        c->OMSetBlendState(nullptr, nullptr, 0xffffffff);        // no blending, every channel written
        c->OMSetDepthStencilState(nullptr, 0);
        c->IASetInputLayout(nullptr);
        c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        c->VSSetShader(m_vs.Get(), nullptr, 0);
        c->HSSetShader(nullptr, nullptr, 0);
        c->DSSetShader(nullptr, nullptr, 0);
        c->GSSetShader(nullptr, nullptr, 0);
        c->SOSetTargets(0, nullptr, nullptr);
        c->SetPredication(nullptr, FALSE);
        c->PSSetShader(m_ps5.Get(), nullptr, 0);
        c->PSSetShaderResources(0, 1, &sr);
        c->Draw(3, 0);
        if (m_def) {
            ComPtr<ID3D11CommandList> cl;
            if (FAILED(m_def->FinishCommandList(FALSE, &cl))) { e = "the copy pass's command list failed"; m_def.Reset(); return false; }
            m_ctx->ExecuteCommandList(cl.Get(), TRUE);   // TRUE: mpv's state on the immediate context as it was
        } else {
            ID3D11ShaderResourceView* nullSrv = nullptr; ID3D11RenderTargetView* nullRt = nullptr;
            m_ctx->PSSetShaderResources(0, 1, &nullSrv);
            m_ctx->OMSetRenderTargets(1, &nullRt, nullptr);
        }
        if (m_srv.size() > 64) m_srv.clear();   // pushcore's ring is small; guard against a growing map anyway
        return true;
    }

    // PUSHMPC_ENGINE_VERIFY=1 (tests, e.g. the GPU harness's nativefix NF4): the written output against pushcore's frame
    // it came from, read back in three 64 x 64 blocks (top left, centre, bottom right) on the CPU, per pixel as the
    // mean of R, G and B in 0..1 (channel order and bit depth do not matter): a stale or black output, or one written
    // only in part (the scissor rectangle the copy pass once inherited from mpv's renderer), differs by far more than
    // one 8-bit code. Formats it cannot read are counted as not compared.
    static bool ReadNorm(DXGI_FORMAT f, const uint8_t* p, float& v)
    {
        auto half = [](uint16_t h) {
            const uint32_t e = (h >> 10) & 31u, m = h & 1023u;
            const float x = e == 0 ? std::ldexp(float(m), -24) : e == 31 ? 65504.0f : std::ldexp(float(m | 1024u), int(e) - 25);
            return (h & 0x8000u) ? -x : x;
        };
        switch (f) {
        case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_TYPELESS: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_TYPELESS: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
            v = (float(p[0]) + float(p[1]) + float(p[2])) / (3.0f * 255.0f); return true;
        case DXGI_FORMAT_R10G10B10A2_UNORM: case DXGI_FORMAT_R10G10B10A2_TYPELESS: {
            uint32_t x; std::memcpy(&x, p, 4);
            v = (float(x & 1023u) + float((x >> 10) & 1023u) + float((x >> 20) & 1023u)) / (3.0f * 1023.0f); return true; }
        case DXGI_FORMAT_R16G16B16A16_FLOAT: {
            uint16_t h[3]; std::memcpy(h, p, 6);
            v = (half(h[0]) + half(h[1]) + half(h[2])) / 3.0f; return true; }
        default: return false;
        }
    }
    bool ReadBlock(ID3D11Texture2D* t, UINT sub, DXGI_FORMAT f, UINT x0, UINT y0, UINT n, std::vector<float>& out)
    {
        float probe = 0; const uint8_t zero[8] = {};
        if (!ReadNorm(f, zero, probe)) return false;
        ComPtr<ID3D11Texture2D>& st = m_verifyStage[f];
        if (!st) {
            D3D11_TEXTURE2D_DESC d = {}; d.Width = d.Height = 64; d.MipLevels = 1; d.ArraySize = 1; d.SampleDesc.Count = 1;
            d.Format = f; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(m_dev->CreateTexture2D(&d, nullptr, &st))) { m_verifyStage.erase(f); return false; }
        }
        D3D11_BOX box = { x0, y0, 0, x0 + n, y0 + n, 1 };
        m_ctx->CopySubresourceRegion(st.Get(), 0, 0, 0, 0, t, sub, &box);
        D3D11_MAPPED_SUBRESOURCE m = {};
        if (FAILED(m_ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
        const UINT bpp = f == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8 : 4;
        out.resize(size_t(n) * n);
        for (UINT y = 0; y < n; ++y)
            for (UINT x = 0; x < n; ++x) ReadNorm(f, static_cast<const uint8_t*>(m.pData) + size_t(y) * m.RowPitch + size_t(x) * bpp, out[size_t(y) * n + x]);
        m_ctx->Unmap(st.Get(), 0);
        return true;
    }
    void Verify(const Item& it, const D3D11_TEXTURE2D_DESC& sd, ID3D11Texture2D* out, const D3D11_TEXTURE2D_DESC& dd, UINT slice, UINT ow, UINT oh)
    {
        const UINT n = std::min<UINT>(64, std::min(ow, oh));
        const UINT xs[3] = { 0, (ow - n) / 2, ow - n }, ys[3] = { 0, (oh - n) / 2, oh - n };
        static const char* names[3] = { "top left", "centre", "bottom right" };
        std::vector<float> a, b;
        float worst = 0; int where = -1;
        for (int k = 0; k < 3; ++k) {
            if (!ReadBlock(it.fr.texture, 0, sd.Format, xs[k], ys[k], n, a) || !ReadBlock(out, D3D11CalcSubresource(0, slice, dd.MipLevels), dd.Format, xs[k], ys[k], n, b)) { ++m_verifySkip; return; }
            for (size_t i = 0; i < a.size(); ++i) if (const float d = std::abs(a[i] - b[i]); d > worst) { worst = d; where = k; }
        }
        ++m_verifyN;
        if (worst <= 1.0f / 255.0f) return;
        if (++m_verifyBad <= 10) Log(std::format("verify: output {} (source {}, {} {}) differs from pushcore's frame: {} block off by {:.3f} (formats {} -> {})", m_written, it.info.source,
                                                 it.info.generated ? "generated" : "real", it.fr.subframe, names[where], worst, int(sd.Format), int(dd.Format)));
    }

    bool m_owns = false;
    bool m_assumedCaps = false;     // pushcore_capabilities did not answer: Auto judged the adapter (R-MN1)
    std::wstring m_runtimeRoot;
    std::string m_file;   // round 8b: the file option (pmeng_module.cpp: file=, else the scripts' side file); "" = not given: as before
    ComPtr<ID3D11Device> m_dev;
    ComPtr<ID3D11DeviceContext> m_ctx;
    ComPtr<ID3D11DeviceContext4> m_ctx4;
    void (*m_lock)(void*) = nullptr;
    void (*m_unlock)(void*) = nullptr;
    void* m_lockCtx = nullptr;
    pmeng_stream m_st{};
    std::array<int32_t, 4> m_col{};
    std::atomic<pm::DvIn> m_dv{ pm::DvIn::Unknown };   // the source's Dolby Vision by the newest submitted frame
    pm::Settings m_settings;
    pm::Source m_src;
    pm::Display m_disp;
    pm::Choice m_choice;
    pm::Costs m_costs;
    pm::Gpu m_gpu;
    bool m_limited = true;
    // ContentDetect: the GPU pass (d3d11_content.h) and the measured class waiting for the next submit
    D3D11ContentTap m_cd;
    int m_cdState = 0;   // 0 not set up, 1 running, -1 failed (logged once)
    int m_cdCls = 0; bool m_cdCg = false, m_cdPending = false, m_cdHeld = false; float m_cdConf = 0.f;
    ULONGLONG m_cdApplied = 0, m_cdDrainTick = 0; uint64_t m_cdDrainFrom = 0;   // a re-decide waiting for pushcore's queue
    ULONGLONG m_goneTick = 0;   // round 15a: when the route's disarm was taken (0 = none waiting for its re-decide)
    static constexpr ULONGLONG kRedecideMs = 10000;
    static constexpr ULONGLONG kRoutePollMs = 1000;   // the route's state read once a second (the filter's Auto tick)
    pm::RouteSeen m_routeSeen;                        // what of the route this instance's last decision counted (Warm::route)
    PushCoreSettings m_ps{};
    int m_forceK = 0;
    std::deque<Item> m_pending;
    uint64_t m_submitted = 0, m_realOut = 0, m_sinceOpen = 0, m_written = 0, m_generated = 0;
    pmeng_core::OutMap m_map;   // outputs -> sources by timestamp (core_out_map.h)
    ComPtr<ID3D11VertexShader> m_vs;
    ComPtr<ID3D11PixelShader> m_ps5;
    ComPtr<ID3D11DeviceContext> m_def;   // the copy pass's own state (Draw)
    bool m_noDef = false;
    bool m_verify = false;               // PUSHMPC_ENGINE_VERIFY=1 (Verify)
    uint64_t m_verifyN = 0, m_verifyBad = 0, m_verifySkip = 0;
    std::map<DXGI_FORMAT, ComPtr<ID3D11Texture2D>> m_verifyStage;
    std::map<ID3D11Texture2D*, ComPtr<ID3D11ShaderResourceView>> m_srv;
};

} // namespace

Backend* OpenD3D11(const pmeng_device& dev, const pmeng_stream& st, const Options& o, pmeng_output& out, std::string& why)
{
    auto* b = new D3D11Backend();
    if (!b->Init(dev, st, o, out, why)) { delete b; return nullptr; }
    return b;
}

} // namespace pme
