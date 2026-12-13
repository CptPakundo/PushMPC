#include "routes/dshow/src/config.h"
#include "filter/src/PushMpcAdmission.h"
#include "filter/src/PushMpcPacing.h"
#include <algorithm>
#include <cstdlib>
#include "pushmpc/include/pushmpc/pm_root.h"
#include "logic/settings/stored.h"   // the rows (keys) and Wide
#include "platform/store/policy_files.h"
#include "pushmpc/include/pushmpc/pm_data_root.h"   // DataPath   // S12: Bind, the Auto policy set's loader

// ------------------------------------------------------------------------------------------------ config
// User settings: HKCU\Software\PushMPC (PushMpcSettings.h). Debug and test values: HKCU\Software\PushMPC\Filter
// (absent = default); every value can also be overridden for one process with the environment variable
// PUSHMPC_FILTER_<NAME> (tests).
static std::wstring FilterKey() { return pm::RegKey(pm::names::kRegSubFilter); }
static bool EnvStr(const wchar_t* name, std::wstring& out)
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
static void ReadRowB(HKEY k, int row, bool& v) { ReadB(k, pm::stored::Wide(pm::settings::kTable[row].key).c_str(), v); }   // a row's own key (settings_table.h)
pm::Settings UserSettings() { pm::policy_files::Bind(pm::DataPath(L"policy")); pm::Settings s = pm::LoadSettings(); ReadRowB(nullptr, pm::settings::kRow_enable, s.enable); return s; }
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
    c.user = UserSettings();
    c.enable = c.user.enable;
    c.frameLog = c.user.frameLog;
    HKEY k = nullptr;
    RegOpenKeyExW(HKEY_CURRENT_USER, FilterKey().c_str(), 0, KEY_READ, &k);
    // HdrPushFpsToneMap: PushFPS's SDR tone map now encodes for the SDR display's 2.2 (was piecewise sRGB, retired then on
    // 2026-11-23); the user setting HdrToSdr (Auto | Player | PushMPC) picks the route, this forces PushMPC's for A/B runs
    ReadB(k, L"HdrPushFpsToneMap", c.hdrPushFps);
    ReadDw(k, L"LeadUs", c.leadUs);
    ReadB(k, L"Admission", c.admission);
    ReadB(k, L"WatchSettings", c.watch);
    ReadRowB(nullptr, pm::settings::kRow_frameLog, c.frameLog);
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

// P374: the FG admission's held-on-time exemption (pm::AdmissionLateGenerated) is the default (P298 r8 on-screen runs);
// PUSHMPC_TEST_HOLD_EXEMPT=0 restores the old rule. Both counts are logged either way.
bool HoldExempt() { static const bool on = pm::HoldExemptFromEnv(std::getenv("PUSHMPC_TEST_HOLD_EXEMPT")); return on; }
// P504 TEST ONLY (PushMpcAdmission.h LateLoadFromEnv): PUSHMPC_TEST_LATE_LOAD counts a share of generated frames late in a time window
const pm::LateLoadCfg& LateLoad() { static const pm::LateLoadCfg c = pm::LateLoadFromEnv(std::getenv("PUSHMPC_TEST_LATE_LOAD")); return c; }
// CAD-15 TEST ONLY (no host sets it): PUSHMPC_TEST_LATE_K=N counts every generated frame of a k >= N call late at the one late count
// (both consumers see it: the FG admission ladder and the delivery check); count only, the frames and the trace stay real. 0 / unset = off
// SWAP-I3 TEST ONLY: PUSHMPC_TEST_STUCK_OPEN=1 the first settings swap's open waits until abandoned, canSubmit 0 while it lives; =2 also no ShowSource (self-test)
std::atomic<int>& TestStuckOpen() { static std::atomic<int> k = [] { const char* e = std::getenv("PUSHMPC_TEST_STUCK_OPEN"); return e && *e ? std::atoi(e) : 0; }(); return k; }
uint32_t TestLateK() { static const uint32_t k = [] { const char* e = std::getenv("PUSHMPC_TEST_LATE_K"); return e && *e ? uint32_t(std::max(0, std::atoi(e))) : 0u; }(); return k; }
