// step_seq: the stepper contract's window-sequence kind (beside step_trace.cpp, which holds the stepper's other row kinds).
#include "logic_test.h"
#include "step_seq.h"
#include "logic/auto/plan_types.h"
#include "logic/auto/step/admission.h"
#include "logic/auto/step/given.h"
#include "logic/auto/step/gates.h"
#include "logic/auto/step/plan.h"
#include "logic/auto/step/window.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <string>
#include <vector>

// The window-sequence rows of the stepper's gates and of the plan step: the kind and its runner are step_seq.h
namespace {
// RouteWatch + the host's RouteSeen (logic/auto/step/gates.h). Costs by name (the old rows' terms: F2 window 3, its line-art compose,
// the round 12 terms 1.9 / 2.1 / 3.3 / 4.1 ms); '-' = nothing measured. obs <cost> [inv] [off] t= -> none counted grew gone;
// hold t=; reset; take (the host settled); snap (a copy of the host's seen); due / snapdue -> none switch grew gone; gsave (the
// generation now). Fields: counted remembered armed line (the term's line-art flag) ms (the term) seenms gen gensame
SeqSubject RouteSubject()
{
    struct S { pm::RouteWatch w; pm::RouteSeen seen, snap; uint32_t gen = 0; std::map<std::string, pm::RouteCost> c; };
    const auto s = std::make_shared<S>();
    const auto cost = [](double t, double r, double rs, double c, double cs, bool line) { pm::RouteCost x; x.testMs = t; x.repairMs = r; x.repairShare = rs; x.composeMs = c; x.composeShare = cs; x.lineInCompose = line; return x; };
    s->c = { { "-", {} }, { "f2w3", cost(0.35, 4.1, 0.66, 1.2, 0.08, false) }, { "lo", cost(0.35, 4.1, 0.30, 1.2, 0.08, false) }, { "hi", cost(0.35, 4.1, 0.9, 1.2, 0.08, false) },
             { "f2l", cost(0.35, 4.1, 0.66, 0.49, 1.0, false) }, { "f2line", cost(0.35, 4.1, 0.66, 0.49, 1.0, true) }, { "shed", cost(0.35, 4.1, 0.9, 0.49, 1.0, false) },
             { "r19", cost(0.3, 3.0, 0.5333, -1, 0, false) }, { "r21", cost(0.3, 3.0, 0.6, -1, 0, false) }, { "r33", cost(0.3, 3.0, 1.0, -1, 0, false) }, { "r41", cost(0.3, 3.8, 1.0, -1, 0, false) } };
    static const char* const kEv[] = { "none", "counted", "grew", "gone" };
    static const char* const kDue[] = { "none", "switch", "grew", "gone" };
    SeqSubject r;
    r.name = [s](const std::string& n, double& v) { if (n == "W") { v = pm::kRouteShareWindowS; return true; } const auto i = s->c.find(n); if (i == s->c.end()) return false; v = pm::RouteMeanMs(i->second); return true; };
    r.ops["obs"] = [s](SeqArgs& a) {
        const double t = a.Num("t"); const bool inv = a.Flag("inv"), off = a.Flag("off"); const std::string n = a.Word(); const auto i = s->c.find(n);
        if (i == s->c.end()) { a.bad = "unknown cost '" + n + "'"; return std::string(); }
        return std::string(kEv[int(s->w.Observe(!inv, !off, i->second, t))]);
    };
    r.ops["hold"] = [s](SeqArgs& a) { s->w.Hold(a.Num("t")); return std::string(); };
    r.ops["reset"] = [s](SeqArgs&) { s->w.Reset(); return std::string(); };
    r.ops["take"] = [s](SeqArgs&) { s->seen.Take(s->w); return std::string(); };
    r.ops["snap"] = [s](SeqArgs&) { s->snap = s->seen; return std::string(); };
    r.ops["due"] = [s](SeqArgs&) { return std::string(kDue[int(s->seen.Check(s->w))]); };
    r.ops["snapdue"] = [s](SeqArgs&) { return std::string(kDue[int(s->snap.Check(s->w))]); };
    r.ops["gsave"] = [s](SeqArgs&) { s->gen = s->w.Generation(); return std::string(); };
    r.fields = { { "counted", [s] { return double(s->w.Counted()); } }, { "remembered", [s] { return double(s->w.Remembered()); } }, { "armed", [s] { return double(s->w.Armed()); } },
                 { "line", [s] { return double(s->w.Term().lineInCompose); } }, { "ms", [s] { return pm::RouteMeanMs(s->w.Term()); } }, { "seenms", [s] { return s->seen.ms; } },
                 { "gen", [s] { return double(s->w.Generation()); } }, { "gensame", [s] { return double(s->w.Generation() == s->gen); } } };
    return r;
}
// ScreenGate (logic/auto/step/window.h, P455): win e=<expected> d=<drawn>[,<drawn>...] [over] [tr] [susp] [probe] pushes one window per
// drawn count (counters read, cost known; over = cost over budget, tr = a transition window) and decides each with the suspicion /
// probing flags -> the last verdict: no cost severe catas trans ok unknown; [straddle] = a window across an FG level change (P456 (j));
// decide [susp] [probe] -> the verdict now. P456, the renderer's counters (ScrCounters): base dr= dp= (the first read, no window);
// read dr= dp= dl= e= [over] [susp]: one window from drawn / dropped / delivered, expected e when measured, decided unless the stream fell
// back -> the verdict, or off. Fields: steps (windows whose verdict steps down), stepped, catastrophic, trips (fallbacks), fallback,
// bad (ScrBad of the last verdict), mismatch (windows whose ScrBad is not today's rule, the suspicion), drawn (the last window's)
SeqSubject ScreenSubject()
{
    struct S { pm::ScreenGate g; pm::ScrCounters c; pm::ScrWin last; pm::ScrWhy why = pm::ScrWhy::No; bool susp = false; int steps = 0, trips = 0, mismatch = 0; };
    const auto s = std::make_shared<S>();
    static const char* const kWhy[] = { "no", "cost", "severe", "catas", "trans", "ok", "unknown" };
    const auto decide = [s](bool susp, bool probe) { s->why = s->g.Decide(susp, probe, pm::step::SharesOf(pm::policy::OrderOf("visuals").policy)); s->susp = susp; s->steps += pm::ScreenGate::Steps(s->why); return std::string(kWhy[int(s->why)]); };
    SeqSubject r;
    r.name = [](const std::string&, double&) { return false; };
    r.ops["win"] = [s, decide](SeqArgs& a) {
        pm::ScrWin w; w.expected = uint32_t(a.Num("e")); w.qpOk = w.costKnown = true; w.costOver = a.Flag("over"); w.transition = a.Flag("tr");
        if (a.Flag("straddle")) w.unknown = pm::ScrUnknown::Straddle;
        const bool susp = a.Flag("susp"), probe = a.Flag("probe"); std::string res; std::istringstream ds(a.Has("d") ? a.kv["d"] : "");
        for (std::string d; std::getline(ds, d, ',');) {
            double v = 0; if (!SeqEval(d, a.name, v)) { a.bad = "number '" + d + "'"; break; }
            w.drawn = uint32_t(v); s->g.Push(w); s->last = w; res = decide(susp, probe);
        }
        return res;
    };
    r.ops["decide"] = [decide](SeqArgs& a) { const bool susp = a.Flag("susp"), probe = a.Flag("probe"); return decide(susp, probe); };
    r.ops["base"] = [s](SeqArgs& a) { pm::ScrWin w; s->c.Read(int(a.Num("dr")), int(a.Num("dp")), 0, w); return std::string(); };
    r.ops["read"] = [s, decide](SeqArgs& a) {
        pm::ScrWin w; w.costKnown = w.costOver = a.Flag("over"); const bool susp = a.Flag("susp");
        const int dr = int(a.Num("dr")), dp = int(a.Num("dp")); const uint64_t dl = uint64_t(a.Num("dl")); const uint32_t e = uint32_t(a.Num("e"));
        s->trips += s->c.Read(dr, dp, dl, w); w.expected = w.qpOk && w.unknown == pm::ScrUnknown::No ? e : 0; s->g.Push(w); s->last = w;
        const bool on = !s->c.fallback; std::string res = "off";
        if (on) res = decide(susp, false); else { s->why = pm::ScrWhy::No; s->susp = susp; }
        s->mismatch += pm::ScrBad(on, s->why, susp, w) != susp;
        return res;
    };
    r.fields = { { "steps", [s] { return double(s->steps); } }, { "stepped", [s] { return double(s->steps > 0); } }, { "catastrophic", [s] { return double(s->g.Catastrophic()); } },
                 { "trips", [s] { return double(s->trips); } }, { "fallback", [s] { return double(s->c.fallback); } }, { "bad", [s] { return double(pm::ScrBad(!s->c.fallback, s->why, s->susp, s->last)); } },
                 { "mismatch", [s] { return double(s->mismatch); } }, { "drawn", [s] { return double(s->last.drawn); } } };
    return r;
}
// ContentSettleGate (logic/auto/step/gates.h, P264): a content class drives a mid-play plan change only once settled. seg t0= t1= pd=
// img= runs ContentDetect's cues-only integrator (its kDecay kOn kOff kClip kCapOn, by name) over the segment's 0.5 s windows (drawn
// probability pd; the image model's img, < 0 none), the Auto side re-deciding every window; plan k= the running plan's key (class * 2
// + CG); push key= pd= img= one window as it is. Names: cues model (the settle times). Fields: plan changes firstt (the first change's
// time) drawn (the plan's class is drawn) settled share (the gate's verdict now)
SeqSubject SettleSubject()
{
    struct S { pm::ContentSettleGate g; int plan = 0, changes = 0, cls = 0; double firstT = -1, L = 0; };
    const auto s = std::make_shared<S>();
    SeqSubject r;
    r.name = [](const std::string& n, double& v) {
        v = n == "cues" ? pm::kContentSettleCuesSec : n == "model" ? pm::kContentSettleModelSec : pm::kContentSettleShare; return n == "cues" || n == "model" || n == "settleshare"; };
    r.ops["plan"] = [s](SeqArgs& a) { s->plan = int(a.Num("k")); return std::string(); };
    r.ops["push"] = [s](SeqArgs& a) { const int key = int(a.Num("key")); const float pd = float(a.Num("pd")), img = float(a.Num("img")); s->g.Push(key, pd, img); return std::string(); };
    r.ops["seg"] = [s](SeqArgs& a) {
        const double t0 = a.Num("t0"), t1 = a.Num("t1"); const float pd = float(a.Num("pd")), img = float(a.Num("img"));
        using D = pushmpc::content::ContentDetector;
        for (double t = t0; t < t1 - 1e-9; t += pm::kContentWindowSec) {
            const double q = std::clamp(double(pd), pushmpc::content::kProbClamp, 1.0 - pushmpc::content::kProbClamp);
            s->L = std::min(D::kDecay * s->L + std::clamp(std::log(q / (1.0 - q)), -double(D::kClip), double(D::kClip)), double(D::kCapOn * D::kOn));
            if (s->L > D::kOn) s->cls = 1; else if (s->L < -D::kOff) s->cls = 3;
            const int key = s->cls * 2; s->g.Push(key, pd, img);
            if (key != s->plan && s->g.Evaluate(s->plan / 2 == 0).settled) { s->plan = key; ++s->changes; if (s->firstT < 0) s->firstT = t; }
        }
        return std::string();
    };
    r.fields = { { "plan", [s] { return double(s->plan); } }, { "changes", [s] { return double(s->changes); } }, { "firstt", [s] { return s->firstT; } },
                 { "drawn", [s] { return double(s->plan / 2 == 1); } }, { "settled", [s] { return double(s->g.Evaluate(s->plan / 2 == 0).settled); } },
                 { "share", [s] { return double(s->g.Evaluate(s->plan / 2 == 0).share); } } };
    return r;
}
// NrCutHold (gates.h, W3c): NR Auto's hand-drawn switch-off held to the next scene cut. step cuts= [stopped] (NR Auto on, the pick off;
// stopped = NR not running) -> the state 0 1 2; tick cls= cuts= [input] [file] = the filter's tick: Balanced's pick for the class, the running NR is
// the last plan's (what Decide makes of the state: the plan contract's q.nrcut rows), file = a new file first -> on / off. Fields: released (this
// step released the hold), base (the cut count at detection), flips (NR switched in a file), releases
SeqSubject CutHoldSubject()
{
    struct S : pm::NrCutHold { bool running = true; int flips = 0, releases = 0; };
    const auto h = std::make_shared<S>();
    SeqSubject r;
    r.name = [](const std::string&, double&) { return false; };
    r.ops["step"] = [h](SeqArgs& a) { const uint64_t cuts = uint64_t(a.Num("cuts")); return std::to_string(h->Step(true, true, !a.Flag("stopped"), cuts, false)); };
    r.ops["tick"] = [h](SeqArgs& a) {
        const bool file = a.Flag("file"), input = a.Flag("input"), off = !pm::NrAutoPick(pm::NrPreset::Balanced, int(a.Num("cls")), false).on;
        if (file) { h->NewFile(); h->running = true; }
        const int st = h->Step(true, off, h->running, uint64_t(a.Num("cuts")), input); const bool on = st == 1 || (st == 0 && !off);
        h->releases += h->released; h->flips += on != h->running && !file; h->running = on; return std::string(on ? "on" : "off");
    };
    r.fields = { { "flips", [h] { return double(h->flips); } }, { "releases", [h] { return double(h->releases); } }, { "released", [h] { return double(h->released); } }, { "base", [h] { return double(h->baseCuts); } } };
    return r;
}
// NrCutHost (gates.h, W4g / W4h: mpv native, VapourSynth): the hold of a host whose only cut signal is pushcore's count. step [core=] [cls=] [off]
// [stopped]: the core's count read first (none = no count: 1x), the class (1, drawn), off = NR not on Auto, stopped = NR not running -> the
// state 0 1 2; take -> the one-shot release 1 / 0; file = a new file. Fields: state cuts seen release
SeqSubject CutHostSubject()
{
    const auto h = std::make_shared<pm::NrCutHost>();
    SeqSubject r;
    r.name = [](const std::string&, double&) { return false; };
    r.ops["step"] = [h](SeqArgs& a) { if (const double c = a.Opt("core", -1); c >= 0) h->FeedCore(uint64_t(c)); const bool off = a.Flag("off"), st = a.Flag("stopped"); return std::to_string(h->Step(!off, pm::NrPreset::Balanced, int(a.Opt("cls", 1)), false, !st)); };
    r.ops["take"] = [h](SeqArgs&) { return std::string(h->TakeRelease() ? "1" : "0"); };
    r.ops["file"] = [h](SeqArgs&) { h->NewFile(); return std::string(); };
    r.fields = { { "state", [h] { return double(h->hold.state); } }, { "cuts", [h] { return double(h->cuts); } }, { "seen", [h] { return double(h->seen); } }, { "release", [h] { return double(h->release); } } };
    return r;
}
// The Auto loop's plan step (plan.h: the swap behind the live rung P603 / P607 / P613, the multiplier hold P707 / P713, the cap read
// P667 / CAD-24 / P640, the latch's yield P681 / P795 / P765): each tick = pm::step::PlanTick itself on default Decide inputs. set
// [mult=] [cap=]: the applied k, the ladder cap (kept until set again). tick [live|half] [swap] [pend] [idle]
// [drop] [clear] [apply] [dt=] [retire=] [ask=] [held=] -> its latch after the tick, 1 / 0: live = rung 2 on, half = the half-step; dt
// ms since the last tick (1000); retire = a teardown that many ms ago (none if absent); ask / pend = the cost ask, held = the ask the
// apply half held; apply = the apply half's ask after the tick (if latched, none asked). rule [old] [gap30] [plain]: the old rules' arms
// as state around the step (old = the sum zeroed on an off tick, gap30 = zeroed after the 30 s re-trip window off: an off tick's sum is
// not read by its own verdict; plain = no latch kept: SwapRungAllowed alone). Fields: first (the first latched tick, -1 none), count
// (latched ticks), the state's latch onMs asked hold raw res, the last tick's ev (0 kept 1 set 2 yield 3 cleared) retired holdMoved
// rawWas runK floor decideCap
SeqSubject LatchSubject()
{
    struct S { pm::step::PlanState st; pm::step::PlanOut o; ::PushCoreSettings ap{}; int cap = 0; bool old = false, gap30 = false, plain = false; int64_t q = 0, td = 0; int t = 0, first = -1, count = 0; };
    const auto s = std::make_shared<S>();
    SeqSubject r;
    r.name = [](const std::string&, double&) { return false; };
    r.ops["rule"] = [s](SeqArgs& a) { s->old = a.Flag("old"); s->gap30 = a.Flag("gap30"); s->plain = a.Flag("plain"); return std::string(); };
    r.ops["set"] = [s](SeqArgs& a) { s->ap.multiplier = uint32_t(a.Opt("mult", s->ap.multiplier)); s->cap = int(a.Opt("cap", s->cap)); return std::string(); };
    r.ops["tick"] = [s](SeqArgs& a) {
        const bool lv = a.Flag("live"), half = a.Flag("half"), sw = a.Flag("swap"), pend = a.Flag("pend"), idle = a.Flag("idle"), drop = a.Flag("drop"), clear = a.Flag("clear"), apply = a.Flag("apply");
        const double retire = a.Opt("retire", -1); pm::step::PlanState& st = s->st;
        s->q += int64_t(a.Opt("dt", 1000));
        if (retire >= 0) s->td = s->q - int64_t(retire);
        if (s->plain) st.latch = false;
        const pm::step::PlanFacts f{ s->q, 1000.0, pm::LadderPos{ 0, lv, half }, s->cap, int(a.Opt("ask", 0)), pend, s->td, drop, sw, clear, int(a.Opt("held", 0)), !idle, 0u, false, s->ap };
        const pm::Settings set; pm::Choice runs; runs.multiplier = int(s->ap.multiplier); const pm::Source src; const pm::Display d; const pm::Costs c; const pm::Gpu g;
        s->o = pm::step::PlanTick(st, f, { set, src, d, c, g, pm::WalkPolicy(pm::policy::Resolve(set.preset)), {}, runs });
        if ((s->old && !lv) || (s->gap30 && st.acc.offMs >= pm::kRung2RetripMs)) st.acc.onMs = 0.0;
        if (apply && st.latch && !st.askQ) st.askQ = s->q;
        if (st.latch) { ++s->count; if (s->first < 0) s->first = s->t; }
        ++s->t; return std::string(st.latch ? "1" : "0");
    };
    r.fields = { { "first", [s] { return double(s->first); } }, { "count", [s] { return double(s->count); } }, { "latch", [s] { return double(s->st.latch); } },
                 { "onMs", [s] { return s->st.acc.onMs; } }, { "asked", [s] { return double(s->st.askQ != 0); } }, { "hold", [s] { return double(s->st.hold.latched); } },
                 { "raw", [s] { return double(s->st.capRead.raw); } }, { "res", [s] { return double(s->st.capRead.resolved); } }, { "ev", [s] { return double(s->o.latchEv); } },
                 { "retired", [s] { return double(s->o.retired); } }, { "holdMoved", [s] { return double(s->o.holdMoved); } }, { "rawWas", [s] { return double(s->o.capRawWas); } },
                 { "runK", [s] { return double(s->o.runK); } }, { "floor", [s] { return double(s->o.run.countFloor); } }, { "decideCap", [s] { return double(s->o.asked.autoCap); } } };
    return r;
}
// The closed loop (P624 / P629): the ladder's half at graph k 8 under a load trace, every step the product's own, in the host's order. Each
// 250 ms window: the tick top on the ladder word (LadderTickTop), the pending half's end (Commit), the tick's decision (TickDecide: the
// window, PlanJudged, the store, Commit). Every 4th window the Auto tick: PlanTick, then AutoGate, which hands over a live apply or the latched
// plan's swap. The apply lands through LadderMultStep + LadderLiveApplyReset, the swap retires through LadderWordNewGraph. Test-side, the row's
// data: load from= to= [ends] [every=] [knob]: s; a window is late (26 of its 52 frames) while the load is on, the applied k is above the half and the level
// is 0; full groups and the lift fit while it is off; ends = the load ends at the retire; every= the load comes back each so many s; knob = the
// test knob's load (PUSHMPC_TEST_LATE_LOAD at 20 %: 10 late frames, none on the fast model, the measured costs still fit). host [land=] [block=] [retire=] [swap]: windows an apply
// takes to land (4; < 0 never), Auto ticks with a raise due on a graph that is not steady, windows ask -> retire, the latched plan is a swap,
// nofast = no fast model on this graph.
// Auto's plan makes 8 wherever the count may move, and holds it under the cap PlanTick handed Decide where it may not (count.h). rule: the old rules' arms as state around the step (dropfast = rung 2 off at the half's
// ask, nogiveup = the pending half's clock stands, edge = a tick that is not steady takes the cap's change as
// seen, oldreset = a retire that only drops rung 2, offreset = the live time zeroed on an off tick). run s= to that time. break: a seek or a pause before the next window. Fields: k cap rank dead gaveup landed (halves) stamps (upgrade
// watches armed) normal (late windows at 8x off full without the fast model) stuck (s below 8x with the ladder back up) capbad (windows with
// a cap above the half) changes (under load) grow (no completed k / 2 hold shorter than the last) returned (a return from rung 2 is stamped)
// latcht (the plan's swap latch first set, s, -1 never) r2t (rung 2 first on) maxlevel
// rett (the retire's time, -1 none) retcap rethalf retpend (the ladder right after it)
SeqSubject LoopSubject()
{
    static constexpr int kK = 8, kHalf = 4; static constexpr uint64_t kGen = 52, kKnobLate = 10; static constexpr double kFreq = 1000.0;
    struct S {
        double from = 0, to = 0; int land = 4, block = 0, retire = 4; bool ends = false, swap = false, dropfast = false, nogiveup = false, edge = false, oldreset = false, knob = false, nofast = false, offreset = false, blind = false;
        bool brk = false, autoBrk = false; pm::Choice runs; pm::step::CountHad had; double every = 0; int latchW = -1, r2W = -1, maxlevel = 0;
        pm::step::TickState t; pm::step::PlanState plan; pm::step::Posted post; std::atomic<uint64_t> word{ 0 }; uint64_t seen = 0; pm::LadderCostMem mem;
        ::PushCoreSettings ap{}; pm::Settings taken; pm::step::AutoPlan pend; bool reset = false; int grace = 0, halfPub = 0, capAtLive = 0, pendK = 0, landW = -1;
        int64_t td = 0, graphQ = 0, costQ = 0; int w = 0, askW = -1, retW = -1, holdW = -1;
        int moves = 0, shown = kK; uint32_t gaveBack = 0, taken2 = 0; double onTimeMs = 0;
        int landed = 0, stamps = 0, raises = 0, normal = 0, stuck = 0, capbad = 0, changes = 0; bool gaveup = false; std::vector<int> holds; pm::LadderCtl ret;
        bool Open() const { return askW >= 0 && retW < 0; }
        bool Store(const pm::LadderCtl& c)
        {
            if (!pm::LadderWordStore(word, seen, c.pos, c.cap, c.costAsk, c.costPending)) return false;
            t.r.ctl = c; mem = pm::LadderCostMemOf(c, mem, pm::LadderUnpack(seen).epoch); return true;
        }
        void NewGraph(pm::step::Graph g)
        {
            const pm::step::GraphRule& r = pm::step::RuleOf(g); post = pm::step::PostFold(post, pm::step::PostOf(r, pm::AdmissionNewGraph(0).grace)); capAtLive = 0;
            if (r.ladder) { reset = true; pm::LadderWordNewGraph(word, pm::AdmissionNewGraph(pm::LadderUnpack(word).pos.level).level); }
        }
    };
    const auto s = std::make_shared<S>(); s->ap.multiplier = kK; s->runs.multiplier = kK;
    const auto window = [s] {
        S& x = *s; using namespace pm::step; const pm::WalkPolicy walk(pm::policy::Resolve("visuals")); const pm::Display d;
        const double t = x.w * 0.25; const int64_t q = 1000000000 + int64_t(x.w) * 250; if (!x.graphQ) x.graphQ = q;
        const double tl = x.every > 0 ? std::fmod(t, x.every) : t; const bool inLoad = tl >= x.from && tl < x.to; const auto graphK = [&] { return int(x.ap.multiplier); };
        if (x.Open() && x.w >= x.askW + x.retire) {   // the swap's retire
            x.retW = x.w; x.td = x.graphQ = q; x.ap.multiplier = uint32_t(x.pendK);
            if (x.oldreset) { pm::LadderCtl o = x.t.r.ctl; o.pos.rung2On = false; o.pos.level = 0; o.pending = false; x.seen = x.word; x.Store(o); } else x.NewGraph(Graph::SwapRetire);
            const pm::LadderWord n = pm::LadderUnpack(x.word); x.ret = {}; x.ret.cap = n.cap; x.ret.pos = n.pos; x.ret.pending = !x.reset && x.t.r.ctl.pending;
        }
        if (x.landW >= 0 && x.w >= x.landW) {   // a live apply lands
            const int was = graphK(); x.landW = -1; x.ap.multiplier = uint32_t(x.pendK); const pm::LadderWord n = pm::LadderUnpack(x.word);
            const bool step = n.epoch == x.pend.pendEpoch && n.cap == x.pend.cap && pm::LadderMultStep(was, x.pendK, x.capAtLive, x.pend.cap);
            x.NewGraph(pm::LadderLiveApplyReset(true, step).newGraph ? Graph::LiveMult : Graph::HalfStep); if (step) x.capAtLive = x.pend.cap;
            if (inLoad) { ++x.changes; if (x.pendK == kHalf) x.holdW = x.w; else if (x.holdW >= 0) { x.holds.push_back(x.w - x.holdW); x.holdW = -1; } }
        }
        const bool on = inLoad && !(x.ends && x.retW >= 0);
        {   // the tick top
            const uint64_t now = x.word; const pm::LadderTickTopOut o = pm::LadderTickTop(x.t.r.ctl, walk, x.mem, std::exchange(x.reset, false), x.seen, now, 0, false, {}, x.Open(), graphK(), x.nogiveup ? 0.0 : 250.0);
            x.seen = now; x.mem = o.mem; x.t.r.ctl = o.was; if (o.reset) x.halfPub = 0;
            x.grace = TakePosted(x.t.e, x.grace, std::exchange(x.post, {}));
            if (!o.publish || x.Store(o.nc)) {
                x.t.r.ctl = o.nc; x.mem = pm::LadderCostMemOf(o.nc, x.mem, pm::LadderUnpack(x.seen).epoch);
                if (o.was.pending && !o.nc.pending) {
                    Plan p; p.kind = o.nc.halfDead ? Move::GiveUp : Move::HalfLanded; p.ctl = o.nc; p.r2Was = o.was.pos.rung2On; x.gaveup = x.gaveup || o.nc.halfDead; x.landed += !o.nc.halfDead;
                    if (const Done c = Commit(x.t.e, x.t.p, x.t.r, p, q, kFreq); c.grace >= 0) x.grace = c.grace;
                }
            }
        }
        {   // the window and its move
            const pm::LadderCtl& c = x.t.r.ctl; const uint64_t late = on && graphK() > kHalf && c.pos.level == 0 && !(x.knob && c.pos.rung2On) ? (x.knob ? kKnobLate : kGen / 2) : 0;
            TickFacts f{ .m = { walk } }; f.statsOk = true; f.brk.any = x.t.brk.any + std::exchange(x.brk, false); f.w.scr.costKnown = true; f.w.scr.costOver = on && !x.knob; f.w.lateLoadHit = x.knob && late; f.w.q = f.m.q = q; f.w.freq = f.m.freq = kFreq; f.w.grace = x.grace; f.w.w.level = f.m.level = c.pos.level;
            f.w.w.pres = f.m.pres = kGen - late; f.w.w.late = f.m.late = late; f.w.fullFits = f.m.fullFits = f.m.liftFits = !on || x.knob || x.blind; f.m.rung2On = c.pos.rung2On; f.m.fast = !x.nofast; f.m.budget = 1; f.m.predictedFull = c.pos.level == 1 ? f.m.liftFits ? 0.5 : 2.0 : -1.0;
            f.w.swap.open = f.w.swap.traceOpen = f.m.anySwapOpen = x.Open(); if (x.Open()) f.w.swap.coreMs = f.w.swap.msSinceStart = (x.w - x.askW) * 250.0;
            x.halfPub = pm::LadderHalfFromSrc(x.halfPub, c.cap, { graphK(), true, kK, false, true, graphK() }); f.m.halfPub = x.halfPub; f.m.halfFor = f.m.graphK = graphK();
            const TickOut o = TickDecide(x.t, Entry::Locked, f, [&](const Plan& p) { return x.Store(p.ctl); });
            x.t = o.s; if (o.grace >= 0) x.grace = o.grace;
            x.onTimeMs = x.t.e.good * 250.0; x.gaveBack += o.held && o.mv.kind == Move::CountUp;
            if (pm::LadderCtl n = x.t.r.ctl; x.dropfast && n.pending && n.pos.rung2On) { n.pos.rung2On = false; x.Store(n); }
        }
        const pm::LadderCtl& c = x.t.r.ctl; const int rank = pm::LadderRank(c.pos);
        x.capbad += c.cap > 0 && rank < 2; x.normal += on && graphK() == kK && rank >= 1 && c.pos.level == 0 && !c.pos.rung2On;
        if (const int now = c.pos.level > 0 ? 3 - c.pos.level : graphK(); now != std::exchange(x.shown, now)) ++x.moves;
        x.maxlevel = std::max(x.maxlevel, c.pos.level); if (c.pos.rung2On && x.r2W < 0) x.r2W = x.w;
        x.stuck += !on && t > x.to && c.cap == 0 && !c.pending && rank <= 1 && graphK() < kK;
        if (x.w++ % 4) return;
        // the Auto tick
        const pm::LadderWord n = pm::LadderUnpack(x.word); pm::Settings set; const pm::Source src; const pm::Costs costs; const pm::Gpu g; const bool open = x.Open();
        x.had.Ladder(n.cap > 0 || n.pos.level > 0, TickMs(q, kFreq));
        const Since since{ .broke = x.autoBrk && !x.had.bar.HoldsAtBreak(TickMs(q, kFreq)), .spare = x.gaveBack != x.taken2 && n.cap <= 0 ? x.had.most : x.had.Spare(x.runs.multiplier, TickMs(q, kFreq), x.onTimeMs) };
        const PlanOut po = PlanTick(x.plan, { q, kFreq, n.pos, n.cap, n.costAsk, n.costPending, x.td, false, open, false, 0, true, 0u, true, x.ap }, { set, src, d, costs, g, walk, since, x.runs });
        if (x.offreset && !pm::LadderLiveRungOn(n.pos)) x.plan.acc.onMs = 0.0;
        if (x.plan.latch && x.latchW < 0) x.latchW = x.w - 1;
        const int res = x.plan.capRead.resolved, k = since.Free() || (since.spare && (!on || x.blind)) ? (po.asked.autoCap > 0 ? std::min(kK, po.asked.autoCap) : kK) : HeldAt(x.runs, po.asked, po.run).run.countFloor; set.autoCap = res;
        AutoFacts a; a.tickWord = a.nowWord = n; a.swapOpen = open; a.capRaw = x.plan.capRead.raw; a.capResolved = res; a.up = k > graphK(); a.multiplierMoves = k != graphK(); a.partSame = false;
        const bool swap = x.swap && x.plan.latch && x.askW < 0, blocked = a.up && x.block > 0; x.block -= blocked; a.same = k == graphK() && !swap;
        a.graph.settingsPending = x.landW >= 0 || open; a.graph.reloading = blocked; a.capAlone = CapAlone(set, x.taken, d, d);
        a.inputs = a.inputsBase = InputMoved(set, x.taken, d, d, false, CapChange::Counts); a.capOnlyInput = CapOnlyInput(a.capAlone, false, 0);
        a.cost = { TickMs(q - x.graphQ, kFreq), x.costQ != 0, TickMs(q - x.costQ, kFreq), a.up, on && !x.blind ? 2.0 : 0.5, 1.0, false, 0.0, (since.broke || since.spare) && a.multiplierMoves };
        const AutoOut o = AutoGate(a);
        if (a.inputs && (o.exit > AutoExit::Stale || (x.edge && blocked))) x.taken = set;
        if (o.costChanged) x.costQ = q;
        if (o.exit > AutoExit::Stale) x.autoBrk = false, x.taken2 = x.gaveBack;   // Auto has decided with the break, and with what the ladder gave back
        if (o.exit == AutoExit::Apply || o.exit == AutoExit::SameLeave) x.runs.multiplier = k;
        if (o.exit != AutoExit::Apply) return;
        x.raises += k > graphK(); if (!a.inputs && x.had.Back(graphK(), k)) x.had.Returned(TickMs(q, kFreq));
        x.stamps += pm::UpgradeWatchArms(a.up, a.inputs, false, !x.edge && x.had.Back(graphK(), k)); x.had.Moved(graphK(), k, TickMs(q, kFreq)); if (x.plan.latch && !x.plan.askQ) x.plan.askQ = q;
        x.pend = o.plan; x.pendK = k; if (swap) x.askW = x.w - 1; else x.landW = x.land < 0 ? 1 << 30 : x.w - 1 + x.land;
    };
    SeqSubject r;
    r.name = [](const std::string&, double&) { return false; };
    r.ops["load"] = [s](SeqArgs& a) { s->from = a.Num("from"); s->to = a.Num("to"); s->ends = a.Flag("ends"); s->knob = a.Flag("knob"); s->every = a.Opt("every", 0); return std::string(); };
    r.ops["host"] = [s](SeqArgs& a) { s->land = int(a.Opt("land", s->land)); s->block = int(a.Opt("block", s->block)); s->retire = int(a.Opt("retire", s->retire)); s->swap = a.Flag("swap"); s->nofast = a.Flag("nofast"); return std::string(); };
    r.ops["rule"] = [s](SeqArgs& a) { s->dropfast = a.Flag("dropfast"); s->nogiveup = a.Flag("nogiveup"); s->edge = a.Flag("edge"); s->oldreset = a.Flag("oldreset"); s->offreset = a.Flag("offreset"); return std::string(); };
    r.ops["own"] = [s](SeqArgs&) { s->ap.multiplier = kHalf; s->runs.multiplier = kHalf; s->had.Moved(kK, kHalf, 0); s->blind = true; return std::string(); };   // Auto itself went from 8 to 4 at an earlier seek, and its costs say that 8 fits, whatever comes late
    r.ops["break"] = [s](SeqArgs&) { s->brk = s->autoBrk = true; return std::string(); };
    r.ops["run"] = [s, window](SeqArgs& a) { for (const double to = a.Num("s"); s->w * 0.25 <= to;) window(); return std::string(); };
    r.fields = { { "k", [s] { return double(s->ap.multiplier); } }, { "cap", [s] { return double(s->t.r.ctl.cap); } }, { "rank", [s] { return double(pm::LadderRank(s->t.r.ctl.pos)); } },
                 { "dead", [s] { return double(s->t.r.ctl.halfDead); } }, { "gaveup", [s] { return double(s->gaveup); } }, { "landed", [s] { return double(s->landed); } }, { "stamps", [s] { return double(s->stamps); } }, { "raises", [s] { return double(s->raises); } },
                 { "normal", [s] { return double(s->normal); } }, { "stuck", [s] { return s->stuck * 0.25; } }, { "capbad", [s] { return double(s->capbad); } }, { "moves", [s] { return double(s->moves); } }, { "changes", [s] { return double(s->changes); } },
                 { "grow", [s] { return double(std::is_sorted(s->holds.begin(), s->holds.end())); } }, { "returned", [s] { return double(s->t.r.rung2.at != 0); } }, { "rett", [s] { return s->retW < 0 ? -1.0 : s->retW * 0.25; } },
                 { "latcht", [s] { return s->latchW < 0 ? -1.0 : s->latchW * 0.25; } }, { "r2t", [s] { return s->r2W < 0 ? -1.0 : s->r2W * 0.25; } }, { "maxlevel", [s] { return double(s->maxlevel); } },
                 { "retcap", [s] { return double(s->ret.cap); } }, { "rethalf", [s] { return double(s->ret.pos.halfOn); } }, { "retpend", [s] { return double(s->ret.pending); } } };
    return r;
}
const SeqSubjects kSeqSubjects = { { "route", RouteSubject }, { "screen", ScreenSubject }, { "settle", SettleSubject }, { "cuthold", CutHoldSubject }, { "cuthost", CutHostSubject },
                                                                          { "latch", LatchSubject }, { "loop", LoopSubject } };
}  // namespace
LOGIC_MODULE(step_seq)
{
    // RouteWatch (the hosts' trigger for a prompt re-decide): counted after one share window armed and measured; held one share
    // window after a reload (round 12c) or a host's Hold; a sticky maximum while armed; Gone at the gate's disarm; round 15a: an
    // arm again in the file starts from the term it measured; a new file (Reset) forgets it; round 12b: the line-art flag rides along
    const std::string grew = "obs f2w3 t=0; obs f2w3 t=W ?counted; obs hi t=W+1 ?grew";
    // round 12 (mpcfix F2, window 4: counted at 2.1 ms, the term grew to 3.3 and 4.1 ms): the hosts' RouteSeen dues, step by step
    const std::string g1 = "obs r21 t=0 ?none; obs r33 t=1 ?none; obs r41 t=2 ?none; due ?none", g2 = g1 + "; obs r21 t=W ?counted; due ?switch",
        g3 = g2 + "; take; due ?none", g4 = g3 + "; gsave; obs r19 t=W+1 ?none; obs r21 t=W+2 ?none; due ?none", g5 = g4 + "; obs r41 inv off t=W+3 ?none; due ?none",
        g6 = g5 + "; obs r33 t=W+4 ?none", g7 = g6 + "; obs r33 t=2W+4 ?grew; due ?grew", g8 = g7 + "; obs r41 t=2W+5 ?grew; due ?grew",
        g9 = g8 + "; take; due ?none; obs r33 t=2W+6 ?none", g10 = g9 + "; snap; obs - off t=2W+7 ?gone; due ?gone", g11 = g10 + "; take; obs r21 t=100; obs r21 t=100+W; snapdue ?grew; due ?switch";
    // P456 (h): one stuck window (cost over), with the suspicion; st3 = the windows of 3 more reads after the fallback (2 suspected)
    const std::string st = "read dr=1000 dp=5 dl=60 e=60 over", stS = st + " susp", st3 = "; " + stS + " n=2 ?off; " + st + " ?off";
    // P264: pk-a's segments (the image model's reading appended per row); mix = 2 windows for, 1 against
    const std::string pkA = "seg t0=0 t1=4 pd=0.6 img=", pkB = "; seg t0=4 t1=8.5 pd=0.05 img=", pkC = "; seg t0=8.5 t1=21 pd=0.97 img=", pkD = "; seg t0=21 t1=33 pd=0 img=",
        pkE = "; seg t0=33 t1=40 pd=0.97 img=", mix = "; push key=2 pd=0.9 img=-1 n=2; push key=2 pd=0.2 img=-1";
    // P603 / P607: the live rung's first 10 s (latched at the 10th tick); P607 C1's recurring load (7 s on / 35 s off) over 120 s
    const std::string lead = "tick live n=10 ?0; want first=-1; tick live ?1", rec = "; tick live n=7; tick n=35; tick live n=7; tick n=35; tick live n=7; tick n=30";
    // the plan step's rows: applied 4x; latched by 11 s of live rung
    const std::string m4 = "set mult=4; ", l11 = m4 + "tick live n=11", load = "load from=2 to=12; ", at100 = "load from=100 to=", hour = "; run s=3600";   // the closed loop's
    const SeqRow rows[] = {
        { "route", "route watch, round 12b + 15a: line art seen in this arm's compose stays with a higher term, and with the term an arm again in this file starts from; a new file starts without it",
          "obs f2line t=0; obs f2line t=W ?counted; obs shed t=W+1 ?grew; want line=1 ms=shed; obs - off t=W+2; obs f2l t=W+3 ?counted; want remembered=1 line=1 ms=shed; obs f2l t=2W+3; reset; obs f2l t=100; obs f2l t=100+W", "counted=1 remembered=0 line=0" },
        { "route", "route watch: counted once the route has been armed one share window (3 s) and is measured", "obs - off t=0 ?none; obs f2w3 t=1 ?none; obs f2w3 t=1+W-0.01 ?none; obs f2w3 t=1+W ?counted", "counted=1 ms=f2w3" },
        { "route", "route watch: armed but nothing measured: nothing counted", "obs - t=0; obs - t=10 ?none", "counted=0 ms=0" },
        { "route", "route watch: a new graph's first share window after a reload is held (round 12c: its shares refill first)", "obs f2w3 t=0; obs f2w3 t=W ?counted; obs - inv off t=W+1 ?none; obs f2w3 t=W+2 ?none; obs hi t=W+3 ?none", "counted=1 ms=f2w3" },
        { "route", "route watch: a higher measurement while armed raises the term (one Grew event, round 12)", "obs f2w3 t=0; obs f2w3 t=W ?counted; obs - inv off t=W+1; obs f2w3 t=W+2; obs hi t=2W+2 ?grew", "ms=hi" },
        { "route", "route watch: Hold() after a host's rebuild holds the readings one share window, then a higher one is Grew", "obs f2w3 t=0; obs f2w3 t=W ?counted; hold t=10; obs hi t=11 ?none; obs hi t=10+W ?grew", "counted=1" },
        { "route", "route watch: an invalid read is never a disarm", "obs f2w3 t=0; obs f2w3 t=W ?counted; obs - inv off t=W+1 ?none", "counted=1" },
        { "route", "route watch: the gate's disarm: gone, once", "obs f2w3 t=0; obs f2w3 t=W ?counted; obs - off t=W+1 ?gone; obs - off t=W+2 ?none", "counted=0 ms=0" },
        { "route", "route watch, round 15a: an arm again in the same file counts the term it measured before, at the arm", grew + "; obs - off t=W+2 ?gone; obs f2w3 t=W+3 ?counted; obs f2w3 t=2W+3 ?none", "remembered=1 ms=hi" },
        { "route", "route watch: a new file's first arm counts after its own share window (Reset forgets the last file's term)", grew + "; obs - off t=W+2 ?gone; obs f2w3 t=W+3 ?counted; obs - off t=W+4 ?gone; reset; obs f2w3 t=W+5 ?none; obs f2w3 t=2W+5 ?counted", "remembered=0 ms=f2w3" },
        { "route", "route watch: a disarm before the term was counted needs no re-decide", "obs f2w3 t=0; obs - off t=1 ?none", "counted=0" },
        { "route", "route growth: rising readings before the term is counted are no Grew", g1, "gen=0" },
        { "route", "route growth: counted at 2.1 ms: the host's switch (round 10, as before)", g2, "ms=2.1" },
        { "route", "route growth: the host settled: nothing due", g3, "seenms=2.1" },
        { "route", "route growth: a lower or equal reading is no event and nothing due", g4, "gensame=1 ms=2.1" },
        { "route", "route growth: a read that is not of the running full graph changes nothing", g5, "gensame=1 ms=2.1" },
        { "route", "route growth: the share window after that read is held (round 12c)", g6, "ms=2.1" },
        { "route", "route growth: 2.1 -> 3.3 ms after Counted: Grew, the host's growth re-decide is due", g7, "ms=3.3" },
        { "route", "route growth: two rises before the host settled (a re-decide waiting): still due, with the higher term", g8, "ms=4.1" },
        { "route", "route growth: settled at 4.1 ms; 3.3 again is no event (the term is a sticky maximum)", g9, "seenms=4.1 ms=4.1" },
        { "route", "route growth, round 15a: Gone stops counting the term; the host's due is Gone (the running choice stays, nothing applies at once)", g10, "counted=0 ms=0" },
        { "route", "route growth: gone and counted again between two host reads: a re-decide is still due", g11, "counted=1" },
        { "route", "route growth: a host's Reset of a counted term (a new file) is a new generation", g11 + "; gsave; reset", "gensame=0 counted=0" },
        // P455 (a): the 9 logged r9/r10 step-downs (P454 replay: presents per 250 ms in the 2 s before each step, oldest first; 29.97 x 8
        // at 240 Hz = 60 expected per window), the suspicion raised every window and the cost over budget: the screen confirms none
        { "screen", "screen gate: logged r9/r10 step-down 1 is held back", "win e=60 over susp d=60,60,60,60,60,60,59,28", "steps=0" },
        { "screen", "screen gate: logged r9/r10 step-down 2 is held back", "win e=60 over susp d=54,56,56,54,55,58,59,60", "steps=0" },
        { "screen", "screen gate: logged r9/r10 step-down 3 is held back", "win e=60 over susp d=57,54,56,56,57,60,60,58", "steps=0" },
        { "screen", "screen gate: logged r9/r10 step-down 4 is held back", "win e=60 over susp d=60,60,60,60,60,58,57,59", "steps=0" },
        { "screen", "screen gate: logged r9/r10 step-down 5 is held back", "win e=60 over susp d=56,54,52,57,60,59,56,58", "steps=0" },
        { "screen", "screen gate: logged r9/r10 step-down 6 is held back", "win e=60 over susp d=60,59,60,58,55,57,55,57", "steps=0" },
        { "screen", "screen gate: logged r9/r10 step-down 7 is held back", "win e=60 over susp d=60,60,60,60,60,60,59,59", "steps=0" },
        { "screen", "screen gate: logged r9/r10 step-down 8 is held back", "win e=60 over susp d=60,60,60,59,56,57,59,58", "steps=0" },
        { "screen", "screen gate: logged r9/r10 step-down 9 is held back", "win e=60 over susp d=59,59,59,60,57,57,58,56", "steps=0" },
        // (b) sustained overload: 1.15x the interval (8 of 60 frames missing, 13 %), cost over every window: steps in 1.0-1.5 s (window 4-6)
        { "screen", "screen gate: sustained overload (13 % missing, cost over) steps down in 1.0-1.5 s", "win e=60 over susp d=52,52,52 ?ok; want stepped=0; win e=60 over susp d=52,52,52 ?cost", "stepped=1" },
        // (c) the catastrophic backstop: > 50 % missing for 8 windows (2 s) steps even when every window is a transition; 1.75 s does not
        { "screen", "screen gate: > 50 % missing for 2 s inside a swap steps (backstop); 1.75 s does not", "win e=60 tr d=25,25,25,25,25,25,25; want catastrophic=0 steps=0; win e=60 tr d=25 ?catas", "catastrophic=1" },
        // (d) transition windows (swap overlap, quick start, < 1.5 s after a teardown) never step for 13 % missing
        { "screen", "screen gate: transition windows with 13 % missing never step down", "win e=60 over tr susp d=52 n=16; decide susp ?trans", "steps=0" },
        // P456 (h) stuck counters: 60 delivered a window, drawn / dropped stand still for 20 windows, the suspicion raised in 2 of
        // every 3: unknown (today's rule) until the 4th, which falls back, once; never the backstop
        { "screen", "screen gate: stuck renderer counters for 20 windows: no backstop, decisions = today's rule, fallback after 4 windows",
          "base dr=1000 dp=5; " + stS + " n=2 ?unknown; " + st + " ?unknown; want trips=0; " + stS + " ?off; want trips=1 fallback=1; " + stS + " ?off; " + st + " ?off" + st3 + st3 + st3 + st3 + "; " + stS + " n=2 ?off",
          "trips=1 fallback=1 steps=0 mismatch=0" },
        // (i) a counter reset (drawn goes back): one unknown window, judged by the delivery counts and the costs (bad with both, not without); then measured again
        { "screen", "screen gate: a renderer counter reset gives one unknown window (the delivery counts and the costs decide it), then measured again",
          "base dr=500 dp=0; read dr=560 dp=0 dl=60 e=60 susp ?ok; read dr=620 dp=0 dl=60 e=60 susp ?ok; read dr=10 dp=0 dl=60 e=60 susp over ?unknown; want bad=1; decide ?unknown; want bad=0; "
          "read dr=70 dp=0 dl=60 e=60 susp ?ok; want drawn=60; read dr=130 dp=0 dl=60 e=60 susp ?ok; read dr=190 dp=0 dl=60 e=60 susp ?ok", "fallback=0" },
        // (j) a window straddling an FG level / multiplier change does not count toward the backstop: 7 windows > 50 % missing, the
        // straddle, 7 more: no backstop; the 8th after the straddle: backstop
        { "screen", "screen gate: a window straddling an FG level change never counts toward the backstop",
          "win e=60 tr d=25,25,25,25,25,25,25; win e=0 tr straddle susp probe d=40; win e=60 tr d=25,25,25,25,25,25,25; want steps=0 catastrophic=0; win e=60 tr d=25 ?catas", "catastrophic=1" },
        // P264, replayed window traces. pk-a (P261, anime): measuring, a false "not drawn" stretch, drawn, a false "not drawn" for ~12 s, drawn again
        { "settle", "content settle: pk-a flips, cues only: the plan ends drawn after one change, the 12 s false \"not drawn\" withheld", pkA + "-1" + pkB + "-1" + pkC + "-1" + pkD + "-1" + pkE + "-1", "plan=2 changes=1" },
        { "settle", "content settle: pk-a flips, the image model reads drawn: the plan ends drawn after one change", pkA + "0.95" + pkB + "0.95" + pkC + "0.95" + pkD + "0.95" + pkE + "0.95", "plan=2 changes=1" },
        // 3D CG animation (clip A, P257): a drawn reading at 92 % for 14 s the gate must not act on (3D CG is in the not-drawn class)
        { "settle", "content settle: 3D CG animation (clip A) drawn reading 92 % for 14 s, mid-play, cues only: withheld (20 s needed)", "plan k=6; seg t0=0 t1=14 pd=0.92 img=-1; seg t0=14 t1=30 pd=0.05 img=-1", "plan=6 changes=0" },
        { "settle", "content settle: 3D CG animation (clip A) drawn reading 92 % for 14 s, first decision, the image model disagrees: never drawn", "seg t0=0 t1=14 pd=0.92 img=0.05; seg t0=14 t1=30 pd=0.05 img=0.03", "drawn=0 changes=0..1" },
        // real changes still pass: cues only after 20 s, with the image model agreeing after 10 s
        { "settle", "content settle: a real change to drawn mid-play, cues only, at about 20 s", "plan k=6; seg t0=0 t1=30 pd=0.95 img=-1", "changes=1 firstt=cues-1..cues+3" },
        { "settle", "content settle: a real change to drawn mid-play, the image model agreeing, at about 10 s", "plan k=6; seg t0=0 t1=30 pd=0.95 img=0.9", "changes=1 firstt=model-1..model+3" },
        // a mixed span (3 of 10 windows against, share 60 %) is not settled; measuring has nothing to settle
        { "settle", "content settle: mixed votes are withheld", "push key=2 pd=0.2 img=-1" + mix + mix + mix, "share<settleshare settled=0" },
        { "settle", "content settle: measuring never settles", "push key=0 pd=0.5 img=-1 n=20", "settled=0" },
        // W3c-3 (c): NR stopped during the hold (state 1, no input change): back to 0, no release though a cut came; NR running again
        // starts a fresh hold whose baseline is the count then (the cut during the gap does not release it); state 2 stays with NR off
        { "cuthold", "NR cut hold: NR stopped while held -> 0, no release; fresh baseline on re-entry; released stays (W3c-3)",
          "step cuts=4 ?1; step cuts=5 stopped ?0; want released=0; step cuts=5 ?1; step cuts=5 ?1; want released=0 base=5; step cuts=6 ?2; want released=1; step cuts=6 stopped ?2", "" },
        { "cuthold", "NR cut hold: the class leaves hand-drawn before any cut: NR never switches (W3c)", "tick cls=3 cuts=5 ?on; tick cls=1 cuts=5 ?on; tick cls=1 cuts=5 ?on; tick cls=3 cuts=5 ?on; tick cls=3 cuts=6 ?on", "flips=0 releases=0" },
        { "cuthold", "NR cut hold: one switch, at the cut (W3c)", "tick cls=3 cuts=5 ?on; tick cls=1 cuts=5 n=2 ?on; tick cls=1 cuts=6 ?off; tick cls=1 cuts=6 ?off; tick cls=1 cuts=7 ?off", "flips=1 releases=1" },
        { "cuthold", "NR cut hold: off stays through drawn -> live -> drawn; an input change ends it (W3c)",
          "tick cls=1 cuts=0 ?on; tick cls=1 cuts=1 ?off; tick cls=3 cuts=2 ?off; tick cls=1 cuts=3 ?off; tick cls=3 cuts=3 ?off; tick cls=3 cuts=3 input ?on; tick cls=3 cuts=3 ?on", "flips=2 releases=1" },
        { "cuthold", "NR cut hold: the baseline is the count at detection; a new file resets (W3c)",
          "tick cls=3 cuts=9 ?on; tick cls=1 cuts=9 n=2 ?on; tick cls=1 cuts=10 ?off; tick cls=0 cuts=0 file ?on; tick cls=1 cuts=0 n=2 ?on", "flips=1 releases=1" },
        { "cuthost", "NR cut host, W4g: live: none; drawn holds; the next counted cut switches off, the release taken once; it stays off; a new file resets",
          "step cls=3 ?0; step core=3 ?1; want release=0; step core=3 ?1; step core=4 ?2; take ?1; take ?0; step stopped ?2; want seen=4; file", "state=0 cuts=0 seen=0 release=0" },
        { "cuthost", "NR cut host, W4g: a new core's count from 0 is no cut, its first one is", "step core=5 ?1; step core=0 ?1; step core=1 ?2", "release=1" },
        { "cuthost", "NR cut host, W4g: no count (1x): held", "step n=60 ?1", "release=0" },
        { "cuthost", "NR cut host, W4g: the class back ends the hold", "step ?1; step cls=3 ?0", "release=0" }, { "cuthost", "NR cut host, W4g: NR off Auto ends the hold", "step ?1; step off ?0", "release=0" },
        // P613 (P607 carried 3): a clean return clears the latch, the summed live time stays (live 0-11 s, clean 12-19 s, live from 20 s).
        // The old replay's quality column (Decide with rung 2 loaded = not latched) is P597 R1's two cases at the same inputs (auto_test)
        { "latch", "latch, P613 R3: a returning load re-latches at the first tick back (cleared at 12 s on the clean return, latched again at 20 s)",
          "tick live n=10 ?0; want first=-1; tick live n=2 ?1; tick n=8 ?0; want count=2; tick live ?1", "first=10 count=3" },
        { "latch", "latch, P613 R3 sensitivity: the old reset-on-off rule needs 10 s again (not latched at 20 s)", "rule old; tick live n=12; tick n=8; tick live ?0", "count=2" },
        // P603 (P591 Left b): the swap behind the live rung; B1 latched from 10 s of live rung (the Low graph) and held while it runs on
        { "latch", "latch, P603 B1: live rung on from 0 s -> carried before 10 s, latched (the swap) from 10 s (set at the 10 s tick, the sum 10 s, no cap read)",
          m4 + lead + "; want ev=1 onMs=10000 floor=0 raw=0 res=0; tick live n=10 ?1", "first=10 count=11" },
        { "latch", "latch, P603 B1 sensitivity: live rung off -> no swap", "tick n=21 ?0", "count=0" },
        { "latch", "latch, P603 B1 sensitivity: live rung held only 9 s -> no swap", "tick live n=9; tick n=12 ?0", "count=0" },
        // B2: the swap opens at 11 s and retires at 14 s; B3: a clean return (live rung off, no swap open) before / after the latch
        { "latch", "latch, P603 B2: the latch holds through the swap (11-13 s) and clears at the swap retire (14 s)",
          lead + "; tick live swap n=3 ?1; want count=4; tick live retire=0 ?0", "first=10 count=4 ev=3 retired=1" },
        { "latch", "latch, P603 B2 sensitivity: plain SwapRungAllowed (no latch) drops mid-swap", "rule plain; tick live n=11 ?1; tick live swap ?0", "count=1" },
        { "latch", "latch, P603 B3: a clean return at 5 s: never latched", "tick live n=5; tick n=16 ?0", "count=0" },
        { "latch", "latch, P603 B3: latched at 10 s, a clean return at 12 s with no swap and nothing asked: cleared (carried again)", "tick live n=12 ?1; tick ?0", "count=2 ev=3 retired=0" },
        // P607 (R-a): a load that comes and goes (7 s on / 35 s off, past the 30 s re-trip window): the summed live time reaches 10 s at 45 s
        { "latch", "latch, P607 C1: a recurring load (7 s on / 35 s off): live time summed over re-entries -> the swap at 45 s (2nd entry)",
          "tick live n=7; tick n=35; tick live n=3 ?0; tick live ?1", "first=45" },
        { "latch", "latch, P607 C1 sensitivity: the old reset-on-off rule never swaps in 120 s",
          "rule old" + rec, "count=0" },
        { "latch", "latch, P607 C1 sensitivity: a 30 s gap reset never swaps in 120 s",
          "rule gap30" + rec, "count=0" },
        // P607 (R-b): latched at 10 s with an Auto apply then, a clean return at 11 s, the swap open 13-15 s, retired at 16 s
        { "latch", "latch, P607 C3: a clean return after the latch, before the swap opens: the asked apply holds it (11-15 s), cleared at the retire",
          "tick live n=10 ?0; want first=-1; tick live apply ?1; tick n=2 ?1; tick swap n=3 ?1; want count=6; tick retire=0 ?0", "first=10 count=6" },
        { "latch", "latch, P607 C3 sensitivity: no apply hold (the P603 rule) -> cleared at 11 s", "tick live n=11 ?1; tick ?0", "count=1" },
        // P613 (Left a slice): fast 0-5 s, the half-step from 6 s on the same graph -> the swap at 10 s
        { "latch", "latch, P613 L1: the live-rung time runs on across fast -> half (same graph, live rung) -> swap at 10 s", "tick live n=6; tick half n=4 ?0; tick half ?1", "first=10" },
        { "latch", "latch, P613 L1 sensitivity: the half counted as a new graph -> not 10 s", "tick live n=6; tick half retire=0; tick half n=14", "first=11..20" },
        // C05-27: the plan step's other rows (were step_trace.cpp's step_plan; its held-through-the-swap row = B2, clean return = B3, set = B1)
        { "latch", "latch, P607 R-b: an apply while latched holds it through a clean return under 10 s, lets go at 10 s",
          l11 + "; tick live apply; tick n=9 ?1; want ev=0 asked=1; tick ?0", "ev=3 asked=0" },
        { "latch", "latch, P607: a stalled tick counts 1.5 s at most", m4 + "tick live; tick live dt=9000 n=6 ?0", "ev=0 onMs=9000" },
        { "latch", "latch, P607: a new graph zeroes the sum", m4 + "tick live n=10; tick live retire=1000 ?0", "onMs=1000" },
        { "latch", "latch, P607 C1b: 120 s off zeroes the live-rung sum (119 s keeps it)", "tick live n=10; tick n=119; want onMs=9000; tick", "onMs=0" },
        { "latch", "latch, P681: a pending cost rung goes first, the set is vetoed without a line", m4 + "tick live ask=2 pend n=11 ?0", "ev=0 hold=4 decideCap=4" },
        { "latch", "latch, P681 yield: a held latch gives way to a fresh pending ask", l11 + "; tick live ask=2 pend ?0", "ev=2 hold=4 holdMoved=1" },
        { "latch", "latch, P795: a held lowering does not make the latch yield", l11 + "; tick live ask=2 pend held=2 ?1", "ev=0" },
        { "latch", "latch, P681: no yield while the latch's own rebuild is asked", l11 + "; tick live apply; tick live ask=2 pend ?1", "ev=0 asked=1" },
        { "latch", "latch, P765: a dropped plan clears the asked stamp", l11 + "; tick live apply; tick live drop ?1", "asked=0" },
        { "latch", "latch, P707: the hold stays 2 s after the ask went, clears after 2.5 s",
          m4 + "tick ask=2 pend; tick n=2; want hold=4 holdMoved=0 decideCap=4; tick", "hold=0 holdMoved=1 decideCap=0" },
        { "latch", "latch, P713: a new source clears the hold at once", m4 + "tick ask=2 pend; tick ask=2 pend clear", "hold=0 holdMoved=1" },
        { "latch", "latch, P713: the old ask still on the word after a new source latches nothing, a fresh one after ask 0 does",
          m4 + "tick ask=4 pend; set mult=2; tick ask=4 pend clear; tick ask=4 pend; want hold=0; tick; tick ask=3 pend", "hold=2" },
        { "latch", "latch, P713: a new source with ask 0 on the word: the next ask latches", "set mult=3; tick clear; tick ask=2 pend", "hold=3" },
        { "latch", "latch, P713: time outside Active does not clear the hold", m4 + "tick ask=4 pend; set mult=2; tick idle n=10; tick ask=4", "hold=4" },
        { "latch", "latch, P707: the hold stands over the new graph's ticks with no ask and the same ask again", m4 + "tick ask=3 pend; set mult=2; tick n=2; want hold=4 decideCap=4; tick ask=3 pend dt=200", "hold=4" },
        { "latch", "latch, P707: a give-up's lower code keeps it, a raised ask takes the running multiplier", m4 + "tick ask=4 pend; set mult=2; tick ask=3; want hold=4; tick ask=4 pend", "hold=2" },
        { "latch", "latch, P707: no hold below 2x", "set mult=1; tick ask=3 pend", "hold=0" },
        { "latch", "latch, P713: not active, nothing latches", m4 + "tick ask=2 pend idle", "hold=0 runK=4" },
        { "latch", "latch, P667: the ladder's cap is what Decide gets", "set mult=5; tick; want raw=0 res=0; set cap=4; tick half", "raw=4 res=4 rawWas=0 runK=5" },
        // P624 / P629 (the closed loop): 8x under a 10 s load only the half or 2X absorbs (2-12 s), then clear
        { "loop", "loop, P624 W1: fast -> half under load: the fast model stays on until the half lands (no late window of the normal model at 8x); it lands once and stays, until the film has had twenty seconds with time to spare", load + "run s=22", "landed=1 normal=0 capbad=0 k=4" },
        { "loop", "loop, P624 W1 sensitivity: rung 2 dropped at the half's ask -> the normal model at 8x under load", "rule dropfast; " + load + "run s=60", "normal=1..99" },
        { "loop", "loop, P624 W7: the half's landing keeps the rung and is no return from rung 2; a break after the load takes it to full", load + "run s=4; want k=4 rank=2 cap=4 landed=1 returned=0; run s=14; break; run s=60", "returned=0 k=8 rank=0" },
        { "loop", "loop, P624 W2: the load clears, then a break: the cap lift lands past a blocked Auto tick, arms no upgrade watch, 8x at full again", load + "host block=1; run s=14; break; run s=60", "k=8 cap=0 rank=0 stamps=0 stuck=0..3 capbad=0" },
        { "loop", "loop, P624 W2 sensitivity: the blocked tick takes the cap's change as seen -> the lift is an upgrade", "rule edge; " + load + "host block=1; run s=14; break; run s=60", "stamps=1" },
        { "loop", "loop, P624 W3: the half never lands: given up after 3 s: cap off, the half dead on this graph, 2X", load + "host land=-1; run s=11", "gaveup=1 dead=1 cap=0 rank=3 capbad=0" },
        { "loop", "loop, P624 W3 sensitivity: no give-up -> stuck at the half with the cap on", "rule nogiveup; " + load + "host land=-1; run s=11", "gaveup=0 cap=4 rank=2" },
        { "loop", "loop, P624 W3b: the half lands after the give-up: 8x comes back at a break with no upgrade watch", load + "host land=14 block=1; run s=14; break; run s=60", "gaveup=1 k=8 cap=0 stamps=0" },
        { "loop", "loop, P624 W3b sensitivity: the blocked tick takes the cap's change as seen -> an upgrade", "rule edge; " + load + "host land=14 block=1; run s=14; break; run s=60", "gaveup=1 stamps=1" },
        { "loop", "loop, P629 0: 60 s of a load only the half absorbs: one change of the multiplier", "load from=2 to=62; run s=61", "changes=1 k=4 capbad=0" },
        { "loop", "loop, F6: Auto itself raises the count at a seek and it does not hold: it stays away for a minute, over every seek, then it may try again",
          "own; load from=0 to=700; run s=10; want k=4 raises=0; break; run s=20; want raises=1 k=4; break; run s=40; break; run s=60; want raises=1 k=4 cap=0..4; run s=88; break; run s=95", "raises=2" },
        // the count comes back by itself (the user, 12-30) and does not go up and down (12-05). moves: how often the number of pictures on the screen changed
        { "loop", "loop, late: a stall of two seconds: down once, back once, in half a minute", at100 + "102; run s=99; want moves=0 k=8; run s=140; want moves=2 k=8 rank=0; run s=400", "moves=2 k=8 rank=0 stamps=0 capbad=0" },
        { "loop", "loop, late: a busy minute: back within half a minute of its end", at100 + "160; run s=159; want moves=1 k=4; run s=190", "moves=2 k=8 rank=0" },
        { "loop", "loop, late: too slow for good: it settles", at100 + "99999; run s=1000", "moves=1 k=4" },
        { "loop", "loop, late: a busy minute every five, an hour: the wait grows", "load from=200 to=260 every=300" + hour, "moves=2..16" },
        { "loop", "loop, late: too slow for good where every cost says that it fits: 1, 2, 4, 8 minutes between the tries", "own; load from=0 to=99999; run s=1200", "moves=9..15" },
        { "loop", "loop, late: Auto's own lower count of a seek comes back too", "own; run s=15; want k=4 raises=0; run s=30", "raises=1 k=8 moves=1..2" },
        { "loop", "loop, F6: one that holds is there for good", "own; run s=20; break; run s=60; break; run s=100", "raises=1 k=8" },
        { "loop", "loop, P629 R W4: the swap behind the half retires: cap, half and pending are gone, 8x at full after the next break", "load from=2 to=40 ends; host retire=6 swap; run s=25; break; run s=40", "rett=10..20 retcap=0 rethalf=0 retpend=0 k=8 rank=0 capbad=0" },
        { "loop", "loop, P629 R W4 sensitivity: a retire that only drops rung 2 keeps the cap and the half", "rule oldreset; load from=2 to=40 ends; host retire=6 swap; run s=40", "rett=10..20 retcap=4 rethalf=1" },
        // the knob's loads (PUSHMPC_TEST_LATE_LOAD: 10 of 52 frames late, the fast model absorbs them): P508 12:100:20, 12:3:20 each 60 s, P511 16:8:20
        { "loop", "loop, P613 T-A: a 100 s load the fast model absorbs, with returns and re-trips: the summed live time sets the swap latch while the load runs", "load from=12 to=112 knob; run s=110", "latcht=12..26 maxlevel=0 returned=1" },
        { "loop", "loop, P613 T-A sensitivity: the old reset-on-off rule latches later", "rule offreset; load from=12 to=112 knob; run s=110", "latcht=27..40" },
        { "loop", "loop, P613 T-B: a 3 s load every 60 s: the summed live time latches on a later visit", "load from=12 to=15 every=60 knob; run s=180", "latcht=60..180 maxlevel=0" },
        { "loop", "loop, P613 T-B sensitivity: the old reset-on-off rule never latches", "rule offreset; load from=12 to=15 every=60 knob; run s=180", "latcht=-1" },
        { "loop", "loop, P511 row length: an 8 s load on the fast model: rung 2 inside the load, no FG step, back at full within the 60 s row", "load from=16 to=24 knob; run s=60", "r2t=16..24 maxlevel=0 rank=0 k=8" },
        { "loop", "loop, P511 row length: without the fast model: no rung 2, never level 2, back at full at a break after the load", "host nofast; load from=16 to=24 knob; run s=26; break; run s=60", "r2t=-1 landed=1..9 maxlevel=0..1 rank=0 k=8" },
        { "latch", "latch, CAD-24 / P640: latched with the cap on, the half's k is floor and cap; no graph, latched and asked: none",
          "set mult=5 cap=4; tick half n=11 ?1; want floor=4 raw=4 res=4; tick half apply; tick half idle ?1", "floor=0 raw=4 res=0" },
    };
    SeqRows(lt_counts_, "step seq", kSeqSubjects, rows, __FILE__, __LINE__);
    // each plant fails for its own reason
    const auto why = [](const char* subject, const char* script, const char* want) { return RunSeq(kSeqSubjects, { subject, "planted", script, want }); };
    CHECK(why("route", "obs f2w3 t=0 ?counted", "") == "step 1 (obs): result none");
    CHECK(why("route", "obs f2w3 t=0; obs f2w3 t=W", "counted=0") == "counted=0 reads 1.000000");
    CHECK(why("route", "obs f2w3 t=0; want armed=0", "") == "step 2 (want): armed=0 reads 1.000000");
    CHECK(why("route", "observe f2w3 t=0", "") == "step 1 (observe): unknown op");
    CHECK(why("routes", "obs f2w3 t=0", "") == "unknown subject 'routes'");
    CHECK(why("route", "obs f2w3 t=0", "count=1") == "unknown field 'count=1'");
    CHECK(why("route", "obs f2w3 t=0 dt=1", "") == "step 1 (obs): unknown argument 'dt'");
    CHECK(why("route", "obs f2w3 of t=0", "") == "step 1 (obs): unknown word 'of'");
    CHECK(why("route", "obs f2w4 t=0", "") == "step 1 (obs): unknown cost 'f2w4'");
    CHECK(why("route", "obs f2w3 t=W+x", "") == "step 1 (obs): number 'W+x'");
    CHECK(why("screen", "win e=60 d=52 sup", "") == "step 1 (win): unknown word 'sup'");
    CHECK(why("route", "obs f2w3", "") == "step 1 (obs): argument 't' missing");
    CHECK(why("route", "obs f2w3 t=0; obs f2w3 t=W", "counted=2..3") == "counted=2..3 reads 1.000000");   // a range: lo..hi   // C05-12: a missing number never reads as a default
    CHECK(why("route", "obs f2w3 t=0; obs f2w3 t=W", "counted<1") == "counted<1 reads 1.000000");   // C05-17: a strict bound, names allowed
    CHECK(why("route", "obs f2w3 t=0 n=3 !armed=0", "") == "step 1 (obs): step 1: armed=0 reads 1.000000");   // C06-17: kept after every repeat
    CHECK(why("route", "obs f2w3 t=0 seeds=1", "") == "step 1 (obs): no seeds in this subject");
}
