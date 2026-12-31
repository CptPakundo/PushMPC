// The request behind the page's status box (app/ui/live.js): every video that plays now, as its player wrote it (logic/status/live.h), the
// player by the name the players table gives its program.
#pragma once
#include "../../engine/include/pushmpc/pm_players.h"
#include "../../logic/status/live.h"
#include "../../platform/os/live_table.h"
#include "bridge.h"

namespace pm { namespace app {

inline std::string PlayerName(const std::string& program)
{
    const auto low = [](std::string s) { for (char& c : s) if (c >= 'A' && c <= 'Z') c += 'a' - 'A'; return s; };
    for (int i = 0; i < players::kRowCount; ++i) for (const char* const* p = players::kRows[i].proc; p && *p; ++p) if (low(*p) == low(program)) return players::kRows[i].name;
    return program;
}
// {"players":[{"id","name","runs":["..."],"off","video","change","why","changed","lacks":[{"row","why","takes","left"}]}]}
inline Reply LiveRead(const JValue&)
{
    std::string all;
    for (const live::Seen& x : live::List()) {
        const auto r = live::Read(x.text);
        if (!r) continue;   // written over while it was read: the write signals again
        std::string runs;
        for (const std::string& s : r->runs) runs += (runs.empty() ? "" : ",") + Text(s);
        all += (all.empty() ? "{\"id\":" : ",{\"id\":") + Text(x.file) + ",\"name\":" + Text(PlayerName(r->player)) + ",\"runs\":[" + runs + "],\"off\":" + Text(r->off) + ",\"video\":" + Text(r->video)
            + ",\"change\":" + Text(r->change) + ",\"why\":" + Text(r->why) + ",\"changed\":" + std::to_string(r->changed) + ",\"lacks\":" + live::Lacks(r->lacks) + "}";
    }
    return { "{\"players\":[" + all + "]}" };
}

} }  // namespace pm::app
