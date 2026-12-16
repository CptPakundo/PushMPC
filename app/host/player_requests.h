// The player requests of the bridge (bridge.h): the page's view of the players table (logic/players/players.h), over the one detection and the one
// program that changes a player's connection (the updater, started as for the components: component_requests.h Started; its runs are in components.work).
//   players.list        every player of this system that is here or can be got somewhere, with its state (ListJson)
//   players.connect | repair | disconnect   {"id"}: one operation, started hidden; the run's id is "player/<id>"
//   players.install     {"id"}: a player that can be installed from here (players.h WayOf), started the same way; the checks are install.h's
//   players.homepage    {"id"}: the table's own address opens in the user's browser; the page never hands an address over
#pragma once
#include "../../logic/players/players.h"
#include "component_requests.h"

namespace pm { namespace app {

inline constexpr const char* kNotOpened = "notOpened";

template <class Host> Reply PlayersList(const JValue&) { return { players::ListJson(Host::Pc(), Host::Root()) }; }
template <class Host, players::Act act> Reply PlayersRun(const JValue& args)
{
    const players::Row* r = players::Find(args.str("id"));   // only a word of the table reaches the command line
    if (!r || r->step < 0) return { {}, kBadArgs };
    const std::string op = players::kActs[int(act)];
    return Started<Host>({ "player", "--op", op, "--id", r->player }, op, std::string(players::kRunId) + r->player);
}
template <class Host> Reply PlayersInstall(const JValue& args)
{
    const players::Row* r = players::Find(args.str("id"));
    if (!r || !players::WayOf(*r).tool) return { {}, kBadArgs };
    return Started<Host>({ "player", "--op", "install", "--id", r->player }, "install", std::string(players::kRunId) + r->player);
}
template <class Host> Reply PlayersHomepage(const JValue& args)
{
    const players::Row* r = players::Find(args.str("id"));
    if (!r || !r->homepage) return { {}, kBadArgs };
    return Host::Open(r->homepage) ? Reply{ "{\"opened\":true}" } : Reply{ {}, kNotOpened };
}

} }  // namespace pm::app
