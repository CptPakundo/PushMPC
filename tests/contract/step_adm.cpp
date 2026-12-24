// step_adm: the FG admission's rules on recorded window sequences (one subject of the shared runner, step_seq.h) and its pure rules on tables.
#include "logic_test.h"
#include "step_seq.h"
#include "logic/auto/step/admission.h"
#include <memory>
#include <string>
#include <string_view>

// adm: every window is one admission tick (pm::step::TickDecide) with no renderer counters (screenOn false: the delivery counts decide) and a store
// that holds; the product's order, history, grace, moves and clocks, nothing beside them. 1 q = 1 ms, a window 250 ms.
// win w=<presented>/<late>[,...] one tick per window: [nofit] the measured cost is over the budget, [nocost] not measured, [screen=] the player counts what it showed and so many of 100 are missing, [hold=] pairs held whole so far (HoldExcuse;
// none = not reported), [swap=] a swap is open, so many ms since its start at the first window, [old] the old graph is attached, [quick] the
// quick start's overlap, [over=] ms since the handover -> down up keep grace hold swap (the swap excuse) swaphold overlap quick other.
// flush [bare] [busy moved idle lost]: a seek (PlanFlush), then the seek's grace windows unless bare; its first look finds the core lock busy, the facts moved,
// nothing to judge, or its store lost. graph <reload|retire> [fresh]: a new graph's counts (AdmissionNewGraph,
// PostOf). set level=. shadow w= the swap trace's old rules (AdmShadow) -> down keep grace lowest; seed: the shadow from the real history; snew.
// Fields: level grace n (history) good first (the first window that stepped down) downs excused left; dlate of dall = the last step down's
// history; slevel sn sgrace = the shadow's
namespace {
std::vector<pm::AdmWin> AdmWins(SeqArgs& a)
{
    std::vector<pm::AdmWin> v; std::istringstream in(a.Has("w") ? a.kv["w"] : ""); char slash = 0, end = 0;
    for (std::string t; std::getline(in, t, ',');) { pm::AdmWin w{}; std::istringstream one(t); if (!(one >> w.pres >> slash >> w.late) || slash != '/' || one >> end) a.bad = "window '" + t + "'"; v.push_back(w); }
    return v;
}
SeqSubject AdmSubject()
{
    using pm::step::Exit; using pm::step::Move;
    struct S { pm::step::TickState s; pm::step::Breaks brk; pm::HoldExcuse hold; pm::AdmShadow sh; int64_t q = 0; int level = 0, grace = 0, wins = 0, first = -1, downs = 0, excused = 0, left = 0; uint32_t dlate = 0, dall = 0; };
    const auto s = std::make_shared<S>();
    const auto tick = [s](pm::step::TickFacts& f, pm::step::Entry entry = pm::step::Entry::Locked, bool stores = true) {
        f.brk = s->brk;
        s->q += 250; f.w.running = true; f.w.q = f.m.q = s->q; f.w.freq = f.m.freq = 1000.0; f.w.grace = s->grace; f.w.w.level = f.m.level = s->level; f.m.fullFits = f.w.fullFits;
        const pm::step::TickOut o = pm::step::TickDecide(s->s, entry, f, [stores](const pm::step::Plan&) { return stores; });
        s->s = o.s; if (o.grace >= 0) s->grace = o.grace;
        if (o.held) s->level = o.s.r.ctl.pos.level;
        return o;
    };
    SeqSubject r;
    r.name = [](const std::string&, double&) { return false; };
    r.ops["set"] = [s](SeqArgs& a) { s->level = s->s.r.ctl.pos.level = int(a.Num("level")); return std::string(); };
    r.ops["win"] = [s, tick](SeqArgs& a) {
        const bool fits = !a.Flag("nofit"), known = !a.Flag("nocost"), old = a.Flag("old"), quick = a.Flag("quick"); const double swap = a.Opt("swap", -1), over = a.Opt("over", -1), holds = a.Opt("hold", -1), screen = a.Opt("screen", -1); std::string res; int k = 0;
        for (const pm::AdmWin& w : AdmWins(a)) {
            pm::step::TickFacts f{ .m = { pm::WalkPolicy(pm::policy::Resolve("visuals")) } }; const bool open = swap >= 0 || (old && !quick);
            f.w.w.pres = f.m.pres = w.pres; f.w.w.late = f.m.late = w.late; f.w.fullFits = fits && known; f.w.scr.costKnown = known; f.w.scr.costOver = known && !fits; f.w.w.holdExcused = s->hold.Window(int64_t(holds), fits);
            f.w.swap.open = open; f.w.swap.coreMs = swap < 0 ? -1.0 : swap + 250.0 * k; f.w.swap.oldAttached = old; f.w.swap.traceOpen = quick; f.w.swap.msSinceStart = f.w.swap.msSinceHandover = over; f.m.anySwapOpen = open || quick;
            if (f.w.screenOn = screen >= 0; f.w.screenOn) { f.w.scr.qpOk = true; f.w.scr.expected = 100; f.w.scr.drawn = uint32_t(100 - screen); }
            const pm::step::TickOut o = tick(f); ++k;
            const bool down = o.exit == Exit::Judged && o.mv.kind == Move::Down;
            if (down) { ++s->downs; if (s->first < 0) s->first = s->wins; s->dlate = o.mv.late; s->dall = o.mv.pres + o.mv.late; }
            s->excused += o.exit == Exit::SwapExcuse; s->left += o.exit == Exit::Overlap; ++s->wins;
            res = down ? "down" : o.exit == Exit::Judged ? o.mv.kind == Move::None ? "keep" : "other" : o.exit == Exit::Grace ? "grace" : o.exit == Exit::HoldExcuse ? "hold"
                : o.exit == Exit::SwapExcuse ? "swap" : o.exit == Exit::SwapHold ? "swaphold" : o.exit != Exit::Overlap ? "other" : std::string_view(o.why).starts_with("left out: quick handover") ? "quick" : "overlap";
        }
        return res;
    };
    r.ops["flush"] = [s, tick](SeqArgs& a) {
        pm::step::TickFacts f{ .m = { pm::WalkPolicy(pm::policy::Resolve("visuals")) } }; f.w.fullFits = true; ++s->brk.any;
        using pm::step::Entry; tick(f, a.Flag("busy") ? Entry::Busy : a.Flag("moved") ? Entry::FactsMoved : a.Flag("idle") ? Entry::NotJudged : Entry::Locked, !a.Flag("lost"));
        if (!a.Flag("bare")) s->grace = pm::step::TakePosted(s->s.e, s->grace, pm::step::PostGrace(pm::step::kParams.graceSeek));
        return std::string();
    };
    r.ops["graph"] = [s](SeqArgs& a) {
        const std::string g = a.Word(); if (g != "reload" && g != "retire") { a.bad = "graph '" + g + "'"; return std::string(); }
        const pm::AdmNewGraph ng = pm::AdmissionNewGraph(s->level, a.Flag("fresh")); s->level = ng.level; s->s.r.ctl = pm::LadderCtlNewGraph();
        s->grace = pm::step::TakePosted(s->s.e, s->grace, pm::step::PostOf(pm::step::RuleOf(g == "reload" ? pm::step::Graph::Reload : pm::step::Graph::SwapRetire), ng.grace));
        return std::string();
    };
    r.ops["shadow"] = [s](SeqArgs& a) { static const char* const kCf[] = { "keep", "grace", "down", "lowest" }; std::string res; for (const pm::AdmWin& w : AdmWins(a)) res = kCf[int(s->sh.Window(w.pres, w.late))]; return res; };
    r.ops["seed"] = [s](SeqArgs&) { s->sh.Seed(s->s.e.hist, s->s.e.histN, s->grace, s->level); return std::string(); };
    r.ops["snew"] = [s](SeqArgs&) { s->sh.NewGraph(); return std::string(); };
    r.fields = { { "level", [s] { return double(s->level); } }, { "grace", [s] { return double(s->grace); } }, { "n", [s] { return double(s->s.e.histN); } }, { "good", [s] { return double(s->s.e.good); } },
                 { "first", [s] { return double(s->first); } }, { "downs", [s] { return double(s->downs); } }, { "excused", [s] { return double(s->excused); } }, { "left", [s] { return double(s->left); } },
                 { "dlate", [s] { return double(s->dlate); } }, { "dall", [s] { return double(s->dall); } }, { "slevel", [s] { return double(s->sh.level); } }, { "sn", [s] { return double(s->sh.n); } },
                 { "sgrace", [s] { return double(s->sh.grace); } } };
    return r;
}
std::string Times(int n, const std::string& s) { std::string o = s; while (--n > 0) o += "; " + s; return o; }
}  // namespace

