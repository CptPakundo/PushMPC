// The variable-refresh requests of the bridge (bridge.h): what can switch it on for the players here and whether it is, and the user's OK for
// a player whose driver setting needs Windows' permission. The choice itself is the table's row VrrSwitch: settings.write stores it
// and VrrActs follows it. Pc = the PC: { pc (vrr::SwitchPc) } (vrr_win.h; a made-up one in the contract). The rule: logic/vrr/switch.h.
#pragma once
#include "../../logic/vrr/switch.h"
#include "settings_requests.h"

namespace pm { namespace app {

inline std::string VrrWords(const vrr::Did& d)   // ask: the players that wait for the user's OK (vrr.allow)
{
    std::string ask;
    for (const auto& g : d.gated) ask += (ask.empty() ? "" : ",") + Text(stored::Bytes(g));
    return "\"done\":" + std::string(d.ok ? "true" : "false") + ",\"note\":" + Text(stored::Bytes(d.say)) + ",\"ask\":[" + ask + "]";
}
// {"can":"<what can switch it>" ("" = nothing here),"experimental":bool,"state":"on"|"off"|"unknown","saved":bool (something to put back)}
template <class Pc> Reply VrrRead(const JValue&)
{
    Pc here; const vrr::Offer o = vrr::Ask(here.pc);
    return { "{\"can\":" + Text(o.row ? stored::Bytes(o.row->name) : "") + ",\"experimental\":" + (o.row && o.row->experimental ? "true" : "false")
           + ",\"state\":\"" + (o.state == 1 ? "on" : o.state == 0 ? "off" : "unknown") + "\",\"saved\":" + (o.holds ? "true" : "false") + "}" };
}
template <class Pc> Reply VrrAllow(const JValue&) { Pc here; return { "{" + VrrWords(vrr::Allow(here.pc)) + "}" }; }
// after a saved write of a row: what the row switches outside the settings, as more members of the reply ("" = nothing)
template <class Pc> struct VrrActs {
    static std::string After(int row, const Settings& now)
    {
        if (row != settings::kRow_vrrSwitch) return {};
        Pc here; return "," + VrrWords(vrr::Follow(here.pc, vrr::SwitchMode(now.vrrSwitch)));
    }
};

} }  // namespace pm::app
