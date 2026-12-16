// PushMpcLearned.h: what Auto keeps between sessions of what this GPU can do (HKCU\Software\PushMPC\Learned, model 4),
// built so that load from other programs on the GPU cannot lower later picks for good.
//
// Principle: foreign load can only make a card look SLOWER, never faster. So
//   - within a session the costs follow the measurements as before (LearnCosts: the running graph's p95, smoothed;
//     the step-downs, the delivery check and the admission react to "how it does now");
//   - between sessions each value keeps a short history, one entry per session that measured it (the session's last
//     value). The saved value is the LOWEST of the last kKeepSessions entries: a faster session lowers it at once, a
//     slower one raises it only once kKeepSessions sessions in a row measured it slower (the low one drops out);
//   - a value slower than its prior that fewer than kKeepSessions sessions measured is not trusted: the prior stays
//     (with Decide's own family factors) until enough sessions agree;
//   - P333: the anime upscaler values (AnimeSr-<model>) are trusted from the first session that measured them, slower
//     than the prior too (trustFirst, as the speed test): their prior is a guess from a published speed figure, not
//     this card's, and the value is the stage's own GPU time; a faster later session still lowers it at once. Before,
//     a measured 8.27 ms against the 6.5 ms prior stayed untrusted for 3 sessions and Auto kept planning 6.5 ms
//     (runs r3-09 / r3-10, 12-05). P333b bounds: one session alone raises it to at most 1.5x the whole-stage prior
//     (capFirst; more needs 2 sessions, the lower of them), and a value that makes Auto skip the model it would run on
//     the priors expires after kSkipStaleSessions sessions (not kStaleSessions), so that model is measured again;
//   - an entry older than kStaleSessions sessions expires: a value Auto stopped running goes back to its prior, so
//     the candidate is tried again (the per-file step-downs and the 5-min failed-upgrade ban bound the churn);
//   - the PushFlow speed test keeps the same history per tier value (its p95, the statistic the priors were derived
//     with), the first run trusted (it measures this card), its results never expire: a faster run replaces a slower
//     result, a slower one only when kKeepSessions runs agree. It runs when a value is missing (as in 1.0); no
//     periodic rerun (it would load the GPU during playback).
// The plain values (FgScale3, NrMs, PfFirst1, ...) are the saved values the readers use (the filter and
// routes/vapoursynth/src/autopick.h); "<name>.h" holds the history ("session:value;..."); "Session" counts the sessions.
// Model 4: values learned under the old rules (model 3: every value followed the last measurement) are not used; the
// filter moves them into the subkey "model3" (OldModelKey) on the first model-4 load, nothing is deleted.
// Pure functions over a name -> text map, so tests/contract/learned.cpp runs the same rules without a registry or GPU.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cwchar>
#include <format>
#include <map>
#include <string>
#include <vector>

#include "../../../logic/auto/decide.h"   // Costs, Gpu, Decide

