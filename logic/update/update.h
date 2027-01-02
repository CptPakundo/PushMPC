// logic/update: the one update loop over the component list (pm::components::kRows, generated from schema/components.json).
// Pure: no Windows, no registry, no network. The updater injects version compare, the file system, the per-unit checks
// (selected by Row::check) and the failure sink; the contract (tests/contract/update.cpp) injects fakes on a temp folder.
//   Verdicts  the one keep-or-take rule (Plan and Setup's pre-download query): built units by version (an installed newer
//          one is kept: Setup never downgrades), fetched units pinned by the release (any other version follows it, an
//          installed newer one too: our core is tested against the pin) unless a built unit that directly requires it is
//          kept: a fetched unit follows the release whose requiring unit is in place after the run (core kept -> the
//          installed runtime kept; none installed -> the pin)
//   Fits   the one rule which versions of two parts work together; Newest: the newest set of versions that fits
//   Plan   which units change, in row order = apply order: Verdicts > 0, or 0 with other build identity or bad files, each as far as it fits what is
//          here after the run; one that does not fit yet waits (waits, with the reason), a file another part knows stays (Change::stay)
//   Apply  what is held waits (Waits), the rest goes: every staged file is verified, exchanged (mover.h),
//          then the checks run; what a failed check blames goes back with its changed dependants and what does not fit the older versions (GoesToo), a failure is recorded per blamed unit, keyed on
//          the combination (every blamed unit's version): Plan holds the unit (and its changed dependants) only while the
//          release offers that same combination again; a new version of any blamed unit lets it try again. A unit with
//          no installed version (first install) is never rolled back to nothing: it stays, recorded; the outcome is
//          RolledBack only when something was restored, else Done with unit + why set (the caller reports it); cleared =
//          the units whose failure record is void: each changed unblamed unit no check covers, and when no check failed,
//          every unit a COUNTED passing check covered (its row + what it requires, current ones included); a check that
//          does not count (After returns nullopt: no GPU) verifies nothing. Nothing staged = check every installed unit
//          (Setup's repair), After only: Before is the baseline of a swap, and nothing swaps
//   Superseded  the waiting units Setup's own carry the same or a newer version of (Setup installs its own); one it does
//          not carry stays
//          An exchange that broke off is finished or undone first, by what the journal says, whatever the caller brought; then its checks run as after any other
//          (a step that needs the installed one's own result is not counted). staged in the result = the units this run was about
//   Waits  a module loaded from a unit's folder holds that unit; a loaded core also all it requires (it opens the runtime's files when it needs them); a unit that requires one that waits, waits
//   CompareVersions  the one version order, below
//   LateStatus, LateExit  a run in which a part could not be fetched (late) never ends as done: not "UpToDate", not exit 0
//   kWaitsExit  a list that may not go over a waiting update (--alone) was not taken: nothing was done
//   kBusyExit  a run somebody asked for did nothing, because another one had the install all the time it waited: never exit 0 either, and never 2: that one's pending files are not this run's to clear
//   OwnsTask  the logon task is this PC's, not a run's: one whose registry root is redirected (a test, a sandbox) neither sets it up nor removes it
// "requires" is transitive: a unit's check runs when it or anything it requires changed.
#pragma once
#include "../../engine/include/pushmpc/pm_components.h"
#include "../../engine/include/pushmpc/pm_names.h"
#include "mover.h"
#include "trial.h"   // a test that its clock ended (kCutEvenings)
#include <algorithm>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace pm { namespace update {
namespace fs = std::filesystem;
using components::Row;
using Rows = std::span<const Row>;

inline int IndexOf(Rows rows, std::string_view id) {
    for (size_t i = 0; i < rows.size(); i++) if (id == rows[i].id) return int(i);
    return -1;
}
// row r lists id in its requires (directly); any row with id + needs: the update list's Row, the component catalogue's Item
template <class R> bool Needs(const R& r, std::string_view id) {
    for (std::string_view n = r.needs; !n.empty();) {
        const size_t e = (std::min)(n.find('|'), n.size());
        if (n.substr(0, e) == id) return true;
        n.remove_prefix((std::min)(e + 1, n.size()));
    }
    return false;
}
// what row i requires, transitively (i itself excluded); rows are ordered, so a requirement is an earlier row
template <class R> std::vector<bool> Requires(std::span<const R> rows, int i) {
    std::vector<bool> r(rows.size());
    for (int k = i; k >= 0; k--) if (k == i || r[k]) for (int j = 0; j < k; j++) r[j] = r[j] || Needs(rows[k], rows[j].id);
    return r;
}

