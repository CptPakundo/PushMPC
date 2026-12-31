// The one owner of "switch variable refresh on for the players" on Windows: the MPC page, the companion app and every player's start
// ask and switch here. The decision is logic/vrr/switch.h, the choice the setting VrrSwitch, the back ends vrr_writers.h, the
// players the players table (player_files.h). While a film plays, its screen: the screen host (hdr_host.h) runs FilmOs.
#pragma once
#include "vrr_query.h"   // DisplayVendor
#include "vrr_writers.h"
#include "../os/player_files.h"
#include "../../engine/include/pushmpc/pm_data_root.h"   // InstallRoot
#include "../store/registry.h"

namespace pm {

// PushMPC's own mpv (empty: not there)
inline std::wstring OwnMpvPath() { const std::wstring r = InstallRoot(), at = r + L"\\mpv-native\\mpv.exe"; return !r.empty() && players::IsFile(at) ? at : std::wstring(); }
// every player PushMPC knows that is on this PC, the one that asks marked. MPC-HC always: PushMPC installs into it
inline vrr::Programs PlayersHere(const wchar_t* asks = vrr::kNvPlayers[0])
{
    vrr::Programs ps; const std::wstring own = OwnMpvPath();
    for (const wchar_t* exe : vrr::kNvPlayers) {
        const bool me = _wcsicmp(exe, asks) == 0; std::wstring at = players::FindPlayer(exe);
        if (me || exe == vrr::kNvPlayers[0] || !at.empty() || (_wcsicmp(exe, L"mpv.exe") == 0 && !own.empty())) ps.push_back({ exe, std::move(at), false, me });
    }
    if (!own.empty()) ps.push_back({ L"mpv.exe", own, true });
    return ps;
}
inline vrr::SwitchPc WinSwitchPc(WinVrrWriters& writers, HWND window = nullptr, const wchar_t* asks = vrr::kNvPlayers[0])
{
    writers.film.window = window;
    return { [window] { MONITORINFOEXW mi{}; mi.cbSize = sizeof(mi); GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTOPRIMARY), &mi); return DisplayVendor(mi); },
             [&writers](const std::string& id) { return writers(id); }, [asks] { return PlayersHere(asks); } };
}
// what a film's screen switch asks of this PC (logic/vrr/film.h), for the player's screen host
inline vrr::FilmSwitch::Os FilmOs(std::function<vrr::SwitchMode()> mode)
{
    const auto writers = std::make_shared<WinFilmWriters>();
    return { [writers](const std::string& id) { return (*writers)(id); },
             [](const std::wstring& slot) { MONITORINFOEXW mi{}; wcsncpy_s(mi.szDevice, WinFilmWriters::NameNow(slot).c_str(), _TRUNCATE); return DisplayVendor(mi); }, std::move(mode) };
}
// the user's choice, stored and followed at once
inline vrr::Did SwitchVrr(const vrr::SwitchPc& pc, vrr::SwitchMode mode)
{
    const StoreSave saved = UpdateSettings([&](Settings& s) { s.vrrSwitch = int(mode); });
    if (saved == StoreSave::Busy || saved == StoreSave::Failed) return { false, L"The choice could not be stored; nothing was changed" };
    return vrr::Follow(pc, mode);
}
// A player's start (once per process, every Windows route): the player itself is switched on where the choice is made and it is not yet.
// Off, the default: one stored value is read and nothing else runs
template <class Log> void VrrAtPlayerStart(Log&& log)
{
    static std::atomic<bool> done{ false };
    if (done.exchange(true)) return;
    const auto mode = vrr::SwitchMode(LoadSettings().vrrSwitch);
    if (mode == vrr::SwitchMode::Off) return;
    wchar_t path[MAX_PATH] = {}; GetModuleFileNameW(nullptr, path, MAX_PATH);
    const std::wstring at = path, exe = at.substr(at.find_last_of(L'\\') + 1);
    if (const players::Row* r = players::RowOfExe(exe.c_str()); r && players::NoPlayers(*r, at)) return;   // another program's own copy of a player
    WinVrrWriters writers;
    const vrr::Did d = vrr::AtStart(WinSwitchPc(writers), mode, { exe, at, _wcsicmp(path, OwnMpvPath().c_str()) == 0 });
    if (!d.say.empty()) log("variable refresh for this player: " + stored::Bytes(d.say) + " [" + stored::Bytes(d.log) + "]");
}

}  // namespace pm
