// The Updates tab's requests (bridge.h), over the one owner of the update check (platform/os/updates.h).
//   updates.read   {"here": an updater is installed, "running": the check this window started still runs, "on": automatic updates, "early": early
//                  versions too, "installed", "available": versions, "" = not known / none, "checked": UTC time of the last check, "says": the updater's own sentence}
//   updates.check  looks now, hidden: {"started": true} or kNotStarted; it ends with the window
//   updates.set    {"on", "early"}: the choice, answered as updates.read
#pragma once
#include "../../platform/os/updates.h"
#include "component_requests.h"   // kNotStarted

namespace pm { namespace app {

inline HANDLE g_checking = nullptr;   // the check this window started, kept to see its end
inline Reply UpdatesRead(const JValue&)
{
    const UpdateInfo u = ReadUpdateInfo();
    const auto t = [](const std::wstring& s) { return Text(stored::Bytes(s)); };
    return { std::format("{{\"here\":{},\"running\":{},\"on\":{},\"early\":{},\"installed\":{},\"available\":{},\"checked\":{},\"says\":{},\"waits\":{},\"waitsFor\":{},\"waitsSince\":{}}}", HaveUpdater(),
        g_checking && WaitForSingleObject(g_checking, 0) == WAIT_TIMEOUT, u.enabled, u.channel != L"Stable", t(u.installed), t(u.available), t(u.lastCheck), t(u.message), t(u.waits), t(u.waitsFor), t(u.waitsSince)) };
}
inline Reply UpdatesCheck(const JValue&)
{
    if (g_checking && WaitForSingleObject(g_checking, 0) == WAIT_TIMEOUT) return { "{\"started\":true}" };   // one at a time
    if (g_checking) CloseHandle(g_checking);
    g_checking = nullptr;
    return LaunchUpdaterAt(UpdaterPath(), L"--check", &g_checking) ? Reply{ "{\"started\":true}" } : Reply{ {}, kNotStarted };
}
inline Reply UpdatesSet(const JValue& args)
{
    const JValue *on = args.get("on"), *early = args.get("early");
    if (!on || !early || on->type != JValue::Bool || early->type != JValue::Bool) return { {}, kBadArgs };
    WriteUpdatePrefs(args.boolean("on"), args.boolean("early") ? L"Beta" : L"Stable");
    return UpdatesRead(args);
}

} }  // namespace pm::app
