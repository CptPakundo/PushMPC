// The installed core and runtime as the DirectShow route finds and loads them: manifests, versions, pushcore.dll with its
// table (platform/core/loader.h, one load per process), what the GPU can run, and the calls into it that may raise.
#pragma once
#include <windows.h>
#include <d3d11_4.h>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "pushmpc/pushcore_abi.h"
#include "logic/auto/caps.h"   // pm::Gpu
#include "routes/dshow/src/config.h"

std::wstring FileVersionString(const std::wstring& path, const wchar_t* keyName);
// The deployed layout (pushmpc-install.ps1), one versioned component per folder, each with a manifest.txt:
//   %LOCALAPPDATA%\PushMPC\filter\   PushMpcFilter.ax, PushMpcExit.dll
//   %LOCALAPPDATA%\PushMPC\core\     pushcore.dll, shaders\*.dxil (built from the engine named in its manifest)
//   %LOCALAPPDATA%\PushMPC\runtime\  the other makers' parts, each with its own row (schema/components.json) and record (logic/components/installed.h)
// manifest.txt: "key=value" lines (component, version, engine, engine-version, ...), then one "file <sha256> <size> <relative path>" line per file.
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
const PushCoreApi* LoadApi(const Runtime& rt, std::wstring& err);
const PushCoreApi* LoadedCore();   // the table of the core this process has loaded, null before LoadApi took one
// P271: one half of the native upscaler's hand-over at a seamless swap (PushCoreApi.releaseVideoSr / upgradeVideoSr)
using PushCoreVideoSrFn = int (*)(PushCore*);
int SehVideoSr(PushCoreVideoSrFn fn, PushCore* c);
void SehSwitch(int (*fn)(int), int on);   // shareVideoSr / swapOpen around the swap's open; null = this core has none
std::string DescribePhase(PushCore* c);
pm::Gpu QueryGpu(const Runtime& rt, uint64_t luid, std::wstring* log);
PushCore* SehOpen(const PushCoreApi* a, const PushCoreConfig* c, const PushCoreStreamInfo* s, ID3D11Device* d, char* e, uint32_t n);
int SehBench(const PushCoreApi* a, uint64_t luid, const wchar_t* root, PushCoreFlowBench* b);
void SehClose(const PushCoreApi* a, PushCore* c);
std::wstring SettingsSignature(const std::wstring& dir);
