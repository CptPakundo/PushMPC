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
//           dependency row is wanted only so; of "a/b" the one another row needs, else the last); offer/dependency rows are otherwise skipped. act = install / uninstall (Action). Every
//           row carries its why. PlanJson =
//           the plan Setup reads (the updater's --components plan --json; AdapterFacts reads its --gpu).
//   Store   the one install-state file <root>/<kStateFile>, one record per id {status, by, why}; status wanted = the user
//           added it, not fetched yet. Save is its one writer (the text goes to .new, the previous file is kept as .bak when it
//           parses, .new is renamed over the file); Load reads it, a damaged file falls back to .bak (Load).
//           UserChoices reads the host's "id=removed,id=wanted,id=auto" list into by:user records (auto: the choice goes). A host that writes holds its lock on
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

// the system this program runs on (a row's os names those it is for)
#if defined(_WIN32)
inline constexpr const char* kThisOs = "windows";
#elif defined(__APPLE__)
inline constexpr const char* kThisOs = "macos";
#else
inline constexpr const char* kThisOs = "linux";
#endif
struct Facts { uint32_t vendor = 0, device = 0; std::wstring name; std::string package; std::vector<std::string> unlocksOff; std::string os = kThisOs, arch; };   // arch: the PC's processor (a row's arch), "" = not said
enum class Status { Installed, Removed, Failed, Wanted };
enum class By { Auto, User };
inline constexpr const char* kStatus[] = { "installed", "removed", "failed", "wanted" };
inline constexpr const char* kBy[] = { "auto", "user" };
struct Record { Status status = Status::Installed; By by = By::Auto; std::string why, version; };   // version: of the pinned files this record's operation put there ("" = not recorded)
using State = std::map<std::string, Record>;

