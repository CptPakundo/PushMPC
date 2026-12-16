#include "routes/dshow/src/core_library.h"
#include "routes/dshow/src/log.h"
#include "engine/include/pushmpc/pm_data_root.h"
#include "platform/core/player_core.h"
#include <shlobj.h>
#include <KnownFolders.h>
#include "platform/gpu/adapter.h"   // the one adapter read
#include <algorithm>
#include <atomic>
#include <format>
#include <fstream>
#include <sstream>

static constexpr size_t kPushFpsNameLen = 7, kUtf8BomLen = 3, kFileTagLen = 5;   // "PushFPS", the byte order mark, a manifest's "file "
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
Runtime ResolveRuntime(const Config& cfg)
{
    Runtime rt;
    rt.coreFolder = cfg.coreFolder.empty() ? pm::InstalledPart(L"core") : TrimSlashes(cfg.coreFolder);
    rt.corePath = pm::CoreFile(rt.coreFolder);
    rt.root = cfg.runtimeRoot.empty() ? pm::InstalledPart(L"runtime") : TrimSlashes(cfg.runtimeRoot);
    rt.source = cfg.runtimeRoot.empty() ? L"default" : L"RuntimeRoot override";
    if (pm::CoreMoves(rt.corePath)) return rt;   // half-exchanged files say nothing about the install: LoadApi answers for them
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
    rt.shaderDir = DirExists(rt.coreFolder + L"\\shaders") ? rt.coreFolder + L"\\shaders" : std::wstring();
    if (rt.shaderDir.empty() && !DirExists(rt.root + L"\\shaders")) { rt.error = L"no shaders in " + rt.coreFolder + L"\\shaders: reinstall PushMPC"; return rt; }
    // what is missing of it is no reason to refuse the core: its report leaves out the methods of a missing part, with the reason (engine/src/gpu_caps.cpp)
    const pm::components::Installed in = pm::components::ReadInstalled(std::filesystem::path(rt.root).parent_path());
    if (const pm::components::Record* r = pm::components::Find(in.records, "runtime")) rt.runtimeVersion = Widen(r->version);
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
static std::mutex g_libLock;
static pm::Core g_core;
static std::wstring g_libRoot;
const PushCoreApi* LoadedCore() { std::lock_guard<std::mutex> lk(g_libLock); return g_core ? &g_core.api : nullptr; }
const PushCoreApi* LoadApi(const Runtime& rt, std::wstring& err)
{
    std::lock_guard<std::mutex> lk(g_libLock);
    if (!g_core) {
        g_core = pm::LoadPlayerCore(rt.corePath, rt.root);
        if (!g_core) { err = Widen(g_core.why); return nullptr; }
        g_libRoot = rt.root;
        Log(std::format("loaded {} (interface {} to {}, core {}, engine {}), runtime root {}", Narrow(rt.corePath), g_core.api.oldest, g_core.api.now, Narrow(rt.coreVersion), Narrow(rt.engineName), Narrow(rt.root)));
    } else if (!rt.root.empty() && _wcsicmp(g_libRoot.c_str(), rt.root.c_str()) != 0) { err = L"pushcore is already loaded with the runtime root " + g_libRoot; return nullptr; }
    return &g_core.api;
}
// F-T1 diagnostics: the core's reload / close step (nullptr = the holder of its graph lock), for the log when a settings reload is abandoned
static void SehPhase(const PushCoreApi* a, PushCore* c, char* b, uint32_t n)
{
    __try { a->debugPhase(c, b, n); } __except (EXCEPTION_EXECUTE_HANDLER) { strcpy_s(b, n, "(phase report raised an exception)"); }
}
// P271: one call of the hand-over; an exception counts as an error (-1000)
int SehVideoSr(PushCoreVideoSrFn fn, PushCore* c)
{
    __try { return fn(c); } __except (EXCEPTION_EXECUTE_HANDLER) { return -1000; }
}
void SehSwitch(int (*fn)(int), int on)
{
    __try { if (fn) fn(on); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
std::string DescribePhase(PushCore* c)
{
    const PushCoreApi* a = LoadedCore();
    if (!a || !a->debugPhase) return "(this core has no phase report)";
    char b[512] = {};
    SehPhase(a, c, b, sizeof(b));
    return std::string(b);
}
static void SehCaps(const PushCoreApi* a, uint64_t luid, const wchar_t* root, PushCoreCaps* c)
{
    __try { a->capabilities(luid, root, c); } __except (EXCEPTION_EXECUTE_HANDLER) { c->available = 0; }
}
// What this GPU can run, as Auto and the page see it. luid 0 = DXGI's first hardware adapter.
pm::Gpu QueryGpu(const Runtime& rt, uint64_t luid, std::wstring* log)
{
    pm::Gpu g;
    g.available = 0;
    std::wstring err;
    const PushCoreApi* api = rt.error.empty() ? LoadApi(rt, err) : nullptr;
    if (!api) {
        g.family = pm::kFamUnknown;
        for (auto& r : g.reason) r = L"PushMPC's core is not available";
        if (log) *log = L"capabilities unknown: " + (rt.error.empty() ? err : rt.error);
        return g;
    }
    auto c = pmSized<PushCoreCaps>();
    SehCaps(api, luid, rt.root.c_str(), &c);
    g = pm::GpuOf(&c, pm::kRoutes[pm::kRouteDshow].stages, Widen);
    // NIS: pushcore_capabilities looks for the NIS shaders in PushFPS's shader folder, which pushcore's FIRST open in a
    // process sets (RuntimePaths override): before that open it looked next to mpc-hc64.exe and said "missing", after it
    // in core\shaders (RC1 F5: "not on this GPU" in the first filter of a process, available in a later one). Checked
    // here in the folder every open uses, so the answer no longer depends on what ran before. NIS is a shader: every
    // DirectX 12 GPU runs it.
    {
        const std::wstring dir = !rt.shaderDir.empty() ? rt.shaderDir : rt.root + L"\\shaders";
        g.hardware |= 1u << pm::kCapNis;
        if (FileExists(dir + L"\\NisScalerSdr.dxil") && FileExists(dir + L"\\NisColor.dxil")) { g.available |= 1u << pm::kCapNis; g.reason[pm::kCapNis].clear(); }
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
int SehBench(const PushCoreApi* a, uint64_t luid, const wchar_t* root, PushCoreFlowBench* b)
{
    __try { return a->pushFlowBench(luid, root, b); } __except (EXCEPTION_EXECUTE_HANDLER) { return PUSHCORE_ERROR; }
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
