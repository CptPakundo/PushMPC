// pm::policy, the ONE loaded set of Auto policies (DR-P1 P1): the shipped ones (Auto's data part, else the copy embedded here) and
// the user's policy files (both handed in by platform/store/policy_files.h; this header does no I/O). A set is immutable once installed;
// S25: the entries' order is only where a handle points; the menus' order is each policy's "menuOrder" (data, Listed).
// every reader asks it for the order of a stored policy id (OrderOf) instead of a code-side preset list.
#pragma once
#include <algorithm>
#include <atomic>
#include <cctype>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>
#include "policy_builtin.h"   // the built-in policies
#include "ladder.h"   // LadderOrder, LadderOrderParse: the parser and the walk's view of one policy

namespace pm::policy {

struct File { std::string name, bytes; };   // a file of the data: its name (stem = the policy's id; "types" = types.json) and its bytes
struct Entry { std::string id, name, basedOn; bool user = false, listed = true; LadderOrder order; std::string err{}; int menuOrder = 0; };   // err: why it is not read ("" = readable); menuOrder: its menu place (data)
struct Set { std::vector<Entry> entries; std::string report, def, note; uint32_t gen = 0; Types types; };   // report: "ok", or each rejected file / failed built-in with its reason; then each loaded file's unread names; def: the set's default id (types.json defaultPolicy); types: the set's types.json; note: why Auto's data part is not used, one sentence for the app ("" = it is, or is not there)
// S18 (DR-P1 :61-62): a handle = the installed set's generation (10 bits) and the entry's index in it (6 bits), the 16 bits of the
// ladder's publish word; a handle names one entry of one set for the whole process (a reload never re-points it)
constexpr uint32_t kIndexBits = 6, kGenBits = 10, kMaxEntries = 1u << kIndexBits, kMaxSets = 1u << kGenBits;
struct Ref { uint32_t h = 0; };

inline bool SameId(std::string_view a, std::string_view b)
{
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) { return std::tolower((unsigned char)x) == std::tolower((unsigned char)y); });
}
inline const Entry* Find(const Set& s, std::string_view id) { for (const Entry& e : s.entries) if (SameId(e.id, id)) return &e; return nullptr; }
// a shipped preset whose id a person's own file holds goes by "<id>-shipped": both can be picked, and what was stored under the id is the person's
inline constexpr std::string_view kShippedToo = "-shipped";
// a stored id -> its entry: a readable one as it is; else its basedOn when that is readable; else, once that file is gone, the shipped one it stood
// beside; else the set's declared default (data); -1: that failed too (the set's report names it). "" (no pick) is no entry's id: the default, so a newer default reaches who never picked
inline int At(const Set& s, std::string_view id)
{
    const auto at = [&](std::string_view x) -> int { const Entry* e = Find(s, x); return e && e->err.empty() ? int(e - s.entries.data()) : -1; };
    int i = at(id);
    if (const Entry* e = Find(s, id); i < 0 && e) i = at(e->basedOn);
    if (i < 0 && id.ends_with(kShippedToo)) i = at(id.substr(0, id.size() - kShippedToo.size()));
    return i < 0 ? at(s.def) : i;
}
// F30-1: the entry a preset stands on, as At reads its basedOn (a built-in: itself); a user preset whose chain comes back to it: the default
inline int BaseOf(const Set& s, int i)
{
    const auto up = [&](int x) { return x >= 0 && s.entries[size_t(x)].user ? At(s, s.entries[size_t(x)].basedOn) : x; };
    const int b = up(i); int j = b;
    for (size_t n = 0; n < s.entries.size() && j != i; ++n) j = up(j);
    return j == i && i >= 0 && s.entries[size_t(i)].user ? At(s, s.def) : b;
}
// ... and the built-in its chain ends at (the app's page: what "Reset" goes back to)
inline const std::string& BuiltinOf(const Set& s, std::string_view id)
{
    int i = At(s, id); while (i >= 0 && s.entries[size_t(i)].user) i = BaseOf(s, i);
    return s.entries[size_t(i < 0 ? 0 : i)].id;
}

