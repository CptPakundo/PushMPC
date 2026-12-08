// nv_gsync_test: headless test host for the NVIDIA G-SYNC windowed writer (PushMpcExtras.h). Runs as the mpc-hc host
// (any exe name that is not a player resolves to mpc-hc64.exe). Nothing is shown; output goes to stdout.
//   targets            the players the writer would look at on this machine
//   dump <file.txt>    every driver profile: name, NVIDIA's own or not, programs, every setting (id, type, value,
//                      own/inherited, NVIDIA's default or not) as text, for a before/after compare (first 16 programs per
//                      profile; the driver re-orders program lists on every save: compare them sorted); G-SYNC summary
//   export <file.nip>  NvAPI_DRS_SaveSettingsToFile (NVIDIA's own full export)
//   state | apply | restore    NvGsyncState / NvGsyncApply / NvGsyncRestore
//   vrr                read only: every active display path (identity, mode, HDR, adapter vendor), NVAPI's VRR info flags
//                      and monitor capability bytes (raw), the G-SYNC values for mpc-hc64.exe and the global profile, and
//                      the VRR decision windowed / fullscreen by both rules (nothing is written, nothing is saved)
//   reg                the backup records under HKCU\Software\PushMPC\NvBackup as this process sees them
//   set <exe> <id> <hex> | default <exe> <id> | delete <exe> <id>    one of the two G-SYNC values of a player's profile
//                      (manual repair; any other id and the global profile are refused)
#include "../src/PushMpcAuto.h"
#include "../src/PushMpcExtras.h"
#include "../../logic/vrr/policy.h"
#include <cstdio>
#include <string>
#include <vector>
using namespace pm;

