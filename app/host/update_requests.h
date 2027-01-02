// The Updates card's requests (bridge.h). Windows: over the one owner of the update check (platform/os/updates.h).
//   updates.read   {"here": an updater is installed, "running": the check this window started still runs, "on": automatic updates, "early": early
//                  versions too, "installed": the release that lies here (release_list.h), "available": versions, "" = not known / none, "checked": UTC time of the last check, "says": the updater's own sentence, "card": what waits for a free graphics card
//                  (logic/update/card_wait.h; null = nothing): {"what", "since": ms since 1970, "long": so long that the page offers to try it now}}
//   updates.check  looks now, hidden: {"started": true} or kNotStarted; it ends with the window
//   updates.try    tries what waits for the card now, beside whoever uses it, hidden: {"started": true} or kNotStarted; it goes on without the window
//   updates.set    {"on", "early"}: the choice, answered as updates.read
// Linux and macOS: the component engine's program is the updater (its "update", logic/components/own_parts.h). It runs only when asked, so
// nothing is stored: updates.read has no "on", "early" and "checked", but "install": the newer version can be set up now, and "installing".
//   updates.install  sets it up, hidden: {"started": true} or kNotStarted
#pragma once
#include "../../logic/components/release_list.h"   // InstalledRelease
#include "component_requests.h"   // kNotStarted, Started, Read
#ifdef _WIN32
#include "../../logic/update/card_wait.h"
#include "../../platform/os/updates.h"
#include "../../platform/os/live_table.h"
#include <ctime>
#endif

namespace pm { namespace app {

inline constexpr const char* kOwnRun = "update";   // the run's id among the runs this window started
// the state word of the run's last line, as the page's sentence; the engine's own reason where it gives one
inline std::string OwnSays(const std::string& state, const std::string& version, std::string why)
{
    const std::string named = names::kProductNameA + (" " + version);
    if (state == "none") return kSayNoRelease;
    if (state == "available") return named + " is out.";
    if (!why.empty()) { why[0] = char(std::toupper((unsigned char)why[0])); if (!why.ends_with('.')) why += "."; }
    if (state == "uptodate") return named + " is up to date." + (why.empty() ? "" : " " + why);
    if (state == "done") return named + " is installed. Open your players again to use it." + (why.empty() ? "" : " " + why);
    return why.empty() ? "That did not finish; try again." : why;
}
template <class Host> Reply OwnUpdatesRead(const JValue&)
{
    const std::string installed = InstalledRelease(Host::Root()); std::error_code e;
    std::string says, newer; bool running = false, installing = false;
    for (const RunText& r : Host::Runs()) if (r.id == kOwnRun) {
        JValue last; std::string err; JsonParse(Read(r).last, last, err); running = r.running; installing = running && r.op == "install"; if (running) continue;
        const std::string state = last.str("update"); newer = state == "available" ? last.str("release") : "";
        says = OwnSays(state, state == "uptodate" ? installed : last.str("release"), last.str("why"));
    }
    return { std::format("{{\"here\":{},\"running\":{},\"installing\":{},\"install\":{},\"installed\":{},\"available\":{},\"says\":{}}}", std::filesystem::exists(Host::Program(), e), running, installing, !newer.empty(), Text(installed), Text(newer), Text(says)) };
}
template <class Host, bool kLook> Reply OwnUpdatesRun(const JValue&)
{
    for (const RunText& r : Host::Runs()) if (r.id == kOwnRun && r.running) return { "{\"started\":true}" };   // one at a time
    return Started<Host>(kLook ? std::vector<std::string>{ "update", "--look" } : std::vector<std::string>{ "update" }, kLook ? "look" : "install", kOwnRun);
}

#ifdef _WIN32
inline constexpr const char* kFilmOpen = "A video is open. Close it first, then try again.";
inline HANDLE g_checking = nullptr; inline bool g_trying = false;   // the run this window started, kept to see its end; trying: it tries what waits for the card
inline bool Checking() { return g_checking && WaitForSingleObject(g_checking, 0) == WAIT_TIMEOUT; }
template <class Host> Reply UpdatesRead(const JValue&)
{
    const UpdateInfo u = ReadUpdateInfo(); const update::CardWait card = update::WaitFrom(stored::Bytes(u.cardWaits));
    const auto t = [](const std::wstring& s) { return Text(stored::Bytes(s)); };
    return { std::format("{{\"here\":{},\"running\":{},\"on\":{},\"early\":{},\"installed\":{},\"available\":{},\"checked\":{},\"says\":{},\"waits\":{},\"waitsFor\":{},\"waitsSince\":{},\"trying\":{},\"card\":{}}}", HaveUpdater(),
        Checking(), u.enabled, u.channel != L"Stable", Text(InstalledRelease(Host::Root())), t(u.available), t(u.lastCheck), t(u.message), t(u.waits), t(u.waitsFor), t(u.waitsSince), g_trying && Checking(),
        card ? std::format("{{\"what\":{},\"since\":{}000,\"long\":{}}}", Text(card.what), card.since, card.Long(std::time(nullptr))) : "null") };
}
template <bool kTry> Reply UpdatesRun(const JValue&)
{
    if (kTry && !live::List().empty()) return { {}, kFilmOpen };   // a film has the card, whoever asks
    if (Checking()) return { "{\"started\":true}" };   // one at a time
    if (g_checking) CloseHandle(g_checking);
    g_checking = nullptr; g_trying = kTry;
    return LaunchUpdaterAt(UpdaterPath(), kTry ? L"--apply --beside" : L"--check", &g_checking, !kTry) ? Reply{ "{\"started\":true}" } : Reply{ {}, kNotStarted };
}
template <class Host> Reply UpdatesSet(const JValue& args)
{
    const JValue *on = args.get("on"), *early = args.get("early");
    if (!on || !early || on->type != JValue::Bool || early->type != JValue::Bool) return { {}, kBadArgs };
    WriteUpdatePrefs(args.boolean("on"), args.boolean("early") ? L"Beta" : L"Stable");
    return UpdatesRead<Host>(args);
}
#endif

} }  // namespace pm::app
