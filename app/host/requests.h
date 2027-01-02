// Every request the page can make: the ONE table (bridge.h serves it). A new page adds its rows here.
#pragma once
#include "component_requests.h"
#include "components_host.h"
#include "hdrpin_requests.h"
#include "help_requests.h"
#include "live_requests.h"
#include "players_host.h"
#include "policy_requests.h"
#include "speed_requests.h"
#include "store.h"
#include "update_requests.h"
#ifdef _WIN32
#include "pins_win.h"
#include "vrr_win.h"
#endif

namespace pm { namespace app {

using Store = HostStore;
using Components = HostComponents;
using Players = HostPlayers;
#ifdef _WIN32
using Pins = WinPins;
#endif
inline constexpr Request kRequests[] = {
    { "settings.read", SettingsRead<Store> },
#ifdef _WIN32   // Linux and macOS tie a colour profile to its screen themselves: no such rows, and no HdrPin or VrrSwitch on the page (settings_requests.h OnPage)
    { "settings.write", SettingsWrite<Store, VrrActs<WinVrr>> },
    { "hdrpin.read", HdrPinRead<Store, Pins> },
    { "hdrpin.change", HdrPinChange<Store, Pins> },
    { "vrr.read", VrrRead<WinVrr> },
    { "vrr.allow", VrrAllow<WinVrr> },
    { "help.defaults", HelpDefaults<Store, VrrActs<WinVrr>> },
#else
    { "settings.write", SettingsWrite<Store> },
    { "help.defaults", HelpDefaults<Store> },
    { "updates.read", OwnUpdatesRead<Components> },
    { "updates.check", OwnUpdatesRun<Components, true> },
    { "updates.install", OwnUpdatesRun<Components, false> },
#endif
    { "help.copy", HelpCopy<Components> },
    { "help.logs", HelpLogs },
    { "live.read", LiveRead },
    { "speeds.read", SpeedsRead<Store> },
    { "policy.read", PolicyRead<Store> },
    { "policy.save", PolicySave },
    { "policy.remove", PolicyRemove },
    { "components.list", ComponentsList<Components> },
    { "components.plan", ComponentsPlan<Components> },
    { "components.run", ComponentsRun<Components> },
    { "components.provision", ComponentsProvision<Components> },
    { "components.newest", ComponentsNewest<Components> },
    { "components.measure", ComponentsMeasure<Components> },
    { "components.stop", ComponentsStop<Components> },
    { "components.work", ComponentsWork<Components> },
    { "players.list", PlayersList<Players> },
    { "players.connect", PlayersRun<Players, players::Act::Connect> },
    { "players.repair", PlayersRun<Players, players::Act::Repair> },
    { "players.disconnect", PlayersRun<Players, players::Act::Disconnect> },
    { "players.install", PlayersInstall<Players> },
    { "players.homepage", PlayersHomepage<Players> },
#ifdef _WIN32
    { "updates.read", UpdatesRead<Components> },
    { "updates.check", UpdatesRun<false> },
    { "updates.try", UpdatesRun<true> },
    { "updates.set", UpdatesSet<Components> },
#endif
};

} }  // namespace pm::app
