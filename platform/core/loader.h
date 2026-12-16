// platform/core/loader.h - the one way a program takes the installed core: where its file is, whether its files are being exchanged, the module
// with the DLLs it needs, its table when both sides' numbers meet, and in words a user can act on why a pair does not fit. The DirectShow
// route, VapourSynth's host (with it VLC's and Kodi's bridge), mpv's module, the updater's check, the app and the engine's own tools use it.
#pragma once
#include "../../engine/include/pushmpc/pushcore_abi.h"
#include <string>
#ifdef _WIN32
#include "../os/win.h"
#include <filesystem>
#include <mutex>
#include "../../engine/include/pushmpc/pm_data_root.h"
#endif
#include "../../engine/include/pushmpc/pm_components.h"
#include "../../logic/components/installed.h"
#include "../../logic/settings/adapter_arg.h"   // ListArg

namespace pm {

// the core's table, when its range of interface numbers and the caller's meet: a zeroed copy that holds what both know, so a function this
// core does not have reads as null. "" = taken, else why not. Every function of the first step must be there but selfTest: who calls it says so
inline std::string TakeTable(PushCoreGetApiFn getApi, PushCoreApi& api, uint32_t now = PUSHCORE_NOW, uint32_t oldest = PUSHCORE_OLDEST)
{
    api = {};
    if (!getApi) return "the installed PushMPC core is damaged (it has no interface): repair PushMPC";
    const PushCoreApi* t = getApi(now);
    const auto numbers = [&] { return " (the core's interface: " + (t ? std::to_string(t->oldest) + " to " + std::to_string(t->now) : std::string("newer")) + ", this player module's: " + std::to_string(oldest) + " to " + std::to_string(now) + ")"; };
    if (!t || t->oldest > now) return "this player module is too old for the installed PushMPC core: update PushMPC" + numbers();
    if (t->now < oldest) return "the installed PushMPC core is too old for this player module: update PushMPC" + numbers();
    if (!pmAgree(now, oldest, t->now, t->oldest)) return "the installed PushMPC core is damaged (its interface numbers make no sense): repair PushMPC" + numbers();
    PushCoreApi a; pmTake(&a, sizeof a, t);
    const bool whole = a.open && a.close && a.lastError && a.canSubmit && a.submit && a.poll && a.presented && a.flush && a.setSettings && a.applySettings && a.reload && a.outputInfo && a.stats
        && a.stageSpans && a.takeGpuTimings && a.capabilities && a.pushFlowBench && a.importChainSession && a.hdrCurvePresets;
    if (!whole) return "the installed PushMPC core is damaged (a part of its interface is missing): repair PushMPC";
    api = a;
    return {};
}

// the record of this core's install (<root>/core/<the file>) says that files of the core, or of a part its row in the parts table requires, are
// being exchanged; a folder without a record: no. An engine part that moves is its host's question
inline bool CoreMoves(const std::filesystem::path& dll)
{
    const components::Installed in = components::ReadInstalled(dll.parent_path().parent_path());
    const auto moves = [&](std::string_view part) { const components::Record* r = components::Find(in.records, std::string(part)); return r && r->moving; };
    for (const components::Row& row : components::kRows) {
        if (row.check != components::Check::CoreStartup) continue;   // the core's own row
        const auto needs = ListArg(row.needs, '|');
        return moves(row.id) || std::any_of(needs.begin(), needs.end(), moves);
    }
    return false;
}

#ifdef _WIN32
inline std::wstring CoreFile(const std::wstring& folder) { return folder + L"\\pushcore.dll"; }
inline PushCoreGetApiFn CoreEntry(HMODULE dll) { return reinterpret_cast<PushCoreGetApiFn>(GetProcAddress(dll, "pushcore_getApi")); }

struct Core {
    enum class Fault { None, Missing, Moving, NoLoad, Unfit };
    HMODULE dll = nullptr; PushCoreApi api{}; Fault fault = Fault::None; std::string why;
    explicit operator bool() const { return dll != nullptr; }
    void Keep() const { HMODULE h = nullptr; GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, reinterpret_cast<LPCWSTR>(dll), &h); }   // until the process ends: the warm core outlives its host
    void Free() { if (dll) FreeLibrary(dll); dll = nullptr; api = {}; }
};
// from its own folder, the runtime's root and System32 only, the root on the search path while it loads. The record is asked before and once
// more with the module in hand: the updater marks first and looks for who holds the file after, so one of the two sees the other
inline Core LoadCore(const std::wstring& dll, const std::wstring& runtimeRoot)
{
    Core c;
    const auto no = [&](Core::Fault f, std::string why) { c.Free(); c.fault = f; c.why = std::move(why); return c; };
    const char* const moves = "PushMPC is being updated: it is back when the player starts the next time";
    std::error_code none;
    if (CoreMoves(dll)) return no(Core::Fault::Moving, moves);   // first: a cut exchange may have left no file at all
    if (!std::filesystem::exists(dll, none)) return no(Core::Fault::Missing, "PushMPC's core is not installed (no " + stored::Bytes(dll) + "): install or repair PushMPC");
    const DLL_DIRECTORY_COOKIE cookie = runtimeRoot.empty() ? nullptr : AddDllDirectory(runtimeRoot.c_str());
    c.dll = LoadLibraryExW(dll.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_USER_DIRS | LOAD_LIBRARY_SEARCH_SYSTEM32);
    const DWORD error = c.dll ? 0 : GetLastError();
    if (cookie) RemoveDllDirectory(cookie);
    if (!c.dll) return no(Core::Fault::NoLoad, "the installed PushMPC core does not load (Windows error " + std::to_string(error) + ", " + stored::Bytes(dll) + "): repair PushMPC");
    if (CoreMoves(dll)) return no(Core::Fault::Moving, moves);
    if (const std::string why = TakeTable(CoreEntry(c.dll), c.api); !why.empty()) return no(Core::Fault::Unfit, why);
    return c;
}
// the ids of its HDR curves, comma-separated ("" = none)
inline std::string HdrCurves(const PushCoreApi& api) { char b[256] = {}; api.hdrCurvePresets(b, sizeof b); return b; }
// the same of the installed core, for a program that runs no video: loaded for the answer and let go at once (a program that kept it would hold
// up its update), asked again only when the file is another one
inline std::string InstalledHdrCurves()
{
    static std::mutex one; static std::filesystem::file_time_type seen{}; static std::string ids;
    const std::lock_guard<std::mutex> lock(one);
    const std::wstring dll = CoreFile(InstalledPart(L"core"));
    std::error_code none; const auto at = std::filesystem::last_write_time(dll, none);
    if (none) { seen = {}; return ids = {}; }
    if (at == seen) return ids;
    seen = at; ids.clear();
    Core c = LoadCore(dll, InstalledPart(L"runtime"));
    if (c) ids = HdrCurves(c.api);
    else if (c.fault == Core::Fault::Moving) seen = {};
    c.Free();
    return ids;
}
#else
inline std::string InstalledHdrCurves() { return {}; }   // the curve is a setting of the DirectShow route alone
#endif

}  // namespace pm
