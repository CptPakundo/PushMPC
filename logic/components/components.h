// logic/components: the component manager's engine over the one catalogue (catalogue.h, generated from schema/components.json and
// schema/gpu.json; design notes-dr-cm). Pure: std only, no OS, registry or network calls; the Store reads and writes one file under the
// root it is given (a temp root in the contract, tests/contract/components.cpp).
//   Facts   what a plan reads about this PC: the adapter (vendor, device id, name: the one family rule, caps.h FamilyOf / ChipOf; a
//           test stand-in is the same input), the runtime package Setup chose, the unlocks switched off. The host fills it.
//   Applies a row's selector over named facts: no per-vendor or per-family rule in code (a family rule is a gpu.json column).
//   PlanProvision  each row in apply order: required rows always; auto rows where they apply, unless the user removed them (a
//           removed/by:user record holds: a missing folder cannot tell "removed" from "never installed"); offer/never rows are listed
//           as skipped. install = no installed record yet. Every row carries its why. PlanJson = the plan Setup reads (the
//           updater's --components plan --json; AdapterFacts reads its --gpu).
//   Store   the one install-state file <root>/components-state.json, one record per id {status, by, why}; Save is its one writer
//           (the text goes to .new, the previous file is kept as .bak, .new is renamed over the file); Load reads it.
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
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace pm { namespace components {
namespace fs = std::filesystem;

struct Facts { uint32_t vendor = 0, device = 0; std::wstring name; std::string package; std::vector<std::string> unlocksOff; };
enum class Status { Installed, Removed, Failed };
enum class By { Auto, User };
struct Record { Status status = Status::Installed; By by = By::Auto; std::string why; };
using State = std::map<std::string, Record>;

inline std::vector<std::string_view> Split(std::string_view s) {   // "a|b" -> a, b
    std::vector<std::string_view> r;
    while (!s.empty()) { const size_t e = (std::min)(s.find('|'), s.size()); r.push_back(s.substr(0, e)); s.remove_prefix((std::min)(e + 1, s.size())); }
    return r;
}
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
    for (std::string_view u : Split(it.unlocks)) { const std::string n = u[0] == '@' ? FactOf(f, u.substr(1)) : std::string(u); if (!n.empty()) r += (r.empty() ? "" : "|") + n; }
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
        const auto p = Split(it.package);
        if (std::find(p.begin(), p.end(), std::string_view(f.package)) == p.end()) { why = "needs the " + std::string(it.package) + " runtime package"; return false; }
    }
    if (*it.unlocks) {
        const auto names = UnlockNames(it, f);
        bool on = false;
        for (std::string_view u : Split(names)) on = on || !UnlockOff(f, u);
        if (!on) { why = std::string("switched off (unlock ") + it.unlocks + ")"; return false; }
    }
    return true;
}

struct Action { int row; bool install; std::string why; };   // install: no installed record yet
struct Plan { std::vector<Action> want, skipped; };
inline Plan PlanProvision(const Facts& f, const State& s) {
    Plan p;
    for (size_t i = 0; i < std::size(kCatalogue); i++) {
        const Item& it = kCatalogue[i];
        const auto rec = s.find(it.id);
        const bool installed = rec != s.end() && rec->second.status == Status::Installed;
        std::string why;
        if (it.provision == Provision::Required) why = "required";
        else if (it.provision != Provision::Auto) { p.skipped.push_back({ int(i), false, it.provision == Provision::Offer ? "offered" : "never by itself" }); continue; }
        else if (!Applies(it, f, why)) { p.skipped.push_back({ int(i), false, why }); continue; }
        else if (rec != s.end() && rec->second.status == Status::Removed && rec->second.by == By::User) { p.skipped.push_back({ int(i), false, "removed by the user" }); continue; }
        else why = "applies here";
        p.want.push_back({ int(i), !installed, why });
    }
    return p;
}
// the plan as JSON (the updater's --components plan --json, Setup reads it): {"want": [...], "skipped": [...]}, each row in apply
// order {id, install, source, unlock (UnlockNames), why}
inline std::string PlanJson(const Facts& f, const Plan& p) {
    std::string t = "{";
    for (const auto* list : { &p.want, &p.skipped }) {
        t += list == &p.want ? "\"want\": [" : "], \"skipped\": [";
        for (const Action& a : *list) {
            const Item& it = kCatalogue[a.row];
            t += std::string(&a == list->data() ? "" : ", ") + "{\"id\": \"" + JsonEscape(it.id) + "\", \"install\": " + (a.install ? "true" : "false") +
                 ", \"source\": \"" + JsonEscape(it.source) + "\", \"unlock\": \"" + JsonEscape(UnlockNames(it, f)) + "\", \"why\": \"" + JsonEscape(a.why) + "\"}";
        }
    }
    return t + "]}";
}

// ------------------------------------------------------------------ Store
inline constexpr const char* kStateFile = "components-state.json";
inline constexpr const char* kStatus[] = { "installed", "removed", "failed" };
inline constexpr const char* kBy[] = { "auto", "user" };
inline std::string StateText(const State& s) {
    std::string t = "{\"version\": 1, \"records\": {";
    bool first = true;
    for (const auto& [id, r] : s) {
        t += std::string(first ? "\n" : ",\n") + "  \"" + JsonEscape(id) + "\": {\"status\": \"" + kStatus[int(r.status)] + "\", \"by\": \"" + kBy[int(r.by)] + "\", \"why\": \"" + JsonEscape(r.why) + "\"}";
        first = false;
    }
    return t + "\n}}\n";
}
// the one writer: <file>.new, then the previous file copied to <file>.bak, then .new renamed over the file
inline bool Save(const fs::path& root, const State& s) {
    const fs::path f = root / kStateFile, n = fs::path(f).concat(".new"), b = fs::path(f).concat(".bak");
    std::error_code e;
    fs::create_directories(root, e);
    { std::ofstream o(n, std::ios::binary | std::ios::trunc); o << StateText(s); if (!o.flush()) return false; }
    if (fs::exists(f, e)) fs::copy_file(f, b, fs::copy_options::overwrite_existing, e);
    if (e) return false;
    fs::rename(n, f, e);
    return !e;
}
// ok = false: the file is there and damaged (CM3: the .bak fallback); no file = an empty state
inline State Load(const fs::path& root, bool* ok = nullptr) {
    State s; if (ok) *ok = true;
    std::ifstream in(root / kStateFile, std::ios::binary);
    if (!in) return s;
    std::stringstream b; b << in.rdbuf();
    JValue v; std::string err;
    const JValue* recs = JsonParse(b.str(), v, err) ? v.get("records") : nullptr;
    if (!recs || recs->type != JValue::Object) { if (ok) *ok = false; return s; }
    for (const auto& [id, r] : recs->o) {
        Record x;
        for (size_t i = 0; i < std::size(kStatus); i++) if (r.str("status") == kStatus[i]) x.status = Status(i);
        x.by = r.str("by") == kBy[1] ? By::User : By::Auto;
        x.why = r.str("why");
        s[id] = x;
    }
    return s;
}
} }  // namespace pm::components