namespace {
using detail::DrsSetting;
constexpr int kEndEnum = -7;   // NVAPI_END_ENUMERATION

std::wstring Value(const DrsSetting& st, const detail::DrsValue& v)
{
    switch (st.type) {
    case 0: return std::format(L"dword {:08X}", v.dword);
    case 1: {   // binary: length + FNV-1a of the bytes
        uint32_t h = 2166136261u, n = std::min<uint32_t>(v.binary.length, 4096);
        for (uint32_t i = 0; i < n; ++i) h = (h ^ v.binary.bytes[i]) * 16777619u;
        return std::format(L"binary len {} fnv {:08X}", v.binary.length, h);
    }
    case 2: case 3: { std::wstring s(v.text, wcsnlen(v.text, 2047)); return std::format(L"string \"{}\"", s); }
    default: return std::format(L"type {}", st.type);
    }
}
std::string Utf8(const std::wstring& w)
{
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}
void Out(const std::wstring& w) { std::printf("%s\n", Utf8(w).c_str()); }

struct Session {
    nvp::Api a; void* s = nullptr; bool ok = false;
    Session() : a(nvp::Load()) { ok = a.ok() && a.create(&s) == 0 && s && a.load(s) == 0; }
    ~Session() { if (s) a.destroy(s); }
};

int Dump(const wchar_t* file)
{
    auto q = detail::NvApi();
    Session x; if (!x.ok) { Out(L"no NVAPI session"); return 2; }
    auto enumProfiles = reinterpret_cast<int(__cdecl*)(void*, uint32_t, void**)>(q(0xBC371EE0));
    auto enumSettings = reinterpret_cast<int(__cdecl*)(void*, void*, uint32_t, uint32_t*, DrsSetting*)>(q(0xAE3039DA));
    if (!enumProfiles || !enumSettings) { Out(L"enum entry points missing"); return 2; }
    FILE* f = nullptr; if (_wfopen_s(&f, file, L"wb") != 0 || !f) { Out(L"cannot write the dump"); return 2; }
    void* g = nullptr; void* b = nullptr; x.a.global(x.s, &g); if (x.a.base) x.a.base(x.s, &b);
    std::vector<DrsSetting> sts(64);
    uint32_t profiles = 0, settings = 0;
    for (uint32_t i = 0; ; ++i) {
        void* p = nullptr;
        const int r = enumProfiles(x.s, i, &p);
        if (r == kEndEnum) break;
        if (r != 0) { std::fprintf(f, "ENUM PROFILE %u FAILED %d\n", i, r); break; }
        nvp::ProfileFacts pf; nvp::Facts(x.a, x.s, p, pf);
        std::wstring apps; for (const auto& n : pf.names) apps += L" [" + n + L"]";
        std::fprintf(f, "P \"%s\" predefined %d%s%s apps %u%s\n", Utf8(pf.name).c_str(), pf.predefined ? 1 : 0, p == g ? " GLOBAL" : "",
                     p == b ? " BASE" : "", pf.apps, Utf8(apps).c_str());
        ++profiles;
        for (uint32_t start = 0; ; ) {
            for (auto& st : sts) { st = {}; st.version = uint32_t(sizeof(DrsSetting)) | (1u << 16); }
            uint32_t n = uint32_t(sts.size());
            const int e = enumSettings(x.s, p, start, &n, sts.data());
            if (e == kEndEnum || n == 0) break;
            if (e != 0) { std::fprintf(f, "  ENUM SETTINGS FAILED %d\n", e); break; }
            for (uint32_t k = 0; k < n; ++k) {
                const auto& st = sts[k];
                std::fprintf(f, "  S %08X loc %u isDefault %u %s\n", st.id, st.location, st.predefined, Utf8(Value(st, st.current)).c_str());
                ++settings;
            }
            start += n;
            if (n < sts.size()) break;
        }
    }
    std::fclose(f);
    Out(std::format(L"dump: {} profiles, {} settings", profiles, settings));
    // the G-SYNC summary: global and every player's profile
    Out(std::format(L"global: mode {} request {}", NvGlobalValue(x.a, x.s, kNvVrrMode), NvGlobalValue(x.a, x.s, kNvVrrRequest)));
    for (const auto& pl : vrr::kPlayers) {
        if (!pl.exe || !*pl.exe || (pl.os & vrr::kWin) == 0) continue;
        void* p = nvp::FindProfile(x.a, x.s, pl.exe);
        if (!p) { Out(std::format(L"{}: no profile (global applies)", pl.exe)); continue; }
        nvp::ProfileFacts pf; nvp::Facts(x.a, x.s, p, pf);
        std::wstring line = std::format(L"{}: profile \"{}\" predefined {} apps {}{};", pl.exe, pf.name, pf.predefined ? 1 : 0, pf.apps, p == g ? L" GLOBAL" : L"");
        for (uint32_t id : { kNvVrrMode, kNvVrrRequest, vrr::kNvVrrAppOverrideId }) {
            DrsSetting st{}; st.version = uint32_t(sizeof(DrsSetting)) | (1u << 16);
            const int r = x.a.get(x.s, p, id, &st);
            line += r == 0 ? std::format(L" {:08X}={} loc {} isDefault {} default {}", id, st.current.dword, st.location, st.predefined,
                                         st.predefinedValid ? std::to_wstring(st.defaultValue.dword) : L"-")
                           : std::format(L" {:08X}=none({})", id, r);
        }
        Out(line);
    }
    return 0;
}
int Export(const wchar_t* file)
{
    auto q = detail::NvApi();
    Session x; if (!x.ok) { Out(L"no NVAPI session"); return 2; }
    std::vector<wchar_t> name(file, file + wcslen(file) + 1);
    auto fn = reinterpret_cast<int(__cdecl*)(void*, wchar_t*)>(q(0x2BE25DF8));   // NvAPI_DRS_SaveSettingsToFile
    if (!fn) { Out(L"entry point missing"); return 2; }
    const int r = fn(x.s, name.data());
    Out(std::format(L"export {} -> {}", file, r));
    return r == 0 ? 0 : 1;
}
int One(const std::wstring& op, const wchar_t* exe, uint32_t id, uint32_t v)
{
    if (id != kNvVrrMode && id != kNvVrrRequest && id != vrr::kNvVrrAppOverrideId) { Out(L"refused: only the three G-SYNC values"); return 2; }
    Session x; if (!x.ok) { Out(L"no NVAPI session"); return 2; }
    void* p = nvp::FindProfile(x.a, x.s, exe);
    if (!p) { Out(L"no profile"); return 2; }
    void* g = nullptr; x.a.global(x.s, &g);
    if (p == g) { Out(L"refused: that is the global profile"); return 2; }
    int r = -1;
    if (op == L"set") r = nvp::SetValue(x.a, x.s, p, id, v) ? 0 : 1;
    else if (op == L"delete") r = x.a.delSetting(x.s, p, id);
    else if (op == L"default") r = x.a.restoreDefault ? x.a.restoreDefault(x.s, p, id) : -99;
    const int sv = r == 0 ? x.a.save(x.s) : 0;
    Out(std::format(L"{} {} {:08X} -> {}, save {}", op, exe, id, r, sv));
    return r == 0 && sv == 0 ? 0 : 1;
}
void Reg()
{
    NvRegStore store;
    const auto keys = store.Keys();
    Out(std::format(L"backup records: {}", keys.size()));
    for (const auto& k : keys) {
        HKEY h = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, (NvBackupKey() + L"\\" + k).c_str(), 0, KEY_READ, &h) != ERROR_SUCCESS) continue;
        std::wstring line = L"  [" + k + L"]";
        for (DWORD i = 0; ; ++i) {
            wchar_t n[256]; DWORD nn = 256, t = 0; BYTE d[2048] = {}; DWORD dn = sizeof(d) - 2;
            if (RegEnumValueW(h, i, n, &nn, nullptr, &t, d, &dn) != ERROR_SUCCESS) break;
            line += std::format(L" {}=", n);
            line += t == REG_DWORD ? std::format(L"dword:{:08X}", *reinterpret_cast<DWORD*>(d)) : std::wstring(reinterpret_cast<wchar_t*>(d));
        }
        RegCloseKey(h);
        Out(line);
    }
}
int Vrr()
{
    auto q = detail::NvApi();
    if (!q) { Out(L"NVAPI unavailable"); return 2; }
    auto idByName = reinterpret_cast<int(__cdecl*)(const char*, uint32_t*)>(q(0xAE457190));
    struct Info { uint32_t version, flags, reserved[4]; };
    auto getVrr = reinterpret_cast<int(__cdecl*)(uint32_t, Info*)>(q(0xDF8FDA57));
    struct Caps { uint32_t version; uint16_t size; uint32_t infoType, connectorType; uint8_t valid; uint8_t data[49]; };
    auto getCaps = reinterpret_cast<int(__cdecl*)(uint32_t, Caps*)>(q(0x3B05C7E1));
    vrr::NvProgram g;
    { Session x; NvApiIo io(x.a, x.s); if (x.ok) g = vrr::ReadNvProgram(io, io.Find(L"mpc-hc64.exe"));
      Out(x.ok ? std::format(L"global profile: mode {} request {}; mpc-hc64.exe effective (own else global): mode {} request {} override {} gated {}; scope {}",
                             NvGlobalValue(x.a, x.s, kNvVrrMode), NvGlobalValue(x.a, x.s, kNvVrrRequest), g.mode, g.request, g.appOverride, int(g.f.gated), g.Scope())
               : std::wstring(L"no NVAPI DRS session")); }
    UINT32 np = 0, nm = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) != ERROR_SUCCESS) { Out(L"display config sizes failed"); return 2; }
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(np); std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths.data(), &nm, modes.data(), nullptr) != ERROR_SUCCESS) { Out(L"display config query failed"); return 2; }
    Out(std::format(L"active paths: {}", np));
    for (UINT32 i = 0; i < np; ++i) {
        const auto& pa = paths[i];
        DISPLAYCONFIG_SOURCE_DEVICE_NAME sn{}; sn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME; sn.header.size = sizeof(sn);
        sn.header.adapterId = pa.sourceInfo.adapterId; sn.header.id = pa.sourceInfo.id; DisplayConfigGetDeviceInfo(&sn.header);
        DISPLAYCONFIG_TARGET_DEVICE_NAME tn{}; tn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME; tn.header.size = sizeof(tn);
        tn.header.adapterId = pa.targetInfo.adapterId; tn.header.id = pa.targetInfo.id; DisplayConfigGetDeviceInfo(&tn.header);
        DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO ac{}; ac.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO; ac.header.size = sizeof(ac);
        ac.header.adapterId = pa.targetInfo.adapterId; ac.header.id = pa.targetInfo.id;
        const bool acOk = DisplayConfigGetDeviceInfo(&ac.header) == ERROR_SUCCESS;
        const auto& rr = pa.targetInfo.refreshRate;
        UINT32 w = 0, h = 0;
        if (pa.sourceInfo.modeInfoIdx < nm && modes[pa.sourceInfo.modeInfoIdx].infoType == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) {
            w = modes[pa.sourceInfo.modeInfoIdx].sourceMode.width; h = modes[pa.sourceInfo.modeInfoIdx].sourceMode.height; }
        uint16_t vendor = 0;
        { DISPLAY_DEVICEW dd{}; dd.cb = sizeof(dd);
          for (DWORD k = 0; EnumDisplayDevicesW(nullptr, k, &dd, 0); ++k, dd = DISPLAY_DEVICEW{}, dd.cb = sizeof(dd))
              if (wcscmp(dd.DeviceName, sn.viewGdiDeviceName) == 0) { vendor = vrr::VendorFromDeviceId(dd.DeviceID); break; } }
        Out(std::format(L"[{}] {} \"{}\" path {}", i, sn.viewGdiDeviceName, tn.monitorFriendlyDeviceName, tn.monitorDevicePath));
        Out(std::format(L"    mode {}x{} @ {:.3f} Hz ({}/{}), output tech {}, HDR {} (supported {}, wcg forced {}), vendor {:04X}", w, h,
                        rr.Denominator ? double(rr.Numerator) / rr.Denominator : 0.0, rr.Numerator, rr.Denominator, int(pa.targetInfo.outputTechnology),
                        acOk ? int(ac.advancedColorEnabled) : -1, acOk ? int(ac.advancedColorSupported) : -1, acOk ? int(ac.wideColorEnforced) : -1, vendor));
        char name[CCHDEVICENAME * 2]{}; WideCharToMultiByte(CP_ACP, 0, sn.viewGdiDeviceName, -1, name, int(sizeof(name)), nullptr, nullptr);
        uint32_t id = 0; const int ri = idByName ? idByName(name, &id) : -99;
        if (ri != 0) { Out(std::format(L"    NVAPI display id: none ({})", ri)); continue; }
        Info info{}; info.version = uint32_t(sizeof(Info)) | (1u << 16);
        const int rv = getVrr ? getVrr(id, &info) : -99;
        Out(std::format(L"    NVAPI id {:08X}; GetVRRInfo -> {}, flags {:#x} (enabled {} possible {} requested {} indicator {} inVrrMode {})", id, rv, info.flags,
                        info.flags & 1u, (info.flags >> 1) & 1u, (info.flags >> 2) & 1u, (info.flags >> 3) & 1u, (info.flags >> 4) & 1u));
        Caps c{}; c.version = uint32_t(sizeof(Caps)) | (1u << 16); c.size = uint16_t(sizeof(Caps)); c.infoType = 0x1002;
        const int rc = getCaps ? getCaps(id, &c) : -99;
        Out(std::format(L"    GetMonitorCapabilities(generic) -> {}, valid {:#x}, connector {}, data {:02X} {:02X} {:02X} {:02X} (supportVRR {} ULMB {} trueGsync {} RLA {} currentlyCapableOfVRR {})",
                        rc, c.valid, c.connectorType, c.data[0], c.data[1], c.data[2], c.data[3], c.data[0] & 1u, (c.data[0] >> 1) & 1u, (c.data[0] >> 2) & 1u,
                        (c.data[0] >> 3) & 1u, (c.data[0] >> 4) & 1u));
        const bool running = (info.flags & 1u) || (info.flags & 16u), possible = (info.flags & 2u) || (info.flags & 4u);
        const bool caps = rc == 0 && (c.valid & 1u) && (c.data[0] & 1u) && (c.data[0] & 16u);
        for (bool fs : { false, true }) {
            VrrProbe f; f.mode = g.mode; f.request = g.request; f.appOverride = g.appOverride; f.gated = g.f.gated; VrrDecide(f, possible || caps || running, running, fs);   // the pre-R3 filter rule (caps counted)
            vrr::WinProbeFacts wf; wf.known = true; wf.windowKnown = true; wf.nvPossible = possible; wf.nvCaps = caps; wf.nvRunning = running; wf.mode = g.mode; wf.request = g.request;
            const vrr::VrrView pv = vrr::DecideWin(wf, fs);
            Out(std::format(L"    {}: old filter rule {} ({}); shared rule {} ({})", fs ? L"fullscreen" : L"windowed  ", f.active ? 1 : 0, f.how, vrr::ToInt(pv.active), pv.how));
        }
    }
    return 0;
}
}  // namespace

