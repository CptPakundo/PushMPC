// logic/update: the one update loop over the component list (pm::components::kRows, generated from schema/components.json).
// Pure: no Windows, no registry, no network. The updater injects version compare, the file system, the per-unit checks
// (selected by Row::check) and the failure sink; the contract (tests/contract/update.cpp) injects fakes on a temp folder.
//   Verdicts  the one keep-or-take rule (Plan and Setup's pre-download query): built units by version (an installed newer
//          one is kept: Setup never downgrades), fetched units pinned by the release (any other version follows it, an
//          installed newer one too: our core is tested against the pin) unless a built unit that directly requires it is
//          kept: a fetched unit follows the release whose requiring unit is in place after the run (core kept -> the
//          installed runtime kept; none installed -> the pin)
//   Plan   which units change, in row order = apply order: Verdicts > 0, or 0 with other build identity or bad files
//   Apply  verify every staged file, judge what can be judged where it is staged (Checks::Staged), swap in row order
//          (folder -> rollback slot, staged -> folder), run the other checks, roll back what a failed check blames plus its changed dependants, record a failure per blamed unit, keyed on
//          the combination (every blamed unit's version): Plan holds the unit (and its changed dependants) only while the
//          release offers that same combination again; a new version of any blamed unit lets it try again. A unit with
//          no installed version (first install) is never rolled back to nothing: it stays, recorded; the outcome is
//          RolledBack only when something was restored, else Done with unit + why set (the caller reports it); cleared =
//          the units whose failure record is void: each changed unblamed unit no check covers, and when no check failed,
//          every unit a COUNTED passing check covered (its row + what it requires, current ones included); a check that
//          does not count (After returns nullopt: no GPU) verifies nothing. Nothing staged = check every installed unit
//          (Setup's repair), After only: Before is the baseline of a swap, and nothing swaps. A staged unit that fails for
//          a reason of this PC that can pass (Checks::later: a file could not be downloaded) holds everything back while there
//          is a working version to wait with (Whole, of it and of the staged units that require it): Outcome::Later, nothing
//          moves, nothing is recorded, the staged folders stay for the next check, which offers the same units again. Without
//          one everything goes in and stays, unrecorded: an incomplete new version mends what a broken one can not do
//   Superseded  the waiting units Setup's own carry the same or a newer version of (Setup installs its own); one it does
//          not carry stays
//   CompareVersions  the one version order, below
//   LateStatus, LateExit  a run in which a part could not be fetched (late) never ends as done: not "UpToDate", not exit 0
// "requires" is transitive: a unit's check runs when it or anything it requires changed.
#pragma once
#include "../../engine/include/pushmpc/pm_components.h"
#include <algorithm>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace pm { namespace update {
namespace fs = std::filesystem;
using components::Row;
using Rows = std::span<const Row>;

inline bool EqI(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++) if ((a[i] | 32) != (b[i] | 32)) return false;
    return true;
}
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

// ------------------------------------------------------------------ Plan
struct Entry { std::string unit, version, vendor, identity; int experimental = -1; };   // a release.json entry; identity = manifestSha256 (built) or package sha256 (+subset) (fetched); experimental -1 = not given
struct Installed { bool present = false; std::string version, identity; bool filesOk = true; };
inline bool Whole(const Installed& in) { return in.present && in.filesOk; }   // a working version: its manifest is there and its files are
struct Change { int row; Entry entry; bool experimental; };
struct PlanResult { std::vector<Change> changes; std::vector<int> noVendorEntry, held; };   // noVendorEntry: the release has the unit, not for this vendor; held: a failure record's combination offered again
struct Record { std::string unit; std::vector<std::pair<std::string, std::string>> versions; };   // a failure: the unit + every blamed unit's version then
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
    for (size_t i = 0; i < rows.size(); i++) {   // a fetched unit: kept with a kept built unit that requires it, else the pin
        if (rows[i].kind != components::Kind::Fetched || offered[i].empty()) continue;
        bool kept = false;   // only an installed copy can be kept: none installed -> the pin
        for (size_t j = i + 1; ins[i].present && j < rows.size(); j++) kept = kept || (rows[j].kind == components::Kind::Built && v[j] < 0 && Needs(rows[j], rows[i].id));
        if (kept || v[i] != 0) v[i] = kept ? -1 : 1;
    }
    return v;
}