inline constexpr std::string_view kScript = "script:";   // a script row's source: script:<file>
inline bool IsScript(const Item& it) { return std::string_view(it.source).rfind(kScript, 0) == 0; }
inline bool IsHosted(const Item& it) { return IsScript(it) || *it.step; }   // the host's script sets it up (operations.h Verb): a script row, or a release row with a Setup step
inline std::string_view ScriptOf(const Item& it) { return std::string_view(it.source).substr(kScript.size()); }
inline bool OnOs(const Item& it, std::string_view os) { const auto l = ListArg(it.os, '|'); return std::find(l.begin(), l.end(), os) != l.end(); }
// a row by its id; -1 = none, or a row that is for another system than os
inline int CatalogueIndex(std::string_view id, std::string_view os = kThisOs) {
    for (size_t i = 0; i < std::size(kCatalogue); i++) if (id == kCatalogue[i].id) return OnOs(kCatalogue[i], os) ? int(i) : -1;
    return -1;
}
// the rows one requirement names on this system: itself, or for "a/b" each of them (any one will do); none = it asks nothing here
inline std::vector<int> AnyOf(std::span<const Item> cat, std::string_view need, std::string_view os) {
    std::vector<int> r;
    for (std::string_view id : ListArg(need, '/')) for (size_t j = 0; j < cat.size(); j++) if (id == cat[j].id && OnOs(cat[j], os)) r.push_back(int(j));
    return r;
}
// a part Setup lays down itself: its marks say whether it is there (Setup leaves no record of it), its record who decided
inline bool Marked(const fs::path& root, const Item& it) { const auto l = ListArg(it.marks, '|'); std::error_code e; return std::any_of(l.begin(), l.end(), [&](std::string_view m) { return fs::is_regular_file(root / m, e); }); }
inline void Seen(const fs::path& root, const Item& it, State& s) {
    if (!*it.marks) return;
    const auto r = s.find(it.id); const bool there = Marked(root, it), said = r != s.end() && r->second.status == Status::Installed;
    if (there && (r == s.end() || r->second.status == Status::Removed)) s[it.id] = { Status::Installed, By::Auto, "set up by Setup" };
    else if (!there && said) s.erase(r);
}
// a family's named fact ("" = none)
inline std::string FamilyFact(uint32_t family, std::string_view key) {
    for (const Fact& x : kFacts) if (x.family == int(family) && key == x.key) return x.value;
    return "";
}
// a named fact on this adapter: its own row first (gpu.json adapters: vendor, name key), then its chip's (ChipOf), then its family's (FamilyOf);
// no hardware GPU = no chip or family facts
inline std::string FactOf(const Facts& f, std::string_view key) {
    for (const gpu::AdapterFact& x : gpu::kAdapterFacts) if (key == x.key && (!x.vendor || x.vendor == f.vendor) && (!*x.nameKey || NameHas(f.name, x.nameKey))) return x.value;
    if (!HardwareGpu(f.vendor)) return "";
    if (const auto* c = ChipOf(f.vendor, f.device))
        for (const Fact& x : kFacts) {
            if (x.family >= 0 || key != x.key) continue;
            std::wstring_view n = c->name; std::string_view m = x.chip;
            if (n.size() == m.size() && std::equal(n.begin(), n.end(), m.begin(), [](wchar_t a, char b) { return a == wchar_t(b); })) return x.value;
        }
    return FamilyFact(FamilyOf(f.vendor, f.name), key);
}
// A text from a file (a manifest, the registry) as a word that may stand on a command line: the catalogue's package vendor it names, whole, else
// ""; a switch's name of letters, digits and _, else "" (a text with a blank would be a second option)
inline std::string KnownPackage(std::string_view text) { for (const char* p : kPackages) if (text == p) return p; return ""; }
inline std::string SwitchName(std::string_view text) {
    return std::all_of(text.begin(), text.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; }) ? std::string(text) : "";
}
// a key=value line of the manifest of a release row's folder; "" = no such line, or no manifest there
inline constexpr const char* kManifestFile = "manifest.txt";
inline std::string ManifestValue(const fs::path& folder, const std::string& key) {
    std::ifstream in(folder / kManifestFile); std::string found;
    for (std::string l; std::getline(in, l);) {
        while (!l.empty() && (l.back() == '\r' || l.back() == ' ')) l.pop_back();
        if (l.rfind(key + "=", 0) == 0) found = l.substr(key.size() + 1);
    }
    return found;
}
// the package of the installed runtime: the vendor= line of its manifest (as Setup recorded its choice); "" = none installed, or no vendor the catalogue knows
inline std::string InstalledPackage(const fs::path& root) { return KnownPackage(ManifestValue(root / "runtime", "vendor")); }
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
    if (const auto a = ListArg(it.arch, '|'); !a.empty() && !f.arch.empty() && std::find(a.begin(), a.end(), std::string_view(f.arch)) == a.end()) { why = "not for this processor (" + f.arch + ")"; return false; }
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
    const auto userRec = [&](size_t i) { const auto r = s.find(cat[i].id); return r != s.end() && r->second.by == By::User && (cat[i].provision == Provision::Auto || cat[i].provision == Provision::Offer) ? &r->second : nullptr; };
    std::vector<int> blocked(n, -1);   // the row the user removed: this one or one it requires (transitively); the removal wins over a pull
    for (size_t i = 0; i < n; i++) {   // apply order: a row's requires are earlier rows (schema/gen.js)
        if (const Record* u = userRec(i); u && u->status == Status::Removed) { blocked[i] = int(i); continue; }
        for (std::string_view q : ListArg(cat[i].needs, '|')) if (const auto g = AnyOf(cat, q, f.os); !g.empty() && blocked[i] < 0 && std::all_of(g.begin(), g.end(), [&](int j) { return blocked[j] >= 0; })) blocked[i] = blocked[g[0]];
    }
    std::vector<Action> rows(n);
    std::vector<bool> wanted(n);
    std::vector<std::string> by(n);   // the earliest wanted row that requires it
    struct Any { std::vector<int> of; std::string by; }; std::vector<Any> any(n);   // "a/b" at its last row: that one stands in where nothing pulled an earlier one
    for (size_t i = n; i-- > 0;) {   // reverse apply order, so every pull is known before its row
        const Item& it = cat[i];
        const auto rec = s.find(it.id);
        const Record* user = userRec(i);
        if (by[i].empty() && std::all_of(any[i].of.begin(), any[i].of.end(), [&](int j) { return by[j].empty(); })) by[i] = any[i].by;
        const bool installed = rec != s.end() && rec->second.status == Status::Installed;
        std::string why, pull;
        bool want = true;
        if (it.provision == Provision::Required) why = "required";
        else if (blocked[i] >= 0) { want = false; why = blocked[i] == int(i) ? "removed by the user" : "needs " + std::string(cat[blocked[i]].name) + ", which the user removed"; }
        else if (user) why = "added by the user";
        else if (it.provision == Provision::Auto && Applies(it, f, why)) why = "applies here";
        else if (it.provision == Provision::Offer && installed && Applies(it, f, why)) why = "set up by Setup";   // an offer that was taken: it stays, with what it requires
        else if (!by[i].empty()) { pull = by[i]; why = "required by " + pull; }   // wanted solely by the pull
        else if (it.provision != Provision::Auto) { want = false; if (it.provision != Provision::Offer) why = "only with a row that requires it"; else if (Applies(it, f, why)) why = "offered"; }
        else want = false;   // Applies' why
        rows[i] = { int(i), want ? !installed : installed && rec->second.by == By::Auto, why, pull };
        wanted[i] = want;
        if (want) for (std::string_view q : ListArg(it.needs, '|')) if (const auto g = AnyOf(cat, q, f.os); g.size() == 1) by[g[0]] = it.id; else if (!g.empty()) any[g.back()] = { g, it.id };
    }
    Plan p;
    for (size_t i = 0; i < n; i++) if (OnOs(cat[i], f.os)) (wanted[i] ? p.want : p.skipped).push_back(rows[i]);   // another system's row is in no plan here
    return p;
}
// the plan as JSON (the updater's --components plan --json, Setup reads it): {"want": [...], "skipped": [...]}, each row in apply
// order {id, install (want) | uninstall (skipped), source, unlock (UnlockNames), community, why, requiredBy, step (a row one of Setup's steps sets up: Setup skips the step of one the user removed)}
inline std::string PlanJson(const Facts& f, const Plan& p) {
    std::string t = "{";
    for (const auto* list : { &p.want, &p.skipped }) {
        t += list == &p.want ? "\"want\": [" : "], \"skipped\": [";
        for (const Action& a : *list) {
            const Item& it = kCatalogue[a.row];
            t += std::string(&a == list->data() ? "" : ", ") + "{\"id\": \"" + JsonEscape(it.id) + (list == &p.want ? "\", \"install\": " : "\", \"uninstall\": ") + (a.act ? "true" : "false") +
                 ", \"source\": \"" + JsonEscape(it.source) + "\", \"unlock\": \"" + JsonEscape(UnlockNames(it, f)) + "\", \"community\": " + (it.community ? "true" : "false") + ", \"why\": \"" + JsonEscape(a.why) + "\", \"requiredBy\": \"" + JsonEscape(a.requiredBy) + "\"" + (*it.step ? std::string(", \"step\": \"") + it.step + "\"" : "") + "}";
        }
    }
    return t + "]}";
}