// ------------------------------------------------------------------ the path guard: of a pinned file, and of a folder the signed list names
// rel strictly below folder, by path parts ("a/b2/x" is not below "a/b")
inline bool Below(const fs::path& rel, const fs::path& folder) {
    auto r = rel.begin();
    for (const auto& f : folder) { if (r == rel.end() || *r != f) return false; ++r; }
    return !folder.empty() && r != rel.end();
}
// a relative path of plain parts (a member's too: the unpacker gets it as an argument); a part that ends in a dot or a space is another name to Windows
inline bool PlainRel(std::string_view s) {
    const fs::path r{ std::string(s) };
    if (s.empty() || s.front() == '-' || s.front() == '@' || s.find_first_of(":\\") != s.npos || !r.has_filename() || r.has_root_directory()) return false;
    return std::none_of(r.begin(), r.end(), [](const fs::path& c) { const std::string p = c.string(); return p.empty() || p.back() == '.' || p.back() == ' '; });
}
inline std::string Rel(std::string s) { for (char& c : s) c = c == '\\' ? '/' : c >= 'A' && c <= 'Z' ? char(c | 32) : c; return s; }   // a path as a key

// ------------------------------------------------------------------ the part contract (schema/components.json "about")
// Parts of different age work together when they FIT: their ranges overlap for every interface one of them gives and the other speaks, and every
// file one of them knows (for this card) is the file the other brings. Two parts that both only speak an interface never meet there. Nothing else
// is compared: no version number of a part is ever held against another's.
struct Range { int oldest = 0, now = 0; };   // the interface numbers a part takes; 0, or oldest above now = a broken one: it fits nothing
struct Tie { std::string feature, file, sha256; std::vector<std::string> cards, also; };   // the feature needs this very file on these cards (none: on every card); also: the other builds of it that it takes as well
struct Part {   // one version of a part, as its manifest or its entry of the signed list says it (release_list.h PartOf)
    std::string id, version, needs;   // needs: as Row's
    std::map<std::string, Range> speaks; std::vector<std::string> gives; std::vector<Tie> knows;
    std::vector<std::vector<std::string>> together;   // files that move together
    std::map<std::string, std::string> files;         // Rel(install-root relative) -> SHA-256
};
inline bool ForCard(const std::vector<std::string>& cards, std::string_view card) { return cards.empty() || card.empty() || std::find(cards.begin(), cards.end(), card) != cards.end(); }   // card "" = not known: every tie counts
inline bool Overlap(const Range& a, const Range& b) { return a.oldest > 0 && b.oldest > 0 && (std::max)(a.oldest, b.oldest) <= (std::min)(a.now, b.now); }
inline std::string Say(std::string s, std::initializer_list<std::pair<const char*, std::string>> words) {   // a sentence of the words table, its {names} filled
    for (const auto& [k, v] : words) for (const std::string n = std::string("{") + k + "}"; s.find(n) != s.npos;) s.replace(s.find(n), n.size(), v);
    return s;
}
inline bool Takes(const Tie& t, std::string_view sha256) { return EqI(sha256, t.sha256) || std::any_of(t.also.begin(), t.also.end(), [&](const std::string& x) { return EqI(sha256, x); }); }   // a build of its file that the feature works with
// "" = a and b work together on this card, else why a has to wait
inline std::string Fits(const Part& a, const Part& b, std::string_view card) {
    for (const auto& [x, y] : { std::pair{ &a, &b }, std::pair{ &b, &a } }) {
        for (const std::string& id : x->gives) if (const auto g = x->speaks.find(id), s = y->speaks.find(id); s != y->speaks.end() && (g == x->speaks.end() || !Overlap(g->second, s->second))) return Say(components::kSayOtherAge, { { "part", a.id }, { "other", b.id } });
        for (const Tie& t : x->knows) if (const auto f = y->files.find(t.file); ForCard(t.cards, card) && f != y->files.end() && !Takes(t, f->second)) return Say(components::kSayKnownFile, { { "part", a.id }, { "feature", t.feature }, { "file", t.file } });
    }
    return "";
}
// The newest set that fits: one version of every part, an earlier part's newest first. now = what is there (null = nothing), to = what it may be,
// newest first (null = without it). What is there together already is not judged; a part fits nothing that lacks a part it needs. Empty = no such set
struct Slot { std::string id; const Part* now = nullptr; std::vector<const Part*> to; };
inline std::vector<const Part*> Newest(std::vector<Slot> s, std::string_view card) {
    const auto fits = [&](size_t i, const Part* a, size_t j, const Part* b) {
        if (a == s[i].now && b == s[j].now) return true;
        return a && b ? Fits(*a, *b, card).empty() : !(a && Needs(*a, s[j].id)) && !(b && Needs(*b, s[i].id));
    };
    for (bool more = true; more;) {   // a version no version of some other part fits is out, until every one left has a partner everywhere
        more = false;
        for (size_t i = 0; i < s.size(); i++) for (size_t j = 0; j < s.size(); j++) if (i != j)
            more |= std::erase_if(s[i].to, [&](const Part* a) { return std::none_of(s[j].to.begin(), s[j].to.end(), [&](const Part* b) { return fits(i, a, j, b); }); }) > 0;
    }
    std::vector<const Part*> r;
    const std::function<bool()> go = [&] {
        const size_t i = r.size();
        if (i == s.size()) return true;
        for (const Part* a : s[i].to) {
            bool ok = true; for (size_t j = 0; j < i; j++) ok = ok && fits(i, a, j, r[j]);
            if (!ok) continue;
            r.push_back(a); if (go()) return true; r.pop_back();
        }
        return false;
    };
    go();
    return r;
}