// every shipped preset (shipped: "types" = types.json, the others presets), then each user file: a file whose stem is not its id, that is
// read-only where a user's is not, whose id is loaded already, or that fails the parser is rejected whole: it stays an entry under its
// file name with its reason (err, also in the report), so a reader standing on it falls back to its basedOn (Resolve). A user file is
// always listed (ruling S28-1: "listed" hides shipped ones only). A readable file of a person's keeps its id, whatever is shipped later: the shipped preset of that
// id goes by another one (kShippedToo). As the set's default it stays that, and it is what a file stands on that names its own id as its base
inline Set BuildOn(const std::vector<File>& shipped, const std::vector<File>& user)
{
    Set s;
    std::string types, unread;
    for (const File& f : shipped) if (f.name == "types") types = f.bytes;
    Types& t = s.types; std::string why; parseTypesRaw(types, nullptr, t, why); s.def = t.defaultPolicy;
    const auto add = [&](std::string_view what, const std::string& bytes, bool isUser, const std::optional<std::string>& own = {}) {   // own: the name of the person's preset that holds this shipped one's id
        Entry e{ std::string(what), {}, {}, isUser, true, LadderOrderParse(types, bytes) };
        Policy head;   // a rejected file's header as far as the parser read it (its basedOn: the fallback); the order stays empty
        if (std::string why; !e.order.ok) parsePolicyRaw(bytes, e.order.types, head, why);
        const Policy& p = e.order.ok ? e.order.policy : head;
        e.err = s.entries.size() >= kMaxEntries ? "Only " + std::to_string(kMaxEntries) + " presets can be loaded at once"   // S21 (F6): past a handle's index, per file
            : !e.order.ok ? e.order.err : !SameId(p.id, what) ? "its id \"" + p.id + "\" is not its file name"
            : p.readOnly == isUser ? (isUser ? "a user policy is not read-only" : "a shipped preset is read-only") : Find(s, p.id) ? "the id of a policy already loaded" : "";
        if (!e.err.empty()) s.report += (s.report.empty() ? "" : "; ") + std::string(what) + ": " + e.err;
        else if (!e.order.unread.empty()) unread += "; " + std::string(what) + ": " + e.order.unread;
        e.name = p.name.empty() ? e.id : p.name; e.basedOn = p.basedOn; e.listed = isUser || p.listed; e.menuOrder = p.menuOrder.value_or(t.defaultMenuOrder);
        if (own) {
            const std::string id = e.id + std::string(kShippedToo);
            if (SameId(e.id, s.def)) s.def = id;
            if (SameId(e.basedOn, e.id)) e.basedOn = e.order.policy.basedOn = id;
            if (SameId(*own, e.name)) e.name = e.order.policy.name = e.name + " (built-in)";
            e.id = e.order.policy.id = id;
        } else if (isUser && SameId(e.basedOn, e.id) && Find(s, e.id + std::string(kShippedToo))) e.basedOn = e.id + std::string(kShippedToo);
        s.entries.push_back(std::move(e));
    };
    const auto held = [&](const File& f) -> std::optional<std::string> {
        for (const File& u : user) if (SameId(u.name, f.name)) if (const LadderOrder o = LadderOrderParse(types, u.bytes); o.ok && !o.policy.readOnly && SameId(o.policy.id, f.name)) return o.policy.name;
        return {}; };
    for (const File& f : shipped) if (f.name != "types") add(f.name, f.bytes, false, held(f));
    for (const File& f : user) add(f.name, f.bytes, true);
    std::vector<std::shared_ptr<Layer>> l; for (const Entry& e : s.entries) l.push_back(std::make_shared<Layer>(e.order.policy));
    for (size_t i = 0; i < l.size(); ++i) if (const int b = BaseOf(s, int(i)); b >= 0 && size_t(b) != i) s.entries[i].order.policy.base = l[i]->base = l[size_t(b)];
    if (const Entry* d = Find(s, s.def); !d || !d->err.empty()) s.report += (s.report.empty() ? "" : "; ") + std::string("the default policy \"") + s.def + "\" is not loaded";
    if (s.report.empty()) s.report = "ok"; else s.report = "FAILED " + s.report;
    s.report += unread;
    return s;
}
// the set Auto runs: the part's own files (part: Auto's data part, platform/store/policy_files.h Part; empty = it is not there), taken
// whole or not at all: its types fit and are read, so is every preset, and none of the built-in copy's is missing. Else the built-in
// copy, whole too, with the reason in "note"
inline Set Build(const std::vector<File>& user, const std::vector<File>& part = {})
{
    std::vector<File> own; for (const auto& f : builtin::kFiles) own.push_back({ f.id, f.bytes });
    if (part.empty()) return BuildOn(own, user);
    const auto in = [](const std::vector<File>& l, const std::string& id) { return std::any_of(l.begin(), l.end(), [&](const File& f) { return SameId(f.name, id) && !f.bytes.empty(); }); };   // an empty file is none
    std::string why;
    for (const File& f : own) if (why.empty() && !in(part, f.name)) why = f.name + ".json is missing";
    if (why.empty()) for (const Entry& e : BuildOn(part, {}).entries) if (why.empty() && !e.err.empty()) why = e.err;
    if (why.empty()) return BuildOn(part, user);
    Set s = BuildOn(own, user);
    s.note = "Auto uses the presets this program came with, because the updated ones could not be used (" + why + ").";
    s.report += "; " + s.note;
    return s;
}
// the installed sets: grow-only (a set is never freed while the process lives; a reload is a user action, KBs each)
// S18: a set's slot is its generation (a handle's high bits); past kMaxSets sets a reload is refused: the set in effect stays and the
// returned report names the refusal (never a wrapped handle). S21: an entry past kMaxEntries is never readable (Build), so its
// index never reaches a handle
// S20: refused = the last refused set until the next set installs (its report joins the start report, LadderOrderReport)
struct Registry { std::mutex m; std::vector<std::unique_ptr<const Set>> keep; std::atomic<const Set*> gens[kMaxSets] = {}; uint32_t n = 0; std::atomic<const Set*> now{ nullptr }, refused{ nullptr }; };
inline Registry& Reg() { static Registry r; return r; }
inline const Set& Install(Set s)
{
    Registry& r = Reg();
    std::lock_guard l(r.m);
    if (r.n >= kMaxSets) {   // kept for its report only: never in effect, no generation
        s.report = "REFUSED reload: set " + std::to_string(r.n) + " (a handle holds " + std::to_string(kMaxSets) + " sets per process); the set in effect stays";
        r.keep.push_back(std::make_unique<const Set>(std::move(s)));
        r.refused = r.keep.back().get();
        return *r.keep.back();
    }
    s.gen = r.n++;
    r.keep.push_back(std::make_unique<const Set>(std::move(s)));
    r.gens[r.keep.back()->gen] = r.keep.back().get(); r.now = r.keep.back().get(); r.refused = nullptr;
    return *r.keep.back();
}
// the built-ins alone, installed only while no set is (under the lock: a reader never replaces a set a loader installed)
inline void InstallDefault()
{
    Registry& r = Reg();
    std::lock_guard l(r.m);
    if (r.now.load()) return;
    Set s = Build({}); s.gen = r.n++;
    r.keep.push_back(std::make_unique<const Set>(std::move(s)));
    r.gens[r.keep.back()->gen] = r.keep.back().get(); r.now = r.keep.back().get();
}
// the set in effect: the built-ins alone until a loader installs one (logic never reads a file)
inline const Set& Current()
{
    if (const Set* s = Reg().now.load()) return *s;
    InstallDefault();
    return *Reg().now.load();
}
// the entries offered in the preset menus (the policy's own "listed"), in the data's order (S25: "menuOrder", then name, then id)
inline std::vector<const Entry*> Listed()
{
    std::vector<const Entry*> out; for (const Entry& e : Current().entries) if (e.listed) out.push_back(&e);
    std::stable_sort(out.begin(), out.end(), [](const Entry* a, const Entry* b) { return std::tie(a->menuOrder, a->name, a->id) < std::tie(b->menuOrder, b->name, b->id); });
    return out;
}
// a stored id -> the handle of its entry (At), else of the first one
inline Ref Resolve(std::string_view id)
{
    const Set& s = Current(); const int i = At(s, id);
    return Ref{ (s.gen << kIndexBits) | uint32_t(i < 0 ? 0 : i) };
}
// the entry a handle names, in the set it was bound in (nullptr: a handle no installed set holds)
inline const Entry* EntryOf(Ref r)
{
    Current();
    const Set* s = Reg().gens[(r.h >> kIndexBits) & (kMaxSets - 1)].load(); const uint32_t i = r.h & (kMaxEntries - 1);
    return s && i < s->entries.size() ? &s->entries[i] : nullptr;
}
// S23 (F5): the set's declared default (types.json defaultPolicy), the handle a reader starts from
inline Ref Default() { return Resolve(Current().def); }
// B8d: a handle no installed set holds, or an entry whose order did not parse (Resolve's last fallback), reads the set's default:
// preset data, never a hand-built order (no share = a zero budget); only broken built-in data leaves none (the start report names it)
inline const LadderOrder& OrderOf(Ref r)
{
    static const LadderOrder none;
    if (const Entry* e = EntryOf(r); e && e->order.ok) return e->order;
    const Entry* d = Find(Current(), Current().def); return d && d->order.ok ? d->order : none;
}
inline const LadderOrder& OrderOf(std::string_view id) { return OrderOf(Resolve(id)); }
// a named number under a stored preset
inline double NumberOf(std::string_view preset, Num n) { return NumberOf(OrderOf(preset).policy, n); }
inline const std::string& IdOf(Ref r) { static const std::string none; const Entry* e = EntryOf(r); return e ? e->id : none; }
// S20 (F-b, user card 12-14 "Short + tooltip"): the preset menu every host shows: the listed entries in Listed's order, each with its
// label (its name; "<name> (not loaded)" when rejected) and, for a rejected one, the plain sentence the menu's tooltip carries: why,
// and which preset Auto runs instead (a host tips its control, not one list item, so the sentence names the preset)
// id = what a pick of it stores
struct MenuItem { const Entry* e; std::string label, tip, id; };
inline MenuItem ItemOf(const Entry* e)   // S28: one entry as every list shows it (the menus, the bridge's policy.read)
{
    const Entry* run = e->err.empty() ? nullptr : EntryOf(Resolve(e->id));
    return !run ? MenuItem{ e, e->name, e->order.unread.empty() ? "" : e->name + ": " + e->order.unread + ".", e->id } : MenuItem{ e, e->name + " (not loaded)", e->name + ": this preset could not be loaded, so Auto uses "
        + run->name + " until it is fixed. What failed: " + e->err + ".", e->id };
}
// first "no pick", named by the preset it stands for, as every Auto is
inline MenuItem NoPick() { const Entry* d = EntryOf(Default()); return { d, "Auto (" + (d ? d->name : std::string()) + ")", "", "" }; }
inline std::vector<MenuItem> Menu() { std::vector<MenuItem> out{ NoPick() }; for (const Entry* e : Listed()) out.push_back(ItemOf(e)); return out; }
// S21: the menu's one tooltip: every not-loaded entry's sentence, joined (both hosts tip the control, not an item)
inline std::string MenuTip(const std::vector<MenuItem>& menu) { std::string t; for (const MenuItem& m : menu) if (!m.tip.empty()) t += (t.empty() ? "" : " ") + m.tip; return t; }

} // namespace pm::policy

namespace pm {
// the start report: "ok", or each rejected policy with its reason (without a policy the ladder has no cost step and no half); a
// refused reload (policy_set Install) adds its report until a set installs
inline std::string LadderOrderReport() { const policy::Set* x = policy::Reg().refused.load(); return policy::Current().report + (x ? "; " + x->report : ""); }
} // namespace pm
