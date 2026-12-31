// pm::step, the moves: a step down or up the ladder in two phases. Plan (PlanDown, PlanUp, PlanFlush) decides the move and the
// ctl to store; the host stores it in the one word; only when that store held, Commit does the step's bookkeeping. A store lost
// to a new graph leaves what Plan wrote before it (the position sync, the ask-lowering stamp) and nothing else, as before.
// No clock, lock, log or thread: the host fills MoveFacts, stores, sets the grace (another thread's too) and writes the lines.
#pragma once
#include "given.h"
#include "ladder.h"
#include <atomic>
#include <optional>
#include <utility>

namespace pm::step {

// State, the rungs: the ladder controller, the re-trip counts with their stamps (rung 2: the last return; lower: the last ask
// lowering) and the last change into or out of rung 2. The half's re-trip count stays in the ctl: its age there is summed tick
// time (msSinceHalfUp), not a stamp
struct Retrip { int count = 0; int64_t at = 0; };
struct Rungs { LadderCtl ctl; Retrip rung2, lower; int64_t rung2Change = 0; };

// Facts of one move. level and rung2On are the atomics as read (the copier's writes win); the ctl's own position can differ
struct MoveFacts {
    WalkPolicy preset;                                                       // a15: Auto's preset as its tick last published (the rungs' order); no default
    int64_t q = 0; double freq = 1.0;
    int level = 0; bool rung2On = false;
    bool fast = false; int halfPub = 0, halfFor = 0, graphK = 0, costNext = 0;   // what the rungs' availability is made from
    bool anySwapOpen = false;
    uint32_t landSerial = 0, pubFor = 0; double sinceLandMs = kPostLandHoldMs;     // the last landing and the one Auto republished for
    bool liftFits = false, fullFits = false, rateChanged = false;                  // rateChanged: the break is one of speed (TickDecide sets it from the counts)
    bool cut = true;                                                               // a scene cut since the last window (a host with no cut signal does not wait for one)
    uint64_t pres = 0, late = 0;
    double predictedFull = -1.0, budget = 0.0, reducedPredicted = -1.0, reducedWindowMs = 0.0, routeMs = 0.0;
};
inline double SinceMs(const MoveFacts& f, int64_t stamp, double never) { return stamp ? TickMs(f.q - stamp, f.freq) : never; }
inline RungAvail Avail(const LadderCtl& c, const MoveFacts& f)
{
    return LadderAvailLive(c, f.preset, f.fast, f.halfPub, f.halfFor, f.graphK, LadderCostDeliverCode(kLadderCostLive, f.costNext, f.anySwapOpen));
}

enum class Move : uint8_t { None, Held, Withdrawn, CostAsk, Rung2, Down, Rung2Up, AskLowered, CountUp, RateRung2, RateDown, FlushUp, GiveUp, HalfLanded, CostLanded, Rung2Lost };
inline bool IsDown(Move k) { return k >= Move::Held && k <= Move::Down; }   // what PlanDown returns
struct Plan {
    Move kind = Move::None; LadderCtl ctl;        // the ctl to store
    int level = 0;                                // the level after the move
    bool postLand = false, costReleased = false;  // Held by a landing Auto has not republished for; a severe window let the step pass a pending cost ask
    bool r2Was = false;
    int graceWas = 0;                             // CostLanded: the grace as read (the landing keeps a longer one)
    uint32_t pres = 0, late = 0; int wins = 0;    // the delivery history the step was taken on
    int good = 0, need = 0, takenWas = 0;         // clean windows; rung 2's damped need; the cost code before the lowering
    const char* why = ""; double reduced = -1.0;
};

inline Plan PlanDown(const Evidence& e, Rungs& r, const MoveFacts& f, bool backstop, bool costRelease)
{
    Plan m; m.level = f.level; m.kind = Move::Held;
    if (LadderPostLandHeld(backstop, f.landSerial, f.pubFor, f.sinceLandMs)) { m.postLand = true; return m; }
    if (LadderStepHeld(r.ctl, backstop, costRelease)) return m;
    m.wins = e.histN;
    for (int i = 0; i < e.histN; ++i) { m.pres += e.hist[i].pres; m.late += e.hist[i].late; }
    r.ctl.pos.level = f.level; r.ctl.pos.rung2On = f.rung2On;   // the position sync: stays when the store is lost
    m.r2Was = r.ctl.pos.rung2On;
    m.ctl = LadderCtlDown(r.ctl, Avail(r.ctl, f), backstop, costRelease);
    if (!backstop && LadderCostEnded(r.ctl, m.ctl, f.preset).withdrawn) { m.kind = Move::Withdrawn; return m; }
    m.costReleased = !backstop && costRelease && m.ctl.costPending;
    if (!backstop && LadderCostAskedNow(r.ctl, m.ctl)) { m.kind = Move::CostAsk; return m; }
    if (f.level >= 2 && m.ctl.pos.level >= 2) return m;   // no frames left and no picture step open: held
    m.kind = m.ctl.pos.level == f.level ? Move::Rung2 : Move::Down;
    m.level = m.ctl.pos.level;
    return m;
}

// Whether a given-up count may come back from here: nothing is under way, and no picture step the list names behind the frames can still be asked back first. at: the ctl at the level that runs
inline bool CountOpen(const LadderCtl& at, const MoveFacts& f) { return LadderRank({ f.level, false, at.pos.halfOn }) >= 2 && LadderUpOk(at) && !LadderCostLowerOk(at, f.preset); }
inline LadderCtl CtlAt(const Rungs& r, const MoveFacts& f) { LadderCtl at = r.ctl; at.pos.level = f.level; at.pos.rung2On = f.rung2On; return at; }

// The ways up inside a film. Better pictures at a scene cut: rung 2 back to the normal model, the cost ask one code lower. Then the count that was given up, all there is room for at once, since
// each change is seen: at a cut too, but it does not wait for one longer than for the time to spare. Room: by the measured costs, as at a break; with no made picture nothing of them is
// measured, and a film that had been on time with them gets a try
inline Plan PlanUp(const Evidence& e, const Pace& p, Rungs& r, const MoveFacts& f, const Params& P = kParams)
{
    Plan m; m.level = f.level; m.good = e.good; m.r2Was = r.ctl.pos.rung2On;
    if (f.q < p.holdUntil) return m;
    const double now = TickMs(f.q, f.freq), onTime = e.good * P.windowMs;
    if (const LadderCtl at = CtlAt(r, f); !f.anySwapOpen && p.bar.Open(now, onTime) && (f.cut || onTime >= 2 * P.countSpareMs) && CountOpen(at, f)
        && (f.level == 0 ? f.liftFits : f.predictedFull > 0 ? f.fullFits : p.bar.Stalled(now))) {
        r.ctl.pos = at.pos; m.kind = Move::CountUp; m.ctl = LadderCtlFlushUp(r.ctl, f.liftFits); m.level = 0;
        return m;
    }
    if (!f.cut) return m;
    m.need = Rung2UpCleanWinsFor(r.rung2.count);
    if (f.level == 0 && !r.ctl.pos.halfOn && LadderUpOk(r.ctl) && LadderRung2Up(f.rung2On, e.good, SinceMs(f, r.rung2Change, 1e9), TickMs(f.q - p.lastProbe, f.freq), m.need)) {
        m.kind = Move::Rung2Up; m.ctl = r.ctl; m.ctl.pos = { 0, false, false };
        return m;
    }
    if (kLadderCostLive && !f.rung2On && !f.anySwapOpen && LadderCostLowerOk(r.ctl, f.preset) && e.good >= LadderCostLowerWins(r.ctl, r.lower.count)) {
        m.kind = Move::AskLowered; m.takenWas = r.ctl.costTaken;
        r.lower.at = f.q;   // before the store: stays when it is lost
        m.ctl = LadderCostLower(r.ctl, f.preset);
    }
    return m;
}

// A judged window: bad steps down while there is something left to give (a severe window may pass a pending cost ask), else the ways up
inline Plan PlanJudged(const Evidence& e, const Pace& p, Rungs& r, const Window& w, const MoveFacts& f)
{
    if (w.bad && (f.level < 2 || f.costNext > 0)) return PlanDown(e, r, f, false, LadderCostHoldReleased(r.ctl.costPending, f.anySwapOpen, w.swapOpenMs, GraceSevere(f.pres, f.late)));
    return PlanUp(e, p, r, f);
}

// A break in the film (a flush, a resume) or a playback-rate change: the histories start over; a faster rate whose full groups are clearly over the
// new budget takes rung 2 or steps down to the cost-sized level at once. A given-up count comes back here without waiting for time to spare: to full groups unless
// they are known not to fit, what came back failed just now (Bar), or a picture step the list names behind the frames can still be asked back first
inline Plan PlanFlush(Evidence& e, const Pace& p, Rungs& r, const MoveFacts& f, const Params& P = kParams)
{
    Plan m; m.level = f.level;
    e.histN = 0; e.good = 0; e.scr.Reset();
    const bool over = f.rateChanged && f.level == 0 && f.predictedFull > f.budget * P.rateOver;
    if (over && !r.ctl.pos.halfOn && !r.ctl.pending && RateChangeTakesRung2(f.level, f.rung2On, f.fast)) {
        m.kind = Move::RateRung2; m.ctl = r.ctl; m.ctl.pos = { 0, true, false };
        return m;
    }
    const bool fits = f.level == 0 ? f.liftFits : f.fullFits || f.predictedFull <= 0;
    const LadderCtl at = CtlAt(r, f);
    if (!over && !(CountOpen(at, f) && fits && !p.bar.HoldsAtBreak(TickMs(f.q, f.freq)))) return m;
    r.ctl.pos = at.pos;   // the position sync
    m.r2Was = r.ctl.pos.rung2On;
    if (over) { m.kind = Move::RateDown; m.reduced = f.reducedPredicted; m.ctl = LadderCtlBackstopTo(r.ctl, f.reducedPredicted <= f.budget ? 1 : 2); m.level = m.ctl.pos.level; }
    else { m.kind = Move::FlushUp; m.ctl = LadderCtlFlushUp(r.ctl, f.liftFits); }
    return m;
}

// The fast model is not loaded on this graph any more: rung 2 ends in place (level 0 was already sent)
inline Plan PlanRung2Lost(const Rungs& r) { Plan m; m.kind = Move::Rung2Lost; m.ctl = r.ctl; m.ctl.pos.rung2On = false; m.r2Was = r.ctl.pos.rung2On; return m; }

// What another thread wants of the admission state (a new graph's counts and grace; a grace after a start, Run or a seek; a swap's
// start, where its excuse counts of the log begin again) is posted:
// one word, folded where it is posted, taken at the tick top.
// A new graph is ONE event for the tick (F1): its writer posts (P), raises the ladder reset (R), then moves the word (W); the tick top reads
// the word (w), consumes the reset (r), then takes the posts (p). So a tick that reads a new graph's word has its reset and its post; a
// tick in flight on the old word leaves the post (R2: a post is keyed by the epoch of the graph word it belongs to). The host's two sequences
// (NewGraph, the top of AdmissionTick) are written in these orders; the rows of tests/contract/step_facts.cpp run every interleaving.
inline constexpr char kNewGraphWrite[] = "PRW", kTickTopRead[] = "wrp";
// R9: the facts the admission tick reads besides its own ladder state (the multiplier, the mode, reloading, the swap, the old graph) have ONE
// owner. They are private: written only by Facts::Run, read through facts->x. The graph word's two moves (the host's NewGraph and
// LadderEpochOnly) take the scope as a parameter, so a word and the facts of its graph change inside one scope. The gate is one word: low byte =
// scopes open, above = scopes begun (a count: nested scopes and writers on two threads need no lock). The tick reads the gate first (g), then
// the word (w), the posts (p) and the facts it reads before the lock (f); its one check (v) runs after the try lock, in the hold the swap and the
// old graph are read in. Its view holds only if no scope was open at g and the gate did not move up to v; else the window is left out
inline constexpr char kTickFactsRead[] = "gwpfv";
inline bool FactsMoved(uint32_t seen, uint32_t now) { return (seen & 255) != 0 || seen != now; }
// one Open of a change scope: one more open scope (the low byte FactsMoved reads) and one more change (the bits above it)
inline constexpr uint32_t kFactsGateOpen = (1u << 8) | 1u;
// R10: one row per host writer of a tick fact: what it writes, in the host's order (N a new graph: its post, its reset, its word; E the word
// alone; S the swap; O the old graph; F the multiplier; M the mode; L reloading), and whether the host's core lock holds the whole row.
// R14: the row RUNS the site: Facts::Run walks it, calls the site's step for each letter and stores that letter's fact from the value the step
// named (unnamed = kept), so a site cannot write a fact its row does not have. The rows of tests/contract/step_facts.cpp run the same runner
enum class Writer : uint8_t { QuickHandover, Retire, SwapStart, SwapHandover, SwapEnd, OldGone, Activate, Mode, Reloading, Reload, LateTakeOver, LiveApply };
struct WriterRow { const char* where; const char* seq; bool held; };
inline constexpr WriterRow kWriters[] = {
    { "quick start handover", "OF", true }, { "retire", "OSNF", true }, { "swap start", "S", true }, { "swap handover", "NO", true },
    { "a swap ends", "S", true }, { "the old graph goes", "O", true }, { "activation", "F", true }, { "mode", "M", false },
    { "reloading", "L", false }, { "reload", "FNL", false }, { "late reload take-over", "NFM", false }, { "live apply", "ENF", true },
};
template <class Mode, class Core, class Gate = std::atomic<uint32_t>> class Facts {
    Gate gate_{ 0 }; std::atomic<uint32_t> ran_{ 0 };   // ran_: the rows run so far, one bit per Writer (R23: the host logs each first run)
    struct { std::atomic<uint32_t> mult{ 4 }; std::atomic<Mode> mode{ Mode{} }; std::atomic<bool> reloading{ false }; bool swap = false; Core old{}; } v_;   // the field table: the plan's multiplier, the mode, reloading; the host's core lock guards swap (the handover in progress is a swap, not the quick start) and old
public:
    const auto* operator->() const { return &v_; }   // every reader: facts->mult
    uint32_t Seen() const { return gate_.load(); }
    uint32_t Ran() const { return ran_.load(); }
    struct Vals { std::optional<uint32_t> mult; std::optional<Mode> mode; std::optional<bool> reloading, swap; std::optional<Core> old; };   // named or kept (R18)
    class Change : public Vals {   // one run of a row: the values its steps name, and the gate, opened at the first write that changes a fact (R15)
        friend Facts; Facts& f_; bool open_ = false;
        explicit Change(Facts& f) : Vals{}, f_(f) {}
        ~Change() { if (open_) f_.gate_.fetch_sub(1); }
    public:
        void Open() { if (!open_) { f_.gate_.fetch_add(kFactsGateOpen); open_ = true; } }   // a graph move (N, E) opens it itself, before its word
    };
    template <class Step> void Run(Writer w, Step&& step)
    {
        Change c(*this); ran_.fetch_or(1u << unsigned(w));
        const auto at = [&](char a, auto& field, auto& v) { v.reset(); step(a, c); if (v && *v != field) { c.Open(); field = *v; } };   // R18: compared at the store, not with the value before a step that waited; a value that is there already opens nothing
        for (const char* a = kWriters[size_t(w)].seq; *a; ++a) switch (*a) {
            case 'F': at(*a, v_.mult, c.mult); break; case 'M': at(*a, v_.mode, c.mode); break; case 'L': at(*a, v_.reloading, c.reloading); break;
            case 'S': at(*a, v_.swap, c.swap); break; case 'O': at(*a, v_.old, c.old); break; default: step(*a, c);
        }
    }
};
// R22: the tick's exits before the step, in the host's order, ONE path (AdmissionTick and the replay of tests/contract/step_trace.cpp run it):
// not judged (admission off, one multiplier, reloading, not active); the core lock tried; the facts gate (R9, in that hold); the lock busy
// fewer than kBusyJudgeAfter windows in a row (lost); else judged with the lock, or from the delivery counts (P324). busyRun: the caller's count
inline constexpr int kBusyJudgeAfter = 3;
enum class Entry : uint8_t { NotJudged, FactsMoved, Busy, BusyJudged, Locked };
template <class TryLock, class MovedNow> Entry TickEntry(bool judged, TryLock&& tryLock, MovedNow&& moved, int& busyRun)
{
    if (!judged) return Entry::NotJudged;
    const bool locked = tryLock();
    if (moved()) return Entry::FactsMoved;
    if (locked) { busyRun = 0; return Entry::Locked; }
    return ++busyRun < kBusyJudgeAfter ? Entry::Busy : Entry::BusyJudged;
}
struct Posted { bool reset = false; int graceSet = -1, graceFloor = 0; bool swapStart = false; uint32_t graph = 0; };   // the counts start over; the grace is set (-1 = kept); then at least this; a swap started; the epoch of the graph word it belongs to
// The count rule a new graph carries (R1), one row per site: ladder = the ladder starts over (its reset is raised, the word moves to the next
// epoch); counts = the window history and the clean count start over; grace = the new graph's grace is set (else kept as it runs). The
// handover and the live FG change under the upscaler step keep both to the retire (P659, P707); the ladder's own half-step and the late
// reload's take-over keep the ladder (P667); the quick retire keeps the activation's grace, and the counts too with admission off;
// carry = a row that keeps the ladder lands the cap the live apply carried (the half-step; the take-over keeps the cap as it runs)
enum class Graph : uint8_t { SwapRetire, Reload, LiveMult, QuickRetire, QuickRetireOff, Handover, LiveFgUnderStep, HalfStep, LateTakeOver };
struct GraphRule { const char* where; bool ladder, counts, grace, carry = false; };
inline constexpr GraphRule kGraphRules[] = {
    { "swap retire", true, true, true }, { "reload", true, true, true }, { "live multiplier change", true, true, true },
    { "quick start retire", true, true, false }, { "quick start retire", true, false, false },
    { "handover", true, false, false }, { "live FG change under the upscaler step", true, false, false },
    { "the ladder's own half-step", false, true, true, true }, { "late reload take-over", false, true, true },
};
inline const GraphRule& RuleOf(Graph g) { return kGraphRules[size_t(g)]; }
inline Posted PostOf(const GraphRule& r, int grace) { return { r.counts, r.grace ? grace : -1, 0 }; }   // grace: the new graph's
inline Posted PostGrace(int atLeast) { return { false, -1, atLeast }; }
inline Posted PostSwapStart() { return { false, -1, 0, true }; }
inline uint64_t PostedPack(const Posted& p) { return uint64_t(p.graph) << 32 | (p.swapStart ? 1u << 17 : 0u) | (p.reset ? 1u << 16 : 0u) | uint32_t(p.graceSet + 1) << 8 | uint32_t(p.graceFloor); }
inline Posted PostedUnpack(uint64_t v) { return { (v >> 16 & 1u) != 0, int(v >> 8 & 0xFFu) - 1, int(v & 0xFFu), (v >> 17 & 1u) != 0, uint32_t(v >> 32) }; }
// the posts in their order as one: a set grace replaces a floor posted before it, a floor after it holds; the newer graph word is the key
inline Posted PostFold(Posted was, const Posted& add)
{
    was.reset = was.reset || add.reset; was.swapStart = was.swapStart || add.swapStart;
    if (int32_t(add.graph - was.graph) > 0) was.graph = add.graph;
    if (add.graceSet >= 0) { was.graceSet = add.graceSet; was.graceFloor = 0; }
    was.graceFloor = std::max(was.graceFloor, add.graceFloor);
    return was;
}
// the tick top's move: the evidence as the posts leave it; returns the grace
inline int TakePosted(Evidence& e, int grace, const Posted& p)
{
    if (p.reset) { e.histN = 0; e.good = 0; }
    return std::max(p.graceSet >= 0 ? p.graceSet : grace, p.graceFloor);
}

// R2: a post is taken by a tick that read its graph word or a newer one; a tick that read an OLDER word leaves the whole posted word in place
// (a floor or a swap start folded into it waits with it: its order against the set grace is in the fold). The writer of a new graph keys its
// post before the word moves: the epoch read + 1 (the word then moves by at least one, so a key is never ahead of the word)
inline bool PostDue(const Posted& p, uint32_t epochRead) { return int32_t(p.graph - epochRead) <= 0; }
template <class AtomicU64> inline void PostAdd(AtomicU64& word, Posted p, uint32_t graph)
{
    p.graph = graph;
    uint64_t was = word.load();
    while (!word.compare_exchange_weak(was, PostedPack(PostFold(PostedUnpack(was), p)))) {}
}
template <class AtomicU64> inline Posted PostTake(AtomicU64& word, uint32_t epochRead)
{
    uint64_t was = word.load();
    for (;;) {
        const Posted p = PostedUnpack(was);
        if (!PostDue(p, epochRead)) return {};
        if (word.compare_exchange_weak(was, 0)) return p;
    }
}

// What the host does after Commit: the grace (-1 = leave it) and, for a withdrawn lowering, the landing clock and serial
struct Done { int grace = -1; bool landBump = false; };

// The bookkeeping of a move whose store held. The tick top stores the pending half's and the cost ask's ends itself and passes
// the stored ctl with rung 2 as it was: Move::GiveUp, HalfLanded, CostLanded
inline Done Commit(Evidence& e, Pace& p, Rungs& r, const Plan& m, int64_t q, double freq, const Params& P = kParams)
{
    Done d;
    const double sinceReturn = r.rung2.at ? TickMs(q - r.rung2.at, freq) : -1.0;
    const auto down = [&](double holdS) { d.grace = P.graceDown; p.lastDown = q; p.holdUntil = q + int64_t(holdS * freq); p.lastProbe = q; ++p.changes; };
    const auto up = [&] { e.good = 0; e.histN = 0; e.scr.Reset(); d.grace = 0; p.lastUp = q; p.lastProbe = q; ++p.changes; };
    switch (m.kind) {
    case Move::Withdrawn: d.landBump = true; break;
    case Move::CostAsk:   // as a step, without the backoff doubling: the rate did not change
        e.histN = 0; e.good = 0; down(p.backoffS);
        r.lower.count = Rung2RetripsAfterEntry(r.lower.count, r.lower.at ? TickMs(q - r.lower.at, freq) : -1.0);
        e.scr.Reset(); break;
    case Move::Rung2: case Move::Down:
        if (LadderRank(m.ctl.pos) >= 2) p.bar.Gone(TickMs(q, freq));   // a count that came back just now did not hold
        if (p.changes && TickMs(q - p.lastUp, freq) < P.doubleWithinMs) p.backoffS = std::min(P.backoffMaxS, std::max(P.backoffMinS, p.backoffS * P.backoffFactor));
        if (m.ctl.pos.rung2On != m.r2Was) r.rung2Change = q;
        if (m.kind == Move::Rung2 && m.ctl.pos.rung2On && !m.r2Was && m.level == 0) r.rung2.count = Rung2RetripsAfterEntry(r.rung2.count, sinceReturn);
        e.histN = 0; e.good = 0; down(p.backoffS); e.scr.Reset(); break;
    case Move::GiveUp: if (m.ctl.pos.rung2On != m.r2Was) r.rung2Change = q; e.histN = 0; e.good = 0; down(p.backoffS); break;
    case Move::HalfLanded: case Move::Rung2Lost: if (m.ctl.pos.rung2On != m.r2Was) r.rung2Change = q; break;
    case Move::CostLanded: {   // the cheaper plan is judged on fresh windows; the window that straddles the landing is left out
        const LadderAdmReset ar = LadderCostLandAdm(true, e.histN, e.good, m.graceWas);
        e.histN = ar.histN; e.good = ar.good; d.grace = ar.grace;
        if (ar.scrReset) e.scr.Reset();
        break; }
    case Move::Rung2Up:
        r.rung2Change = q;
        if (LadderRung2Returned({ 0, m.r2Was, false }, m.ctl.pos)) r.rung2.at = q;
        up(); break;
    case Move::AskLowered: up(); break;
    case Move::CountUp: up(); d.grace = P.graceRun; p.bar.Came(TickMs(q, freq)); break;   // the first groups run cold
    case Move::RateRung2: r.rung2.count = Rung2RetripsAtOtherEntry(r.rung2.count, sinceReturn); r.rung2Change = q; down(P.rateHoldS); break;
    case Move::RateDown: if (m.r2Was && !m.ctl.pos.rung2On) r.rung2Change = q; down(P.rateHoldS); break;
    case Move::FlushUp: p.lastUp = q; p.bar.Came(TickMs(q, freq)); ++p.changes; break;
    default: break;
    }
    return d;
}

// a10/a12: the admission tick's decision as ONE step (facts in, actions out), in the tick's order: the entry exits (TickEntry), the rung-2
// poll, the flush (PlanFlush), the window's exits (Classify), the move (the backstop's PlanDown, else PlanJudged), the store and Commit;
// each exit with the reason the tick writes and its trace feed (2 judged, 1 lost, 0 hold excuse, -1 history reset). e04b: two phases:
// the host reads every fact first (TickEntry on its try-lock and facts gate, then the facts that entry admits), then this decides
// over them; one port, store(plan): the host's one store (false = lost to a new graph: no Commit, the state after the plan, the
// dropped row). The counters and lines are the host's
enum class Exit : uint8_t { NotJudged, FactsMoved, Busy, Flush, NotRunning, Backstop, Overlap, HoldExcuse, Grace, SwapExcuse, SwapHold, Judged };
struct TickState { Evidence e; Pace p; Rungs r; int busyRun = 0; Breaks brk; };   // brk: the breaks this step has acted on (given.h)
// S3c: statsOk / r2Avail = the rung-2 poll's facts (a locked window's stats read; the fast model loaded on this graph); statsOk false = no poll
struct TickFacts { bool judged = false, lock = false, moved = false, statsOk = false, r2Avail = true; Breaks brk; WindowFacts w; MoveFacts m; };   // the try-lock's and the facts gate's results as read; brk: the film's breaks now
// why: none for Held (no row); lost: the rung-2 poll's plan when its store held; held / dropped: the move's store held / was lost;
// done: Commit's (the landing clock); grace: the grace the host sets (-1 = leave it)
struct TickOut { Exit exit = Exit::NotJudged; Entry entry = Entry::NotJudged; Window win; Plan mv, lost; const char* why = nullptr; int feed = -1; TickState s; Done done; bool held = false, dropped = false; int grace = -1; };
inline const char* DroppedWhy(Move k)   // a lost store's row; FlushUp keeps the flush's own row
{
    switch (k) {
    case Move::FlushUp: return nullptr;
    case Move::RateRung2: return "rate change rung 2 dropped: a new graph came in";
    case Move::RateDown: return "rate change step dropped: a new graph came in";
    case Move::Rung2Up: return "rung 2 return dropped: a new graph came in";
    case Move::AskLowered: return "upscaler ask lower dropped: a new graph came in";
    case Move::CountUp: return "count back dropped: a new graph came in";
    default: return "step down dropped: a new graph came in";
    }
}
inline const char* MoveWhy(Move k)
{
    switch (k) {
    case Move::Held: return nullptr;
    case Move::Withdrawn: return "held upscaler lowering withdrawn (rate held)";
    case Move::CostAsk: return "upscaler step asked (rate held)";
    case Move::Rung2: return "stepped down to rung 2 (fast model, rate held)";
    case Move::Down: return "stepped down";
    case Move::Rung2Up: return "stepped up from rung 2";
    case Move::AskLowered: return "upscaler ask lowered";
    case Move::CountUp: return "the count comes back (time to spare)";
    case Move::RateRung2: return "playback rate change: rung 2 (history reset)";
    case Move::RateDown: return "playback rate change: stepped down (history reset)";
    default: return "history pushed, keep";
    }
}
// s.busyRun: as TickEntry left it (entry = its result)
template <class Store> TickOut TickDecide(TickState s, Entry entry, const TickFacts& f, Store&& store, const Params& P = kParams)
{
    TickOut o; o.entry = entry;
    MoveFacts m = f.m;   // the move's facts; a held rung-2-lost store turns the word's rung 2 off (the host read it before the store)
    const auto out = [&](Exit x, const char* why, int feed) { o.exit = x; o.why = why; o.feed = feed; o.s = s; return o; };
    if (o.entry == Entry::NotJudged) { NotJudged(s.e); return out(Exit::NotJudged, "not judged: admission off, single multiplier, reloading or not active (history reset)", -1); }
    if (o.entry == Entry::FactsMoved) return out(Exit::FactsMoved, "skipped: the graph's facts moved since this tick's top (this window is lost)", 1);
    if (o.entry == Entry::Busy) return out(Exit::Busy, "skipped: the core lock was busy (this window is lost)", 1);
    if (f.statsOk && !f.r2Avail && s.r.ctl.pos.rung2On)   // P497: rung 2 off where the fast model is not loaded (a lost store: the tick goes on)
        if (const Plan l = PlanRung2Lost(s.r); store(l)) { o.lost = l; s.r.ctl = l.ctl; m.rung2On = l.ctl.pos.rung2On; Commit(s.e, s.p, s.r, l, m.q, m.freq, P); }
    o.mv.level = m.level;
    const auto put = [&](Exit x, const char* why, int feed) {   // the move's one store: Held and keep (None) never store
        if (o.mv.kind == Move::None || o.mv.kind == Move::Held) return out(x, why, feed);
        if (!store(o.mv)) { o.dropped = true; if (const char* d = DroppedWhy(o.mv.kind)) { why = d; feed = -1; } return out(x, why, feed); }
        o.held = true; s.r.ctl = o.mv.ctl; o.done = Commit(s.e, s.p, s.r, o.mv, m.q, m.freq, P);
        if (o.done.grace >= 0) o.grace = o.done.grace;
        return out(x, why, feed);
    };
    if (f.brk != s.brk) {   // a break counts as acted on only here, and only when its move's store held: at the exits above, or lost, the next window finds it
        m.rateChanged = f.brk.speed != s.brk.speed;
        o.mv = PlanFlush(s.e, s.p, s.r, m, P);
        const Breaks was = std::exchange(s.brk, f.brk);
        put(Exit::Flush, o.mv.kind == Move::RateRung2 || o.mv.kind == Move::RateDown ? MoveWhy(o.mv.kind) : "flush or rate change (history reset)", -1);
        if (o.dropped) o.s.brk = was;
        return o;
    }
    o.win = Classify(s.e, s.p, f.w, SharesOf(policy::OrderOf(m.preset.v).policy), P);
    if (o.win.graceUsed) o.grace = f.w.grace - 1;
    if (LadderRank({ m.level, false, s.r.ctl.pos.halfOn }) < 2) s.p.bar.Ran(s.e.good * P.windowMs);
    switch (o.win.cls) {
    case WinClass::NotRunning: return out(Exit::NotRunning, "not judged: not running (history reset)", -1);
    case WinClass::Backstop: o.mv = PlanDown(s.e, s.r, m, true, false); return put(Exit::Backstop, MoveWhy(o.mv.kind), 2);
    case WinClass::Overlap: return out(Exit::Overlap, AdmissionOverlapLeftOut(f.w.swap.oldAttached, f.w.swap.open, f.w.swap.msSinceHandover), 2);
    case WinClass::HoldExcuse: return out(Exit::HoldExcuse, "left out: hold excuse", 0);
    case WinClass::Grace: return out(Exit::Grace, "grace window, left out (not severe)", 2);
    case WinClass::SwapExcuse: return out(Exit::SwapExcuse, f.w.busyJudged ? "left out: swap excuse (lock busy: live swap flags, last locked costs)" : "left out: swap excuse", 2);
    case WinClass::SwapHold: return out(Exit::SwapHold, o.win.path == LadderWinPath::RetryHold ? "left out: a failed swap's retry waits, the ladder takes no step [S6b]" : "left out: a swap is open, the ladder takes no step [P726]", 2);
    default: o.mv = PlanJudged(s.e, s.p, s.r, o.win, m); return put(Exit::Judged, MoveWhy(o.mv.kind), 2);
    }
}

}  // namespace pm::step
