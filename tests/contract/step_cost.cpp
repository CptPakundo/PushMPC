// step_cost: the per-frame-cost rung of the FG ladder (the cheaper upscaler step: its ask, landing, give-up, way back) as sequences on the product's
// own step, rung 2 (the fast FG model) under the tester's late-load knob, and the ladder's pure rules on tables.
#include "logic_test.h"
#include "step_seq.h"
#include "logic/auto/step/admission.h"
#include "logic/auto/step/move.h"
#include <algorithm>
#include <atomic>
#include <map>
#include <memory>
#include <string>
#include <vector>

// cost: the delivery tick's ladder half in the host's order (AdmissionTick, LadderStore, NewGraph, LadderEpochOnly): one word, one memory, one answer
// word of Auto. Epoch 20 at the start, applied 2x. An op starts at the word the last tick left.
// Numbers: P S the ask's 10 s and 30 s, R the retry's 30 s, H the swap hold's 3.5 s, A the code of the anime upscaler's step (behind the frames).
// set ask= taken= ms= level= cap= k= [pend rung2 half hpend hdead dead lowerdead retrips= halfup=]: the ctl anew, stored. judged wins= good= grace=: the window evidence
// with 8 windows missing on screen. answer [same] [applied] [held] [code=] [ep=]: Auto's answer, under the word's ask on the word's epoch unless named.
// graph [keep] [level=]: a new graph, the ask kept or not. live: a live landing (the epoch only). source: the source changed. swap <on|off>.
// tick [dt=]: LadderTickTop, then the store -> landed gaveup withdrawn held wait idle. down [back] [fast] [severe] [open=] [half=] [code=]: a bad window's
// step, severe with the swap open for so long -> ask held withdrawn step. up [fast] [fits] [half=]: a long clean run's step -> lower step none. break [fits]: a seek or a pause, fits = the plan without the cap has room -> step none. All: lost = a new graph came in between. Fields beside the ctl's:
// wask wcap epoch (the word's) sent (the level the submits send, fast model loaded) gaps (SentWord, since the last set) reset publish (the last tick's) holds (ends
// that wait for Auto) wins good grace missing (the evidence)
namespace {
const pm::WalkPolicy kVisuals{ pm::policy::Resolve("visuals") };
// the host's atomic word, every value it takes looked at: gaps = values that would send a full group on the normal model
struct SentWord {
    uint64_t v = pm::LadderPack({ 20, {}, 0 }); int gaps = 0;
    uint64_t load() const { return v; }
    bool compare_exchange_strong(uint64_t& was, uint64_t now)
    {
        if (v != was) { was = v; return false; }
        v = now; gaps += pm::LadderSentWord(now, true) == 0; return true;
    }
    bool compare_exchange_weak(uint64_t& was, uint64_t now) { return compare_exchange_strong(was, now); }
};
SeqSubject CostSubject()
{
    using pm::step::Move;
    struct S {
        pm::step::Rungs r; pm::step::Evidence e; pm::step::Pace p; pm::LadderCostMem mem; pm::LadderTickTopOut o;
        SentWord word; std::atomic<uint64_t> answer{ 0 }; std::atomic<uint32_t> mark{ 0 };
        uint64_t seen = word.v; bool raised = false, source = false, swap = false; int k = 2, grace = 0, holds = 0; int64_t q = 1000000;
    };
    const auto s = std::make_shared<S>();
    const auto store = [s](const pm::LadderCtl& c) {
        if (pm::LadderCostFreshAsk(c, s->mem)) s->answer = 0;
        if (!pm::LadderWordStore(s->word, s->seen, c.pos, c.cap, c.costAsk, c.costPending)) return false;
        s->r.ctl = c; s->mem = pm::LadderCostMemOf(c, s->mem, pm::LadderUnpack(s->seen).epoch);
        return true;
    };
    const auto take = [s, store](const pm::step::Plan& m) {
        if (!store(m.ctl)) return false;
        if (const int g = pm::step::Commit(s->e, s->p, s->r, m, s->q, 1000.0).grace; g >= 0) s->grace = g;
        return true;
    };
    const auto facts = [s] {
        pm::step::MoveFacts f{ kVisuals }; f.q = s->q; f.freq = 1000.0; f.level = s->r.ctl.pos.level; f.rung2On = s->r.ctl.pos.rung2On; f.halfFor = f.graphK = s->k; f.anySwapOpen = s->swap;
        return f;
    };
    SeqSubject r;
    r.name = [](const std::string& n, double& v) {
        static const std::map<std::string, double> k{ { "P", pm::kCostPendingMaxMs }, { "S", pm::kCostSwapMaxMs }, { "R", pm::kCostLowerRetryMs }, { "H", pm::kSwapHoldMaxMs },
                                                      { "A", double(pm::LadderCode(pm::policy::OrderOf(kVisuals.v), "upscale.anime:off")) } };
        const auto f = k.find(n); if (f != k.end()) v = f->second;
        return f != k.end();
    };
    r.ops["set"] = [s, store](SeqArgs& a) {
        pm::LadderCtl c; s->k = int(a.Opt("k", s->k)); c.pos = { int(a.Opt("level", 0)), a.Flag("rung2"), a.Flag("half") }; c.cap = int(a.Opt("cap", 0)); c.pending = a.Flag("hpend"); c.halfDead = a.Flag("hdead");
        c.costAsk = int(a.Opt("ask", 0)); c.costTaken = int(a.Opt("taken", 0)); c.costPending = a.Flag("pend"); c.costPendingMs = a.Opt("ms", 0); c.costDead = a.Flag("dead"); c.lowerDead = a.Flag("lowerdead");
        c.halfRetrips = int(a.Opt("retrips", 0)); c.msSinceHalfUp = a.Opt("halfup", -1);
        s->mem = {}; store(c); s->word.gaps = 0; return std::string();
    };
    r.ops["judged"] = [s](SeqArgs& a) {
        s->e.histN = int(a.Num("wins")); s->e.good = int(a.Num("good")); s->grace = int(a.Num("grace"));
        pm::ScrWin w; w.expected = 100; w.qpOk = true; for (int i = 0; i < pm::kScrWins; ++i) s->e.scr.Push(w);
        return std::string();
    };
    r.ops["answer"] = [s](SeqArgs& a) {
        const pm::LadderWord w = pm::LadderUnpack(s->word.v); const bool same = a.Flag("same"), applied = a.Flag("applied"), held = a.Flag("held");
        s->answer = pm::LadderCostSeenPack({ uint32_t(w.epoch + int(a.Opt("ep", 0))), int(a.Opt("code", w.costAsk)), same, applied, held }); return std::string();
    };
    r.ops["graph"] = [s](SeqArgs& a) { s->raised = true; pm::LadderWordNewGraph(s->word, int(a.Opt("level", -1)), a.Flag("keep")); return std::string(); };
    r.ops["live"] = [s](SeqArgs&) { pm::LadderWordEpochOnly(s->word, s->mark); return std::string(); };
    r.ops["source"] = [s](SeqArgs&) { s->source = true; return std::string(); };
    r.ops["swap"] = [s](SeqArgs& a) { const std::string w = a.Word(); s->swap = w == "on"; if (!s->swap && w != "off") a.bad = "swap '" + w + "'"; return std::string(); };
    r.ops["tick"] = [s, store](SeqArgs& a) {
        const double dt = a.Opt("dt", 250); const uint64_t now = s->word.v; s->q += int64_t(dt);
        s->o = pm::LadderTickTop(s->r.ctl, kVisuals, s->mem, s->raised, s->seen, now, s->mark, s->source, pm::LadderCostSeenUnpack(s->answer), s->swap, s->k, dt);
        s->raised = s->source = false; s->seen = now; s->mem = s->o.mem; s->r.ctl = s->o.was;
        if (s->o.publish) store(s->o.nc); else { s->r.ctl = s->o.nc; s->mem = pm::LadderCostMemOf(s->r.ctl, s->mem, pm::LadderUnpack(now).epoch); }
        const pm::LadderCostEnd& end = s->o.costEnd; s->holds += pm::LadderCostEndHolds(end);
        if (end.landed && !s->o.costSame) { pm::step::Plan m; m.kind = Move::CostLanded; m.ctl = s->r.ctl; m.graceWas = s->grace; s->grace = pm::step::Commit(s->e, s->p, s->r, m, s->q, 1000.0).grace; }
        return std::string(end.landed ? "landed" : end.gaveUp ? "gaveup" : end.withdrawn ? "withdrawn" : s->r.ctl.costHeld ? "held" : s->r.ctl.costPending ? "wait" : "idle");
    };
    r.ops["down"] = [s, take, facts](SeqArgs& a) {
        pm::step::MoveFacts f = facts(); f.fast = a.Flag("fast"); f.halfPub = int(a.Opt("half", 0)); f.costNext = int(a.Opt("code", 0)); const bool back = a.Flag("back"), severe = a.Flag("severe");
        const pm::step::Plan m = pm::step::PlanDown(s->e, s->r, f, back, pm::LadderCostHoldReleased(s->r.ctl.costPending, s->swap, a.Opt("open", -1), severe));
        if (m.kind != Move::Held && !take(m)) return std::string("lost");
        return std::string(m.kind == Move::Held ? "held" : m.kind == Move::CostAsk ? "ask" : m.kind == Move::Withdrawn ? "withdrawn" : "step");
    };
    r.ops["up"] = [s, take, facts](SeqArgs& a) {
        pm::step::Evidence clean; clean.good = 100000; pm::step::MoveFacts f = facts(); f.fast = a.Flag("fast"); f.halfPub = int(a.Opt("half", 0));
        const pm::step::Plan m = pm::step::PlanUp(clean, {}, s->r, f);
        if (m.kind != Move::None && !take(m)) return std::string("lost");
        return std::string(m.kind == Move::None ? "none" : m.kind == Move::AskLowered ? "lower" : "step");
    };
    r.ops["break"] = [s, take, facts](SeqArgs& a) {
        pm::step::MoveFacts f = facts(); f.liftFits = a.Flag("fits");
        const pm::step::Plan m = pm::step::PlanFlush(s->e, {}, s->r, f);
        return std::string(m.kind == Move::None ? "none" : take(m) ? "step" : "lost");
    };
    const auto ctl = [s, &r](const char* n, auto get) { r.fields[n] = [s, get] { return double(get(s->r.ctl)); }; };
    ctl("ask", [](auto& c) { return c.costAsk; }); ctl("taken", [](auto& c) { return c.costTaken; }); ctl("pend", [](auto& c) { return c.costPending; }); ctl("ms", [](auto& c) { return c.costPendingMs; });
    ctl("dead", [](auto& c) { return c.costDead; }); ctl("dfails", [](auto& c) { return c.deadFails; }); ctl("dretry", [](auto& c) { return c.deadRetryMs; });
    ctl("lowerdead", [](auto& c) { return c.lowerDead; }); ctl("lfails", [](auto& c) { return c.lowerFails; }); ctl("lretry", [](auto& c) { return c.lowerRetryMs; });
    ctl("level", [](auto& c) { return c.pos.level; }); ctl("rung2", [](auto& c) { return c.pos.rung2On; }); ctl("half", [](auto& c) { return c.pos.halfOn; }); ctl("cap", [](auto& c) { return c.cap; });
    ctl("retrips", [](auto& c) { return c.halfRetrips; }); ctl("halfup", [](auto& c) { return c.msSinceHalfUp; });
    ctl("hdead", [](auto& c) { return c.halfDead; }); ctl("lowerok", [](auto& c) { return pm::LadderCostLowerOk(c, kVisuals); });
    r.fields["wcap"] = [s] { return double(pm::LadderUnpack(s->word.v).cap); };
    r.fields["wask"] = [s] { return double(pm::LadderUnpack(s->word.v).costAsk); }; r.fields["epoch"] = [s] { return double(pm::LadderUnpack(s->word.v).epoch); };
    r.fields["reset"] = [s] { return double(s->o.reset); }; r.fields["publish"] = [s] { return double(s->o.publish); }; r.fields["holds"] = [s] { return double(s->holds); };
    r.fields["wins"] = [s] { return double(s->e.histN); }; r.fields["good"] = [s] { return double(s->e.good); }; r.fields["grace"] = [s] { return double(s->grace); };
    r.fields["sent"] = [s] { return double(pm::LadderSentWord(s->word.v, true)); }; r.fields["gaps"] = [s] { return double(s->word.gaps); };
    r.fields["missing"] = [s] { return double(s->e.scr.Catastrophic()); };
    return r;
}
// load: rung 2 (the fast FG model) and the late-load knob, one admission tick (TickDecide) per 250 ms window, no renderer counts (the delivery counts
// decide), full groups fit, a store that holds. A window has 52 generated frames, gen1 at 2X, none at level 2. set [rung2] [nofast] [gen1=] [knob=<the
// tester's string>]. win [late=] [break]: so many of them late (their cost over the budget), raised by the knob as the host raises it; break = a seek first. Fields, times in s, -1 = never: sent (the level the
// submits send, 3 = fast model) rung2t level1t level2t (first window there) left1 (2X left) lastt (last window not on full groups of the normal model)
// returns rett (from the fast model to the normal one, the first) close (the most that follow one within 30 s, from the first on) clean (the fewest
// clean windows before one) direct (steps from the normal model straight to 2X)
SeqSubject LoadSubject()
{
    struct S {
        pm::step::TickState t; pm::LateLoadCfg knob; std::vector<int> sent; std::vector<double> back; bool fast = true, probe = false; int grace = pm::step::kParams.graceStart, clean = 0, least = 9999; uint64_t gen1 = 7;
        double First(int level) const { for (size_t i = 0; i < sent.size(); ++i) if (sent[i] == level) return i * 0.25; return -1; }
    };
    const auto s = std::make_shared<S>();
    SeqSubject r;
    r.name = [](const std::string& n, double& v) { v = pm::kRung2UpCleanWins; return n == "C"; };
    r.ops["set"] = [s](SeqArgs& a) {
        s->t.r.ctl.pos.rung2On = a.Flag("rung2"); s->fast = !a.Flag("nofast"); s->gen1 = uint64_t(a.Opt("gen1", 7));
        if (a.kv.count("knob")) { a.read["knob"] = true; s->knob = pm::LateLoadFromEnv(a.kv["knob"].c_str()); if (!s->knob.on) a.bad = "knob '" + a.kv["knob"] + "'"; }
        return std::string();
    };
    r.ops["win"] = [s](SeqArgs& a) {
        const pm::LadderPos pos = s->t.r.ctl.pos; const double ms = 250.0 * double(s->sent.size()); pm::step::TickFacts f{ .m = { kVisuals } };
        const uint64_t gen = pos.level == 0 ? 52 : pos.level == 1 ? s->gen1 : 0, real = std::min(gen, uint64_t(a.Opt("late", 0))), late = pm::TestLateInject(real, gen, ms, s->knob, pos.rung2On);
        f.brk.any = s->t.brk.any + a.Flag("break"); f.w.scr.costKnown = true; f.w.scr.costOver = real > 0;
        f.w.q = f.m.q = int64_t(ms); f.w.freq = f.m.freq = 1000.0; f.w.grace = s->grace; f.w.w.level = f.m.level = pos.level; f.m.rung2On = pos.rung2On; f.m.fast = s->fast;
        f.w.w.pres = f.m.pres = gen - late; f.w.w.late = f.m.late = late; f.w.fullFits = f.m.fullFits = true; f.w.lateLoadHit = late != real;
        const pm::step::TickOut o = pm::step::TickDecide(s->t, pm::step::Entry::Locked, f, [](const pm::step::Plan&) { return true; });
        s->t = o.s; if (o.grace >= 0) s->grace = o.grace;
        const pm::LadderPos now = s->t.r.ctl.pos; s->clean = late ? 0 : s->clean + 1;
        s->sent.push_back(pm::LadderLevelSent(pm::LadderWanted(now.level, now.rung2On), s->fast));
        if (pos.rung2On && s->sent.back() == 0) { s->back.push_back(ms / 1000.0); s->least = std::min(s->least, s->clean); }
        return std::to_string(s->sent.back());
    };
    r.fields = { { "sent", [s] { return double(s->sent.back()); } }, { "rung2t", [s] { return s->First(3); } }, { "level1t", [s] { return s->First(1); } }, { "level2t", [s] { return s->First(2); } },
                 { "left1", [s] { for (size_t i = 1; i < s->sent.size(); ++i) if (s->sent[i - 1] == 1 && s->sent[i] != 1) return i * 0.25; return -1.0; } },
                 { "lastt", [s] { for (size_t i = s->sent.size(); i-- > 0;) if (s->sent[i]) return i * 0.25; return -1.0; } },
                 { "returns", [s] { return double(s->back.size()); } }, { "rett", [s] { return s->back.empty() ? -1.0 : s->back[0]; } }, { "clean", [s] { return double(s->least); } },
                 { "close", [s] { int most = 0; for (size_t i = 1; i < s->back.size(); ++i) { int n = 0; for (size_t j = i; j < s->back.size(); ++j) n += s->back[j] - s->back[i] < 30; most = std::max(most, n); } return double(most); } },
                 { "direct", [s] { int n = 0; for (size_t i = 1; i < s->sent.size(); ++i) n += s->sent[i - 1] == 0 && s->sent[i] == 1; return double(n); } } };
    return r;
}
const SeqSubjects kSubjects = { { "cost", CostSubject }, { "load", LoadSubject } };
pm::RungAvail Offer(int taken, bool dead, int code) { pm::LadderCtl c; c.costTaken = taken; c.costDead = dead; return pm::LadderAvailLive(c, kVisuals, false, 0, 8, 8, code); }
int Reset(const pm::LiveApplyReset& r) { return r.newGraph * 8 + r.epochOnly * 4 + r.clearHist * 2 + r.routeHold; }
}  // namespace

