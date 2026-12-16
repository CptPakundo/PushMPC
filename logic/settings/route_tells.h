// What a route does not honour of the user's settings, said once per open in the host's log. Read from the generated table alone (routes[].forces and the
// rows' route lists, schema/settings.json): a setting a route learns drops out of the line with the route's data.
#pragma once
#include <string>
#include "settings_table.h"

namespace pm {

// the names of the settings the user moved off their default that route r fixes to another word or does not take ("": all honoured)
template <class S> std::string RouteTells(const S& s, RouteId r)
{
    const S own{}, fixed = ForRoute(own, r);
    std::string t;
    for (int i = 0; i < settings::kCount; ++i) {
        const settings::Desc& d = settings::kTable[i];
        if (!d.routes || (d.routes >> r & 1u)) continue;   // no player route's setting (the app's and the store's own rows), or taken
        bool told = false;                                 // a route that fixes it to the user's own word honours it
        settings::Visit(s, i, [&](const auto& mine, const auto& was, const auto& route) { told = !(mine == was) && !(mine == route); }, own, fixed);
        if (told) t += (t.empty() ? "" : ", ") + std::string(*d.label ? d.label : d.key);
    }
    return t;
}
// the line, in the host's log
template <class S, class Log> void TellRoute(const S& s, RouteId r, Log&& log)
{
    if (const std::string t = RouteTells(s, r); !t.empty()) log("settings this player does not take (" + std::string(kRoutes[r].label) + "): " + t);
}

}  // namespace pm