// ------------------------------------------------------------------ Plan
struct Entry { std::string unit, version, identity; int experimental = -1; Part part; };   // a release.json entry; identity = manifestSha256; experimental -1 = not given
struct Installed { bool present = false; std::string version, identity; bool filesOk = true; Part part; std::vector<OwnFile> files; };   // files: what its own list names, the list itself too, below its folder; none = it has no list
struct Change { int row; Entry entry; bool experimental; std::vector<std::string> stay; };   // stay: files of the installed version that stay as they are (Rel), the rest moves
struct Wait { int row; std::string why; };
struct PlanResult { std::vector<Change> changes; std::vector<int> held; std::vector<Wait> waits; };   // waits: newer, but it does not fit what is here yet; held: a failure record's combination offered again
struct Record { std::string unit; std::vector<std::pair<std::string, std::string>> versions; };   // a failure: the unit + every blamed unit's version then
// the files of now that stay while the rest of it moves to next: those a part that is here knows (for this card) and next would change or not name,
// with every file that moves together with one of them
inline std::vector<std::string> Stays(const Part& now, const Part& next, const std::vector<Installed>& here, std::string_view card) {
    std::vector<std::string> r;
    const auto add = [&](const std::string& f) { const bool fresh = std::find(r.begin(), r.end(), f) == r.end(); if (fresh) r.push_back(f); return fresh; };
    for (const Installed& x : here) for (const Tie& t : x.part.knows) {
        const auto a = now.files.find(t.file), b = next.files.find(t.file);
        if (x.present && ForCard(t.cards, card) && a != now.files.end() && Takes(t, a->second) && (b == next.files.end() || !Takes(t, b->second))) add(t.file);
    }
    for (bool more = !r.empty(); more;) {
        more = false;
        for (const auto* l : { &now.together, &next.together }) for (const auto& g : *l) if (std::any_of(g.begin(), g.end(), [&](const std::string& f) { return std::find(r.begin(), r.end(), f) != r.end(); })) for (const std::string& f : g) more |= add(f);
    }
    return r;
}
// CompareVersions (<0, 0, >0): v1.2.3, 0.6.0-beta.1, 1.0.0+veyra2.2.4, veyra-2.2.4-nvidia, 2.0.0w. A total order on
// (main numbers, release after its pre-release, main text, pre numbers, build numbers): missing numbers count 0
// (2.0 == 2.0.0); a text suffix on the main part sorts after the plain version (2.0.0 < 2.0.0w < 2.0.0x < 2.0.1, case
// ignored); pre-release and build text are not versions (veyra-2.2.4-nvidia == veyra-2.2.4-amd: a vendor; beta.1 == rc.1:
// accepted, 1.0 ships no beta/rc tags, so no two releases differ only there).
inline int CompareVersions(std::string_view a, std::string_view b) {
    struct V { std::vector<long long> n[3]; bool pre = false; std::string text; };
    auto parse = [](std::string_view s) {
        V v; if (!s.empty() && (s[0] == 'v' || s[0] == 'V')) s.remove_prefix(1);
        const size_t plus = (std::min)(s.find('+'), s.size()), dash = (std::min)(s.find('-'), plus);
        v.pre = dash < plus;
        const std::string_view part[3] = { s.substr(0, dash), s.substr((std::min)(dash + 1, plus), plus - (std::min)(dash + 1, plus)), s.substr((std::min)(plus + 1, s.size())) };
        for (int k = 0; k < 3; k++) {
            long long cur = -1;
            for (char c : part[k]) {
                if (c >= '0' && c <= '9') { cur = (cur < 0 ? 0 : cur * 10) + (c - '0'); continue; }
                if (cur >= 0) v.n[k].push_back(cur);
                cur = -1;
                if (k == 0 && c != '.') v.text += char(c >= 'A' && c <= 'Z' ? c + 32 : c);
            }
            if (cur >= 0) v.n[k].push_back(cur);
        }
        return v;
    };
    auto nums = [](const std::vector<long long>& x, const std::vector<long long>& y) {
        for (size_t i = 0; i < (std::max)(x.size(), y.size()); i++) { long long p = i < x.size() ? x[i] : 0, q = i < y.size() ? y[i] : 0; if (p != q) return p < q ? -1 : 1; }
        return 0;
    };
    const V x = parse(a), y = parse(b);
    if (int c = nums(x.n[0], y.n[0])) return c;
    if (x.pre != y.pre) return x.pre ? -1 : 1;   // 0.6.0-beta.1 < 0.6.0
    if (x.text != y.text) return x.text < y.text ? -1 : 1;
    if (int c = nums(x.n[1], y.n[1])) return c;
    return nums(x.n[2], y.n[2]);                  // +veyra2.2.5 > +veyra2.2.4 (the core's engine build)
}

