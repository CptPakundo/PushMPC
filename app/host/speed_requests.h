// The request behind the page's speeds (app/ui/speeds.js): what Auto counts with for each method it may choose on this PC (logic/auto/speeds.h).
//   speeds.read  {"known": whether this PC's methods are known (a player has asked the card; else only what has a figure is listed), "rows": [{"id",
//                 "label", "ms", "measured": false = a first estimate, "at": ms since 1970, "level", "times", "in", "out": what the figure is for}]}
#pragma once
#include <format>
#include "../../logic/auto/speeds.h"
#include "../../platform/store/cost_file.h"
#include "settings_requests.h"

namespace pm { namespace app {

template <class Store> Reply SpeedsRead(const JValue&)
{
    const Settings s = Store::Load();   // the types and the preset in effect
    const AppGpu a = Store::Gpu(); Gpu g; g.family = a.family; g.available = g.hardware = a.available; g.name = a.name;
    speeds::Pc pc; pc.preset = s.preset; if (a.measured) { pc.g = &g; pc.d = Store::Screen(); }
    std::string rows;
    for (const speeds::Speed& x : speeds::Of(cost_file::Load(), policy::Current().types, pc))
        rows += std::format("{}{{\"id\":{},\"label\":{},\"ms\":{:.3g},\"measured\":{},\"at\":{},\"level\":{},\"times\":{},\"in\":[{},{}],\"out\":[{},{}]}}", rows.empty() ? "" : ",", Text(x.id), Text(x.label),
                            x.ms, x.measured, x.at, Text(x.key.level), x.key.times, x.key.inW, x.key.inH, x.key.outW, x.key.outH);
    return { std::format("{{\"known\":{},\"rows\":[{}]}}", a.measured, rows) };
}

} }  // namespace pm::app
