// pm::policy, the ONE loaded set of Auto policies (DR-P1 P1): the built-ins (embedded, kFiles order, so their handles never move) and
// the user's policy files (handed in by platform/store/policy_files.h; this header does no I/O). A set is immutable once installed;
// every reader asks it for the order of a stored policy id (OrderOf) instead of a code-side preset list.
#pragma once
#include <atomic>
#include <cctype>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>
#include "ladder.h"   // LadderOrder, LadderOrderParse: the parser and the walk's view of one policy

namespace pm::policy {

struct File { std::string name, bytes; };   // a user policy file: its name (stem = the policy's id) and its bytes
struct Entry { std::string id, name, basedOn; bool user = false; LadderOrder order; };
struct Set { std::vector<Entry> entries; std::string report; };   // report: "ok", or each rejected file / failed built-in with its reason
struct Ref { uint32_t h = 0; };                                   // an entry of the installed sets (index; built-ins first, stable)

inline bool SameId(std::string_view a, std::string_view b)
{
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) { return std::tolower((unsigned char)x) == std::tolower((unsigned char)y); });
}
inline const Entry* Find(const Set& s, std::string_view id) { for (const Entry& e : s.entries) if (SameId(e.id, id)) return &e; return nullptr; }

// every embedded policy, then each user file: a file whose stem is not its id, that is read-only, that names a built-in's id, or that
// fails the parser is rejected whole (listed in the report, never an entry)
inline Set Build(const std::vector<File>& user)
{
    Set s;
    std::string types;
    for (auto& f : builtin::kFiles) if (std::string_view(f.id) == "types") types = f.bytes;
    const auto add = [&](std::string_view what, const std::string& bytes, bool isUser) {
        Entry e{ {}, {}, {}, isUser, LadderOrderParse(types, bytes, builtin::kBinaryVersion) };
        const Policy& p = e.order.policy;
        std::string why = !e.order.ok ? e.order.err : !isUser ? "" : !SameId(p.id, what) ? "its id \"" + p.id + "\" is not its file name"
            : p.readOnly ? "a user policy is not read-only" : Find(s, p.id) ? "the id of a policy already loaded" : "";
        if (!why.empty()) { s.report += (s.report.empty() ? "" : "; ") + std::string(what) + ": " + why; if (isUser) return; }
        e.id = isUser ? p.id : std::string(what); e.name = p.name; e.basedOn = p.basedOn;
        s.entries.push_back(std::move(e));
    };
    for (auto& f : builtin::kFiles) if (std::string_view(f.id) != "types") add(f.id, f.bytes, false);
    for (const File& f : user) add(f.name, f.bytes, true);
    if (s.report.empty()) s.report = "ok"; else s.report = "FAILED " + s.report;
    return s;
}
// the installed sets: grow-only (a set is never freed while the process lives; a reload is a user action, KBs each)
struct Registry { std::mutex m; std::vector<std::unique_ptr<const Set>> all; std::atomic<const Set*> now{ nullptr }; };
inline Registry& Reg() { static Registry r; return r; }
inline const Set& Install(Set s)
{
    Registry& r = Reg();
    std::lock_guard l(r.m);
    r.all.push_back(std::make_unique<const Set>(std::move(s)));
    r.now = r.all.back().get();
    return *r.all.back();
}
// the set in effect: the built-ins alone until a loader installs one (logic never reads a file)
inline const Set& Current()
{
    if (const Set* s = Reg().now.load()) return *s;
    static const bool once = (Install(Build({})), true);
    (void)once;
    return *Reg().now.load();
}
// a stored id -> its entry: a readable one as it is; else its basedOn when that is readable; else Prefer visuals (the default row word)
inline Ref Resolve(std::string_view id)
{
    const Set& s = Current();
    const auto at = [&](std::string_view x) -> int { const Entry* e = Find(s, x); return e && e->order.ok ? int(e - s.entries.data()) : -1; };
    int i = at(id);
    if (const Entry* e = Find(s, id); i < 0 && e) i = at(e->basedOn);
    if (i < 0) i = at("visuals");
    return Ref{ uint32_t(i < 0 ? 0 : i) };
}
inline const LadderOrder& OrderOf(Ref r)
{
    const Set& s = Current();
    static const LadderOrder none;
    return r.h < s.entries.size() ? s.entries[r.h].order : none;
}
inline const LadderOrder& OrderOf(std::string_view id) { return OrderOf(Resolve(id)); }
inline const std::string& IdOf(Ref r) { static const std::string none; const Set& s = Current(); return r.h < s.entries.size() ? s.entries[r.h].id : none; }

} // namespace pm::policy

namespace pm {
// the start report: "ok", or each rejected policy with its reason (without a policy the ladder has no cost step and no half)
inline std::string LadderOrderReport() { return policy::Current().report; }
} // namespace pm