// per row: > 0 the offered version replaces the installed one, 0 the same version, < 0 kept; offered "" = not offered (0)
inline std::vector<int> Verdicts(Rows rows, const std::vector<std::string>& offered, const std::vector<Installed>& ins) {
    std::vector<int> v(rows.size());
    for (size_t i = 0; i < rows.size(); i++) v[i] = offered[i].empty() ? 0 : ins[i].present ? CompareVersions(offered[i], ins[i].version) : 1;
    return v;
}

inline PlanResult Plan(Rows rows, const std::vector<Entry>& release, const std::function<Installed(const Row&)>& installed,
                       const std::vector<Record>& failed = {}, std::string_view card = {}) {
    PlanResult p;
    std::vector<const Entry*> es(rows.size());
    std::vector<Installed> ins(rows.size());
    std::vector<std::string> offered(rows.size());
    for (int i = 0; i < int(rows.size()); i++) {
        for (auto& x : release) if (!es[i] && x.unit == rows[i].id) es[i] = &x;
        ins[i] = installed(rows[i]); offered[i] = es[i] ? es[i]->version : "";
    }
    const std::vector<int> v = Verdicts(rows, offered, ins);
    for (int i = 0; i < int(rows.size()); i++) {
        const Row& r = rows[i]; const Entry* e = es[i]; const Installed& in = ins[i];
        if (!e || (!in.present && r.install == components::Install::IfPresent)) continue;
        const int c = v[i];
        if (c > 0 || (c == 0 && ((!e->identity.empty() && !EqI(e->identity, in.identity)) || !in.filesOk)))
            p.changes.push_back({ i, *e, e->experimental >= 0 ? e->experimental != 0 : r.experimental });
    }
    std::vector<bool> hold(rows.size());   // a failure record's combination; any other part moves when it fits
    std::vector<Change> go;
    for (auto& c : p.changes) {
        for (auto& f : failed) {
            bool same = f.unit == rows[c.row].id && !f.versions.empty();
            for (auto& [u, v] : f.versions) { int j = IndexOf(rows, u); same = same && j >= 0 && es[j] && es[j]->version == v; }
            hold[c.row] = hold[c.row] || same;
        }
        if (hold[c.row]) p.held.push_back(c.row); else go.push_back(c);
    }
    // what is left moves part by part, as far as the result fits
    std::vector<Slot> slots;
    for (size_t i = 0; i < rows.size(); i++) {
        ins[i].part.id = rows[i].id; ins[i].part.needs = rows[i].needs;
        const Part* now = ins[i].present ? &ins[i].part : nullptr;
        slots.push_back({ rows[i].id, now, { now } });
    }
    std::vector<Part> next(go.size()), some(go.size());
    for (size_t k = 0; k < go.size(); k++) {
        Change& c = go[k]; Slot& s = slots[c.row];
        next[k] = c.entry.part; next[k].id = s.id; next[k].needs = rows[c.row].needs;
        if (s.now) for (const std::string& f : c.stay = Stays(*s.now, next[k], ins, card)) {
            if (!next[k].files.count(f)) next[k].files[f];   // a file the list does not name counts as another one
            if (some[k].id.empty()) some[k] = next[k];
            if (const auto had = s.now->files.find(f); had != s.now->files.end()) some[k].files[f] = had->second; else some[k].files.erase(f);
        }
        if (!c.stay.empty() && some[k].files != s.now->files) s.to.insert(s.to.begin(), &some[k]);
        s.to.insert(s.to.begin(), &next[k]);
    }
    const std::vector<const Part*> best = Newest(slots, card);
    p.changes.clear();
    for (size_t k = 0; k < go.size(); k++) {
        Change& c = go[k]; const Part* to = best[c.row];
        if (to == &next[k]) c.stay.clear();
        if (to == &next[k] || to == &some[k]) { p.changes.push_back(std::move(c)); continue; }
        std::string why;
        for (size_t j = 0; j < best.size() && why.empty(); j++) if (int(j) != c.row) why = best[j] ? Fits(next[k], *best[j], card) : Needs(next[k], slots[j].id) ? Say(components::kSayMissing, { { "part", next[k].id }, { "other", slots[j].id } }) : "";
        p.waits.push_back({ c.row, why });
    }
    return p;
}

