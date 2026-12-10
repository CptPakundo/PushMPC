#include "routes/dshow/src/config.h"
#include "pushmpc/include/pushmpc/pm_root.h"

// ------------------------------------------------------------------------------------------------ config
// User settings: HKCU\Software\PushMPC (PushMpcSettings.h). Debug and test values: HKCU\Software\PushMPC\Filter
// (absent = default); every value can also be overridden for one process with the environment variable
// PUSHMPC_FILTER_<NAME> (tests).
static std::wstring FilterKey() { return pm::RegKey(pm::names::kRegSubFilter); }
bool EnvStr(const wchar_t* name, std::wstring& out)
{
    wchar_t buf[1024];
    const std::wstring n = std::wstring(L"PUSHMPC_FILTER_") + name;
    const DWORD r = GetEnvironmentVariableW(n.c_str(), buf, 1024);
    if (r == 0 || r >= 1024) return false;
    out = buf;
    return true;
}
static void ReadDw(HKEY k, const wchar_t* name, int& v)
{
    DWORD d = 0, sz = sizeof(d), type = 0;
    if (k && RegQueryValueExW(k, name, nullptr, &type, (BYTE*)&d, &sz) == ERROR_SUCCESS && type == REG_DWORD) v = int(d);
    std::wstring e;
    if (EnvStr(name, e)) v = _wtoi(e.c_str());
}
static void ReadB(HKEY k, const wchar_t* name, bool& v) { int i = v ? 1 : 0; ReadDw(k, name, i); v = i != 0; }
static void ReadS(HKEY k, const wchar_t* name, std::wstring& v)
{
    wchar_t buf[1024] = {};
    DWORD sz = sizeof(buf) - 2, type = 0;
    if (k && RegQueryValueExW(k, name, nullptr, &type, (BYTE*)buf, &sz) == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ)) v = buf;
    std::wstring e;
    if (EnvStr(name, e)) v = e;
}
Config ReadConfig()
{
    Config c;
    c.user = pm::LoadSettings();
    c.enable = c.user.enable;
    c.frameLog = c.user.frameLog;
    HKEY k = nullptr;
    RegOpenKeyExW(HKEY_CURRENT_USER, FilterKey().c_str(), 0, KEY_READ, &k);
    { std::wstring e; if (EnvStr(L"Enable", e)) c.enable = _wtoi(e.c_str()) != 0; }
    // HdrPushFpsToneMap: PushFPS's SDR tone map now encodes for the SDR display's 2.2 (was piecewise sRGB, retired then on
    // 2026-11-23); the user setting HdrToSdr (Auto | Player | PushMPC) picks the route, this forces PushMPC's for A/B runs
    ReadB(k, L"HdrPushFpsToneMap", c.hdrPushFps);
    ReadDw(k, L"LeadUs", c.leadUs);
    ReadB(k, L"Admission", c.admission);
    ReadB(k, L"WatchSettings", c.watch);
    { std::wstring e; if (EnvStr(L"FrameLog", e)) c.frameLog = _wtoi(e.c_str()) != 0; }
    ReadB(k, L"PrerollLead", c.preroll);
    ReadB(k, L"ReopenOnDeviceLost", c.reopenOnLost);
    ReadB(k, L"WarmCache", c.warmCache);
    ReadB(k, L"Prewarm", c.prewarm);
    ReadB(k, L"QuickStart", c.quickStart);
    ReadB(k, L"SeamlessReload", c.seamlessReload);
    ReadB(k, L"QuickVsr", c.quickVsr);
    ReadB(k, L"PaceWarmup", c.paceWarmup);
    ReadB(k, L"QuickTransients", c.quickTransients);
    ReadS(k, L"RuntimeRoot", c.runtimeRoot);
    ReadS(k, L"CoreFolder", c.coreFolder);
    ReadS(k, L"PushFpsFolder", c.folder);
    ReadS(k, L"DataDir", c.dataDir);
    ReadDw(k, L"SimulateDeviceLost", c.simulateLostSec);
    ReadDw(k, L"SimulateNoOutput", c.simulateNoOutputSec);
    ReadDw(k, L"ReloadTimeoutMs", c.reloadTimeoutMs);
    ReadDw(k, L"FullOpenDelayMs", c.fullOpenDelayMs);
    ReadDw(k, L"SimulateDeviceLostMode", c.simulateLostMode);
    ReadS(k, L"ForceFallback", c.forceFallback);
    ReadB(k, L"ForceP010", c.forceP010);
    ReadB(k, L"SkipY416", c.skipY416);
    ReadB(k, L"SkipManifestCheck", c.skipManifest);
    ReadB(k, L"ItmBypass", c.itmBypass);
    if (k) RegCloseKey(k);
    return c;
}