namespace pm::learned {

inline constexpr const wchar_t* kModel = L"4";
inline constexpr int kKeepSessions = 3;        // a slower value is saved only when this many sessions in a row agree
inline constexpr uint32_t kStaleSessions = 20; // a value not measured for this many sessions goes back to its prior
inline constexpr uint32_t kSkipStaleSessions = 3;   // P333b: an anime value that makes Auto skip its model expires sooner
inline constexpr double kFirstCapOfPrior = 1.5;     // P333b: one session raises an anime value to at most 1.5x its prior

using Values = std::map<std::wstring, std::wstring>;   // registry value name -> REG_SZ text

struct Entry { uint32_t session = 0; double v = 0; };
inline std::vector<Entry> Decode(const std::wstring& s)
{
    std::vector<Entry> e;
    size_t i = 0;
    while (i < s.size()) {
        size_t j = s.find(L';', i); if (j == std::wstring::npos) j = s.size();
        const std::wstring part = s.substr(i, j - i);
        const size_t c = part.find(L':');
        if (c != std::wstring::npos) {
            const double v = _wtof(part.c_str() + c + 1);
            const unsigned long sid = wcstoul(part.substr(0, c).c_str(), nullptr, 10);
            if (std::isfinite(v) && v > 0) e.push_back({ uint32_t(sid), v });
        }
        i = j + 1;
    }
    return e;
}
inline std::wstring Encode(const std::vector<Entry>& e)
{
    std::wstring s;
    for (const auto& x : e) s += std::format(L"{}{}:{:.4f}", s.empty() ? L"" : L";", x.session, x.v);
    return s;
}
inline bool Fresh(const Entry& e, uint32_t session) { return e.session + kStaleSessions > session; }   // newer (another process) too
// this session's value into the history: replaces this session's entry (periodic saves), else appended; stale entries
// and all but the newest kKeepSessions go
// (age false: the speed test's results never expire, only the newest kKeepSessions runs count; staleness only makes it due)
inline void Record(std::vector<Entry>& h, uint32_t session, double v, bool age = true)
{
    if (age) h.erase(std::remove_if(h.begin(), h.end(), [&](const Entry& e) { return !Fresh(e, session); }), h.end());
    auto it = std::find_if(h.begin(), h.end(), [&](const Entry& e) { return e.session == session; });
    if (it != h.end()) it->v = v; else h.push_back({ session, v });
    std::sort(h.begin(), h.end(), [](const Entry& a, const Entry& b) { return a.session < b.session; });
    while (h.size() > size_t(kKeepSessions)) h.erase(h.begin());
}
// the saved value: the lowest fresh entry of the last kKeepSessions; untrusted (false) when none is fresh, or when it is
// slower than the prior (neutral) and fewer than kKeepSessions sessions measured it (trustFirst: the speed test)
// (capFirst > 0, P333b: with one session alone the value is at most capFirst; 2 sessions: the lower of them, uncapped)
inline bool Resolve(const std::vector<Entry>& h, uint32_t session, double neutral, double& out, bool trustFirst = false, bool age = true, double capFirst = 0)
{
    double m = 0; int n = 0;
    for (const auto& e : h) if (!age || Fresh(e, session)) { m = n ? std::min(m, e.v) : e.v; ++n; }
    if (!n) return false;
    if (capFirst > 0 && n < 2) m = std::min(m, capFirst);
    if (!trustFirst && neutral > 0 && m > neutral && n < kKeepSessions) return false;
    out = m;
    return true;
}

// the learned values: name, the Costs member, its "learned" flag (nullptr: animeSrLearned, unknown = -1), the prior it
// is judged against, the range LoadLearned accepted before, and shared: the hosts that do not learn read its saved value too
// (ReadSaved; false: the filter's alone so far)
struct Slot { std::wstring name; double* v; bool* flag; double neutral; double lo, hi; bool shared = true; bool trustFirst = false; double capFirst = 0; };
inline std::wstring FgSlotName(int key) { return std::format(L"FgScale{}", key); }   // a frame generation key's value (FgKeyOf)
inline std::vector<Slot> Slots(Costs& c)
{
    const Costs d{};
    std::vector<Slot> s;
    for (int i = 0; i < kFgKeys; ++i) s.push_back({ FgSlotName(i), &c.fgScale[i], &c.fgLearned[i], 1.0, 0.05, 20 });
    s.push_back({ L"VsrScale", &c.vsrScale, &c.learnedVsr, 1.0, 0.1, 10 });
    s.push_back({ L"IvsrScale", &c.ivsrScale, &c.learnedIvsr, 1.0, 0.1, 10, false });
    s.push_back({ L"XessScale", &c.xessScale, &c.learnedXess, 1.0, 0.1, 10, false });
    s.push_back({ L"NrMs", &c.nrMs, &c.learnedNr, d.nrMs, 0.05, 200 });   // W4c: since then only from a 1080p-class temporal-off graph
    // W4c: NR ms per processed megapixel by work-size class and temporal flag (NrPlanMs); judged against the 1080p prior per Mpx
    for (int i = 0; i < kNrCostClasses; ++i)
        for (int t = 0; t < 2; ++t)
            s.push_back({ NrCostSlotName(i, t != 0), &c.nrPerMpx[i][t], &c.nrLearnedAt[i][t], d.nrMs / kNrCostClassMpx[0], 0.005, 100 });
    s.push_back({ L"Hdr4kMs", &c.hdr4k, &c.learnedHdr, d.hdr4k, 0.05, 30 });
    s.push_back({ L"Deband1080Ms", &c.deband1080, &c.learnedDeband, d.deband1080, 0.001, 20 });
    s.push_back({ L"Base4kMs", &c.base4k, &c.learnedBase, d.base4k, 0.05, 20, false });
    // round 12b: the sign hold's own measured cost (LearnRest), kept out of Base4kMs; a Learned key from before it has
    // none, and its readers use the prior then
    s.push_back({ L"Signs4kMs", &c.signs4k, &c.learnedSigns, d.signs4k, kSigns4kMin, 20 });
    for (int i = 0; i < kAnimeSrModels; ++i)   // the prior per input Mpx on this card (AnimeSrCostMs without a learned value)
        s.push_back({ std::wstring(L"AnimeSr-") + AnimeSrModel(i).id, &c.animeSrLearned[i], nullptr, AnimeSrModel(i).msPerMpx * c.card, 0.01, 500, false, true,   // P333: trusted from the first session,
                       kFirstCapOfPrior * AnimeSrPriorPerInMpx(i, c.card) });   // P333b: one session alone at most 1.5x the prior
    return s;
}
inline std::wstring Get(const Values& v, const std::wstring& n) { auto it = v.find(n); return it == v.end() ? std::wstring() : it->second; }
// W4e: an NrMpx slot's class and temporal flag (Slots' pointer into c.nrPerMpx), or false for any other slot
inline bool NrSlotOf(const Costs& c, const double* p, int& cls, int& t)
{
    const double* b = &c.nrPerMpx[0][0];
    if (p < b || p >= b + kNrCostClasses * 2) return false;
    cls = int(p - b) / 2; t = int(p - b) % 2;
    return true;
}
// W4e: the work size paired with the per-Mpx value x that Resolve picked from h: the NrAtMpx-* history entry of the same
// session; 0 when there is none (an older key without sizes: NrPlanMs uses the class representative)
inline double NrPairedAt(const std::vector<Entry>& h, const std::vector<Entry>& at, uint32_t session, double x)
{
    for (const auto& e : h)
        if (Fresh(e, session) && std::abs(e.v - x) < 1e-9)
            for (const auto& a : at) if (a.session == e.session && a.v >= kNrAtMpxLo && a.v <= kNrAtMpxHi) return a.v;
    return 0;
}

// A new session: the counter goes up (the session number for this filter instance).
inline uint32_t BeginSession(Values& v)
{
    const uint32_t s = uint32_t(wcstoul(Get(v, L"Session").c_str(), nullptr, 10)) + 1;
    v[L"Session"] = std::to_wstring(s);
    return s;
}
// The subkey (of the Learned key) that keeps the values of an older model before Reset replaces them ("model3"), or
// empty when there is nothing to keep (no values, or already this model). The filter copies them there (and a restored
// older backup lands there again at the next load), so the user's learned state is never deleted.
inline std::wstring OldModelKey(const Values& v)
{
    const std::wstring m = Get(v, L"Model");
    if (m.empty() || m == kModel) return std::wstring();
    std::wstring safe;
    for (wchar_t ch : m) if (iswalnum(ch)) safe += ch;
    return L"model" + (safe.empty() ? std::wstring(L"unknown") : safe);
}
// Values written under another model or for another GPU are dropped from the map (the caller keeps an older model's
// values first: OldModelKey).
inline void Reset(Values& v, const std::wstring& gpu)
{
    if (Get(v, L"Gpu") == gpu && Get(v, L"Model") == kModel) return;
    const std::wstring sessions = Get(v, L"Session");
    v.clear();
    v[L"Gpu"] = gpu; v[L"Model"] = kModel;
    if (!sessions.empty()) v[L"Session"] = sessions;   // the count goes on (staleness stays meaningful)
}

// PushFlow's speed test (absolute ms at 4K per tier): history per value, the first run trusted
inline bool LoadBench(const Values& v, uint32_t session, Costs& c)
{
    bool bench = true, rebuild = true;
    for (int t = 0; t < 3; ++t) {
        double x = 0;
        if (Resolve(Decode(Get(v, std::format(L"PfFirst{}.h", t))), session, 0, x, true, false)) c.pfFirst[t] = x; else bench = false;
        if (Resolve(Decode(Get(v, std::format(L"PfNext{}.h", t))), session, 0, x, true, false)) c.pfNext[t] = x; else bench = false;
        if (Resolve(Decode(Get(v, std::format(L"PfRebuild{}.h", t))), session, 0, x, true, false)) c.pfRebuild[t] = x; else rebuild = false;
    }
    c.pfBenched = bench;
    c.pfRebuildBenched = bench && rebuild;
    return bench;
}
// one speed test run (p95 per tier; < 0 = not measured): into the histories, the plain values rewritten
inline void RecordBench(Values& v, uint32_t session, const double first[3], const double next[3], const double rebuild[3])
{
    for (int t = 0; t < 3; ++t) {
        const struct { const wchar_t* n; double x; } items[] = { { L"PfFirst", first[t] }, { L"PfNext", next[t] }, { L"PfRebuild", rebuild[t] } };
        for (const auto& it : items) {
            const std::wstring name = std::format(L"{}{}", it.n, t);
            auto h = Decode(Get(v, name + L".h"));
            if (it.x > 0) Record(h, session, it.x, false);
            v[name + L".h"] = Encode(h);
            double r = 0;
            if (Resolve(h, session, 0, r, true, false)) v[name] = std::format(L"{:.3f}", r); else v.erase(name);
        }
    }
    v[L"PfBenchVersion"] = L"2";
}

// The saved values into Costs at the start of a session (after the card factor is known: the anime priors use it).
// Returns the number of trusted values.
inline int LoadCosts(const Values& v, uint32_t session, Costs& c)
{
    int n = 0;
    for (auto& s : Slots(c)) {
        double x = 0;
        const auto h = Decode(Get(v, s.name + L".h"));
        if (!Resolve(h, session, s.neutral, x, s.trustFirst, true, s.capFirst) || x < s.lo || x > s.hi) continue;
        *s.v = x;
        if (s.flag) *s.flag = true;
        ++n;
        // W4e: the size the NR value was measured at (not counted as a value of its own)
        if (int i = 0, t = 0; NrSlotOf(c, s.v, i, t)) c.nrAtMpx[i][t] = NrPairedAt(h, Decode(Get(v, NrAtSlotName(i, t != 0) + L".h")), session, x);
    }
    return n;
}
// This session's measured values (name -> the session's latest value) into the histories; every plain value rewritten
// from its history (a stale or untrusted one removed, so the readers use the prior).
// skipped (P333b): the anime values that made Auto skip their model this session: entries kSkipStaleSessions old expire
inline void SaveSession(Values& v, uint32_t session, const std::map<std::wstring, double>& measured, const Costs& c, const std::vector<std::wstring>& skipped = {})
{
    Costs tmp = c;
    for (auto& s : Slots(tmp)) {
        auto h = Decode(Get(v, s.name + L".h"));
        if (std::find(skipped.begin(), skipped.end(), s.name) != skipped.end())
            h.erase(std::remove_if(h.begin(), h.end(), [&](const Entry& e) { return e.session + kSkipStaleSessions <= session; }), h.end());
        if (auto it = measured.find(s.name); it != measured.end() && it->second >= s.lo && it->second <= s.hi) Record(h, session, it->second);
        else h.erase(std::remove_if(h.begin(), h.end(), [&](const Entry& e) { return !Fresh(e, session); }), h.end());
        if (h.empty()) v.erase(s.name + L".h"); else v[s.name + L".h"] = Encode(h);
        double x = 0;
        const bool ok = Resolve(h, session, s.neutral, x, s.trustFirst, true, s.capFirst) && x >= s.lo && x <= s.hi;
        if (ok) v[s.name] = std::format(L"{:.4f}", x); else v.erase(s.name);
        // W4e: the NR value's measured work size ("NrAtMpx-<h>-t<0|1>", Mpx): recorded with this session's value; entries kept
        // only for sessions the value's history still has; the plain value = the size paired with the saved value
        if (int i = 0, t = 0; NrSlotOf(tmp, s.v, i, t)) {
            const std::wstring an = NrAtSlotName(i, t != 0);
            auto at = Decode(Get(v, an + L".h"));
            const auto mv = measured.find(s.name), ma = measured.find(an);
            if (mv != measured.end() && mv->second >= s.lo && mv->second <= s.hi && ma != measured.end() && ma->second >= kNrAtMpxLo && ma->second <= kNrAtMpxHi)
                Record(at, session, ma->second);
            at.erase(std::remove_if(at.begin(), at.end(), [&](const Entry& a) { return std::none_of(h.begin(), h.end(), [&](const Entry& e) { return e.session == a.session; }); }), at.end());
            if (at.empty()) v.erase(an + L".h"); else v[an + L".h"] = Encode(at);
            const double pa = ok ? NrPairedAt(h, at, session, x) : 0;
            if (pa > 0) v[an] = std::format(L"{:.4f}", pa); else v.erase(an);
        }
    }
}

// The saved values for a host that does not learn (routes/vapoursynth autopick.h, read-only), get(name) -> text ("" = none): the
// shared slots, each NR value's measured size, and PushFlow's speed test (pfBenched when every tier has both). Returns the count read.
inline constexpr double kBenchLo = 0.1, kBenchHi = 500;   // the speed test's saved values that hosts accept (ms at 4K per tier)
template <class Get> int ReadSaved(Get&& get, Costs& c)
{
    int n = 0;
    const auto num = [&](const std::wstring& name, double& v, bool* flag, double lo, double hi) {
        const std::wstring s = get(name);
        const double x = s.empty() ? -1 : _wtof(s.c_str());
        if (!(x >= lo && x <= hi)) return false;
        v = x; if (flag) *flag = true; ++n;
        return true;
    };
    for (const auto& s : Slots(c)) if (s.shared) num(s.name, *s.v, s.flag, s.lo, s.hi);
    for (int i = 0; i < kNrCostClasses; ++i)
        for (int t = 0; t < 2; ++t) num(NrAtSlotName(i, t != 0), c.nrAtMpx[i][t], nullptr, kNrAtMpxLo, kNrAtMpxHi);   // W4e (absent: the class)
    bool bench = true;
    for (int t = 0; t < 3; ++t) {
        bench = num(std::format(L"PfFirst{}", t), c.pfFirst[t], nullptr, kBenchLo, kBenchHi) && bench;
        bench = num(std::format(L"PfNext{}", t), c.pfNext[t], nullptr, kBenchLo, kBenchHi) && bench;
    }
    c.pfBenched = bench;
    return n;
}

}  // namespace pm::learned