int wmain(int argc, wchar_t** argv)
{
    const std::wstring op = argc > 1 ? argv[1] : L"";
    Out(std::format(L"host {}; restore-default entry {}", NvHostExe(), nvp::Load().restoreDefault ? L"resolved" : L"missing"));
    if (op == L"targets") { for (const auto& t : NvTargetsHere()) Out(std::format(L"target {} {}", t.p ? t.p->exe : L"?", t.ownPath)); return 0; }
    if (op == L"dump" && argc > 2) return Dump(argv[2]);
    if (op == L"export" && argc > 2) return Export(argv[2]);
    if (op == L"state") { Out(std::format(L"state {}", NvGsyncState())); return 0; }
    if (op == L"apply") { std::wstring d; const std::wstring r = NvGsyncApply(&d); Out(L"apply: " + r); Out(L"detail: " + d); return 0; }
    if (op == L"restore") { std::wstring n; wchar_t lad[MAX_PATH] = {}; GetEnvironmentVariableW(L"LOCALAPPDATA", lad, MAX_PATH); const bool ok = NvGsyncRestore({ nullptr, UpdaterPath(lad) }, &n); Out(std::format(L"restore {}: {}", ok ? L"ok" : L"FAILED", n)); return ok ? 0 : 1; }
    if (op == L"reg") { Reg(); return 0; }
    if (op == L"vrr") return Vrr();
    if ((op == L"set" && argc > 4) || ((op == L"default" || op == L"delete") && argc > 3))
        return One(op, argv[2], wcstoul(argv[3], nullptr, 16), op == L"set" ? wcstoul(argv[4], nullptr, 16) : 0);
    Out(L"usage: targets | vrr | dump <txt> | export <file> | state | apply | restore | reg | set <exe> <id> <hex> | default <exe> <id> | delete <exe> <id>");
    return 2;
}
