#include "routes/dshow/src/core_library.h"
#include "routes/dshow/src/log.h"
#include "pushmpc/include/pushmpc/pm_data_root.h"
#include <shlobj.h>
#include <KnownFolders.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <format>
#include <fstream>
#include <sstream>
using Microsoft::WRL::ComPtr;

static constexpr size_t kPushFpsNameLen = 7, kUtf8BomLen = 3, kFileTagLen = 5;   // "PushFPS", the byte order mark, a manifest's "file "
static constexpr int kFilesNamed = 3;   // an incomplete runtime: this many files by name, the rest as a count
static bool ValidPushFpsFolder(const std::wstring& d) { return !d.empty() && FileExists(d + L"\\PushFPS.exe") && DirExists(d + L"\\shaders"); }
static std::wstring Version3(const std::wstring& v)
{
    int a = 0, b = 0, c = 0;
    if (swscanf_s(v.c_str(), L"%d.%d.%d", &a, &b, &c) >= 2) return std::format(L"{}.{}.{}", a, b, c);
    return v;
}

// ------------------------------------------------------------------------------------------------ runtime (as the fork, PushFps.cpp)
std::wstring FileVersionString(const std::wstring& path, const wchar_t* keyName)
{
    DWORD dummy = 0;
    const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &dummy);
    if (!size) return {};
    std::vector<BYTE> buf(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, buf.data())) return {};
    if (!keyName) {
        for (const wchar_t* k : { L"ProductVersion", L"FileVersion" }) {
            const std::wstring v = FileVersionString(path, k);
            if (!v.empty()) return v;
        }
        return {};
    }
    struct LangCp { WORD lang, cp; };
    LangCp* tr = nullptr;
    UINT trLen = 0;
    std::vector<std::wstring> blocks;
    if (VerQueryValueW(buf.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void**>(&tr), &trLen) && tr) {
        for (UINT i = 0; i < trLen / sizeof(LangCp); ++i) blocks.push_back(std::format(L"{:04x}{:04x}", tr[i].lang, tr[i].cp));
    }
    blocks.push_back(L"040904b0");
    for (const auto& b : blocks) {
        wchar_t* val = nullptr;
        UINT len = 0;
        const std::wstring q = L"\\StringFileInfo\\" + b + L"\\" + keyName;
        if (VerQueryValueW(buf.data(), q.c_str(), reinterpret_cast<void**>(&val), &len) && val && len) return val;
    }
    return {};
}
static std::wstring RegStr(HKEY root, const std::wstring& key, const wchar_t* name, REGSAM view)
{
    wchar_t buf[MAX_PATH] = {};
    DWORD sz = sizeof(buf);
    if (RegGetValueW(root, key.c_str(), name, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | (view == KEY_WOW64_32KEY ? RRF_SUBKEY_WOW6432KEY : view == KEY_WOW64_64KEY ? RRF_SUBKEY_WOW6464KEY : 0),
            nullptr, buf, &sz) != ERROR_SUCCESS) return {};
    return buf;
}
static std::wstring DetectInstalledPushFps(std::wstring* how)
{
    const struct { HKEY root; REGSAM view; const wchar_t* name; } keys[] = {
        { HKEY_CURRENT_USER, 0, L"HKCU uninstall key" },
        { HKEY_LOCAL_MACHINE, KEY_WOW64_64KEY, L"HKLM uninstall key" },
        { HKEY_LOCAL_MACHINE, KEY_WOW64_32KEY, L"HKLM (32-bit) uninstall key" },
    };
    const std::wstring un = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall";
    for (const auto& k : keys) {
        HKEY h = nullptr;
        if (RegOpenKeyExW(k.root, un.c_str(), 0, KEY_READ | k.view, &h) != ERROR_SUCCESS) continue;
        for (DWORD i = 0;; ++i) {
            wchar_t sub[256] = {};
            DWORD subLen = 256;
            if (RegEnumKeyExW(h, i, sub, &subLen, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
            const std::wstring sk = un + L"\\" + sub;
            const std::wstring name = RegStr(k.root, sk, L"DisplayName", k.view);
            if (_wcsnicmp(name.c_str(), L"PushFPS", kPushFpsNameLen) != 0) continue;
            for (const wchar_t* v : { L"InstallLocation", L"DisplayIcon" }) {
                std::wstring s = RegStr(k.root, sk, v, k.view);
                if (s.empty()) continue;
                s.erase(std::remove(s.begin(), s.end(), L'"'), s.end());
                if (const auto comma = s.find(L','); comma != std::wstring::npos) s.resize(comma);
                if (s.size() > 4 && _wcsicmp(s.c_str() + s.size() - 4, L".exe") == 0) s = ParentDir(s);
                s = TrimSlashes(s);
                if (ValidPushFpsFolder(s)) { if (how) *how = std::format(L"{} \"{}\"", k.name, name); RegCloseKey(h); return s; }
            }
        }
        RegCloseKey(h);
    }
    for (HKEY root : { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE }) {
        std::wstring s = RegStr(root, L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\PushFPS.exe", nullptr, 0);
        if (s.empty()) continue;
        s.erase(std::remove(s.begin(), s.end(), L'"'), s.end());
        s = ParentDir(s);
        if (ValidPushFpsFolder(s)) { if (how) *how = L"App Paths"; return s; }
    }
    PWSTR p = nullptr;
    std::wstring def;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_UserProgramFiles, 0, nullptr, &p)) && p) { def = std::wstring(p) + L"\\PushFPS"; CoTaskMemFree(p); }
    if (ValidPushFpsFolder(def)) { if (how) *how = L"default install path"; return def; }
    if (how) *how = L"not found (no uninstall entry, no App Paths entry, nothing in " + def + L")";
    return {};
}
Manifest ReadManifest(const std::wstring& dir)
{
    Manifest m;
    std::ifstream f(dir + L"\\manifest.txt");
    if (!f) return m;
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() >= kUtf8BomLen && (unsigned char)line[0] == 0xEF) line.erase(0, kUtf8BomLen); // UTF-8 BOM
        if (line.empty() || line[0] == '#') continue;
        if (line.rfind("file ", 0) == 0) {
            std::istringstream is(line.substr(kFileTagLen));
            Manifest::File fl; std::string sha, rel; uint64_t size = 0;
            is >> sha >> size; std::getline(is, rel);
            while (!rel.empty() && rel[0] == ' ') rel.erase(0, 1);
            fl.sha = Widen(sha); fl.size = size; fl.rel = Widen(rel);
            if (!fl.rel.empty()) m.files.push_back(fl);
        } else if (const auto eq = line.find('='); eq != std::string::npos) {
            m.kv[Widen(line.substr(0, eq))] = Widen(line.substr(eq + 1));
        }
    }
    m.ok = !m.kv.empty();
    return m;
}
// missing or wrong-size files (at most a few named)
static std::wstring CheckManifestFiles(const std::wstring& dir, const Manifest& m)
{
    std::wstring bad; int n = 0;
    for (const auto& f : m.files) {
        WIN32_FILE_ATTRIBUTE_DATA a = {};
        const std::wstring p = dir + L"\\" + f.rel;
        const bool present = GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &a) && !(a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
        const uint64_t size = present ? (uint64_t(a.nFileSizeHigh) << 32) | a.nFileSizeLow : 0;
        if (present && size == f.size) continue;
        if (++n <= kFilesNamed) bad += (bad.empty() ? L"" : L", ") + f.rel + (present ? L" (size differs)" : L" (missing)");
    }
    if (n > kFilesNamed) bad += std::format(L" and {} more", n - kFilesNamed);
    return bad;
}
Runtime ResolveRuntime(const Config& cfg)
{
    Runtime rt;
    const std::wstring base = pm::DataRoot();
    rt.coreFolder = cfg.coreFolder.empty() ? base + L"\\core" : TrimSlashes(cfg.coreFolder);
    rt.corePath = rt.coreFolder + L"\\pushcore.dll";
    if (!FileExists(rt.corePath)) { rt.error = L"PushMPC's core is not installed (no pushcore.dll in " + rt.coreFolder + L"): run pushmpc-install.ps1 install"; return rt; }
    const Manifest core = ReadManifest(rt.coreFolder);
    rt.coreVersion = core.ok ? core.Get(L"version") : L"(no manifest)";
    // the engine the core is built against: the manifest's engine= ("Veyra x.y.z with PushMPC changes"), else the DLL's
    // EngineName; an older core (manifest pushfps= / PushFPSVersion only) is named as PushFPS x.y.z
    rt.engineName = core.ok ? core.Get(L"engine") : std::wstring();
    rt.pushfpsLayer = core.ok ? core.Get(L"pushfps-layer") : std::wstring();
    if (rt.engineName.empty()) rt.engineName = FileVersionString(rt.corePath, L"EngineName");
    if (rt.engineName.empty()) {
        const std::wstring pf = core.ok ? core.Get(L"pushfps") : Version3(FileVersionString(rt.corePath, L"PushFPSVersion"));
        if (!pf.empty()) rt.engineName = L"PushFPS " + pf;
    }
    rt.dataDir = cfg.dataDir;
    if (!cfg.folder.empty()) {
        // developer route: a PushFPS folder as the root, with its own shaders (no manifest check)
        rt.root = TrimSlashes(cfg.folder);
        if (!ValidPushFpsFolder(rt.root)) { rt.error = L"PushFpsFolder " + rt.root + L" holds no PushFPS (PushFPS.exe and shaders)"; return rt; }
        rt.source = L"PushFpsFolder override";
        rt.runtimeVersion = L"PushFPS " + Version3(FileVersionString(rt.root + L"\\PushFPS.exe", nullptr));
        return rt;
    }
    rt.root = cfg.runtimeRoot.empty() ? base + L"\\runtime" : TrimSlashes(cfg.runtimeRoot);
    rt.source = cfg.runtimeRoot.empty() ? L"default" : L"RuntimeRoot override";
    rt.shaderDir = DirExists(rt.coreFolder + L"\\shaders") ? rt.coreFolder + L"\\shaders" : std::wstring();
    if (rt.shaderDir.empty() && !DirExists(rt.root + L"\\shaders")) { rt.error = L"no shaders in " + rt.coreFolder + L"\\shaders: reinstall PushMPC"; return rt; }
    const Manifest run = ReadManifest(rt.root);
    if (!run.ok) { rt.error = L"PushMPC's runtime is not installed (no manifest.txt in " + rt.root + L"): run pushmpc-install.ps1 install"; return rt; }
    rt.runtimeVersion = run.Get(L"version");
    // a graphics card swapped to the other vendor: the runtime is still the old vendor's package (PushMPC's next update or
    // Setup's Repair installs the right one, pushmpc-install.ps1 Resolve-GpuVendor). One plain log line, no message box.
    if (static std::atomic<bool> said{ false }; !said.exchange(true)) {
        const std::wstring rv = run.Get(L"vendor");
        bool any = false, nv = false, amd = false;
        ComPtr<IDXGIFactory1> f;
        if (!rv.empty() && SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) {
            ComPtr<IDXGIAdapter1> a;
            for (UINT i = 0; SUCCEEDED(f->EnumAdapters1(i, &a)); i++, a.Reset()) {
                DXGI_ADAPTER_DESC1 d = {};
                // known cards only (NVIDIA, AMD, Intel), as pushmpc-install.ps1 Resolve-GpuVendor: a remote or virtual adapter alone says nothing
                if (FAILED(a->GetDesc1(&d)) || (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) || (d.VendorId != 0x10DE && d.VendorId != 0x1002 && d.VendorId != 0x8086)) continue;
                any = true; nv = nv || d.VendorId == 0x10DE; amd = amd || d.VendorId == 0x1002;
            }
        }
        if (any && ((rv == L"NVIDIA" && !nv) || (rv == L"AMD" && nv && !amd)))
            LogW(std::format(L"the installed runtime is the {} package and this PC has no {} graphics card now: PushMPC's next update or a "
                             L"Repair in PushMPC setup installs the {} package", rv, rv, nv ? L"NVIDIA" : L"AMD"));
    }
    // requires-runtime: one version, or several separated by '|' (the NVIDIA and the AMD package of one Veyra release)
    const std::wstring need = core.ok ? core.Get(L"requires-runtime") : std::wstring();
    bool runtimeMatches = need.empty();
    for (size_t p = 0; !runtimeMatches && p <= need.size();) {
        const size_t e = std::min(need.find(L'|', p), need.size());
        if (_wcsicmp(need.substr(p, e - p).c_str(), rt.runtimeVersion.c_str()) == 0) runtimeMatches = true;
        p = e + 1;
    }
    if (!runtimeMatches) {
        rt.error = std::format(L"runtime version skew: the core needs runtime {}, {} has {}: run pushmpc-install.ps1 update", need, rt.root, rt.runtimeVersion);
        return rt;
    }
    if (!cfg.skipManifest) {
        const std::wstring bad = CheckManifestFiles(rt.root, run);
        if (!bad.empty()) { rt.error = L"PushMPC's runtime is incomplete: " + bad + L": run pushmpc-install.ps1 install"; return rt; }
    }
    return rt;
}
// The installed PushFPS (only for "Import my PushFPS settings"; never written to)
std::wstring PushFpsDataDir()
{
    const std::wstring d = DetectInstalledPushFps(nullptr);
    if (d.empty()) return {};
    const std::wstring data = d + L"\\runtime_local\\user-data-2.0.0";
    return FileExists(data + L"\\chain-session.v1") ? data : std::wstring();
}
std::mutex g_libLock;
static const PushCoreApi* g_api = nullptr;
uint32_t g_coreFeatures = 0;
uint32_t g_coreFeatures2 = 0;
std::string g_hdrCurvePresets;
static std::wstring g_libRoot;
static PushCoreCapabilitiesFn g_capsFn = nullptr;   // pushcore_capabilities (PUSHCORE_FEATURE_FG_METHODS)
PushCoreFlowBenchFn g_benchFn = nullptr;
PushCorePrewarmFn g_prewarmFn = nullptr;
PushCorePrewarmReleaseFn g_prewarmReleaseFn = nullptr;
using PushCoreDebugPhaseFn = int (*)(PushCore*, char*, uint32_t);   // pushcore_debugPhase (F-T1 diagnostics; optional export)
static PushCoreDebugPhaseFn g_phaseFn = nullptr;
PushCoreVideoSrFn g_releaseSrFn = nullptr;
PushCoreVideoSrFn g_upgradeSrFn = nullptr;
int (*g_shareSrFn)(int) = nullptr;
int (*g_swapOpenFn)(int) = nullptr;
PushCorePrewarm2Fn g_prewarm2Fn = nullptr;
PushCoreDrainFn g_drainFn = nullptr;
// pushcore_routeHandover (PUSHCORE_FEATURE_QUICK_GRAPH, round 8: the held-frame route never arms on the quick graph; the
// full graph takes its gate at the handover). Absent in older cores: the quick graph opens without PUSHCORE_FLAG_QUICK_GRAPH
// and arms by its own evidence, as before
PushCoreRouteHandoverFn g_routeHandoverFn = nullptr;
const PushCoreApi* LoadApi(const Runtime& rt, std::wstring& err)
{
    std::lock_guard<std::mutex> lk(g_libLock);
    if (g_api) {
        if (!rt.root.empty() && _wcsicmp(g_libRoot.c_str(), rt.root.c_str()) != 0) { err = L"pushcore is already loaded with the runtime root " + g_libRoot; return nullptr; }
        return g_api;
    }
    DLL_DIRECTORY_COOKIE cookie = AddDllDirectory(rt.root.c_str());
    HMODULE h = LoadLibraryExW(rt.corePath.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_USER_DIRS | LOAD_LIBRARY_SEARCH_SYSTEM32);
    const DWORD le = GetLastError();
    if (cookie) RemoveDllDirectory(cookie);
    if (!h) { err = std::format(L"LoadLibraryEx({}) failed, error {}", rt.corePath, le); return nullptr; }
    auto getApi = reinterpret_cast<PushCoreGetApiFn>(GetProcAddress(h, "pushcore_getApi"));
    const PushCoreApi* api = getApi ? getApi(PUSHCORE_ABI_VERSION) : nullptr;
    if (!api || api->structSize < sizeof(PushCoreApi) || !api->submit2 || !api->setSettings || !api->importChainSession || !api->takeGpuTimingsSized) { err = L"pushcore ABI mismatch in " + rt.corePath + L" (the filter and the core must be the same release)"; return nullptr; }
    g_api = api; g_libRoot = rt.root;
    if (auto feat = reinterpret_cast<uint32_t(*)(void)>(GetProcAddress(h, "pushcore_features"))) g_coreFeatures = feat();
    if (auto feat2 = reinterpret_cast<uint32_t(*)(void)>(GetProcAddress(h, "pushcore_features2"))) g_coreFeatures2 = feat2();
    if (auto curves = reinterpret_cast<uint32_t(*)(char*, uint32_t)>(GetProcAddress(h, "pushcore_hdrCurvePresets"))) { char b[256] = {}; curves(b, sizeof b); g_hdrCurvePresets = b; }
    g_capsFn = reinterpret_cast<PushCoreCapabilitiesFn>(GetProcAddress(h, "pushcore_capabilities"));
    g_benchFn = reinterpret_cast<PushCoreFlowBenchFn>(GetProcAddress(h, "pushcore_pushFlowBench"));
    g_prewarmFn = reinterpret_cast<PushCorePrewarmFn>(GetProcAddress(h, "pushcore_prewarm"));
    g_prewarmReleaseFn = reinterpret_cast<PushCorePrewarmReleaseFn>(GetProcAddress(h, "pushcore_prewarmRelease"));
    g_prewarm2Fn = reinterpret_cast<PushCorePrewarm2Fn>(GetProcAddress(h, "pushcore_prewarm2"));
    g_phaseFn = reinterpret_cast<PushCoreDebugPhaseFn>(GetProcAddress(h, "pushcore_debugPhase"));
    g_releaseSrFn = reinterpret_cast<PushCoreVideoSrFn>(GetProcAddress(h, "pushcore_release_video_sr"));
    g_upgradeSrFn = reinterpret_cast<PushCoreVideoSrFn>(GetProcAddress(h, "pushcore_upgrade_video_sr"));
    g_shareSrFn = reinterpret_cast<int (*)(int)>(GetProcAddress(h, "pushcore_video_sr_share_next_open"));
    g_swapOpenFn = reinterpret_cast<int (*)(int)>(GetProcAddress(h, "pushcore_swap_next_open"));
    if (g_coreFeatures & PUSHCORE_FEATURE_DRAIN) g_drainFn = reinterpret_cast<PushCoreDrainFn>(GetProcAddress(h, "pushcore_drain"));
    if (g_coreFeatures & PUSHCORE_FEATURE_QUICK_GRAPH) g_routeHandoverFn = reinterpret_cast<PushCoreRouteHandoverFn>(GetProcAddress(h, "pushcore_routeHandover"));
    Log(std::format("loaded {} (ABI {}, core {}, engine {}), runtime root {}", Narrow(rt.corePath), api->abiVersionFn(), Narrow(rt.coreVersion), Narrow(rt.engineName), Narrow(rt.root)));
    return api;
}
// F-T1 diagnostics: pushcore's reload / close step (optional export pushcore_debugPhase; nullptr = the holder of its
// graph lock), for the log when a settings reload is abandoned
static void SehPhase(PushCore* c, char* b, uint32_t n)
{
    __try { g_phaseFn(c, b, n); } __except (EXCEPTION_EXECUTE_HANDLER) { strcpy_s(b, n, "(phase report raised an exception)"); }
}
// P271: one call of a hand-over export; an exception counts as an error (-1000)
int SehVideoSr(PushCoreVideoSrFn fn, PushCore* c)
{
    __try { return fn(c); } __except (EXCEPTION_EXECUTE_HANDLER) { return -1000; }
}
void SehShareSr(int on)
{
    __try { g_shareSrFn(on); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
void SehSwapOpen(int on)
{
    __try { g_swapOpenFn(on); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
std::string DescribePhase(PushCore* c)
{
    if (!g_phaseFn) return "(this pushcore.dll has no phase report)";
    char b[512] = {};
    SehPhase(c, b, sizeof(b));
    return std::string(b);
}
static void SehCaps(uint64_t luid, const wchar_t* root, PushCoreCaps* c)
{
    __try { g_capsFn(luid, root, c); } __except (EXCEPTION_EXECUTE_HANDLER) { c->available = 0; }
}
// What this GPU can run (pushcore_capabilities), as Auto and the page see it. luid 0 = DXGI's first hardware adapter.
pm::Gpu QueryGpu(const Runtime& rt, uint64_t luid, std::wstring* log)
{
    pm::Gpu g;
    g.available = 0;
    std::wstring err;
    if (!rt.error.empty() || !LoadApi(rt, err) || !g_capsFn) {
        g.family = pm::kFamUnknown;
        if (g_api) g.core = pm::CapsOf(g_coreFeatures);   // a core without pushcore_capabilities
        for (auto& r : g.reason) r = L"PushMPC's core is not available";
        if (log) *log = L"capabilities unknown: " + (rt.error.empty() ? err : rt.error);
        return g;
    }
    PushCoreCaps c = {};
    c.structSize = sizeof(c);
    SehCaps(luid, rt.root.c_str(), &c);
    g = pm::GpuOf(&c, g_coreFeatures, g_coreFeatures2, Widen);   // LoadApi read the feature words above
    // NIS: pushcore_capabilities looks for the NIS shaders in PushFPS's shader folder, which pushcore's FIRST open in a
    // process sets (RuntimePaths override): before that open it looked next to mpc-hc64.exe and said "missing", after it
    // in core\shaders (RC1 F5: "not on this GPU" in the first filter of a process, available in a later one). Checked
    // here in the folder every open uses, so the answer no longer depends on what ran before. NIS is a shader: every
    // DirectX 12 GPU runs it.
    {
        const std::wstring dir = !rt.shaderDir.empty() ? rt.shaderDir : rt.root + L"\\shaders";
        auto has = [&](const wchar_t* f) { const DWORD a = GetFileAttributesW((dir + L"\\" + f).c_str()); return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY); };
        g.hardware |= 1u << pm::kCapNis;
        if (has(L"NisScalerSdr.dxil") && has(L"NisColor.dxil")) { g.available |= 1u << pm::kCapNis; g.reason[pm::kCapNis].clear(); }
        else { g.available &= ~(1u << pm::kCapNis); g.reason[pm::kCapNis] = L"the NIS shaders are missing in " + dir; }
    }
    if (log) {
        std::wstring s = std::format(L"GPU {} ({}, vendor {:04X} device {:04X}): available", g.name, pm::FamilyName(g.family), c.vendorId, c.deviceId);
        static const wchar_t* names[] = { L"VFG", L"DLSS-G", L"PushFlow", L"FSR FG", L"FSR 4 FG", L"AMD FRC", L"RTX VSR", L"VSR styles", L"FSR SR", L"NIS", L"RTX HDR", L"Neural Rendering", L"DLSS-G Lite", L"NVOF FG",
                                          L"XeSS FG", L"Intel VPL FI", L"XeSS SR", L"Intel VSR", L"ZLUDA VSR",
                                          L"HelixSR FG", L"HLX FSR 4", L"anime upscalers", L"DLSS SR" };
        static_assert(std::size(names) >= pm::kCapCount, "a name per capability");
        for (uint32_t i = 0; i < pm::kCapCount; ++i) if (g.has(i)) s += std::wstring(L" ") + names[i];
        s += L"; not:";
        for (uint32_t i = 0; i < pm::kCapCount; ++i) if (!g.has(i)) s += std::format(L" {} ({});", names[i], g.reason[i]);
        if (c.nrRuntime[0]) s += L" Neural Rendering runtime " + Widen(c.nrRuntime);
        *log = s;
    }
    return g;
}
// pushcore calls that may raise (an NVIDIA stack failure): SEH, in functions without C++ unwinding
PushCore* SehOpen(const PushCoreApi* a, const PushCoreConfig* c, const PushCoreStreamInfo* s, ID3D11Device* d, char* e, uint32_t n)
{
    __try { return a->open(c, s, d, e, n); } __except (EXCEPTION_EXECUTE_HANDLER) { strcpy_s(e, n, "pushcore_open raised an exception"); return nullptr; }
}
int SehBench(uint64_t luid, const wchar_t* root, PushCoreFlowBench* b)
{
    __try { return g_benchFn ? g_benchFn(luid, root, b) : PUSHCORE_ERROR; } __except (EXCEPTION_EXECUTE_HANDLER) { return PUSHCORE_ERROR; }
}
void SehClose(const PushCoreApi* a, PushCore* c)
{
    __try { a->close(c); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
std::wstring SettingsSignature(const std::wstring& dir)
{
    std::wstring sig;
    WIN32_FIND_DATAW fd = {};
    HANDLE h = FindFirstFileW((dir + L"\\chain-session.v1*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return sig;
    do {
        sig += std::format(L"{}|{}|{:08X}{:08X};", fd.cFileName, (uint64_t(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow, fd.ftLastWriteTime.dwHighDateTime, fd.ftLastWriteTime.dwLowDateTime);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return sig;
}
