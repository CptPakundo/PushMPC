// PushMPC: the RTX 20 DLSS-G port (see PushCoreDlssgPort.h).
#include "PushCoreDlssgPort.h"
#include "engine/src/installed_parts.h"
#include "veyra/Log.h"
#include "../../base/utf8.h"   // the one UTF-8 conversion (D20)

#include <algorithm>
#include <format>
#include <mutex>

namespace pmport {
namespace installed = pushmpc::installed;
namespace {
std::once_flag gOnce;
PortState gState;

// The driver's NGX core, from the key NVIDIA's NGX loader reads (HKLM\SOFTWARE\NVIDIA Corporation\Global\NGXCore,
// FullPath = the driver-store folder holding _nvngx.dll). Mapped before the install so the backend hooks it directly
// (otherwise the backend arms a LoadLibrary hook until the core appears).
bool mapNgxCore(std::string& why)
{
    if (GetModuleHandleW(L"_nvngx.dll")) { why = "NGX core already mapped"; return true; }
    wchar_t dir[MAX_PATH]{};
    DWORD sz = sizeof(dir), type = 0;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\NVIDIA Corporation\\Global\\NGXCore", L"FullPath", RRF_RT_REG_SZ, &type, dir, &sz) != ERROR_SUCCESS) {
        why = "the NVIDIA driver's NGX core is not registered (NGXCore FullPath)";
        return false;
    }
    const std::filesystem::path core = std::filesystem::path(dir) / L"_nvngx.dll";
    if (!LoadLibraryExW(core.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        why = std::format("the NGX core could not be mapped ({}, error {})", pm::stored::Bytes(core.wstring()), GetLastError());
        return false;
    }
    why = "NGX core mapped from " + pm::stored::Bytes(core.wstring());
    return true;
}

void pin(HMODULE m)
{
    HMODULE out = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, reinterpret_cast<LPCWSTR>(m), &out);
}

void install(const std::filesystem::path& runtimeDir, const std::filesystem::path& logFile, uint32_t maxGeneratedFrames, bool lite)
{
    PortState& s = gState;
    s.attempted = true;
    // 1. the port's own files, as the install record names them; 3. compares NVIDIA's runtime with the one the backend serves
    if (const auto v = installed::Whole(kPortPart, installed::Look::Bytes); !v) { s.why = "the community DLSS-G port: " + v.why; return; }
    const std::filesystem::path backendPath = installed::FileOf(kPortPart, kPortBackend), runtimePath = runtimeDir / kPortRuntime;
    if (backendPath.empty() || installed::FileOf(kPortPart, kPortKernels).empty()) { s.why = std::format("the installed port has no {} or no {}", kPortBackend, kPortKernels); return; }
    // 2. the NGX core, then the runtime (NGX later finds this same mapped file first in its search path)
    std::string core;
    if (!mapNgxCore(core)) { s.why = core; return; }
    HMODULE runtime = LoadLibraryExW(runtimePath.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!runtime) { s.why = std::format("the DLSS-G runtime could not be mapped (error {})", GetLastError()); return; }
    HMODULE backend = LoadLibraryExW(backendPath.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!backend) { s.why = std::format("the port's backend could not be mapped (error {}; antivirus or Smart App Control may block it)", GetLastError()); return; }
    using GetInfoFn = int(__cdecl*)(ModBackendInfo*);
    using InstallFn = int(__cdecl*)(const ModInstallArgs*);
    using TuringFn = int(__cdecl*)();
    auto getInfo = reinterpret_cast<GetInfoFn>(GetProcAddress(backend, "DlssgMod_GetInfo"));
    auto doInstall = reinterpret_cast<InstallFn>(GetProcAddress(backend, "DlssgMod_Install"));
    auto turing = reinterpret_cast<TuringFn>(GetProcAddress(backend, "DlssgMod_TuringHost"));
    if (!getInfo || !doInstall || !turing) { s.why = "the port's backend lacks DlssgMod_GetInfo / DlssgMod_Install / DlssgMod_TuringHost"; return; }
    // 3. handshake: ABI 1, and the backend serves exactly this runtime
    ModBackendInfo info;
    if (getInfo(&info) != 0 || info.size != 0x48 || info.abi != 1) { s.why = "the port's backend refused the ABI 1 handshake"; return; }
    if (!info.runtimeSha256 || !pm::components::SameText(installed::Hash(runtimePath), info.runtimeSha256)) {
        s.why = std::format("the port's backend serves another DLSS-G runtime than {}", pm::stored::Bytes(kPortRuntime));
        FreeLibrary(backend); FreeLibrary(runtime);   // nothing is hooked yet
        return;
    }
    // 4. install
    ModInstallArgs a;
    a.runtime = runtime;
    a.options.maxGeneratedFrames = std::clamp<uint32_t>(maxGeneratedFrames, 1, 5);
    a.routeFlags = RouteFlagsFor(a.options.maxGeneratedFrames, lite);
    const std::wstring log = logFile.wstring();
    a.logFile = log.empty() ? nullptr : log.c_str();
    s.touched = true;
    const int r = doInstall(&a);
    // the backend's hooks point into both modules from here on, whatever the result: never unload them
    pin(runtime); pin(backend);
    ModBackendInfo after;
    getInfo(&after);
    const std::string pack = after.kernelPackOutcome ? after.kernelPackOutcome : "?";
    if (r != 0) { s.why = std::format("the port's backend refused the install (result {}, kernel pack {})", r, pack); return; }
    s.installed = true;
    s.lite = lite;
    s.turingHost = turing() == 1;
    s.why = std::format("community DLSS-G port {} installed ({}, kernel pack {}, {} host, preset {}; {})", installed::Version(kPortPart),
                        info.name ? info.name : "?", pack, s.turingHost ? "Turing" : "non-Turing", lite ? "C (FG Lite)" : "A", core);
}
}  // namespace

bool PortFilesPresent(const std::filesystem::path& runtimeDir)
{
    std::error_code ec;
    return std::filesystem::is_regular_file(runtimeDir / kPortRuntime, ec) && bool(installed::Whole(kPortPart, installed::Look::Sizes));
}

const PortState& EnsurePort(const std::filesystem::path& runtimeDir, const std::filesystem::path& logFile, uint32_t maxGeneratedFrames, bool lite)
{
    std::call_once(gOnce, [&] {
        install(runtimeDir, logFile, maxGeneratedFrames, lite);
        if (gState.installed) veyra::log::info("dlssg-port", gState.why);
        else veyra::log::warn("dlssg-port", "not used: " + gState.why);
    });
    return gState;
}
const PortState& CurrentPort() { return gState; }

}  // namespace pmport
