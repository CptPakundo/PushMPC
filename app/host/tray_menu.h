// The menu of the icon beside the clock, as data: every system draws the same rows (platform.h TrayOn). A setting's row is the settings
// page's own: its label, its words and its one write (settings_requests.h); a row no player of this system takes is not there.
#pragma once
#include "settings_requests.h"

namespace pm { namespace app {

inline constexpr int kTraySettings[] = { settings::kRow_enable, settings::kRow_preset };   // the menu's settings, in order

struct TrayItem {
    enum Does { Open, Set, Quit } does = Open;
    std::string text, menu;    // menu = the sub-menu it stands in ("" = the menu itself)
    int mark = -1;             // -1 = none, else a choice: taken or not
    int row = 0; std::string value;   // Set: what the pick writes
};

template <class Store> std::vector<TrayItem> TrayMenu()
{
    std::vector<TrayItem> all{ { TrayItem::Open, std::string("Open ") + names::kTrayTipA } };
    typename Store::Settings s = Store::Load();
    for (const int row : kTraySettings) {
        const Desc& d = settings::kTable[row];
        if (!OnPage(d)) continue;
        std::string now;
        settings::Visit(s, row, [&](auto& m) { now = WordOf(d, m); });
        std::vector<Listed> words;
        if (d.list == settings::List::Policy) for (const policy::MenuItem& m : policy::Menu()) words.push_back({ m.id, m.label });   // the built-in ones too, and no pick
        else for (const settings::Word* w : ItemList(d)) words.push_back({ w->word, w->word });
        if (std::string_view(d.ctype) == "bool" && words.size() == 2) {   // on or off: one row with a tick
            const bool on = d.def == now ? *ValueOf(d, now) != 0 : ValueOf(d, now).value_or(0) != 0;
            all.push_back({ TrayItem::Set, d.label, "", on, row, words[(*ValueOf(d, words[0].id) != 0) == on].id });
        } else for (const Listed& w : words) all.push_back({ TrayItem::Set, w.text, d.label, w.id == now, row, w.id });
    }
    all.push_back({ TrayItem::Quit, "Quit" });
    return all;
}

} }  // namespace pm::app
