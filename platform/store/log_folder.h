// Where the logs lie, which a bug report takes and the app opens: one folder for every part that writes one.
#pragma once
#include <string>
#include <system_error>
#include "../../base/env.h"
#include "../../base/utf8.h"
#ifdef _WIN32
#include "../../engine/include/pushmpc/pm_data_root.h"
#endif

namespace pm::store {

// Linux and macOS, pure: overrideDir = a folder a run was given, before every other
inline std::string ResolvePosixLogDir(const std::string& overrideDir, const std::string& xdgStateHome, const std::string& home, bool mac)
{
    if (!overrideDir.empty()) return overrideDir;
    if (mac) return home.empty() ? std::string() : home + "/Library/Logs/PushMPC";
    if (!xdgStateHome.empty() && xdgStateHome[0] == '/') return xdgStateHome + "/pushmpc/logs";
    return home.empty() ? std::string() : home + "/.local/state/pushmpc/logs";
}
// this user's, made when it is not there; empty = none (no home folder)
inline std::filesystem::path LogFolder([[maybe_unused]] const std::string& overrideDir = {})
{
#ifdef _WIN32
    const std::filesystem::path d = DataPath(L"logs");
#else
#ifdef __APPLE__
    constexpr bool kMac = true;
#else
    constexpr bool kMac = false;
#endif
    const std::filesystem::path d = ResolvePosixLogDir(overrideDir, pm_env_str("XDG_STATE_HOME"), pm_env_str("HOME"), kMac);
#endif
    std::error_code e;
    if (!d.empty()) std::filesystem::create_directories(d, e);
    return d;
}

}  // namespace pm::store
