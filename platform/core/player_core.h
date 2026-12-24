// platform/core/player_core.h - how every player module takes the installed core (the filter, VapourSynth's host with VLC's and Kodi's bridge, mpv's
// module): loaded through loader.h and kept until the process ends. While its files are being exchanged this start runs without PushMPC and the
// installed updater is started to finish, so an exchange that a power loss cut ends by itself. Not inside LoadCore: the updater's own check and
// the app load through it too. Windows, as the core; elsewhere there is nothing.
#pragma once
#ifdef _WIN32
#include "loader.h"
#include "../os/updates.h"   // LaunchUpdater, PostLaunch

namespace pm {

// once per process: a player asks for the core with every video, the updater needs one start
inline void EndExchange() { static std::once_flag asked; std::call_once(asked, [] { PostLaunch([] { LaunchUpdater(L"--apply"); }); }); }
inline Core LoadPlayerCore(const std::wstring& dll, const std::wstring& runtimeRoot, void (*endExchange)() = EndExchange)
{
    Core c = LoadCore(dll, runtimeRoot);
    if (c) c.Keep();
    else if (c.fault == Core::Fault::Moving) endExchange();
    return c;
}

}  // namespace pm
#endif
