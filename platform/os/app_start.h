// The companion app, started by a player beside the first video it plays with PushMPC: its icon beside the clock alone (app/host/session.h),
// gone with the last player. An app that runs already stays as it is, and where no app is installed nothing starts.
#pragma once
#include <filesystem>
#include "../../base/env.h"
#include "../../engine/include/pushmpc/pm_data_root.h"
#include "../../engine/include/pushmpc/pm_names.h"
#ifdef _WIN32
#include "../../logic/install_root.h"
#include "updater_launch.h"   // StartHidden, PostLaunch
#else
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>   // on Linux it declares environ itself, as a C name: before ours
extern char** environ;
#endif

namespace pm {

inline constexpr const char* kTrayStart = "--tray";

#ifdef _WIN32
inline std::filesystem::path InstalledApp() { return std::filesystem::path(InstallRoot()) / install_root::kAppPart / names::kAppExeWin; }
#elif defined(__APPLE__)
inline std::filesystem::path InstalledApp()   // the bundle's own program: asking the system to open the bundle would also open the window of one that runs
{
    const std::filesystem::path in = std::filesystem::path("Contents") / "MacOS" / std::filesystem::path(names::kAppBundleMacA).stem();
    std::error_code e;
    for (const std::string& at : { pm_env_str("HOME") + "/Applications", std::string("/Applications") })
        if (const auto p = std::filesystem::path(at) / names::kAppBundleMacA / in; std::filesystem::exists(p, e)) return p;
    return {};
}
#else
inline std::filesystem::path InstalledApp()   // setup's own, else the package's
{
    std::error_code e;
    std::vector<std::string> in = DataRoots("app");
    in.insert(in.end(), { "/usr/local/bin", "/usr/bin" });
    for (const std::string& at : in)
        if (const auto p = std::filesystem::path(at) / names::kAppExeLinuxA; std::filesystem::exists(p, e)) return p;
    return {};
}
#endif

inline bool AppHidden() { return !pm_env_str(names::kEnvNoWindowA).empty(); }   // a run that shows nothing (tests)

inline void StartTray()
{
    if (AppHidden()) return;
#ifdef _WIN32
    PostLaunch([] {   // not on the player's thread
        const std::filesystem::path exe = InstalledApp();
        std::error_code e;
        if (std::filesystem::exists(exe, e)) StartHidden(exe.wstring(), L"\"" + exe.wstring() + L"\" " + std::wstring(kTrayStart, kTrayStart + std::char_traits<char>::length(kTrayStart)), CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS);
    });
#elif !defined(__ANDROID__)   // no settings app there, and no posix_spawn before Android 9
    std::string exe = InstalledApp().string();
    if (exe.empty()) return;
    std::string sh = "/bin/sh", c = "-c", run = "\"$0\" \"$1\" </dev/null >/dev/null 2>&1 &", word = kTrayStart;   // the shell ends at once: the app is no child of the player
    char* argv[] = { sh.data(), c.data(), run.data(), exe.data(), word.data(), nullptr };
    pid_t p = 0; posix_spawnattr_t own; posix_spawnattr_init(&own);
    posix_spawnattr_setflags(&own, POSIX_SPAWN_SETPGROUP);
    if (::posix_spawn(&p, argv[0], nullptr, &own, argv, environ) == 0) ::waitpid(p, nullptr, 0);
    posix_spawnattr_destroy(&own);
#endif
}

}  // namespace pm
