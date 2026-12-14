// The Auto policy request of the bridge (bridge.h): the loaded preset set as the page shows it (S28, ruling S27-1: the reader side;
// the writer is the next step). Store::Load binds the user's policy files (platform/store/policy_files.h Bind), so the answer is the
// set a player started now reads: {"types": the set's types.json, "default": the id Auto runs when none is stored, "presets": the menus'
// entries in their order (policy_set.h Listed), then the unlisted ones}. A loaded entry carries its policy as the one formatter
// writes it (policy.h format); a rejected one its reason and the menu's own label and sentence (policy_set.h ItemOf).
#pragma once
#include "settings_requests.h"

namespace pm { namespace app {

template <class Store> Reply PolicyRead(const JValue&)
{
    Store::Load();
    const policy::Set& s = policy::Current();
    std::vector<const policy::Entry*> all = policy::Listed();
    for (const policy::Entry& e : s.entries) if (!e.listed) all.push_back(&e);
    std::string o = "{\"types\":" + policy::format(s.types) + ",\"default\":" + Text(policy::IdOf(policy::Default())) + ",\"presets\":[";
    for (const policy::Entry* e : all) {
        const policy::MenuItem m = policy::ItemOf(e);
        o += std::string(o.back() == '[' ? "" : ",") + "{\"id\":" + Text(e->id) + ",\"name\":" + Text(e->name) + ",\"user\":" + (e->user ? "true" : "false")
           + ",\"listed\":" + (e->listed ? "true" : "false")
           + (e->err.empty() ? ",\"policy\":" + policy::format(e->order.policy) : ",\"err\":" + Text(e->err) + ",\"label\":" + Text(m.label) + ",\"tip\":" + Text(m.tip)) + "}";
    }
    return { o + "]}" };
}

} }  // namespace pm::app