// ------------------------------------------------------------------ Store (its file names: catalogue.h kStateFile, kLockFile)
// the records of a state text (through the one JSON reader, json.h); false = not a state file (damaged)
inline bool RecordsFromText(const std::string& text, State& s) {
    JValue v; std::string err;
    const JValue* recs = JsonParse(text, v, err) ? v.get("records") : nullptr;
    if (!recs || recs->type != JValue::Object) return false;
    for (const auto& [id, r] : recs->o) {
        Record x;
        for (size_t i = 0; i < std::size(kStatus); i++) if (r.str("status") == kStatus[i]) x.status = Status(i);
        x.by = r.str("by") == kBy[1] ? By::User : By::Auto;
        x.why = r.str("why"); x.version = r.str("version");
        s[id] = x;
    }
    return true;
}
inline std::string ReadText(const fs::path& p, bool& there) {
    std::ifstream in(p, std::ios::binary); there = bool(in);
    std::stringstream b; if (in) b << in.rdbuf();
    return b.str();
}
// the host's choices "id=removed,id=wanted" (a catalogue id each) as by:user records over s; id=auto drops such a record, so Auto decides
// again (an installed row stays the user's); wanted on an installed row = from now on the user's; false = a malformed entry, or an id that is no row of os
inline bool UserChoices(std::string_view spec, State& s, std::string_view os = kThisOs) {
    for (std::string_view one : ListArg(spec)) {
        const size_t eq = one.find('=');
        if (eq == std::string_view::npos || CatalogueIndex(one.substr(0, eq), os) < 0) return false;
        const std::string_view st = one.substr(eq + 1);
        if (st == "auto") { if (const auto r = s.find(std::string(one.substr(0, eq))); r != s.end() && r->second.by == By::User && r->second.status != Status::Installed) s.erase(r); continue; }
        if (st != kStatus[int(Status::Removed)] && st != kStatus[int(Status::Wanted)]) return false;
        const bool had = s.count(std::string(one.substr(0, eq))) > 0;
        Record& r = s[std::string(one.substr(0, eq))];
        const Status want = st == kStatus[int(Status::Removed)] ? Status::Removed : Status::Wanted;
        if (want == Status::Wanted && r.status == Status::Installed && had) r.by = By::User;
        else if (r.by != By::User || (want == Status::Removed) != (r.status == Status::Removed)) r = { want, By::User, "the user's choice in Setup" };
    }
    return true;
}
inline std::string StateText(const State& s) {
    std::string t = "{\"version\": 1, \"records\": {";
    bool first = true;
    for (const auto& [id, r] : s) {
        t += std::string(first ? "\n" : ",\n") + "  \"" + JsonEscape(id) + "\": {\"status\": \"" + kStatus[int(r.status)] + "\", \"by\": \"" + kBy[int(r.by)] + "\", \"why\": \"" + JsonEscape(r.why) + "\"" + (r.version.empty() ? "" : ", \"version\": \"" + JsonEscape(r.version) + "\"") + "}";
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
// a lost or damaged file: the state is .bak's user records (a removal or an addition by the user) and its script rows' records (the
// only proof that PushMPC set the part up), the two that cannot be derived from disk; neither file = an empty state. ok = false: the file is there and damaged
inline State Load(const fs::path& root, bool* ok = nullptr) {
    State s, bak; if (ok) *ok = true;
    bool there = false;
    const fs::path f = root / kStateFile;
    if (RecordsFromText(ReadText(f, there), s)) return s;
    if (ok) *ok = !there;   // a lost file is no damage, but its .bak still holds the user's records
    s.clear();
    if (RecordsFromText(ReadText(fs::path(f).concat(".bak"), there), bak))
        for (const auto& [id, r] : bak) if (r.by == By::User || std::any_of(std::begin(kCatalogue), std::end(kCatalogue), [&](const Item& it) { return id == it.id && IsScript(it); })) s[id] = r;
    return s;
}
inline State LoadSeen(const fs::path& root) { State s = Load(root); for (const Item& it : kCatalogue) Seen(root, it, s); return s; }   // and what Setup's steps set up: a host's list
} }  // namespace pm::components