// ------------------------------------------------------------------ Apply
struct Checks {   // selected by Row::check in the updater
    virtual void Before(const Row&) {}                    // before the swap (e.g. the installed core's own start-up check)
    virtual std::optional<std::string> After(const Row&) = 0;   // after it: "" passed, nullopt not counted, else why
    bool later = false;   // of After's last why: it is no verdict on the new files. They go back all the same, nothing is held against them, and they are tried again
    bool cut = false;     // ... nor is this one, that a clock ended the check, until it was so on kCutEvenings evenings (trial.h)
    std::string both;     // ... and why nothing speaks against the new one all the same (trial.h Unproven): after as many evenings it goes in, and that is said until it has passed (components/cuts.h)
    int before = 0;       // told before the first of them: on so many earlier evenings a clock ended a check of what is new now; it gets more time (Seconds)
    virtual bool Card() { return true; }   // may a check that uses the graphics card begin now (card_wait.h)? Asked once, before anything moves: what needs one waits, the other units go on. Before says the same with `later`
    // the owner of the evenings (components/cuts.h): those before this one, and that it happened now (written at once, whatever becomes of the files then). A host without clocks has none
    virtual int CutBefore(const Row&, const std::string& version) { (void)version; return 0; }
    virtual void CutNow(const Row&, const std::string& version) { (void)version; }
    virtual ~Checks() = default;
};
struct StagedFile { fs::path rel; std::string sha256; };
struct Staged { int row; std::string version; fs::path dir; std::vector<StagedFile> files; };
inline const wchar_t* LateStatus(const wchar_t* status, bool late) { return late && std::wstring_view(status) == L"UpToDate" ? L"Error" : status; }
inline int LateExit(int rc, bool late) { return rc == 0 && late ? 1 : rc; }
inline constexpr int kWaitsExit = 3, kBusyExit = 4, kCardExit = 5;   // kCardExit: it waits for the graphics card (card_wait.h), and goes on by itself
inline constexpr const wchar_t* kBusyStatus = L"Busy";   // the words: names.json kSayNoTurn, which the installer script reads too
inline bool OwnsTask(std::wstring_view regRoot) { return regRoot == names::kRegRoot; }
// Windows' list of installed apps is this PC's too: a redirected run has an entry of its own, below its root
inline std::wstring AppsKey(std::wstring_view regRoot) { return OwnsTask(regRoot) ? std::wstring(names::kUninstallKey) : std::wstring(regRoot) + L"\\Apps"; }
enum class Outcome { Done, Retry, Restage, RolledBack, Held };   // Held: in use (why), nothing new moves now; Retry: a move failed (all back, no record); Restage: a hash mismatch (nothing moved; that package is gone, so the next run fetches it: one of the right sizes would be taken again)
struct ApplyResult { Outcome outcome = Outcome::Done; std::string unit, why; std::vector<int> rolledBack, blamed, cleared; std::vector<int> waits; Users waitsFor; bool card = false; std::vector<Staged> staged; std::vector<std::string> yours; bool later = false; std::vector<int> refused; std::vector<std::pair<int, std::string>> untested; };   // later: what was rolled back went without a verdict (Checks) and is tried again; refused: a verdict stands against these, also where they could not go back yet; untested: they went in though no check of them ended (Checks::both); yours: files that are not PushMPC's and stay, below the root (with a new name, or where no list is there); waits: units that stay staged, for whom, or (card) for a free graphics card
using Sink = std::function<void(const Record&)>;

