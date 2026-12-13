// The installed core and runtime as the DirectShow route finds and loads them: manifests, versions, pushcore.dll with its optional
// exports (one load per process), what the GPU can run, and the calls into it that may raise.
#pragma once
#include <windows.h>
#include <d3d11_4.h>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "pushmpc/pushcore_abi.h"
#include "routes/dshow/src/PushMpcAuto.h"   // pm::Gpu
#include "routes/dshow/src/config.h"

std::wstring FileVersionString(const std::wstring& path, const wchar_t* keyName);
// The deployed layout (pushmpc-install.ps1), one versioned component per folder, each with a manifest.txt:
//   %LOCALAPPDATA%\PushMPC\filter\   PushMpcFilter.ax, PushMpcExit.dll
//   %LOCALAPPDATA%\PushMPC\core\     pushcore.dll, shaders\*.dxil (built from the engine named in its manifest)
//   %LOCALAPPDATA%\PushMPC\runtime\  the subset of Veyra's official runtime package (FFmpeg, NVIDIA components)
// manifest.txt: "key=value" lines (component, version, engine, engine-version, requires-runtime, package, package-sha256, ...), then one
// "file <sha256> <size> <relative path>" line per file. Here only presence and size are checked (a full hash check of
// ~0.5 GB is the installer's "status"); core's requires-runtime must equal the runtime's version.
struct Manifest {
    std::map<std::wstring, std::wstring> kv;
    struct File { std::wstring sha, rel; uint64_t size = 0; };
    std::vector<File> files;
    bool ok = false;
    std::wstring Get(const wchar_t* k) const { auto it = kv.find(k); return it == kv.end() ? std::wstring() : it->second; }
};
Manifest ReadManifest(const std::wstring& dir);
struct Runtime {
    std::wstring root, shaderDir, corePath, coreFolder, coreVersion, engineName, runtimeVersion, dataDir, source, error;
    std::wstring pushfpsLayer;   // P846: the core manifest's pushfps-layer= (the PushFPS layer inside a Veyra engine), when named
    std::wstring Describe() const
    {
        if (!error.empty()) return error;
        return std::format(L"runtime {} at {} ({}); core {} (engine {}) at {}; settings {}", runtimeVersion, root, source, coreVersion,
            engineName, corePath, dataDir.empty() ? std::wstring(L"PushMPC") : L"PushFPS chain session " + dataDir);
    }
};
Runtime ResolveRuntime(const Config& cfg);
std::wstring PushFpsDataDir();
extern std::mutex g_libLock;
extern uint32_t g_coreFeatures; // pushcore_features() of the loaded pushcore.dll (0 = an older build)
extern uint32_t g_coreFeatures2; // pushcore_features2() (the second feature word; 0 = an older build)
extern std::string g_hdrCurvePresets;  // pushcore_hdrCurvePresets(): Veyra's HDR curve preset ids ("" = no curve stage; the page greys its row)
extern PushCoreFlowBenchFn g_benchFn;     // pushcore_pushFlowBench
extern PushCorePrewarmFn g_prewarmFn;     // pushcore_prewarm (fast start; absent in older cores)
extern PushCorePrewarmReleaseFn g_prewarmReleaseFn;   // pushcore_prewarmRelease
// P271: the native upscaler's hand-over at a seamless swap (optional exports, no feature bit; absent = not available: the
// new graph stays on its stand-in upscaler). release on the old graph: 1 released, 0 nothing, <0 error; upgrade on the
// new graph after a release of 1: 1 switched or scheduled, 0 n/a, <0 failed (it stays on the stand-in)
using PushCoreVideoSrFn = int (*)(PushCore*);
extern PushCoreVideoSrFn g_releaseSrFn;   // pushcore_release_video_sr
extern PushCoreVideoSrFn g_upgradeSrFn;   // pushcore_upgrade_video_sr
extern int (*g_shareSrFn)(int);            // P273: pushcore_video_sr_share_next_open
extern int (*g_swapOpenFn)(int);           // P290: pushcore_swap_next_open (the swap's open warms up light)
extern PushCorePrewarm2Fn g_prewarm2Fn;   // pushcore_prewarm2 (with the NGX core)
extern PushCoreDrainFn g_drainFn;         // pushcore_drain (PUSHCORE_FEATURE_DRAIN: a reload that drops nothing; absent in older cores)
extern PushCoreRouteHandoverFn g_routeHandoverFn;
const PushCoreApi* LoadApi(const Runtime& rt, std::wstring& err);
int SehVideoSr(PushCoreVideoSrFn fn, PushCore* c);
void SehShareSr(int on);
void SehSwapOpen(int on);
std::string DescribePhase(PushCore* c);
pm::Gpu QueryGpu(const Runtime& rt, uint64_t luid, std::wstring* log);
PushCore* SehOpen(const PushCoreApi* a, const PushCoreConfig* c, const PushCoreStreamInfo* s, ID3D11Device* d, char* e, uint32_t n);
int SehBench(uint64_t luid, const wchar_t* root, PushCoreFlowBench* b);
void SehClose(const PushCoreApi* a, PushCore* c);
std::wstring SettingsSignature(const std::wstring& dir);
