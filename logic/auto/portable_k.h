// SPDX-License-Identifier: GPL-3.0-or-later
// Auto's one plan for the portable engines (CPU / Vulkan) on every route: facts in, plan out. Pure: the routes measure
// (the one cost store, vrr_probe, the clock) and pass what they found; nothing here reads a setting or a clock.
#pragma once
#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <optional>
#include <string>
#include "decide.h"                           // the one plan (Decide, NoText): the portable engine is a row of it (f03, design C)
#include "pair_rate.h"                        // SourcePace: the one on-screen rate of a file whose cadence changes
#include "../settings/settings_abi.h"         // PM_SMOOTHER_AUTO / _OFF
#include "policy_set.h"                       // the user's preset: its order and its numbers (share, showMs4k, cpuMaxHeight): data
#include "portable_costs.h"                   // PortableCosts
#include "step/playing.h"                     // the film that plays: what it still takes when it is late

namespace pm {

inline constexpr int kPortableMaxK = 16;
struct PortableFacts {
    int smoother = PM_SMOOTHER_AUTO;   // 0 Auto, 1 off, 2..kPortableMaxK fixed (the registry's Smoother words)
    double fps = 0, displayHz = 0;     // the source's rate; displayHz <= 0: unknown (planned as the one plan's unread display, kDesktopHz fixed)
    int height = 0;
    int vrr = -1;                      // 1 variable refresh runs (vrr_probe.h), 0 / -1 a fixed refresh (known / assumed)
    bool gpu = false;                  // the GPU engine: no height cap (its costs are measured the same way)
    double showMs = -1;                // the player's GPU work per shown frame; < 0: the prior; 0: full screen (no composition)
    bool anyPhasePerRefresh = false;   // the route renders any timestep for each refresh (capture)
    double pairMs = 0, genMs = 0;      // costs: one pair (portable::PairMs: HUD cost only when the lock runs), one generated frame
    bool enable = true;                // false: PushMPC is off (the Enable setting): no plan at all
    double cad[4] = {}; size_t nCad = 0;   // the seen cadences of a file that changes its own (SourcePace::Decide fills them); none: fps alone
    bool guess = false; double off = 1;   // the costs are no measurement of this PC but a first estimate, off by as much as that (PortableCosts)
    bool here = false;                 // ... which stands on what other sizes took on this PC
    int most = kPortableMaxK;          // the most pictures per pair the host has room for, where the count changes from pair to pair
    GrainMs grain = {};                // film grain removal beside the frames, on the same card: judged when its stage opened, the count makes room for it
    std::vector<Candidate> from = {};  // an engine that runs in several ways (candidates.h): each with its cost, in place of pairMs and genMs
    ShownSteps each = {};              // what the engine does with every picture it shows: enlarging it, showing an ordinary one in HDR (row_cost.h)
    void Take(const PortableCosts& c) { pairMs = c.pairMs; genMs = c.genMs; guess = c.guess; off = c.off; here = c.here; grain = c.grain; each = c.each; }   // what its host's engine takes
};
// The display probe (vrr_probe.h VrrActive(fullscreen)) runs only when PushMPC is on: nothing runs while it is off (-1: unknown).
template <class Probe> int VrrWhenOn(bool enable, int fullscreen, Probe&& probe) { return enable ? probe(fullscreen) : -1; }
// A route's facts: the costs measured only when the plan reads them (on, Smoother not Off), then the display probe through VrrWhenOn
template <class Costs, class Probe> PortableFacts PortableFactsFor(bool enable, int smoother, double srcFps, double displayHz, int h, int fullscreen, bool gpu, double showMs, Costs&& costs, Probe&& probe)
{
    const PortableCosts c = enable && smoother != PM_SMOOTHER_OFF ? PortableCosts(costs()) : PortableCosts{};
    PortableFacts f{ smoother, srcFps, displayHz, h, VrrWhenOn(enable, fullscreen, probe), gpu, showMs };
    f.enable = enable; f.Take(c);
    return f;
}
// K6 (ruling K5-1): what a route asks the plan with: its facts, the user's stored Auto preset id (no default: every route names
// the one it read; DecidePortable below resolves it) and its route (the route table's fixed words and stages)
struct PortableAsk { PortableFacts facts; std::string preset; RouteId route; PortableAsk(const PortableFacts& f, std::string p, RouteId r) : facts(f), preset(std::move(p)), route(r) {} };
struct PortablePlan {
    enum Mode { Off, K, EveryRefresh };
    Mode mode = Off;
    int k = 1;                         // the most a pair takes
    uint32_t plan = 0;                 // one on-screen rate for several cadences: the count at the fastest one (k: at the slowest); 0: k for every pair
    double costMs = 0, budgetMs = 0;
    int candidate = -1;                // which of PortableFacts.from it is
    ShownPlan each;                    // ... and what it does with every picture it shows, in this plan (PortableFacts.each)
    int shown = 1;                     // the pictures it shows of one
    std::string why;                   // the Describe line
};

// Auto through the one plan (decide.h; f03 design C): the portable engine is one engine row (its provider in the types data, ordered
// by the core fact) with the route's measured costs on its resource (the CPU engine: CPU time; the GPU engine: GPU time with the
// player's work per shown frame, the preset's showMs4k prior unless measured), the route's fixed words and stages (no pushcore graph),
// the user's preset (its order and its numbers share, showMs4k, cpuMaxHeight: data). The CPU engine stops at x2 above the preset's
// height for Auto only (a fixed setting stays as it is); a route that renders any timestep per refresh takes every refresh its own
// frame where that fits. The Describe line words the plan's numbers.
inline uint32_t PlanOf(const PortablePlan& p) { return p.plan; }   // as a Choice's (plan_types.h)
inline constexpr const char* kPortableProvider = "push.portable";
inline PortablePlan DecidePortable(const PortableAsk& a)
{
    const PortableFacts& f = a.facts;
    PortablePlan r;
    if (!f.enable) { r.why = "PushMPC is off (Enable = 0)"; return r; }
    const LadderOrder& ord = policy::OrderOf(a.preset);
    const double fps = f.fps > 0 ? f.fps : kFilmFps, hz = f.displayHz > 0 ? f.displayHz : kDesktopHz;
    const double showMs = f.showMs >= 0 ? f.showMs : policy::NumberOf(ord.policy, policy::Num::ShowMs4k) * (double(f.height) * double(f.height) * 16.0 / 9.0) / (3840.0 * 2160.0);
    const int cpuMaxHeight = int(policy::NumberOf(ord.policy, policy::Num::CpuMaxHeight));
    const bool capped = !f.gpu && f.height > cpuMaxHeight;
    Settings s = ForRoute(Settings{}, a.route);
    s.smoother = f.smoother == PM_SMOOTHER_AUTO ? kAuto : f.smoother == PM_SMOOTHER_OFF ? kOff : f.smoother;
    const uint32_t width = uint32_t(f.height * 16.0 / 9.0);   // the 16:9 of the showMs prior (the facts carry the height only)
    Source src; src.fps = fps; src.h = uint32_t(f.height); src.w = width;
    std::copy(std::begin(f.cad), std::end(f.cad), src.cad); src.nCad = f.nCad;
    Display d; d.refreshHz = hz; d.vrr = f.vrr == 1;
    Gpu g; g.family = kFamUnknown; g.available = g.hardware = 0; g.stages = kRoutes[a.route].stages;
    RowCost cost{ f.pairMs, f.genMs, f.gpu ? showMs : 0.0, !f.gpu }; cost.off = f.off;
    std::vector<Candidate> from = f.from; for (Candidate& x : from) x.cost.perShownMs = x.cost.cpu ? 0.0 : showMs;
    g.engineRows = { { kPortableProvider, kPortableMaxK, f.most, cost, capped ? 2 : 0, f.anyPhasePerRefresh && !f.guess, std::move(from), f.each } };
    Costs costs; TakeGrain(f.grain, s, costs, src.w, src.h, { src.w, src.h });
    const Choice c = Decide<NoText>(ord, s, src, d, costs, g);
    r.budgetMs = c.budgetMs; r.candidate = c.fgCandidate; r.each = c.each;
    r.shown = c.everyRefresh ? int(std::ceil(hz / fps)) : std::max(1, GraphMultOf(c));
    double shownMs = 0; std::string each; EachStep(f.each, r.each, [&](const char* what, const ShownMs& is, const ShownStep& step) { if (step.on && is.ms > 0) shownMs += is.ms, each += Printed("; %s each of them %.1f ms", what, is.ms); });   // for each picture that is shown
    char b[320];
    // what the words tell of: the way that runs, where none does the cheapest at x2
    for (const Candidate& x : f.from) if (&x == &f.from.front() || x.cost.At(2) < cost.At(2)) cost = x.cost;
    if (r.candidate >= 0) cost = f.from[size_t(r.candidate)].cost;
    const bool guessed = f.from.empty() ? f.guess : cost.off > 1.0, unknown = guessed && cost.pairMs >= PortableCosts::kNeverFits;
    const char* const guess = !guessed ? "" : f.here ? ", a first estimate from other sizes measured on this PC" : ", a first estimate, not measured on this PC yet";
    if (f.smoother == PM_SMOOTHER_OFF) { r.why = "Frame generation is off"; return r; }
    r.k = std::max(1, GraphMultOf(c)); r.plan = PlanOf(c); r.costMs = c.fgRowMs + (c.fgRowMs > 0 ? shownMs * r.shown : 0);
    if (c.everyRefresh) {
        r.mode = PortablePlan::EveryRefresh;
        snprintf(b, sizeof(b), "every screen refresh its own frame (%.1f of %.1f ms per source frame)", r.costMs, r.budgetMs);
    } else if (f.smoother >= 2) {
        r.mode = PortablePlan::K;
        if (unknown) snprintf(b, sizeof(b), "x%d (your setting); not measured on this PC yet", r.k);
        else snprintf(b, sizeof(b), "x%d (your setting); %s%.1f ms per source frame of %.1f ms%s%s", r.k, guessed ? "" : "measured ", r.costMs, r.budgetMs, guess,
                 r.costMs > r.budgetMs ? (f.gpu ? ": over the budget, expect dropped frames" : ": over the CPU budget, expect dropped frames") : "");
    } else {
        r.mode = r.k > 1 ? PortablePlan::K : PortablePlan::Off;
        const FgSearch& m = c.fgSearch;
        const std::string stop = m.overRefresh ? "display x" + std::to_string(m.stopAt - 1) : m.stopAt ? "the budget stops x" + std::to_string(m.stopAt)
                               : capped ? "capped at x2 above " + std::to_string(cpuMaxHeight) + "p" : "the engine's most";
        if (m.overRefresh && m.stopAt == 2) snprintf(b, sizeof(b), "Auto: the display (%.2f Hz) is not faster than the source (%.3f fps): x1", hz, fps);
        else if (r.k == 1 && unknown) snprintf(b, sizeof(b), "Auto: this engine was not measured on this PC yet, so it makes no added frames: x1");
        else if (r.k == 1) snprintf(b, sizeof(b), f.gpu ? "Auto: the GPU path is too slow here (x2 needs %.1f ms per source frame, budget %.1f ms%s): x1" : "Auto: the CPU is too slow here (x2 needs %.1f ms per source frame, budget %.1f ms%s): x1", cost.At(2) + 2 * shownMs, r.budgetMs, guess);
        else snprintf(b, sizeof(b), "Auto: x%d (%s%s; %.1f ms per source frame of %.1f ms; motion %.1f ms, each generated frame %.1f ms%s%s)", r.k, stop.c_str(),
                      m.lastFit > r.k ? (f.vrr == 0 ? ", the even cadence at a fixed refresh" : ", the even cadence at a fixed refresh (assumed)") : f.vrr == 1 ? ", VRR" : "", r.costMs, r.budgetMs, cost.pairMs, cost.perFrameMs,
                      f.gpu ? ", the player's share per shown frame included" : "", guess);
    }
    r.why = b; if (r.shown > 1) r.why += each;
    if (r.plan) { snprintf(b, sizeof(b), "the file's picture rate changes: one on-screen rate of %.2f fps, x%u to x%d; ", fps * r.plan, r.plan, r.k); r.why = b + r.why; }
    return r;
}

// One stream on a portable engine, for every host: the plan that runs and the count of each of its pairs. A file with one cadence keeps the plan's
// count; once a second one is sustained (24p and 30p in one file) the same question is asked with all of them (SourcePace), and where one
// on-screen rate fits them each pair gets its own count. Contract: the module "portable" in tests/contract/route_grids.cpp
struct PortablePace {
    SourcePace source; std::optional<PortableAsk> ask; PortablePlan plan;   // ask: none = no plan taken (plan.k: the host's own count)
    step::PlayingFilm* film = nullptr;   // the film as its host tells of it: a late one takes fewer pictures (Pair). None: it is written to a file, or nobody knows
    struct Count { int k; bool moved; };   // moved: another plan runs from this pair on
    // the host takes a plan: at the open, and when its facts changed. Another source rate = other pictures (fields, film frames): measured anew.
    // Returns the count at that rate
    int Open(PortableAsk a)
    {
        if (ask && ask->facts.fps != a.facts.fps) source.Reset();
        ask = std::move(a); Take(Plan()); source.Take();
        if (film) film->Rate(ask->facts.fps), film->Screen(ask->facts.displayHz, ask->facts.vrr == 1);
        return Nominal();
    }
    // an engine that runs in several ways: the plan's way is the film's, its other cadences are planned from that one alone. Returns the way
    // (PortableFacts.from) that runs; -1: none, the plan makes no added pictures
    int OpenOne(PortableAsk a)
    {
        Open(a); const int runs = plan.candidate;
        if (runs >= 0) ask->facts.from = { a.facts.from[size_t(runs)] };
        return runs;
    }
    int Auto(int k) const { return ask && ask->facts.smoother == PM_SMOOTHER_AUTO ? k : 1; }   // the count a late film may lower (step/playing.h Look): 1: none, it is the user's own
    int Nominal() const { return int(source.Nominal(ask->facts.fps, plan.plan, uint32_t(plan.k))); }
    // every picture before it is submitted (pts 100 ns; speed: the playback speed its times are divided by): the count of the pair ending at it
    Count Pair(long long pts, bool disc, double speed = 1.0)
    {
        if (!ask) return { plan.k, false };
        source.Feed(pts, disc, ask->facts.fps, speed);
        bool moved = false;
        if (source.Moved()) {   // no one rate for the cadences: what runs stays
            PortablePlan p = Plan();
            if ((moved = p.plan || plan.plan || source.OffTag())) Take(std::move(p));
            source.Take();
        }
        const int k = source.Next(plan.plan, uint32_t(plan.k));
        const int takes = k ? k : ask->facts.smoother == PM_SMOOTHER_AUTO ? source.Held(m_fps, plan.k, ask->facts.most) : plan.k;
        return { film ? film->Most(takes) : takes, moved };   // down to 1: the pairs go on being asked for, or the count would never come back
    }
    // what a host makes room for at the open: a slower cadence (24p in a file tagged 30p, or a rate measured below the tag's) takes more per pair
    int Most() const
    {
        PortableAsk a = *ask; a.facts.fps *= kSlowerCadence;
        return plan.k > 1 && a.facts.fps > 1 ? std::clamp(DecidePortable(a).k, plan.k, kPortableMaxK) : plan.k;
    }
    // the host's room (a kept file's plan may ask for more than this open has: asked again within it)
    void Room(int most) { ask->facts.most = most; if (plan.plan && plan.k > most) Take(Plan()); }
private:
    double m_fps = 0;   // the rate the plan was made at
    void Take(PortablePlan p) { plan = std::move(p); m_fps = source.RateOf(ask->facts.fps); }
    static constexpr double kSlowerCadence = 0.8;   // 24 of 30
    PortablePlan Plan() const { return source.Decide(ask->facts, [&](const PortableFacts& f) { return DecidePortable({ f, ask->preset, ask->route }); }); }
};

// A pace whose cadences outlive it: a player makes its filter anew at every seek, so what was seen of a file is kept under the player's number of it
// ("" = not given: nothing is kept) until another file plays. What the film gave up is kept the same way (step/playing.h KeptFilm), from where the host says that it plays (Play)
class FilePace : public PortablePace {
public:
    step::KeptFilm kept;
    FilePace() { film = &kept.film; }
    explicit FilePace(std::string file) : FilePace() { Of(std::move(file)); }
    void Of(std::string file)   // before Open
    {
        m_file = std::move(file);
        Kept& k = Last();
        std::lock_guard<std::mutex> lk(k.lock);
        if (!m_file.empty() && m_file == k.file) { source = k.source; source.steps.Reset(); }   // the same file: a seek
    }
    ~FilePace()
    {
        if (m_file.empty() || source.steps.last == LLONG_MIN) return;   // an engine that got no picture (Auto took another one) has nothing to say
        Kept& k = Last();
        std::lock_guard<std::mutex> lk(k.lock);
        k.file = m_file; k.source = source;
    }
    FilePace(const FilePace&) = delete;
    FilePace& operator=(const FilePace&) = delete;
private:
    struct Kept { std::mutex lock; std::string file; SourcePace source; };
    static Kept& Last() { static Kept* k = new Kept(); return *k; }   // never destroyed: an engine may close after the statics
    std::string m_file;
};

}  // namespace pm
