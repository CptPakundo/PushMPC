// The filter's settings as it reads them: the user's (PushMpcSettings.h) and the debug and test values.
#pragma once
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <string>
#include "routes/dshow/src/PushMpcSettings.h"

namespace pm { struct LateLoadCfg; }   // PushMpcAdmission.h

struct Config {   // S37: the user's settings are not kept here (their one owner is the filter's pm::InPlay)
    bool enable = true;        // the given settings' enable (PUSHMPC_FILTER_Enable overrides it for tests)
    bool hdrPushFps = false;   // HdrPushFpsToneMap (debug): PushMPC (PushFPS) tone-maps HDR to SDR (BGRA) whatever HdrToSdr Auto says
    int leadUs = -1;           // LeadUs: Deliver this long before the frame's time; -1 = auto (half a refresh period - 0.4 ms)
    bool admission = true, watch = true, frameLog = true, preroll = true, reopenOnLost = true, warmCache = true; // WarmCache 0 moves the NGX release into the graph teardown (3-5 s, MPC-HC watchdog): see "Fixes"
    std::wstring runtimeRoot;  // RuntimeRoot: the runtime folder (default %LOCALAPPDATA%\PushMPC\runtime)
    std::wstring coreFolder;   // CoreFolder: pushcore.dll and shaders (default %LOCALAPPDATA%\PushMPC\core)
    std::wstring folder;       // PushFpsFolder (developer): run on a PushFPS folder as the runtime root (its own shaders)
    std::wstring dataDir;      // DataDir (developer): use a PushFPS chain session instead of PushMPC's settings
    int simulateLostSec = 0, simulateLostMode = 1;
    static constexpr int kFullOpenDelayMs = 700;
    int fullOpenDelayMs = kFullOpenDelayMs;   // FullOpenDelayMs: quick start, the full graph opens this long after the quick one
    int simulateNoOutputSec = 0; // debug SimulateNoOutput: the copier stops taking pushcore's frames this long after activation (tests the no-output guard)
    int reloadTimeoutMs = 0;     // debug ReloadTimeoutMs: the settings reload's bound instead of 20 s (e.g. 200: every rebuild is taken over late)
    std::wstring forceFallback; // debug: pass-through with this reason
    bool forceP010 = false;     // debug ForceP010: skip Y416/Y410 (tests the P010 HDR output)
    bool skipY416 = false;      // debug SkipY416: no Y416 at all
    bool skipManifest = false;  // debug SkipManifestCheck: do not check the runtime manifest
    bool itmBypass = false;     // debug ItmBypass: SDR to HDR by the plain 203 cd/m2 mapping (A/B timing of the curve)
    bool prewarm = true;        // Prewarm 0: no pushcore_prewarm at the input connection (fast start)
    bool quickStart = true;     // QuickStart 0: no quick-start graph while the full one opens (fast start)
    bool seamlessReload = true; // SeamlessReload 0 (debug): a mid-play settings rebuild tears the graph down (source frames meanwhile) instead of the swap
    // QuickVsr 1 (debug, for A/B only): the quick graph upscales with the driver's RTX VSR through the D3D11 video processor.
    // Ships off (round 10, the user's "Use NIS"): NVIDIA Image Scaling, the flash protection on; the full graph's RTX VSR
    // takes over at the handover. Window 3 (-Step mpcstart, 1992338): the median of the generated frames dropped late in the
    // quick phase per 0.5 s was 0.0 % with NIS against 6.7 / 10.5 % with the driver's RTX VSR, both with the flash test on.
    bool quickVsr = false;
    bool paceWarmup = true;     // PaceWarmup 0: the source frames shown during the open are taken as fast as the decoder sends them
    // QuickTransients 0: TEST ONLY (the start-up A/B, harness -Step mpcqt): the quick graph opens without the live flash /
    // impact hold (PUSHCORE_HOLD_LIVE_TRANSIENTS), the full graph keeps it. Ships on: the full graph's holds pass unchanged
    // (the protection itself is off unless Flash protection is On, P51).
    bool quickTransients = true;
};
pm::Settings UserSettings();   // the stored settings; Enable also from PUSHMPC_FILTER_Enable (tests), as every filter value
Config ReadConfig(const pm::Settings& user);   // enable and frameLog from the caller's one settings read

bool HoldExempt();
const pm::LateLoadCfg& LateLoad();
std::atomic<int>& TestStuckOpen();
uint32_t TestLateK();