LOGIC_MODULE(step_cost)
{
    const std::string ask4 = "set ask=4 pend ms=500", low = "set ask=3 taken=3; up ?lower", lowFail = low + "; tick dt=P ?gaveup", on2 = "set ask=2 taken=2; down code=3 ?ask; tick dt=P ?gaveup",
        held = low + "; answer same held; tick n=80 ?held", land = "graph keep; answer same; tick ?landed", full = "set ask=3 taken=3";
    const SeqRow rows[] = {
        // P683, P690, P694, P699, P721, P733: the ask through Auto's answer, the landing, the new graph
        { "cost", "no answer: the ask waits, nothing is published again", ask4 + "; tick ?wait", "ask=4 ms=750 reset=0 publish=0 wask=4" },
        { "cost", "a new graph keeps the pending ask, its time and the graph it was made on", ask4 + "; graph keep; tick ?wait; want ask=4 ms=750 reset=1 publish=0 wask=4 epoch=21; answer same; tick ?landed", "taken=4" },
        { "cost", "a new graph whose word lost the ask gets it again", ask4 + "; graph; want wask=0; tick ?wait", "ask=4 publish=1 wask=4" },
        { "cost", "same under the ask on a later graph lands it", ask4 + "; " + land, "ask=4 taken=4 dead=0 reset=1 publish=1" },
        { "cost", "an answer of the ask's own graph lands nothing after the new graph", ask4 + "; graph keep; answer same ep=-1; tick ?wait", "pend=1 dead=0 taken=0" },
        { "cost", "an answer under another code lands nothing", ask4 + "; graph keep; answer same code=2; tick ?wait", "pend=1 dead=0" },
        { "cost", "a live landing moves the epoch only: rung 2 and the dead half stay", ask4 + " rung2 hdead; live; answer same; tick ?landed", "taken=4 reset=0 rung2=1 hdead=1 epoch=21" },
        { "cost", "a live landing with an old answer waits", ask4 + "; live; answer same ep=-1; tick ?wait", "reset=0 pend=1" },
        { "cost", "a real new graph ends rung 2, the cap and the dead half", ask4 + " rung2 half cap=4 hdead; graph keep; tick ?wait", "reset=1 rung2=0 half=0 cap=0 hdead=0" },
        { "cost", "two epoch moves since the last tick are a new graph", ask4 + " hdead; live; live; tick ?wait", "reset=1 hdead=0" },
        { "cost", "same on the ask's graph: nothing cheaper, the ask gives up", ask4 + "; answer same; tick ?gaveup", "dead=1 dfails=1 ask=0 taken=0 publish=1 wask=0 holds=1" },
        { "cost", "same on the ask's graph with a swap open waits", ask4 + "; answer same; swap on; tick ?wait", "pend=1 dead=0" },
        { "cost", "no swap: the ask gives up at 10 s", "set ask=4 pend ms=P-250; tick dt=249 ?wait; tick dt=1 ?gaveup", "dead=1 ask=0 publish=1" },
        { "cost", "a swap open: the ask gives up at 30 s", "swap on; set ask=4 pend ms=S-250; tick dt=249 ?wait; tick dt=1 ?gaveup", "dead=1 ask=0" },
        { "cost", "applied under the ask: its rebuild has the 30 s", "set ask=3 pend; answer applied; tick n=80 ?wait", "pend=1 dead=0" },
        { "cost", "seen but neither same nor applied: 10 s", "set ask=3 pend; answer; tick n=39 ?wait; tick ?gaveup", "dead=1" },
        { "cost", "the landed code stays the cap and is not asked again", ask4 + "; " + land + "; tick ?idle; want ask=4 taken=4 publish=0; down code=4 ?step", "level=1 ask=4 pend=0" },
        { "cost", "a source change clears the ask", ask4 + "; source; tick ?idle", "ask=0 pend=0 publish=1 wask=0" },
        { "cost", "a source change clears the ask though Auto's answer landed it", ask4 + "; graph keep; answer same; source; tick ?idle", "ask=0 taken=0 pend=0 publish=1 wask=0" },
        { "cost", "a source change clears an ask the new graph kept", ask4 + "; graph keep; source; tick ?idle", "ask=0 publish=1 wask=0" },
        { "cost", "a fresh ask forgets an older answer", "answer same code=3 ep=1; down code=3 ?ask; live; tick ?wait", "pend=1 ask=3 epoch=21" },
        // P629, CAD-20..22: the half's way back, its return count and the time since it was left
        { "cost", "the half's return count and its time run on over a new graph", "set retrips=1 halfup=5000; graph keep; tick", "reset=1 retrips=1 halfup=5250" },
        { "cost", "a source change clears both", "set retrips=1 halfup=5000; graph keep; source; tick", "reset=1 retrips=0 halfup=-1" },
        { "cost", "a8.count.seek: the half goes at a break where the plan without its cap fits, never in a clean run", "set k=8 half cap=4; up ?none; break fits ?step", "half=0 cap=0 halfup=0" },
        { "cost", "without that fit the half stays", "set k=8 half cap=4; break ?none", "half=1 cap=4" },
        { "cost", "from 2X with the cap held and no fit: the half, the return count stays", "set level=1 k=8 cap=4 retrips=1 halfup=60000; break ?step", "level=0 half=1 cap=4 retrips=1" },
        // a step the list names behind the frames is still out: its way back stays open at every level, and it holds a seek up only where it can be asked
        { "cost", "lad2.stuck: full groups with the anime step still out: it is asked back", "set ask=A taken=A; want lowerok=1; up ?lower", "ask=A-1 pend=1" },
        { "cost", "lad2.stuck: 2X with the anime step still out: a seek brings the frames back", "set level=1 ask=A taken=A; break ?step", "level=0" },
        { "cost", "no made pictures and the anime step out: it comes back first, then a seek brings the frames", "set level=2 ask=A taken=A; break ?none; up ?lower; graph keep level=2; answer same; tick ?landed; break ?step", "level=0" },
        { "cost", "lad2.anew: no made pictures and the anime step out, the user's own change: all of it back; a later step down comes back at a seek",
          "set level=2 ask=A taken=A; source; graph level=0; tick ?idle; want level=0 ask=0 taken=0 wask=0; down ?step; want level=1; break ?step", "level=0" },
        { "cost", "lad2.stuck: its way back failed just now: the seek brings the frames back", "set level=2 ask=A taken=A lowerdead; break ?step", "level=0" },
        // P707, P713: a landing that built a graph is judged on fresh windows
        { "cost", "the landing clears the windows and the screen's, two windows of grace", ask4 + "; judged wins=3 good=5 grace=0; " + land, "wins=0 good=0 grace=2 missing=0" },
        { "cost", "the landing keeps a longer grace", ask4 + "; judged wins=3 good=5 grace=8; " + land, "grace=8" },
        // P756, P764, P773, P787, P795: one code back at a time
        { "cost", "at full with a landed code it may be lowered", full, "lowerok=1" },
        { "cost", "lowered not at the half", full + " half", "lowerok=0" },
        { "cost", "lowered not under the half's cap", full + " cap=4", "lowerok=0" },
        { "cost", "lowered not at 2X", full + " level=1", "lowerok=0" },
        { "cost", "lowered not on the fast model", full + " rung2", "lowerok=0" },
        { "cost", "lowered not while the half is pending", full + " hpend", "lowerok=0" },
        { "cost", "lowered not while an ask is pending", full + " pend", "lowerok=0" },
        { "cost", "lowered not while the ask is dead", full + " dead", "lowerok=0" },
        { "cost", "lowered not while a failed lowering waits", full + " lowerdead", "lowerok=0" },
        { "cost", "nothing landed, nothing to lower", "set", "lowerok=0" },
        { "cost", "the way back asks one code less and may again once landed", low + "; want ask=2 taken=3 pend=1 level=0; live; answer same; tick ?landed; want ask=2 taken=2 dead=0 lowerdead=0; up ?lower", "ask=1 taken=2" },
        { "cost", "from the first code the ask clears at once", "set ask=1 taken=1; up ?lower", "ask=0 taken=0 pend=0 dead=0 lowerok=0" },
        { "cost", "a failed lowering keeps the code and blocks only lowering", lowFail, "ask=3 taken=3 dead=0 lowerdead=1 lfails=1 lretry=R holds=1 lowerok=0" },
        { "cost", "a failed lowering is tried again after 30 s", lowFail + "; tick n=119; up ?none; tick; up ?lower", "ask=2" },
        { "cost", "the next failure waits 60 s", lowFail + "; tick n=120; up ?lower; tick dt=P ?gaveup; want lfails=2 lretry=2R; tick n=239; up ?none; tick; up ?lower", "ask=2" },
        { "cost", "the retry time runs on over a new graph, the landed code stays", lowFail + "; graph keep; tick", "reset=1 ask=3 taken=3 lowerdead=1 lfails=1 lretry=R-250" },
        { "cost", "a source change forgets the failed lowering", lowFail + "; source; tick", "lowerdead=0 lfails=0 lretry=0" },
        { "cost", "a cheaper code lands after a failed lowering, lowering stays blocked", lowFail + "; down code=4 ?ask; live; answer same; tick ?landed; up ?none", "taken=4 lowerdead=1 dead=0 holds=1" },
        { "cost", "a lowering whose plan is the running graph lands with no rebuild", low + "; answer same; tick ?landed", "ask=2 taken=2 lowerdead=0 lfails=0 lretry=0 holds=0 publish=1" },
        { "cost", "a down ask that gave up blocks both ways for 30 s", on2 + "; want dead=1 dfails=1 dretry=R ask=2; tick n=119; up ?none; tick; up ?lower", "ask=1" },
        { "cost", "a down ask that gave up: the next rung before 30 s", on2 + "; tick n=119; down code=3 ?step", "level=1" },
        { "cost", "a down ask's next failure waits 60 s, over a new graph too", on2 + "; tick n=120; down code=3 ?ask; answer same; tick ?gaveup; want dfails=2 dretry=2R; graph keep; tick", "dead=1 dfails=2 dretry=2R-250" },
        { "cost", "a source change forgets the dead ask", on2 + "; source; tick", "dead=0 dfails=0 dretry=0" },
        { "cost", "a lowering Auto only holds back waits with no time running", held, "pend=1 ask=2 taken=3 ms=0 publish=0 lfails=0 lowerdead=0 holds=0" },
        { "cost", "held on over a new graph", held + "; graph keep; answer same held; tick ?held", "reset=1 pend=1 taken=3" },
        { "cost", "the hold ends: the swap, then one code landed", held + "; answer applied; swap on; tick n=20 ?wait; want ms=5000; swap off; graph keep; answer same; tick ?landed", "ask=2 taken=2" },
        { "cost", "a bad window takes a held lowering back, the next asks cheaper", held + "; down code=4 ?withdrawn; want ask=3 pend=0 lfails=0 level=0; down code=4 ?ask", "ask=4" },
        { "cost", "a lowering not held back holds the step", low + "; down code=4 ?held", "ask=2 level=0" },
        { "cost", "off full the tick takes a held lowering back, no failure", held + "; down back ?step; tick ?withdrawn", "ask=3 lfails=0 lowerdead=0 holds=1" },
        // P498 d: one word carries the level and the fast model, so no submit between them sends the normal model's full group
        { "cost", "from the fast model to 2X: no full group of the normal model between", "set rung2; want sent=3; down fast ?step", "level=1 rung2=0 sent=1 gaps=0" },
        // P738: a stuck swap under a pending ask
        { "cost", "a severe window past the swap's hold takes the next rung, the ask stays", ask4 + "; swap on; down code=3 severe open=H ?step", "level=1 pend=1 ask=4" },
        { "cost", "a severe window with the swap's age unknown too", ask4 + "; swap on; down severe open=-1 ?step", "level=1 pend=1" },
        { "cost", "a severe window inside the swap's hold waits", ask4 + "; swap on; down severe open=H-1 ?held", "level=0" },
        { "cost", "an ordinary window past the hold waits", ask4 + "; swap on; down open=2H ?held", "level=0" },
        { "cost", "no swap open: a severe window waits", ask4 + "; down severe open=-1 ?held", "level=0" },
    };
    SeqRows(lt_counts_, "step_cost", kSubjects, rows, __FILE__, __LINE__);

    using P = pm::LadderWinPath; const auto path = [](bool screen, int level, bool missing, bool open, double ms) { return pm::LadderWindowPath(screen, level, missing, open, ms); };
    pm::LadderCtl pending; pending.costPending = true; pm::LadderCostMem asked; asked.pending = true; pm::LadderCtl one; one.costTaken = 1;
    const pm::LadderCostSeen all = pm::LadderCostSeenUnpack(pm::LadderCostSeenPack({ 0x89ABCDEFu, 7, true, true, true })), bare = pm::LadderCostSeenUnpack(pm::LadderCostSeenPack({ 7, 3, false, false, false }));
    const pm::LadderCostSeen taken = pm::LadderCostSeenUnheld(all), kept = pm::LadderCostSeenUnheld({ 7, 7, true, true, false });
    const pm::LadderWord askWord = pm::LadderUnpack(pm::LadderPack({ 9, { 1, true, true }, 4, 5, true })), landedWord = pm::LadderUnpack(pm::LadderPack({ 9, { 1, true, true }, 4, 7, false }));
    struct Fg { unsigned fgBackend = 0, vfgQuality = 1, fgTier = 1, multiplier = 4; int fgLite = 0; }; const Fg fg; const uint64_t w20 = pm::LadderPack({ 20, {}, 0 }), w21 = pm::LadderPack({ 21, {}, 0 });
    struct Rate { int graph, settings, display; }; const std::map<int, Rate> rates{ { 100, { 10, 1, 1 } } };
    Rules(lt_counts_, "step_cost", {
        // P721, P681: when Auto publishes a cheaper code
        { "a code is offered: active, the multiplier kept, no swap", pm::LadderCostStepOpen(true, 2, 2, false, false, false), 1 },
        { "no code while a swap is open, latched or asked or not", pm::LadderCostStepOpen(true, 2, 2, false, false, true) + pm::LadderCostStepOpen(true, 2, 2, true, false, true) + pm::LadderCostStepOpen(true, 2, 2, false, true, true) + pm::LadderCostStepOpen(true, 2, 2, true, true, true), 0 },
        { "a latch alone offers a code", pm::LadderCostStepOpen(true, 2, 2, true, false, false), 1 },
        { "no code while the latch's own rebuild is asked", pm::LadderCostStepOpen(true, 2, 2, true, true, false), 0 },
        { "an apply with no latch offers a code", pm::LadderCostStepOpen(true, 2, 2, false, true, false), 1 },
        { "no code outside Active", pm::LadderCostStepOpen(false, 2, 2, false, false, false), 0 },
        { "no code when the plan moves the multiplier", pm::LadderCostStepOpen(true, 3, 2, false, false, false), 0 },
        { "no code without frame generation", pm::LadderCostStepOpen(true, 1, 1, false, false, false), 0 },
        // P681, P676, P733: what the delivery side passes on
        { "the published code is offered", Offer(0, false, 3).cost, 3 },
        { "a taken code is not offered again", Offer(3, false, 3).cost, 0 },
        { "a cheaper one than the taken is", Offer(3, false, 4).cost, 4 },
        { "none while the ask is dead", Offer(0, true, 3).cost, 0 },
        { "the delivery side is on", pm::LadderCostDeliverCode(pm::kLadderCostLive, 3, false), 3 },
        { "no code delivered while a swap is open", pm::LadderCostDeliverCode(true, 3, true), 0 },
        { "no code delivered with the switch off", pm::LadderCostDeliverCode(false, 3, false), 0 },
        // P757, P765, P756: a plan made before the ask moved
        { "a landing alone makes the tick's plan stale", pm::LadderPlanStale(7, 0, 3, true, 7, 0, 3, false), 1 },
        { "an ask before the swap start drops the plan", pm::LadderSwapStartDrop(true, 0, false, 3, true), 1 },
        { "a moved pending ask drops it too", pm::LadderSwapStartDrop(true, 3, true, 4, true), 1 },
        { "a landing drops it too", pm::LadderSwapStartDrop(true, 3, true, 3, false), 1 },
        { "the same ask: the swap starts", pm::LadderSwapStartDrop(true, 3, true, 3, true), 0 },
        { "no ask at all: the swap starts", pm::LadderSwapStartDrop(true, 0, false, 0, false), 0 },
        { "no swap, nothing to drop", pm::LadderSwapStartDrop(false, 0, false, 3, true), 0 },
        { "a pending ask that moved is an input", pm::LadderAskInput(2, 3, true), 1 },
        { "a raised pending ask is one too", pm::LadderAskInput(3, 0, true), 1 },
        { "a pending ask acted on is none", pm::LadderAskInput(3, 3, true), 0 },
        { "a move with nothing pending is none", pm::LadderAskInput(3, 2, false), 0 },
        // P745, P773, P749: Auto woken after a landing, the rungs wait for it
        { "a rate change wakes Auto's tick", pm::AutoTickWakes(5, 6, 7, 7), 1 },
        { "a landing wakes it", pm::AutoTickWakes(5, 5, 7, 8, 3, 3), 1 },
        { "a dropped plan wakes it", pm::AutoTickWakes(1, 1, 2, 2, 3, 4), 1 },
        { "nothing moved: the 1 s tick", pm::AutoTickWakes(5, 5, 7, 7, 3, 3), 0 },
        { "after a landing no rung until Auto published", pm::LadderPostLandHeld(false, 8, 7, pm::kPostLandHoldMs - 1), 1 },
        { "a landing newer than the window's clock holds", pm::LadderPostLandHeld(false, 8, 7, -5), 1 },
        { "Auto published: no hold", pm::LadderPostLandHeld(false, 8, 8, 200), 0 },
        { "1 s after the landing: no hold", pm::LadderPostLandHeld(false, 8, 7, pm::kPostLandHoldMs), 0 },
        { "the backstop does not wait for Auto", pm::LadderPostLandHeld(true, 8, 7, 200), 0 },
        // P773, P756: the waits
        { "the retry wait doubles six times at most", pm::LadderCostLowerRetryMs(1000), 64 * pm::kCostLowerRetryMs },
        { "the seventh failure is the longest", pm::LadderCostLowerRetryMs(7), 64 * pm::kCostLowerRetryMs },
        { "the sixth is half of it", pm::LadderCostLowerRetryMs(6), 32 * pm::kCostLowerRetryMs },
        { "a lowering needs the half's clean windows", pm::LadderCostLowerWins(one, 0), pm::kRung2UpCleanWins },
        { "a re-ask soon after a lowering damps the next", pm::LadderCostLowerWins(one, 1), pm::Rung2UpCleanWinsFor(1) },
        // P809: a hold that ends with no input
        { "a held lowering's hold ends: no measured-cost wait", pm::LadderHeldEndBypass(3, 3, true, true, false, false), 1 },
        { "nothing was held", pm::LadderHeldEndBypass(0, 0, true, true, false, false), 0 },
        { "another ask was held", pm::LadderHeldEndBypass(4, 3, true, true, false, false), 0 },
        { "the held ask is not pending", pm::LadderHeldEndBypass(3, 3, false, true, false, false), 0 },
        { "the plan is still the same", pm::LadderHeldEndBypass(3, 3, true, false, false, false), 0 },
        { "an input goes its own way", pm::LadderHeldEndBypass(3, 3, true, true, true, false), 0 },
        { "the swap latch holds", pm::LadderHeldEndBypass(3, 3, true, true, false, true), 0 },
        // P690, P694, P795: Auto's answer word
        { "the answer word carries epoch, code and the three bits", all.epoch == 0x89ABCDEFu && all.code == 7 && all.same && all.applied && all.held, 1 },
        { "and none of them unset", bare.epoch == 7 && bare.code == 3 && !bare.same && !bare.applied && !bare.held, 1 },
        { "a plan that differs takes a held answer back", !taken.held && !taken.same && taken.applied, 1 },
        { "and leaves an answer that was not held", kept.same, 1 },
        { "same only after the holds is held", pm::LadderCostHeldNow(true, false), 1 },
        { "same before them is not", pm::LadderCostHeldNow(true, true), 0 },
        { "not the same plan is not held", pm::LadderCostHeldNow(false, false), 0 },
        { "same on a graph Auto did not apply on", pm::LadderCostSameNow(true, false, 7, 6), 1 },
        { "not on the graph it applied on", pm::LadderCostSameNow(true, false, 7, 7), 0 },
        { "not while a swap is open", pm::LadderCostSameNow(true, true, 7, 6), 0 },
        { "not when the plan differs", pm::LadderCostSameNow(false, false, 7, -1), 0 },
        { "applied under this ask on this graph", pm::LadderCostAppliedNow(7, 3, 7, 3), 1 },
        { "not on another graph", pm::LadderCostAppliedNow(7, 3, 6, 3), 0 },
        { "not under another ask", pm::LadderCostAppliedNow(7, 3, 7, 0), 0 },
        { "not without an ask", pm::LadderCostAppliedNow(7, 0, 7, 0), 0 },
        { "a kept pending ask is not fresh", pm::LadderCostFreshAsk(pending, asked), 0 },
        { "no ask is not fresh", pm::LadderCostFreshAsk({}, {}), 0 },
        // P694, P699, P707: what a live apply starts over (8 the graph, 4 the epoch only, 2 the windows, 1 the route's hold)
        { "a live landing under the ask moves the epoch only", Reset(pm::LadderLiveApplyReset(false, false, true, true)), 4 },
        { "no ask: nothing", Reset(pm::LadderLiveApplyReset(false, false, false, true)), 0 },
        { "another FG quality under the ask is a new graph", Reset(pm::LadderLiveApplyReset(false, false, true, false)), 8 },
        { "without an ask it is not", Reset(pm::LadderLiveApplyReset(false, false, false, false)), 0 },
        { "another multiplier is a new graph", Reset(pm::LadderLiveApplyReset(true, false, true, true)), 11 },
        { "the same FG graph", pm::LadderFgSame(fg, fg), 1 },
        { "another FG method is not", pm::LadderFgSame(fg, Fg{ 2 }), 0 },
        { "nor another quality", pm::LadderFgSame(fg, Fg{ 0, 2 }), 0 },
        { "nor another tier", pm::LadderFgSame(fg, Fg{ 0, 1, 0 }), 0 },
        { "nor another multiplier", pm::LadderFgSame(fg, Fg{ 0, 1, 1, 2 }), 0 },
        { "nor the fast model", pm::LadderFgSame(fg, Fg{ 0, 1, 1, 4, 1 }), 0 },
        { "a raised reset is a new graph", pm::LadderTickTopReset(true, w20, w20, 0), 1 },
        { "an epoch move its marker does not name is one", pm::LadderTickTopReset(false, w20, w21, 22), 1 },
        // P681: the word's cost fields
        { "a word without an ask is packed as before", pm::LadderPack({ 9, { 1, true, true }, 4 }) == ((uint64_t(9) << 32) | 0x40103u), 1 },
        { "an ask leaves the other fields", askWord.epoch == 9 && askWord.cap == 4 && askWord.pos == pm::LadderPos{ 1, true, true }, 1 },
        { "the ask and its pending bit come back", askWord.costAsk * 2 + askWord.costPending, 11 },
        { "a landed ask comes back", landedWord.costAsk * 2 + landedWord.costPending, 14 },
        // P718: back at a rate, its graph
        { "back at a stored rate, its graph", pm::RateGraphRecall(rates, 100, 1, 1) ? pm::RateGraphRecall(rates, 100, 1, 1)->graph : -1, 10 },
        { "a rate not stored has none", pm::RateGraphRecall(rates, 150, 1, 1) != nullptr, 0 },
        { "other settings have none", pm::RateGraphRecall(rates, 100, 2, 1) != nullptr, 0 },
        { "another display has none", pm::RateGraphRecall(rates, 100, 1, 2) != nullptr, 0 },
        // P726, P729, P733, P742: the windows of an open swap
        { "an open swap holds the window", path(true, 0, false, true, 0), P::SwapHold },
        { "up to 3.5 s", path(true, 0, false, true, pm::kSwapHoldMaxMs - 1), P::SwapHold },
        { "then it is judged", path(true, 0, false, true, pm::kSwapHoldMaxMs), P::Judge },
        { "judged with the age unknown", path(true, 0, false, true, -1), P::Judge },
        { "nor is it excused then", pm::SwapExcusedBeforeHandover(true, false, -1, true, 50, 10), 0 },
        { "judged with no swap", path(true, 0, false, false, 1000), P::Judge },
        { "the backstop comes before the hold", path(true, 1, true, true, 1000), P::Backstop },
        { "no backstop without the screen's counts", path(false, 0, true, true, 1000), P::SwapHold },
        { "no backstop at the last level", path(true, 2, true, true, 1000), P::SwapHold },
        { "the quick start's age is its traced start", pm::LadderSwapOpenAgeMs(true, 1000, false, -1), 1000 },
        { "a swap's age is the core's", pm::LadderSwapOpenAgeMs(false, -1, true, 800), 800 },
        { "the larger of both", pm::LadderSwapOpenAgeMs(true, 3600, true, 200), 3600 },
        { "either way", pm::LadderSwapOpenAgeMs(true, 200, true, 3600), 3600 },
        { "nothing open, no age", pm::LadderSwapOpenAgeMs(false, 5000, false, 5000), -1 },
        { "the overlap is left out up to 3.5 s after the handover", pm::AdmissionOverlapLeftOut(true, true, 3499) != nullptr, 1 },
        { "then it is judged too", pm::AdmissionOverlapLeftOut(true, true, 3500) != nullptr, 0 },
    }, __FILE__, __LINE__);
    CHECK(!RunSeq(kSubjects, { "cost", "planted: a full group of the normal model is seen", "set level=1; break ?step", "gaps=0" }).empty());
    CHECK(!RunSeq(kSubjects, { "cost", "planted: a wrong field value is seen", ask4 + "; tick", "ask=3" }).empty());
}

