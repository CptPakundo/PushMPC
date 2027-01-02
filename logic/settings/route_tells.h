// What a route does not honour of the user's settings, said once per open in the host's log. Read from the generated table alone (routes[].forces and the
// rows' route lists, schema/settings.json): a setting a route learns drops out of the line with the route's data.
#pragma once
#include <string>
#include "../../engine/include/pushmpc/pushcore_abi.h"
#include <type_traits>
#include "route_words.h"
#include "settings_table.h"

namespace pm {

// does route r take row i from the user
inline bool RouteTakes(RouteId r, int i) { return (settings::kTable[i].routes >> r & 1u) != 0; }
// why route r does not take row i (nullptr: the data has no reason, or the player's answers, settings::kAnswer_*, lift it)
inline const char* RouteCannot(RouteId r, int i, unsigned answers = 0)
{
    for (const RouteWhy& w : kRouteWhy) if (w.route == r && w.row == i && !(w.unless & answers)) return w.why;
    return nullptr;
}
// the stages a core of that number has (settings::kStage_*)
inline unsigned CoreStages(uint32_t core) { return core < PUSHCORE_RECOLOURS ? ~unsigned(settings::kStage_vision) : ~0u; }
// the stages of route r that run beside it: one the core is too old for is nobody's, unless the player's own drawing does it
inline unsigned StagesWith(RouteId r, uint32_t core)
{
    const Route& x = kRoutes[r];
    return x.stages & (CoreStages(core) | x.hostDraws);
}
// the names of the settings the user moved off their default that route r fixes to another word or does not take, with the reason where
// the data has one ("": all honoured). core: the number of the core that is there
template <class S> std::string RouteTells(const S& s, RouteId r, unsigned answers = 0, uint32_t core = PUSHCORE_NOW)
{
    const unsigned gone = kRoutes[r].stages & ~StagesWith(r, core);
    const S own{}, fixed = ForRoute(own, r, answers);
    std::string t;
    for (int i = 0; i < settings::kCount; ++i) {
        const settings::Desc& d = settings::kTable[i];
        const bool old = gone & settings::kStage_vision && i == settings::kRow_colourVision;
        const char* why = old ? "PushMPC's core here is older than this player's part and does not have it: update PushMPC" : RouteCannot(r, i, answers);
        const bool words = RouteWordsOnly(r, i);           // taken, but for its figures
        if (!d.routes || (RouteTakes(r, i) && !why && !words)) continue;   // no player route's setting (the app's and the store's own rows), or taken
        bool told = false;                                 // a route that fixes it to the user's own word honours it
        settings::Visit(s, i, [&](const auto& mine, const auto& was, const auto& route) { told = !(mine == was) && (old || !(mine == route)); if constexpr (std::is_arithmetic_v<std::remove_cvref_t<decltype(mine)>>) told = told && (!words || double(mine) >= d.lo); }, own, fixed);
        if (!told) continue;
        t += (t.empty() ? "" : ", ") + std::string(*d.label ? d.label : d.key);
        if (why) t += " (" + std::string(why) + ")";
    }
    return t;
}
// the line, in the host's log
template <class S, class Log> void TellRoute(const S& s, RouteId r, Log&& log, unsigned answers = 0, uint32_t core = PUSHCORE_NOW)
{
    if (const std::string t = RouteTells(s, r, answers, core); !t.empty()) log("settings this player does not take (" + std::string(kRoutes[r].label) + "): " + t);
}

}  // namespace pm