inline PlanResult Plan(Rows rows, const std::vector<Entry>& release, const std::function<Installed(const Row&)>& installed,
                       const std::string& vendor, const std::vector<Record>& failed = {}) {
    PlanResult p;
    std::vector<const Entry*> es(rows.size());
    std::vector<Installed> ins(rows.size());
    std::vector<std::string> offered(rows.size());
    for (int i = 0; i < int(rows.size()); i++) {
        const Row& r = rows[i]; bool any = false;
        for (auto& x : release) if (x.unit == r.id) { any = true; if (r.variant != components::Variant::Vendor || EqI(x.vendor, vendor)) { es[i] = &x; break; } }
        if (!es[i] && any) p.noVendorEntry.push_back(i);
        ins[i] = installed(r); offered[i] = es[i] ? es[i]->version : "";
    }
    const std::vector<int> v = Verdicts(rows, offered, ins);
    for (int i = 0; i < int(rows.size()); i++) {
        const Row& r = rows[i]; const Entry* e = es[i]; const Installed& in = ins[i];
        if (!e || (!in.present && r.install == components::Install::IfPresent)) continue;
        const int c = v[i];
        if (c > 0 || (c == 0 && ((!e->identity.empty() && !EqI(e->identity, in.identity)) || !in.filesOk)))
            p.changes.push_back({ i, *e, e->experimental >= 0 ? e->experimental != 0 : r.experimental });
    }
    std::vector<bool> hold(rows.size());   // in row order, so a requirement is decided first (the rollback rule: dependants follow)
    std::vector<Change> go;
    for (auto& c : p.changes) {
        for (auto& f : failed) {
            bool same = f.unit == rows[c.row].id && !f.versions.empty();
            for (auto& [u, v] : f.versions) { int j = IndexOf(rows, u); same = same && j >= 0 && es[j] && es[j]->version == v; }
            hold[c.row] = hold[c.row] || same;
        }
        auto d = Requires(rows, c.row);
        for (size_t j = 0; j < rows.size(); j++) hold[c.row] = hold[c.row] || (d[j] && hold[j]);
        if (hold[c.row]) p.held.push_back(c.row); else go.push_back(c);
    }
    p.changes = std::move(go);
    return p;
}

// ------------------------------------------------------------------ Apply
struct Fs {
    virtual bool Move(const fs::path& from, const fs::path& to) = 0;
    virtual bool Exists(const fs::path& p) = 0;
    virtual void Remove(const fs::path& p) = 0;
    virtual bool RemoveFile(const fs::path&) { return false; }   // one file, never a folder; missing = removed; false = not removed
    virtual std::string Hash(const fs::path& file) = 0;   // SHA-256 hex in the updater
    virtual std::string Holders(const fs::path&) { return ""; }   // who holds a module in or below the folder; "" = nobody
    virtual ~Fs() = default;
};
struct Checks {   // selected by Row::check in the updater
    virtual void Before(const Row&) {}                    // before the swap (e.g. the installed core's own start-up check)
    virtual std::optional<std::string> Staged(const Row&, const fs::path&) { return {}; }   // the unit's check on its staged folder, as After; nullopt: it needs the unit in its place
    virtual std::optional<std::string> After(const Row&) = 0;   // after it (what Staged did not judge): "" passed, nullopt not counted, else why
    bool later = false;                                   // set with a why: not this version's fault, worth another try
    virtual ~Checks() = default;
};
struct StagedFile { fs::path rel; std::string sha256; };
struct Staged { int row; std::string version; fs::path dir; std::vector<StagedFile> files; };
inline const wchar_t* LateStatus(const wchar_t* status, bool late) { return late && std::wstring_view(status) == L"UpToDate" ? L"Error" : status; }
inline int LateExit(int rc, bool late) { return rc == 0 && late ? 1 : rc; }
enum class Outcome { Done, Retry, Restage, Later, RolledBack };   // Retry: a move failed (all back, no record); Restage: a hash mismatch, Later: a file this PC could not get yet (nothing moved)
struct ApplyResult { Outcome outcome = Outcome::Done; std::string unit, why; std::vector<int> rolledBack, blamed, cleared; bool later = false; };   // later: why's check said so
using Sink = std::function<void(const Record&)>;

