// logic/components: the component manager's engine over the one catalogue (catalogue.h, generated from schema/components.json and
// schema/gpu.json; design notes-dr-cm). Pure: std only, no OS, registry or network calls; the Store reads and writes one file under the
// root it is given (a temp root in the contract, tests/contract/components.cpp).
//   Facts   what a plan reads about this PC: the adapter (vendor, device id, name: the one family rule, caps.h FamilyOf / ChipOf; a
//           test stand-in is the same input), the runtime package Setup chose, the unlocks switched off. The host fills it.
//   Applies a row's selector over named facts: no per-vendor or per-family rule in code (a family rule is a gpu.json column).
//   PlanProvision  each row in apply order (over kCatalogue or a fixture span): required rows always; a user's record next, on
//           auto and offer rows (by:user holds against Auto both ways: removed = skipped, and so is every row that requires it - the
//           user's removal wins over a pull; any other status = wanted where the row does not apply too); else auto rows where they
//           apply; else a row a wanted row requires, transitively (requiredBy names the puller ONLY for a row wanted solely so; a
//           dependency row is wanted only so); offer/dependency rows are otherwise skipped. act = install / uninstall (Action). Every
//           row carries its why. PlanJson =
//           the plan Setup reads (the updater's --components plan --json; AdapterFacts reads its --gpu).
//   Store   the one install-state file <root>/<kStateFile>, one record per id {status, by, why}; status wanted = the user
//           added it, not fetched yet. Save is its one writer (the text goes to .new, the previous file is kept as .bak when it
//           parses, .new is renamed over the file); Load reads it, a damaged file falls back to .bak's user records.
//           UserChoices reads the host's "id=removed,id=wanted" list into by:user records. A host that writes holds its lock on
//           <root>/<kLockFile> from Load to Save. Its files are listed in names.json installRoot.files (Setup's uninstall removes them).
#pragma once
#include "catalogue.h"
#include "../auto/caps.h"
#include "../json.h"
#include "../settings/adapter_arg.h"
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <map>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace pm { namespace components {
namespace fs = std::filesystem;

struct Facts { uint32_t vendor = 0, device = 0; std::wstring name; std::string package; std::vector<std::string> unlocksOff; };
enum class Status { Installed, Removed, Failed, Wanted };
enum class By { Auto, User };
struct Record { Status status = Status::Installed; By by = By::Auto; std::string why; };
using State = std::map<std::string, Record>;

inline int CatalogueIndex(std::string_view id) {
    for (size_t i = 0; i < std::size(kCatalogue); i++) if (id == kCatalogue[i].id) return int(i);
    return -1;
}
// a family's named fact ("" = none)
inline std::string FamilyFact(uint32_t family, std::string_view key) {
    for (const Fact& x : kFacts) if (x.family == int(family) && key == x.key) return x.value;
    return "";
}
// a named fact on this adapter: its chip's row first (ChipOf), then its family's (FamilyOf); no hardware GPU = no facts
inline std::string FactOf(const Facts& f, std::string_view key) {
    if (!HardwareGpu(f.vendor)) return "";
    if (const auto* c = ChipOf(f.vendor, f.device))
        for (const Fact& x : kFacts) {
            if (x.family >= 0 || key != x.key) continue;
            std::wstring_view n = c->name; std::string_view m = x.chip;
            if (n.size() == m.size() && std::equal(n.begin(), n.end(), m.begin(), [](wchar_t a, char b) { return a == wchar_t(b); })) return x.value;
        }
    return FamilyFact(FamilyOf(f.vendor, f.name), key);
}
// f's adapter from its text form (Setup's PUSHMPC_TEST_GPU, the updater's --gpu: logic/settings/adapter_arg.h); false = malformed
inline bool AdapterFacts(std::wstring_view g, Facts& f) {
    AdapterArg a;
    if (!ParseAdapterArg(g, a)) return false;
    f.vendor = a.vendor; f.device = a.device; f.name = a.name;
    return true;
}
// an unlock switched off (names as the registry and PUSHMPC_DISABLE_<NAME> give them: any case)
inline bool UnlockOff(const Facts& f, std::string_view u) {
    const auto eq = [&](const std::string& o) { return o.size() == u.size() && std::equal(o.begin(), o.end(), u.begin(), [](char x, char y) { return std::tolower(uint8_t(x)) == std::tolower(uint8_t(y)); }); };
    return std::any_of(f.unlocksOff.begin(), f.unlocksOff.end(), eq);
}
// the row's unlock names on these facts ('@fact' = the unlock that fact names here), '|'-joined
inline std::string UnlockNames(const Item& it, const Facts& f) {
    std::string r;
    for (std::string_view u : ListArg(it.unlocks, '|')) { const std::string n = u[0] == '@' ? FactOf(f, u.substr(1)) : std::string(u); if (!n.empty()) r += (r.empty() ? "" : "|") + n; }
    return r;
}
// the row's selector on these facts (unlocks: on while any of its unlocks is not switched off); why = the first reason it does not apply
inline bool Applies(const Item& it, const Facts& f, std::string& why) {
    if (*it.fact) {
        const std::string_view s = it.fact; const size_t eq = s.find('=');
        const std::string v = FactOf(f, s.substr(0, eq));
        if (eq == std::string_view::npos ? v.empty() || v == "0" : v != s.substr(eq + 1)) { why = "not for this GPU (" + std::string(s) + ")"; return false; }
    }
    if (*it.package) {
        const auto p = ListArg(it.package, '|');
        if (std::find(p.begin(), p.end(), std::string_view(f.package)) == p.end()) { why = "needs the " + std::string(it.package) + " runtime package"; return false; }
    }
    if (*it.unlocks) {
        const auto names = UnlockNames(it, f);
        bool on = false;
        for (std::string_view u : ListArg(names, '|')) on = on || !UnlockOff(f, u);
        if (!on) { why = std::string("switched off (unlock ") + it.unlocks + ")"; return false; }
    }
    return true;
}

// act: a wanted row = install (no installed record yet); a skipped row = uninstall by Auto (installed by:auto: a row the user
// installed stays; hosts run these in reverse apply order, dependants first). requiredBy: the wanted row that pulled it ("" = on its own)
struct Action { int row; bool act; std::string why; std::string requiredBy; };
struct Plan { std::vector<Action> want, skipped; };
inline Plan PlanProvision(const Facts& f, const State& s, std::span<const Item> cat = kCatalogue) {
    const size_t n = cat.size();
    const auto index = [&](std::string_view id) { for (size_t j = 0; j < n; j++) if (id == cat[j].id) return int(j); return -1; };
    const auto userRec = [&](size_t i) { const auto r = s.find(cat[i].id); return r != s.end() && r->second.by == By::User && (cat[i].provision == Provision::Auto || cat[i].provision == Provision::Offer) ? &r->second : nullptr; };
    std::vector<int> blocked(n, -1);   // the row the user removed: this one or one it requires (transitively); the removal wins over a pull
    for (size_t i = 0; i < n; i++) {   // apply order: a row's requires are earlier rows (schema/gen.js)
        if (const Record* u = userRec(i); u && u->status == Status::Removed) { blocked[i] = int(i); continue; }
        for (std::string_view q : ListArg(cat[i].needs, '|')) if (const int j = index(q); j >= 0 && blocked[i] < 0) blocked[i] = blocked[j];
    }
    std::vector<Action> rows(n);
    std::vector<bool> wanted(n);
    std::vector<std::string> by(n);   // the earliest wanted row that requires it
    for (size_t i = n; i-- > 0;) {   // reverse apply order, so every pull is known before its row
        const Item& it = cat[i];
        const auto rec = s.find(it.id);
        const Record* user = userRec(i);
        std::string why, pull;
        bool want = true;
        if (it.provision == Provision::Required) why = "required";
        else if (blocked[i] >= 0) { want = false; why = blocked[i] == int(i) ? "removed by the user" : "needs " + std::string(cat[blocked[i]].name) + ", which the user removed"; }
        else if (user) why = "added by the user";
        else if (it.provision == Provision::Auto && Applies(it, f, why)) why = "applies here";
        else if (!by[i].empty()) { pull = by[i]; why = "required by " + pull; }   // wanted solely by the pull
        else if (it.provision != Provision::Auto) { want = false; why = it.provision == Provision::Offer ? "offered" : "only with a row that requires it"; }
        else want = false;   // Applies' why
        const bool installed = rec != s.end() && rec->second.status == Status::Installed;
        rows[i] = { int(i), want ? !installed : installed && rec->second.by == By::Auto, why, pull };
        wanted[i] = want;
        if (want) for (std::string_view q : ListArg(it.needs, '|')) if (const int j = index(q); j >= 0) by[j] = it.id;
    }
    Plan p;
    for (size_t i = 0; i < n; i++) (wanted[i] ? p.want : p.skipped).push_back(rows[i]);
    return p;
}
// the plan as JSON (the updater's --components plan --json, Setup reads it): {"want": [...], "skipped": [...]}, each row in apply
// order {id, install (want) | uninstall (skipped), source, unlock (UnlockNames), community, why, requiredBy}
inline std::string PlanJson(const Facts& f, const Plan& p) {
    std::string t = "{";
    for (const auto* list : { &p.want, &p.skipped }) {
        t += list == &p.want ? "\"want\": [" : "], \"skipped\": [";
        for (const Action& a : *list) {
            const Item& it = kCatalogue[a.row];
            t += std::string(&a == list->data() ? "" : ", ") + "{\"id\": \"" + JsonEscape(it.id) + (list == &p.want ? "\", \"install\": " : "\", \"uninstall\": ") + (a.act ? "true" : "false") +
                 ", \"source\": \"" + JsonEscape(it.source) + "\", \"unlock\": \"" + JsonEscape(UnlockNames(it, f)) + "\", \"community\": " + (it.community ? "true" : "false") + ", \"why\": \"" + JsonEscape(a.why) + "\", \"requiredBy\": \"" + JsonEscape(a.requiredBy) + "\"}";
        }
    }
    return t + "]}";
}

// ------------------------------------------------------------------ Store (its file names: catalogue.h kStateFile, kLockFile)
inline constexpr const char* kStatus[] = { "installed", "removed", "failed", "wanted" };
inline constexpr const char* kBy[] = { "auto", "user" };
// the records of a state text (through the one JSON reader, json.h); false = not a state file (damaged)
inline bool RecordsFromText(const std::string& text, State& s) {
    JValue v; std::string err;
    const JValue* recs = JsonParse(text, v, err) ? v.get("records") : nullptr;
    if (!recs || recs->type != JValue::Object) return false;
    for (const auto& [id, r] : recs->o) {
        Record x;
        for (size_t i = 0; i < std::size(kStatus); i++) if (r.str("status") == kStatus[i]) x.status = Status(i);
        x.by = r.str("by") == kBy[1] ? By::User : By::Auto;
        x.why = r.str("why");
        s[id] = x;
    }
    return true;
}
inline std::string ReadText(const fs::path& p, bool& there) {
    std::ifstream in(p, std::ios::binary); there = bool(in);
    std::stringstream b; if (in) b << in.rdbuf();
    return b.str();
}
// the host's choices "id=removed,id=wanted" (a catalogue id each) as by:user records over s; false = a malformed or unknown entry
inline bool UserChoices(std::string_view spec, State& s) {
    for (std::string_view one : ListArg(spec)) {
        const size_t eq = one.find('=');
        if (eq == std::string_view::npos || CatalogueIndex(one.substr(0, eq)) < 0) return false;
        const std::string_view st = one.substr(eq + 1);
        if (st != kStatus[int(Status::Removed)] && st != kStatus[int(Status::Wanted)]) return false;
        Record& r = s[std::string(one.substr(0, eq))];
        const Status want = st == kStatus[int(Status::Removed)] ? Status::Removed : Status::Wanted;
        if (r.by != By::User || (want == Status::Removed) != (r.status == Status::Removed)) r = { want, By::User, "the user's choice in Setup" };
    }
    return true;
}
inline std::string StateText(const State& s) {
    std::string t = "{\"version\": 1, \"records\": {";
    bool first = true;
    for (const auto& [id, r] : s) {
        t += std::string(first ? "\n" : ",\n") + "  \"" + JsonEscape(id) + "\": {\"status\": \"" + kStatus[int(r.status)] + "\", \"by\": \"" + kBy[int(r.by)] + "\", \"why\": \"" + JsonEscape(r.why) + "\"}";
        first = false;
    }
    return t + "\n}}\n";
}
// the one writer: <file>.new, then the previous file copied to <file>.bak when it parses (a damaged file never replaces a good
// .bak; with neither, .new is the first .bak), then .new renamed over the file
inline bool Save(const fs::path& root, const State& s) {
    const fs::path f = root / kStateFile, n = fs::path(f).concat(".new"), b = fs::path(f).concat(".bak");
    std::error_code e;
    fs::create_directories(root, e);
    { std::ofstream o(n, std::ios::binary | std::ios::trunc); o << StateText(s); if (!o.flush()) return false; }
    bool there = false; State old;
    if (RecordsFromText(ReadText(f, there), old)) fs::copy_file(f, b, fs::copy_options::overwrite_existing, e);
    else if (!fs::exists(b)) fs::copy_file(n, b, e);   // the first write is its own backup (a lost file keeps the user's records)
    if (e) return false;
    fs::rename(n, f, e);
    return !e;
}
// a lost or damaged file: the state is .bak's user records (the only records not derivable from disk: a removal or an addition by
// the user); neither file = an empty state. ok = false: the file is there and damaged
inline State Load(const fs::path& root, bool* ok = nullptr) {
    State s, bak; if (ok) *ok = true;
    bool there = false;
    const fs::path f = root / kStateFile;
    if (RecordsFromText(ReadText(f, there), s)) return s;
    if (ok) *ok = !there;   // a lost file is no damage, but its .bak still holds the user's records
    s.clear();
    if (RecordsFromText(ReadText(fs::path(f).concat(".bak"), there), bak))
        for (const auto& [id, r] : bak) if (r.by == By::User) s[id] = r;
    return s;
}
} }  // namespace pm::components
