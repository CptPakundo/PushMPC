// PushMPC: helpers for the release round. The updater hook (PushMpcUpdater.exe, HKCU\Software\PushMPC\Update) and anonymised diagnostics.
#pragma once
#include "../../../base/env.h"   // the one environment reader
#include <windows.h>
#include <shellapi.h>
#include <algorithm>
#include <atomic>
#include <cwctype>
#include <format>
#include <string>
#include <vector>
#include "../../../platform/display/reader.h"   // HostPlayer: the host player
#include "../../../logic/auto/decide.h"
#include "../../../platform/display/vrr_switch.h"   // variable refresh for the player alone: the one owner
#include "../../../platform/store/registry.h"   // RegReadStr: the one reader of a stored value
#include "../../../platform/os/files.h"
#include "../../../platform/os/updates.h"
#include "../../../logic/components/release_list.h"   // InstalledRelease: the number a user sees
#include "../../../engine/include/pushmpc/pm_data_root.h"

namespace pm {

// the player this filter runs in, by the name the variable-refresh switch knows it (platform/display/vrr_switch.h)
inline const wchar_t* HostExe()
{
    switch (HostPlayer()) {
    case Host::MpcBe: return vrr::kNvPlayers[1];
    case Host::PotPlayer: return vrr::kNvPlayers[2];
    default: return vrr::kNvPlayers[0];
    }
}

// PushMPC's number for the user: the installed release's
inline std::wstring ReleaseText() { const std::string n = InstalledRelease(InstallRoot()); return n.empty() ? L"(developer build)" : std::wstring(n.begin(), n.end()); }

// ------------------------------------------------------------------------------------------------ updater
// After a Plex or player update: "pushmpc-install.ps1 recheck" (hidden, as the user, never elevated; it asks for
// administrator permission with a normal UAC prompt only when the Plex proxy or a libmpv swap must go back in). Started
// once per player process when a PushMPC player starts, and only when one of those routes is installed. Replaces the
// logon tasks with the highest rights of earlier builds (no task may run a user-writable script elevated).
inline bool MaybeRecheckRoutes()
{
    static std::atomic<bool> s_done{ false };
    const std::wstring base = pm::InstallRoot();
    if (base.empty() || s_done.exchange(true)) return false;
    auto has = [&](const wchar_t* rel) { return GetFileAttributesW((base + rel).c_str()) != INVALID_FILE_ATTRIBUTES; };
    const std::wstring script = base + L"\\" + pm::install_root::kSetupScript;
    if (GetFileAttributesW(script.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    if (!has(L"\\libmpv-swap\\libmpv.json") && !has(L"\\plex\\plex.json") && !has(L"\\plexnative\\pushmpc-plex-native.ps1")) return false;
    wchar_t sys[MAX_PATH] = {};
    if (!GetSystemDirectoryW(sys, MAX_PATH)) return false;
    const std::wstring ps = std::wstring(sys) + L"\\WindowsPowerShell\\v1.0\\powershell.exe";
    return StartHidden(ps, L"\"" + ps + L"\" -NoProfile -NonInteractive -WindowStyle Hidden -ExecutionPolicy Bypass -File \"" + script +
                       L"\" recheck -InstallDir \"" + base + L"\"", CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS, true);   // platform/os/updater_launch.h
}

}  // namespace pm