LOGIC_MODULE(step_adm)
{
    // F5 (the 9bf476f retest, run 20261129-201916, flash clip, 8x at 240 Hz): the frame log in 250 ms windows up to the step down at 20:21:21.836;
    // pushcore held two pairs whole (a flash) in the window before it; full groups 22.9 of 30.7 ms. Past the log: the lasting case goes on one
    // refresh late, the short one is clean. c3: the three clean windows before a swap
    const std::string f5 = "win hold=0 w=53/0,52/0,53/0,52/0,53/0,52/0,53/0 ?keep; ", c3 = "win w=54/0,54/0,54/0 ?keep; ";
    const std::string f3 = "win nofit w=50/13,51/12,50/13 ?keep; win nofit w=51/12 ?down; want level=1 first=3 dlate=50 dall=252; ";
    const std::string seek = "; win nofit w=7/5,8/4 ?grace; win w=12/0 n=4 ?keep";
    const SeqRow rows[] = {
        { "adm", "two windows in a row over 25 % late step down, one does not", "set level=1; win nofit w=20/0,10/5 ?keep; win nofit w=10/5 ?down", "level=2 first=2" },
        { "adm", "one window over 25 % late takes a step up back while it is probed", "set level=1; flush bare; want level=0; win nofit w=10/5 ?down", "level=1 first=0" },
        { "adm", "over 12 % late over four windows steps down from full groups", "win nofit w=53/0,53/0,53/0 ?keep; win nofit w=20/30 ?down", "dlate=30 dall=209" },
        { "adm", "over 12 % late over four windows: not from a lower level", "set level=1; win nofit w=53/0,53/0,53/0,20/30 ?keep", "downs=0 n=4" },
        { "adm", "a8.late.fits: F5 (30 of 235 late in 1.00 s, 22.9 of 30.7 ms), no screen count: nothing is given up", f5 + "win hold=0 w=47/30 ?keep", "downs=0" },
        { "adm", "a8.late.over: the same windows with the cost over the budget step down", f5 + "win nofit hold=0 w=47/30 ?down", "first=7 dlate=30 dall=235" },
        { "adm", "a8.late.unmeasured: late, the cost not measured yet: nothing is given up", "win nocost w=53/0,53/0,53/0,20/30,20/30 ?keep", "downs=0" },
        { "adm", "a8.late.severe: the cost fits but the player misses 40 of 100 on screen for 2 s: one step", Times(7, "win screen=40 w=20/30 ?keep") + "; win screen=40 w=20/30 ?down", "downs=1" },
        { "adm", "a8.late.fits: late at hand-over while the player showed all", Times(12, "win nofit screen=0 w=20/30 ?keep"), "downs=0" },
        { "adm", "a8.up.share: 2 of 208 late keep the clean run", "win w=52/0,52/0,52/0,50/2,52/0,52/0 ?keep", "good=6" },
        { "adm", "a8.up.share: 12 of 208 late end it", "win w=52/0,52/0,52/0,40/12 ?keep", "good=0" },
        { "adm", "F5: late frames only in the hold's window and the next: no step down", f5 + "win hold=2 w=47/30 ?hold; win hold=2 w=49/28 ?hold; win hold=2 w=53/0 n=8 ?keep", "downs=0" },
        { "adm", "F5: a stall past those two windows steps down (the excuse is bounded)", f5 + "win hold=2 w=47/30 ?hold; win hold=2 w=49/28 ?hold; win nofit hold=2 w=50/50 ?down", "first=9" },
        { "adm", "F5: the measured cost does not fit: the same windows count", f5 + "win nofit hold=2 w=47/30 ?down", "first=7" },
        { "adm", "hold excuse: no count, the first count (a baseline) and a new graph's smaller count excuse nothing", "win w=50/5 n=2 ?keep; win hold=5 w=50/5 ?keep; win hold=5 w=50/5 ?keep; win hold=1 w=50/5 ?keep; win hold=1 w=50/5 ?keep", "n=4" },
        { "adm", "hold excuse: the hold's window and the next, never a third", "win hold=0 w=50/5 ?keep; win hold=1 w=50/5 ?hold; win hold=1 w=50/5 ?hold; win hold=1 w=50/5 ?keep", "n=2" },
        // F3 (W11 run 20261130-235759): the old graph's last second (50 of 252 late), then clean windows; measured 1.4-1.6 s at the 2X midpoints
        { "adm", "a8.count.clean60: F3: 2X stays 2X however long it runs clean; the next seek takes it back", f3 + "win w=60/0 n=2; win w=60/0 n=240 ?keep; want level=1; flush", "level=0 downs=1" },
        { "adm", "lad2.break: a seek while the core lock is busy: the next window brings the count back", "set level=1; flush bare busy; want level=1; win w=12/0", "level=0" },
        { "adm", "lad2.break: a seek while the graph's facts move", "set level=1; flush bare moved; want level=1; win w=12/0", "level=0" },
        { "adm", "lad2.break: a pause while nothing is judged (one multiplier, a reload)", "set level=2; flush bare idle; want level=2; win w=12/0", "level=0" },
        { "adm", "lad2.break: a new graph came in between: the seek is not lost with the store", "set level=1; flush bare lost; want level=1; win w=12/0", "level=0" },
        { "adm", "lad2.break: one seek brings the count back once", "set level=1; flush bare busy; win w=12/0; want level=0; set level=1; win w=12/0 n=8 ?keep", "level=1" },
        { "adm", "a8.count.newgraph: F3: a reload's new graph keeps the 2X: two grace windows, no history", f3 + "win w=60/0 n=3; want n=1 good=1; graph reload; want level=1 grace=2 n=0 good=0; win w=60/0 n=2 ?grace; win w=60/0 n=10 ?keep", "level=1 downs=1" },
        { "adm", "a8.count.newgraph: the next film's, or the user's own change: full groups", f3 + "graph reload fresh", "level=0 grace=2 n=0" },
        // P278 / P289: lateness while a swap's new graph is created beside the playing one. P726 / P729: an open swap holds every window under 3500 ms
        { "adm", "swap excuse: mild late windows while the swap opens, cost fits: left out", c3 + "win swap=250 w=50/10,50/10,50/10,50/10 ?swap", "excused=4 downs=0" },
        { "adm", "swap: a severe window is no excuse, the open swap holds it; past 3500 ms it steps down at once", c3 + "win swap=250 w=20/30 ?swaphold; win nofit swap=3500 w=20/30 ?down", "excused=0 downs=1" },
        { "adm", "swap: the cost does not fit: no excuse, the open swap holds; past 3500 ms the normal rules", c3 + "win nofit swap=250 w=50/10 n=4 ?swaphold; win nofit swap=3500 w=50/10,50/10 ?keep; win nofit swap=4000 w=50/10 ?down", "excused=0 dlate=30" },
        { "adm", "swap: none open, the same mild windows step down", c3 + "win nofit w=50/10,50/10 ?keep; win nofit w=50/10 ?down", "first=5 dlate=30 dall=234" },
        { "adm", "swap: past 3500 ms the same mild windows step down", c3 + "win nofit swap=3501 w=50/10,50/10 ?keep; win nofit swap=4001 w=50/10 ?down", "first=5 excused=0" },
        { "adm", "swap excuse: up to 3500 ms after the swap's start, not at 3501; a clean window is none", "win swap=2864 w=50/10 ?swap; win swap=3500 w=50/10 ?swap; win swap=3501 w=50/10 ?keep; win swap=250 w=54/0 ?swaphold", "excused=2" },
        // P274 run B (10x at 24 fps, 03:34:36.105): full groups 30.3 of 38.4 ms
        { "adm", "P274 B: 33 of 248 late in 1.00 s during the swap: left out", c3 + "win swap=240 w=53/33 ?swap", "downs=0" },
        { "adm", "a8.late.fits: P274 B with no swap (33 of 248 late, 30.3 of 38.4 ms): nothing is given up", c3 + "win w=53/33 ?keep", "downs=0" },
        // P289 (P285 runs 1 and 6): the old graph's last frames against the new graph's level
        { "adm", "overlap: P285 run 1, 46 ms after the handover, no cost, 34 of 245 late: left out (the old rules step down)", "win w=55/0,55/0,54/1 ?keep; seed; shadow w=47/33 ?down; win nofit old swap=1862 over=46 w=47/33 ?overlap", "downs=0 left=1" },
        { "adm", "overlap: mild or severe alike", "win old over=46 w=20/30 ?overlap; win old over=46 w=50/10 ?overlap", "left=2 n=0" },
        { "adm", "overlap (P302): left out up to 3500 ms after the handover (or no time known), judged past it", "win old swap=5000 over=3499 w=50/5 ?overlap; win old swap=5000 w=50/5 ?overlap; win old swap=5000 over=3500 w=50/5 ?keep; win old quick over=9000 w=50/5 ?keep", "left=2" },
        { "adm", "overlap: P285 run 6, 18 ms after the quick handover, no cost: left out", "win nofit old quick over=18 w=53/54 ?quick", "left=1 downs=0" },
        { "adm", "overlap: a whole swap: 3 excused, 1 left out, full groups throughout (the old rules step down)",
          "seed; win swap=250 w=54/0 ?swaphold; win swap=1000 w=50/10,50/10,50/10 ?swap; win old swap=1880 over=100 w=53/54 ?overlap; graph retire; win w=50/10 ?grace; shadow w=54/0,50/10,50/10 ?keep; shadow w=50/10 ?down", "downs=0 level=0 excused=3 left=1" },
        // 20 seeks in a 3x stream (6 pairs a window): the cold groups and the queue behind them make 5 and 4 of 12 late
        { "adm", "seek storm: the cold groups' late windows after a seek step nothing down", Times(20, "flush" + seek), "downs=0" },
        { "adm", "a8.bar: without the seek's grace, cost over: the count that came back and failed stays out (3 steps, not 20)", Times(20, "flush bare; win nofit w=7/5,8/4; win nofit w=12/0 n=4"), "downs=3 level=2" },
        // P282: the swap trace's old rules; P281 run 5: two windows lost to the busy lock
        { "adm", "swap trace: the old rules step down where the real ones do", "shadow w=54/0,54/0,54/0,50/10,50/10 ?keep; shadow w=50/10 ?down", "slevel=1 sn=0 sgrace=2" },
        { "adm", "swap trace: run 5 with no window lost steps down at 35 of 89", "shadow w=54/0,52/52 ?keep; shadow w=54/35 ?down", "slevel=1" },
        { "adm", "swap trace: run 5 with two windows lost keeps full groups", "shadow w=54/0,55/29 ?keep", "slevel=0" },
        { "adm", "swap trace: the retire keeps the level; a mild grace window is left out", "set level=1; win w=54/0,54/0 ?keep; seed; want slevel=1 sn=2; snew; shadow w=50/10 ?grace", "slevel=1 sgrace=1 sn=0" },
    };
    SeqRows(lt_counts_, "step adm", { { "adm", AdmSubject } }, rows, __FILE__, __LINE__);
    CHECK(RunSeq({ { "adm", AdmSubject } }, { "adm", "planted", "win w=50-5", "" }) == "step 1 (win): window '50-5'");

    // P492: the level sent for the ladder's wanted level: 3 only with the fast model loaded (else 0: skipped), 0..2 as wanted, the rest clamped
    const struct { int wanted; bool fast; int sent; } levels[] = { { 3, true, 3 }, { 3, false, 0 }, { 0, true, 0 }, { 1, true, 1 }, { 2, true, 2 }, { 0, false, 0 }, { 1, false, 1 }, { 2, false, 2 }, { -1, true, 0 }, { 7, true, 2 }, { 7, false, 2 } };
    for (const auto& w : levels) CHECK_EQ(pm::LadderLevelSent(w.wanted, w.fast), w.sent);
    // P351: the busy lock's swap excuse: a live swap before its handover and locked costs at most 1 s old, then the excuse's own rules. Run r5-02
    using P = pm::BusySwapPath;
    const struct { const char* id; bool open, handed; double ms, age, full; uint64_t pres, late; P want; } busy[] = {
        { "live, costs 759 ms old, fitting", true, false, 111, 759, 21.6, 52, 10, P::Excused }, { "costs exactly 1 s old", true, false, 865, 1000, 21.6, 51, 38, P::Excused },
        { "costs over 1 s old", true, false, 111, 1001, 21.6, 52, 10, P::CostsStale }, { "costs never read", true, false, 111, -1, 21.6, 52, 10, P::CostsStale },
        { "no cost measured", true, false, 111, 500, -1, 52, 10, P::CostsStale }, { "no swap, no start", false, false, -1, 500, 21.6, 52, 10, P::NoLiveSwap },
        { "no swap", false, false, 111, 500, 21.6, 52, 10, P::NoLiveSwap }, { "handed over (as the quick start)", true, true, 111, 500, 21.6, 52, 10, P::NoLiveSwap },
        { "cost over the budget", true, false, 111, 500, 31.0, 52, 10, P::NotExcused }, { "severe", true, false, 111, 500, 21.6, 5, 40, P::NotExcused },
        { "past 3.5 s", true, false, 3501, 500, 21.6, 52, 10, P::NotExcused }, { "a clean window", true, false, 111, 500, 21.6, 52, 0, P::NotExcused },
    };
    for (const auto& w : busy) { const bool ok = pm::BusyLockSwapExcuse(w.open, w.handed, w.ms, w.age, w.full, 30.7, w.pres, w.late) == w.want; if (!ok) std::printf("  step adm: busy lock: %s\n", w.id); CHECK(ok); }
    // P282 / P289: the level at a swap's handover and at the quick graph's retire, with one line when it moved (admission off: as it was)
    const struct { bool quick, on; int was, level; const char* line; bool kept = false; } changes[] = {
        { false, true, 0, 0, "" }, { false, true, 1, 0, "the new graph starts at full groups at handover (the old graph ran 2X midpoints only)" },
        { false, true, 2, 0, "the new graph starts at full groups at handover (the old graph ran no generated frames)" }, { false, false, 1, -1, "" },
        { false, true, 1, 1, "", true }, { false, true, 2, 2, "", true },   // a8.count.newgraph: inside a film
        { true, true, 0, 0, "" }, { true, true, 1, 0, "the full graph starts at full groups at the quick graph's retire (the quick graph's windows had stepped down to 2X midpoints only)" },
        { true, true, 2, 0, "the full graph starts at full groups at the quick graph's retire (the quick graph's windows had stepped down to no generated frames)" }, { true, false, 1, 1, "" },
    };
    for (const auto& w : changes) {
        const pm::AdmHandover h = pm::AdmissionAtHandover(w.on, w.was, !w.kept); const pm::AdmQuickRetire r = pm::AdmissionAtQuickRetire(w.on, w.was); const std::string want = *w.line ? std::string("FG admission: ") + w.line : "";
        const char* const line = w.quick ? r.line : h.line;
        const bool ok = (w.quick ? r.level : h.submitLevel) == w.level && (w.quick ? r.changed : h.changed) == !want.empty() && (line ? line : "") == want && (!w.quick || r.reset == w.on);
        if (!ok) std::printf("  step adm: graph change: quick %d on %d was %d\n", w.quick, w.on, w.was);
        CHECK(ok);
    }
    // P282: the trace's span (the swap open, 2 s past its end, 24 lines), its verdict words and its line
    CHECK(pm::SwapTraceSpan(true, -1) && pm::SwapTraceSpan(false, 0) && pm::SwapTraceSpan(false, 2000) && !pm::SwapTraceSpan(false, 2001) && !pm::SwapTraceSpan(false, -1) && pm::kSwapTraceLines == 24 && pm::TrueLateShare(0, 0, 0) < 0);
    CHECK_EQ(pm::SwapTraceLine({ 846.0, "before handover", "skipped", 53, 35, 1, 0, 2, false, pm::AdmCfText(pm::AdmCf::Keep, 0), pm::AdmCfText(pm::AdmCf::StepDown, 1) }) + "|" + pm::AdmCfText(pm::AdmCf::StepDown, 2) + "|" + pm::AdmCfText(pm::AdmCf::Keep, 1),
        std::string("FG admission trace: +846 ms before handover: skipped; 53 delivered, 35 late (1 dropped): 39.8 % as the rules count (late of delivered + late), true late share 64.8 % (35 of 54); level 0, grace 2 left; "
                    "swap excuse no; old rules as built: keep (full groups); as designed: step down to 2X|step down to no generated frames|keep (2X)"));
}
