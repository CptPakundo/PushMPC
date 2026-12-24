// What the companion app would show of this process now, read as the app reads it: "<what runs> | ... / <last change>"; "" = it plays nothing.
#pragma once
#include "../../logic/status/live.h"
#include "../../platform/os/live_table.h"

inline std::string LiveSeen()
{
    const std::string mine = std::to_string(pm::live::Self()) + "-";
    for (const auto& x : pm::live::List()) if (x.file.rfind(mine, 0) == 0) if (const auto r = pm::live::Read(x.text)) {
        std::string s = r->off;
        for (const auto& w : r->runs) s += (s.empty() ? "" : " | ") + w;
        return s + " / " + r->change + (r->why.empty() ? "" : " because " + r->why);
    }
    return {};
}