inline std::vector<std::string> Asks(Rows rows, int i) {   // the folders whose programs in use hold unit i
    std::vector<std::string> a;
    for (int k = i; k < int(rows.size()); k++) if (k == i || (rows[k].check == components::Check::CoreStartup && Requires(rows, k)[i])) a.push_back(rows[k].folder);
    return a;
}
inline bool UsesCard(Rows rows, int i) {   // does a check of unit i, or of one that runs on it, use the graphics card
    for (int k = i; k < int(rows.size()); k++) if ((rows[k].check == components::Check::CoreStartup || rows[k].check == components::Check::PartMethods) && (k == i || Requires(rows, k)[i])) return true;
    return false;
}
// units in row order; a folder is asked about once. card: may a check use the card (Checks::Card); taken: units wait for it
inline std::vector<int> Waits(Rows rows, const fs::path& root, const std::vector<int>& units, Fs& f, Users& who, const std::function<bool()>& card, bool& taken) {
    std::vector<int> w; std::map<std::string, Users> said; std::optional<bool> free;
    for (int i : units) {
        Users by; for (const std::string& a : Asks(rows, i)) if (!by) { const auto [at, fresh] = said.try_emplace(a); if (fresh) at->second = f.Holders({ root / a }); by = at->second; }
        if (!who) who = by;
        const auto needs = Requires(rows, i);
        bool waits = by || std::any_of(w.begin(), w.end(), [&](int j) { return needs[j]; });
        if (!waits && UsesCard(rows, i)) { if (!free) free = card(); taken = taken || !*free; waits = !*free; }
        if (waits) w.push_back(i);
    }
    return w;
}
inline Leg LegOf(Rows rows, const fs::path& root, const Staged& s, const Installed& had, Fs& f) {
    const Row& r = rows[s.row]; const fs::path at = s.dir.lexically_relative(root);
    Leg l{ r.id, s.version, r.folder, r.rollback, Slashed(at.empty() || *at.begin() == ".." ? s.dir : at), Asks(rows, s.row) };
    std::map<std::string, std::string> sha; for (const StagedFile& x : s.files) sha[Key(x.rel)] = x.sha256;
    for (const fs::path& rel : FilesBelow(s.dir)) { const auto h = sha.find(Key(rel)); l.in.push_back({ rel, h == sha.end() ? f.Hash(s.dir / rel) : h->second, {} }); }
    Leaves(l, root, had.files, true, f);
    return l;
}
// what else has to go back when roll does: the newest set of the new (changed) and the older versions (in their slots, hadOld) that fits. What lay there before fitted together, so
// there is one. A unit may speak a core's interface and require nothing (a player's plugin)
inline std::vector<int> GoesToo(Rows rows, const std::function<Installed(const Row&)>& installed, const std::vector<bool>& changed, const std::vector<bool>& hadOld, const std::vector<bool>& roll) {
    const size_t n = rows.size(); std::vector<Part> here(n), was(n); std::vector<Slot> s(n); std::vector<int> r;
    const auto read = [&](size_t k, bool slot, Part& p) {
        Row at = rows[k]; if (slot) at.folder = at.rollback;
        Installed in = installed(at); p = std::move(in.part); p.id = at.id; p.needs = at.needs;
        if (slot) { std::map<std::string, std::string> f; for (const auto& [rel, sha] : p.files) f[Rel(rows[k].folder + rel.substr((std::min)(rel.size(), std::string_view(at.folder).size())))] = sha; p.files = std::move(f); }
        return in.present ? &p : nullptr; };
    for (size_t k = 0; k < n; k++) {
        const Part* is = read(k, false, here[k]); const bool two = changed[k] && hadOld[k];
        s[k] = { rows[k].id, two ? read(k, true, was[k]) : is, {} };
        if (two && !roll[k]) s[k].to.push_back(is);
        s[k].to.push_back(s[k].now);
    }
    const std::vector<const Part*> best = Newest(s, "");   // every tie counts, as in the updater's Plan
    for (size_t k = 0; k < n; k++) if (s[k].to.size() > 1 && best[k] == s[k].now) r.push_back(int(k));
    return r;
}
// along: what goes with the core in the same exchange, makers' parts it runs on (legs of their own ids, none of a row): they stand with the new core and go back with it, also after a break, when the
// journal alone knows them; "" = legs are they, else why this cannot begin now. mark: the parts' record (mover.h); together: all or none of them (Setup's own run), also when only some are held
inline ApplyResult Apply(Rows rows, const fs::path& root, std::vector<Staged> staged, const std::function<Installed(const Row&)>& installed, Fs& f, Checks& checks, const Sink& failed,
                         const Marker& mark = [](const auto&, bool, auto) { return true; }, bool together = false, const std::function<std::string(std::vector<Leg>&)>& along = {}) {
    ApplyResult res;
    const int n = int(rows.size());
    const auto end = [&](Outcome o, const std::string& unit, const std::string& why) { res.outcome = o; res.unit = unit; res.why = why; res.staged = staged; return res; };
    Mover{ root, f, mark }.Later();   // none of them is an update's: no check waits for its end
    Mover m{ root, f, mark };
    const bool resumed = m.Open(), all = !resumed && staged.empty();
    bool proven = resumed;   // the run that broke off had its checks behind it
    if (resumed) {
        staged.clear();
        for (const Leg& l : m.legs) if (const int i = IndexOf(rows, l.id); i >= 0 && l.way != Way::Back) { staged.push_back({ i, l.version, root / stored::Path(l.dir), {} }); proven = proven && l.way == Way::Keep; }
    } else if (!all) {
        std::vector<int> units; for (const Staged& s : staged) units.push_back(s.row);
        std::sort(units.begin(), units.end());
        res.waits = Waits(rows, root, units, f, res.waitsFor, [&] { return checks.Card(); }, res.card);
        if (together && !res.waits.empty()) res.waits = units;
        std::erase_if(staged, [&](const Staged& s) { return std::count(res.waits.begin(), res.waits.end(), s.row) > 0; });
        if (staged.empty()) return end(Outcome::Held, rows[res.waits[0]].id, res.card && !res.waitsFor ? kSayTaken : res.waitsFor.Why());
        for (auto& s : staged) for (auto& sf : s.files) if (!EqI(f.Hash(s.dir / sf.rel), sf.sha256)) { f.Remove(s.dir); return end(Outcome::Restage, rows[s.row].id, sf.rel.generic_string()); }
    }
    std::vector<const Staged*> by(n, nullptr);
    std::vector<int> evenings(n);
    checks.before = 0; for (auto& s : staged) by[s.row] = &s, evenings[s.row] = checks.CutBefore(rows[s.row], s.version), checks.before = (std::max)(checks.before, evenings[s.row]);
    std::vector<bool> changed(n), hadOld(n), passed(n), covered(n);
    for (int i = 0; i < n; i++) changed[i] = by[i] != nullptr;
    auto toCheck = [&](int i) {
        if (rows[i].check == components::Check::None) return false;
        if (all && f.Exists(root / rows[i].folder)) if (const Installed in = installed(rows[i]); in.present || !in.files.empty()) return true;   // a folder may outlive its part: a user's own file in it
        auto q = Requires(rows, i); q[i] = true;
        for (int j = 0; j < n; j++) if (q[j] && changed[j]) return true;
        return false;
    };
    for (int i = 0; i < n && !all && !resumed; i++) {
        if (toCheck(i)) { checks.Before(rows[i]); if (checks.later) { res.card = true; for (const Staged& s : staged) res.waits.push_back(s.row); return end(Outcome::Held, rows[i].id, kSayTaken); } }   // nothing has moved yet
        if (!by[i]) continue;
        const Installed had = installed(rows[i]);
        m.legs.push_back(LegOf(rows, root, *by[i], had, f));
        for (const auto& [key, to] : m.legs.back().yours) res.yours.push_back(std::string(rows[i].folder) + "/" + Slashed(to));
        if (had.files.empty()) {   // nothing says which files are the part's
            std::set<std::string> goes; for (const fs::path& o : m.legs.back().out) goes.insert(Key(o));
            for (const fs::path& x : FilesBelow(root / rows[i].folder)) if (!goes.count(Key(x))) res.yours.push_back(std::string(rows[i].folder) + "/" + Slashed(x));
        }
    }
    const auto core = [&](int i) { return rows[i].check == components::Check::CoreStartup; };
    if (!all && !resumed && along) if (const auto c = std::find_if(staged.begin(), staged.end(), [&](const Staged& s) { return core(s.row); }); c != staged.end())
        if (const std::string why = along(m.legs); !why.empty()) { for (const Staged& s : staged) res.waits.push_back(s.row); return end(Outcome::Retry, rows[c->row].id, why); }
    if (!all) {
        const Went went = m.Go(resumed);
        if (went == Went::Held && !resumed) for (auto& s : staged) res.waits.push_back(s.row);
        if (went == Went::Held) { res.waitsFor = m.who; return end(Outcome::Held, m.legs[0].id, m.why); }
        if (went == Went::Back) return end(Outcome::Retry, m.stuck, m.why);
        for (const Leg& l : m.legs) if (const int i = IndexOf(rows, l.id); i >= 0) hadOld[i] = !l.out.empty();
        if (staged.empty() || proven) m.End();
        if (staged.empty()) return end(Outcome::Retry, "", "what had broken off went back");
        if (proven) { for (auto& s : staged) res.cleared.push_back(s.row); return end(Outcome::Done, "", ""); }
    }
    bool stays = false;   // what must go back is held: the journal keeps it
    for (int i = 0; i < n; i++) {
        if (!toCheck(i)) continue;
        checks.later = checks.cut = false; checks.both.clear(); const auto v = checks.After(rows[i]);
        if (!v || v->empty()) { passed[i] = v.has_value(); continue; }
        auto q = Requires(rows, i); q[i] = true;
        std::vector<bool> blamed(n), roll(n);
        int days = 1;
        for (int j = 0; j < n; j++) if (blamed[j] = roll[j] = q[j] && changed[j]; blamed[j] && checks.cut) checks.CutNow(rows[j], by[j]->version), days = (std::max)(days, evenings[j] + 1);
        const bool later = checks.later || (checks.cut && days < kCutEvenings);
        if (checks.cut && !checks.both.empty() && !later) { res.untested.push_back({ i, checks.both }); continue; }
        const std::string why = *v + (checks.cut && !later ? ", on " + std::to_string(days) + " days" : "");
        for (int k = 0; k < n; k++) if (changed[k]) { auto d = Requires(rows, k); for (int j = 0; j < n; j++) if (d[j] && blamed[j]) roll[k] = true; }
        for (int k : GoesToo(rows, installed, changed, hadOld, roll)) roll[k] = true;
        std::vector<std::string> back;   // a unit with nothing installed before (first install) has nothing to go back to: it stays
        for (int k = n - 1; k >= 0; k--) if (roll[k] && hadOld[k]) { if (core(k)) for (const Leg& l : m.legs) if (IndexOf(rows, l.id) < 0) back.push_back(l.id);
            back.push_back(rows[k].id); changed[k] = false; res.rolledBack.push_back(k); }
        Record rec;
        for (int j = 0; j < n; j++) if (blamed[j]) rec.versions.push_back({ rows[j].id, by[j]->version });
        for (int j = 0; j < n; j++) if (blamed[j]) { res.blamed.push_back(j); rec.unit = rows[j].id; if (!later) res.refused.push_back(j), failed(rec); }
        if (!back.empty()) { res.outcome = Outcome::RolledBack; if (m.Back(back) != Went::Done) stays = true; }
        if (res.unit.empty()) { res.unit = rows[i].id; res.why = why; res.later = later; } else res.later = res.later && later;   // one verdict is enough to hold them
    }
    std::erase_if(res.untested, [&](const auto& u) { return std::count(res.rolledBack.begin(), res.rolledBack.end(), u.first) != 0; });   // it went back with another part after all
    if (stays) { res.waitsFor = m.who; return end(Outcome::Held, res.unit, res.why); }
    std::vector<bool> ok(n);
    for (int i = 0; i < n; i++) {
        auto q = Requires(rows, i); q[i] = true;
        for (int j = 0; j < n; j++) { covered[j] = covered[j] || (q[j] && rows[i].check != components::Check::None); ok[j] = ok[j] || (q[j] && passed[i] && res.why.empty()); }
    }
    for (int j = 0; j < n; j++) ok[j] = ok[j] || (changed[j] && !covered[j]);
    for (int j : res.blamed) ok[j] = false;
    std::vector<std::string> good;
    for (int j = 0; j < n; j++) if (ok[j]) { res.cleared.push_back(j); good.push_back(rows[j].id); }
    if (!all) m.End();
    mark(good, false, false);   // proven
    res.staged = staged;
    return res;
}

using Unit = std::pair<std::string, std::string>;   // id, version
inline std::vector<int> Superseded(const std::vector<Unit>& units, const std::vector<Unit>& by) {
    std::vector<int> drop;
    for (int i = 0; i < int(units.size()); i++)
        for (auto& o : by) if (o.first == units[i].first && CompareVersions(units[i].second, o.second) <= 0) { drop.push_back(i); break; }
    return drop;
}

} }  // namespace pm::update