inline ApplyResult Apply(Rows rows, const fs::path& root, std::vector<Staged> staged, const std::function<Installed(const Row&)>& installed, Fs& f, Checks& checks, const Sink& failed) {
    ApplyResult res;
    const int n = int(rows.size());
    std::vector<const Staged*> by(n, nullptr);
    for (auto& s : staged) by[s.row] = &s;
    for (auto& s : staged) for (auto& sf : s.files)
        if (!EqI(f.Hash(s.dir / sf.rel), sf.sha256)) return { Outcome::Restage, rows[s.row].id, sf.rel.generic_string() };
    std::vector<bool> changed(n), hadOld(n), passed(n), covered(n);
    const bool all = staged.empty();
    for (int i = 0; i < n; i++) changed[i] = by[i] != nullptr;
    auto dst = [&](int i) { return root / rows[i].folder; };
    auto slot = [&](int i) { return root / rows[i].rollback; };
    auto keep = [&](int i) { fs::path k = slot(i); k += ".keep"; return k; };
    auto toCheck = [&](int i) {
        if (rows[i].check == components::Check::None) return false;
        if (all && f.Exists(dst(i))) return true;
        auto q = Requires(rows, i); q[i] = true;
        for (int j = 0; j < n; j++) if (q[j] && changed[j]) return true;
        return false;
    };
    auto back = [&](int i) {   // the new folder out, the old one back, the older rollback point back
        fs::path bad = dst(i); bad += ".failed";
        f.Remove(bad); f.Move(dst(i), bad); f.Remove(bad);
        if (hadOld[i]) f.Move(slot(i), dst(i));
        if (f.Exists(keep(i))) f.Move(keep(i), slot(i));
        changed[i] = false;
        res.rolledBack.push_back(i);
    };
    std::vector<std::optional<std::string>> early(n);
    std::vector<bool> late(n);
    auto canWait = [&](int i) {
        for (int j = i; j < n; j++) if (by[j] && (j == i || Requires(rows, j)[i]) && !Whole(installed(rows[j]))) return false;
        return true;
    };
    for (int i = 0; i < n && !all; i++) {
        if (toCheck(i)) checks.Before(rows[i]);
        if (!by[i]) continue;
        checks.later = false;
        early[i] = checks.Staged(rows[i], by[i]->dir);
        late[i] = checks.later;
        if (late[i] && canWait(i)) return { Outcome::Later, rows[i].id, *early[i], {}, {}, {}, true };
    }
    std::vector<int> done;
    for (int i = 0; i < n; i++) {
        if (!by[i]) continue;
        hadOld[i] = f.Exists(dst(i));
        bool ok = true;
        if (hadOld[i]) {
            f.Remove(keep(i));
            if (f.Exists(slot(i)) && !f.Move(slot(i), keep(i))) f.Remove(slot(i));
            ok = f.Move(dst(i), slot(i));
            if (!ok && f.Exists(keep(i))) f.Move(keep(i), slot(i));
        }
        if (ok && !f.Move(by[i]->dir, dst(i))) { ok = false; done.push_back(i); }   // back() restores the old folder
        if (!ok) {
            for (auto it = done.rbegin(); it != done.rend(); ++it) back(*it);
            return { Outcome::Retry, rows[i].id, "cannot move", res.rolledBack, {} };
        }
        done.push_back(i);
    }
    for (int i = 0; i < n; i++) {
        if (!toCheck(i)) continue;
        checks.later = late[i];
        const auto v = early[i] ? early[i] : checks.After(rows[i]);
        if (!v || v->empty()) { passed[i] = v.has_value(); continue; }
        const std::string why = *v;
        auto q = Requires(rows, i); q[i] = true;
        for (int j = 0; j < n; j++) checks.later = checks.later || (q[j] && late[j]);   // a unit it requires went in incomplete: not this version's fault either
        std::vector<bool> blamed(n), roll(n);
        for (int j = 0; j < n; j++) blamed[j] = roll[j] = q[j] && changed[j];
        for (int k = 0; k < n; k++) if (changed[k]) { auto d = Requires(rows, k); for (int j = 0; j < n; j++) if (d[j] && blamed[j]) roll[k] = true; }
        bool restored = false;   // a unit with nothing installed before (first install) has nothing to go back to: it stays; after "later" all do (nothing that works to go back to)
        for (int k = n - 1; k >= 0; k--) if (roll[k] && hadOld[k] && !checks.later) { back(k); restored = true; }
        Record rec;
        for (int j = 0; j < n; j++) if (blamed[j]) rec.versions.push_back({ rows[j].id, by[j]->version });
        for (int j = 0; j < n; j++) if (blamed[j]) { res.blamed.push_back(j); rec.unit = rows[j].id; if (!checks.later) failed(rec); }
        if (restored) res.outcome = Outcome::RolledBack;
        if (res.unit.empty()) { res.unit = rows[i].id; res.why = why; res.later = checks.later; }
    }
    std::vector<bool> ok(n);
    for (int i = 0; i < n; i++) {
        if (changed[i]) f.Remove(keep(i));
        auto q = Requires(rows, i); q[i] = true;
        for (int j = 0; j < n; j++) { covered[j] = covered[j] || (q[j] && rows[i].check != components::Check::None); ok[j] = ok[j] || (q[j] && passed[i] && res.why.empty()); }
    }
    for (int j = 0; j < n; j++) ok[j] = ok[j] || (changed[j] && !covered[j]);
    for (int j : res.blamed) ok[j] = false;
    for (int j = 0; j < n; j++) if (ok[j]) res.cleared.push_back(j);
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
