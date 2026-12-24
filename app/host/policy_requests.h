// The Auto policy requests of the bridge (bridge.h): the loaded preset set as the page shows it (S28, ruling S27-1: the reader side;
// S32: the writer below). Store::Load binds the user's policy files (platform/store/policy_files.h Bind), so the answer is the
// set a player started now reads: {"types": the set's types.json, "pick": the stored preset ("" = none), "noPick": the menus' word for none, "runs": the id Auto runs now (the stored preset, resolved), "default": the one it runs when none is stored, "presets": the menus'
// entries in their order (policy_set.h Listed), then the unlisted ones, "note": why Auto's data part is not used ("" = nothing to say)}. A loaded entry carries its policy as the one formatter
// writes it (policy.h format), "on" = the preset it stands on and "base" = the built-in its chain ends at; a rejected one its reason and the menu's own label and sentence (policy_set.h ItemOf).
#pragma once
#include <string_view>
#include "../../logic/auto/provider_caps.h"   // kProviderNeeds: each choice provider's capability
#include "../../platform/store/policy_files.h"   // Save / Remove
#include "settings_requests.h"

namespace pm { namespace app {

// ,"state":{"levels":{type: [its levels, top first]}} for EVERY type of the set (ruling B07-1; the page reads only these): a choice
// type its providers this PC runs (a measured GPU: those whose capability is on, provider_caps.h; unmeasured: all), an ordinal type
// its levels' ids; ,"unmeasured": the "context" types, whose list is their full one (types.json) until a playing screen picks (B07-10);
// ,"facts": what is known of this PC in the words of a "when" (a measured GPU: its family), so a page leaves out the rows of other cards
inline std::string LevelsOf(const policy::Types& types, const AppGpu& g)
{
    const auto runs = [&](const policy::Type& t, const policy::Impl& m) {
        for (const ProviderNeed& n : kProviderNeeds) if (t.id == n.type && m.provider == n.provider) return !g.measured || n.cap == kNoCap || ((g.available >> n.cap) & 1u);
        return false;   // no needs row: gen.js refuses that for the shipped types
    };
    std::string o, un;
    for (const policy::Type& t : types.types) {
        std::string l;
        if (t.kind == "choice") { for (const policy::Impl& m : t.impls) if (runs(t, m)) l += (l.empty() ? "" : ",") + Text(m.provider); }
        else if (!t.impls.empty()) for (const policy::Level& v : t.impls.front().levels) l += (l.empty() ? "" : ",") + Text(v.id);
        if (!t.impls.empty() && t.impls.front().contextLevels) un += (un.empty() ? "" : ",") + Text(t.id);
        o += (o.empty() ? "" : ",") + Text(t.id) + ":[" + l + "]";
    }
    const std::string card = g.measured ? ",\"facts\":{\"family\":" + Text(FamilyRow(g.family).id) + "}" : "";
    return ",\"state\":{\"levels\":{" + o + "},\"unmeasured\":[" + un + "]" + card + "}";
}

template <class Store> Reply PolicyRead(const JValue&)
{
    const Settings now = Store::Load();
    const policy::Set& s = policy::Current();
    std::vector<const policy::Entry*> all = policy::Listed();
    for (const policy::Entry& e : s.entries) if (!e.listed) all.push_back(&e);
    std::string o = "{\"types\":" + policy::format(s.types) + ",\"pick\":" + Text(now.preset) + ",\"noPick\":" + Text(policy::NoPick().label) + ",\"runs\":" + Text(policy::IdOf(policy::Resolve(now.preset))) + ",\"default\":" + Text(policy::IdOf(policy::Default())) + ",\"presets\":[";
    for (const policy::Entry* e : all) {
        const policy::MenuItem m = policy::ItemOf(e);
        o += std::string(o.back() == '[' ? "" : ",") + "{\"id\":" + Text(e->id) + ",\"name\":" + Text(e->name) + ",\"user\":" + (e->user ? "true" : "false")
           + ",\"listed\":" + (e->listed ? "true" : "false")
           + (e->err.empty() ? ",\"policy\":" + policy::format(e->order.policy) + ",\"on\":" + Text(s.entries[size_t(policy::BaseOf(s, int(e - s.entries.data())))].id) + ",\"base\":" + Text(policy::BuiltinOf(s, e->id)) : ",\"err\":" + Text(e->err) + ",\"label\":" + Text(m.label) + ",\"tip\":" + Text(m.tip)) + "}";
    }
    return { o + "],\"note\":" + Text(s.note) + LevelsOf(s.types, Store::Gpu()) + "}" };
}
// S32, the writer's two requests (platform/store/policy_files.h Save / Remove): {"policy": the file's text, "was": its id before
// (optional, a rename)} and {"id"}; the reply {"id", "error": null, or the loader's own sentence for the page}; a busy store answers
// as a busy settings write does (kBusy, settings_requests.h WriteRow)
inline Reply PolicyDone(const policy_files::Saved& s) { return s.busy ? Reply{ {}, kBusy } : Reply{ "{\"id\":" + Text(s.id) + ",\"error\":" + (s.err.empty() ? "null" : Text(s.err)) + "}" }; }
inline Reply PolicySave(const JValue& args)
{
    const JValue *p = args.get("policy"), *was = args.get("was");
    if (!p || p->type != JValue::String || (was && was->type != JValue::String)) return { {}, kBadArgs };
    return PolicyDone(policy_files::Save(DataPath(L"policy"), p->s, was ? was->s : ""));
}
inline Reply PolicyRemove(const JValue& args)
{
    const JValue* id = args.get("id");
    if (!id || id->type != JValue::String) return { {}, kBadArgs };
    return PolicyDone(policy_files::Remove(DataPath(L"policy"), id->s));
}

} }  // namespace pm::app