LOGIC_MODULE(step_rung2)
{
    const auto sparse = [](const char* late) { std::string s; for (int i = 0; i < 20; ++i) s += std::string("; win n=7; win late=") + late; return s; };   // one window in eight with late frames: 5 are 2.4 % of the last four windows, 12 are 5.8 %
    const std::string no2 = "level1t=12..22 level2t=-1 sent=0", burst = "win n=8; win late=26 n=12; win n=40; win late=26 n=4; win n=40";   // 3 s half late, 10 s clean, 1 s, 10 s
    const SeqRow rows[] = {
        // P497, P498: rung 2 before any lower frame rate, and back
        { "load", "the first step down is the fast model, 2X comes later; clean windows raise nothing, a break takes it back", burst + "; want sent=1..2; win break; win", "rung2t=2..4 level1t=3..6 direct=0 returns=0 sent=0" },
        { "load", "with no fast model: 2X, full groups again at a break", "set nofast; " + burst + "; win break; win", "rung2t=-1 level1t=2..4 direct=1..9 returns=0 sent=0" },
        { "load", "a8.up.share: a few late frames every 2 s, under the share: the normal model is back after its normal wait", "set rung2" + sparse("5"), "rett=4..8 returns=1" },
        { "load", "late frames every 2 s, over the share: the normal model is tried after 30 s", "set rung2" + sparse("12"), "rett=30..34" },
        // P504, P508, P511: the knob's 20 % late from 12 s on
        { "load", "no knob, no step", "win n=240", "rung2t=-1 level1t=-1 level2t=-1 lastt=-1" },
        { "load", "3 s of load: one visit to the fast model", "set knob=12:3:20; win n=240", "rung2t=12..15 returns=1 rett=16..18 level1t=-1 sent=0" },
        { "load", "10 s of load: the fast model only, the normal one again after it", "set knob=12:10:20; win n=240", "rung2t=12..21.75 level1t=-1 level2t=-1 lastt=12..52.75 sent=0" },
        { "load", "100 s of load: after the first return at most one in 30 s", "set knob=12:100:20; win n=480", "returns=4..99 close=1 level1t=-1 level2t=-1" },
        { "load", "late on the fast model too: 2X, back at a break after it", "set knob=12:10:20:persist; win n=100; win break; win n=139", "rung2t=12..22 level1t=12..22 left1=22..60 level2t=-1 sent=0" },
        { "load", "late with no fast model: 2X, back at a break after the load", "set nofast knob=12:10:20; win n=100; win break; win n=139", "rung2t=-1 level1t=12..22 left1=22..60 level2t=-1 sent=0" },
        { "load", "8 s of load from 16 s, late on the fast model too: 2X, then full groups at a break after it", "set knob=16:8:20:persist; win n=100; win break; win n=139", "rung2t=16..24 level1t=16..24 left1=24..45 level2t=-1 sent=0" },
        { "load", "the same with no fast model and no half", "set nofast knob=16:8:20; win n=100; win break; win n=139", "rung2t=-1 level1t=16..24 left1=24..45 level2t=-1 sent=0" },
        { "load", "6 frames a window at 2X, late on the fast model too: no level 2", "set knob=12:10:20:persist gen1=6; win n=100; win break; win n=139", no2 },
        { "load", "8 frames a window at 2X, late on the fast model too: no level 2", "set knob=12:10:20:persist gen1=8; win n=100; win break; win n=139", no2 },
        { "load", "6 frames a window at 2X with no fast model: no level 2", "set nofast knob=12:10:20 gen1=6; win n=100; win break; win n=139", no2 },
        { "load", "8 frames a window at 2X with no fast model: no level 2", "set nofast knob=12:10:20 gen1=8; win n=100; win break; win n=139", no2 },
        // P659: a step judged on the old graph's word
        { "cost", "a step down never lands on a new graph, even one with the same values", "graph; down fast ?lost", "sent=0 epoch=21" },
        { "cost", "a step from 2X never lands on a new graph, not in part", "set level=1; graph level=0; break ?lost", "sent=0 epoch=21" },
        { "cost", "a step from the fast model to 2X neither", "set rung2; graph level=0; down fast ?lost", "sent=0 epoch=21" },
        { "cost", "a new graph that keeps its level ends the fast model and the cap", "set level=2 rung2 cap=5; graph", "sent=2 wcap=0 epoch=21" },
        // P667: no half to take
        { "cost", "from no made pictures a break goes to full groups", "set level=2; up fast ?none; break ?step", "level=0 rung2=0 half=0 cap=0" },
    };
    SeqRows(lt_counts_, "step_cost", kSubjects, rows, __FILE__, __LINE__);

    const pm::LateLoadCfg k = pm::LateLoadFromEnv("12:10:20"), persist = pm::LateLoadFromEnv("12:10:20:persist"); pm::LateLoadCfg off = k; off.on = false; int malformed = 0;
    for (const char* e : { "", "x", "12:10", "12:10:0", "12:0:20", "12:10:101", "-1:10:20", "12:10:20:x", "12:10:20:", "12:10:20 ", "12:10:20:persistx", "12:10:20:persist=", "12:10:20:persist=x", "12:10:20:persist=half", "1e3:10:20" }) malformed += pm::LateLoadFromEnv(e).on;
    const auto inject = [](uint64_t late, uint64_t gen, double ms, const pm::LateLoadCfg& c, bool rung2 = false) { return pm::TestLateInject(late, gen, ms, c, rung2); };
    const auto half = [](auto change) { pm::LadderHalfSrc h{ 8, true, 8, false, true, 8 }; change(h); return pm::LadderHalfFromSrc(0, 0, h); };
    const pm::LadderHalfSrc gone{ 4, true, 8, true, false, 0 }; pm::LadderCtl lifted; lifted.liftedCap = 4; pm::LadderCtl dead; dead.halfDead = true;
    const auto offer = [](const pm::LadderCtl& c, int pub, int madeFor, int now) { return pm::LadderAvailLive(c, kVisuals, false, pub, madeFor, now).half; };
    const auto apply = [](int was, int now, int capWas, int capNow) { return Reset(pm::LadderLiveApplyReset(true, pm::LadderMultStep(was, now, capWas, capNow))); };
    Rules(lt_counts_, "step_cost", {
        // P497, P498: the fast model
        { "rung 2 with the model gone sends full groups", pm::LadderSentWord(pm::LadderPack({ 0, { 0, true, false }, 0 }), false), 0 },
        { "16 clean windows and 2 s leave the fast model", pm::LadderRung2Up(true, 16, 2000, 0), 1 },
        { "not 15", pm::LadderRung2Up(true, 15, 1e9, 29999), 0 },
        { "not within 2 s", pm::LadderRung2Up(true, 16, 1999, 0), 0 },
        { "4 clean windows do after 30 s", pm::LadderRung2Up(true, 4, 1e9, 30000), 1 },
        { "not 3", pm::LadderRung2Up(true, 3, 1e9, 1e9), 0 },
        { "nothing to leave", pm::LadderRung2Up(false, 99, 1e9, 1e9), 0 },
        { "damped: not one window early", pm::LadderRung2Up(true, 63, 1e9, 0, 64), 0 },
        { "damped: then it does", pm::LadderRung2Up(true, 64, 1e9, 0, 64), 1 },
        { "the 30 s try is not damped", pm::LadderRung2Up(true, 4, 1e9, 30000, 120), 1 },
        { "a rate change goes over the fast model", pm::RateChangeTakesRung2(0, false, true), 1 },
        { "not when it runs", pm::RateChangeTakesRung2(0, true, true), 0 },
        { "not from 2X", pm::RateChangeTakesRung2(1, false, true), 0 },
        { "not without it", pm::RateChangeTakesRung2(0, false, false), 0 },
        // P508: the damping
        { "no re-trip: 16 clean windows", pm::Rung2UpCleanWinsFor(0), 16 },
        { "one: 64", pm::Rung2UpCleanWinsFor(1), 64 },
        { "two: 30 s", pm::Rung2UpCleanWinsFor(2), 120 },
        { "never more", pm::Rung2UpCleanWinsFor(8), 120 },
        { "never returned: no re-trip", pm::Rung2RetripsAfterEntry(3, -1), 0 },
        { "back within 30 s counts", pm::Rung2RetripsAfterEntry(1, 29999), 2 },
        { "30 s later it starts over", pm::Rung2RetripsAfterEntry(5, 30000), 0 },
        { "the count has a top", pm::Rung2RetripsAfterEntry(pm::kRung2RetripsCap, 10), pm::kRung2RetripsCap },
        // P504, P508: the tester's late-load knob
        { "no knob", pm::LateLoadFromEnv(nullptr).on, 0 },
        { "a malformed knob is off", malformed, 0 },
        { "start, length and share", k.on && !k.persist && k.startMs == 12000 && k.durMs == 10000 && k.pct == 20, 1 },
        { "and persist", persist.on && persist.persist, 1 },
        { "off: the count as it was", inject(3, 30, 15000, off), 3 },
        { "from its first millisecond the share of the frames", inject(0, 30, 12000, k), 6 },
        { "to its last, rounded down", inject(0, 34, 21999, k), 6 },
        { "never over a quarter of a small window", inject(0, 9, 15000, k), 1 },
        { "and none of a window of four", inject(0, 4, 15000, k), 0 },
        { "nor of one of two", inject(0, 2, 15000, k), 0 },
        { "a higher real count stays", inject(9, 30, 15000, k), 9 },
        { "not before it", inject(0, 30, 11999, k), 0 },
        { "not after it", inject(0, 30, 22000, k), 0 },
        { "not before the first frame", inject(2, 30, -1, pm::LateLoadFromEnv("0:10:20")), 2 },
        { "not on the fast model", inject(1, 30, 15000, k, true), 1 },
        { "persist: there too", inject(0, 30, 15000, persist, true), 6 },
        { "persist=rung2: the same", inject(0, 30, 15000, pm::LateLoadFromEnv("12:10:20:persist=rung2"), true), 6 },
        // P663, P613: the half's sources
        { "8x with every source: the half is 4", half([](auto&) {}), 4 },
        { "6x: 3", half([](auto& h) { h.appliedMult = h.evenFor = 6; }), 3 },
        { "8x not live in this core: none", half([](auto& h) { h.liveMultMax = 7; }), 0 },
        { "no live path: none", half([](auto& h) { h.liveMultMax = 0; }), 0 },
        { "the old graph still attached: none", half([](auto& h) { h.handover = true; }), 0 },
        { "another epoch's stats: none", half([](auto& h) { h.statsOk = false; }), 0 },
        { "a pinned multiplier: none", half([](auto& h) { h.autoOwnsMult = false; }), 0 },
        { "an uneven half: none", half([](auto& h) { h.evenFor = 0; }), 0 },
        { "evenness read for another multiplier: none", half([](auto& h) { h.evenFor = 4; }), 0 },
        { "the cap on: the published half stays", pm::LadderHalfFromSrc(4, 4, gone), 4 },
        { "the cap off: it follows its sources", pm::LadderHalfFromSrc(4, 0, gone), 0 },
        { "the core's live limit", pm::LadderLiveMultMax(true, 8), 8 },
        { "a failed call neither", pm::LadderLiveMultMax(false, 8), 0 },
        { "4x of 23.976 is uneven at 120 Hz", pm::CadenceEven(120.0, 23.976 * 4), 0 },
        { "even at 95.904 Hz", pm::CadenceEven(95.904, 23.976 * 4), 1 },
        // P667: the half and its way back
        { "no second half while the lifted cap still runs", offer(lifted, 2, 4, 4), 0 },
        { "with no cap lifted it is offered", offer({}, 2, 4, 4), 2 },
        { "the lift landed: the half again", offer(lifted, 4, 8, 8), 4 },
        { "a half made for the multiplier before: none", offer({}, 4, 8, 4), 0 },
        { "nor the other way", offer({}, 2, 4, 8), 0 },
        { "a dead half: none", offer(dead, 4, 8, 8), 0 },
        { "the cap Decide got is carried", pm::LadderCapCarried(4, 4), 4 },
        { "another is not", pm::LadderCapCarried(4, 3), 0 },
        { "the half's apply keeps the ladder", apply(8, 4, 0, 4), 3 },
        { "its lift too", apply(4, 8, 4, 0), 3 },
        { "the same change with no cap is a new graph", apply(8, 4, 0, 0), 11 },
    }, __FILE__, __LINE__);
}
