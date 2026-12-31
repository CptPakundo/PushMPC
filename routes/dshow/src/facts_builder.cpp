// The DirectShow route's facts builder (plan row e04b): the two ticks (the admission tick on the delivery thread, the Auto
// loop) and their ladder / Auto helpers read the filter's facts, call the one step rule in logic/auto and apply its output.
// The filter's COM shell (create, teardown, interfaces, pages) is in registration.cpp.
#include <streams.h>
#include <initguid.h>
#include "routes/dshow/src/filter.h"
#include "base/bounded_calls.h"   // WhileWaiting
#include <algorithm>
#include <utility>
#include <cmath>
#include <cstring>
#include "pushmpc/unlocks.h"            // T5b: vendor unlocks (off switches, self-test results)
#include "PushMpcShows.h"
#include "routes/dshow/src/ids.h"
#include "routes/dshow/src/graph_life.h"
#include "routes/dshow/src/page_status.h"
#include "routes/dshow/src/source_measure.h"
#include "logic/auto/step/tick.h"   // e04b: the Auto tick past its stations (phase 2, pure)

void CPushMpcFilter::NewGraph(FactsChange& ch, pm::step::Graph site, int level, int grace, int cap)
{
    ch.Open();   // R15: a graph move opens the scope itself, before its word
    const pm::step::GraphRule& rule = pm::step::RuleOf(site);   // R1: the count rule is the site's row
    AdmPost(pm::step::PostOf(rule, grace), rule.ladder);   // F1: a new graph is ONE event for the admission tick (pm::step::kNewGraphWrite): the post first, the word last; the tick reads the other way round
    if (!rule.ladder) { if (rule.carry) m_capAtLastLiveApply = cap; return; }   // P667: the ladder's own half-step and the late take-over keep the ladder (the half-step lands its cap)
    m_rung2Avail = false;
    m_ladderReset = true;   // P645: m_rungs.ctl at the next admission tick top (raised before the word, so the tick re-reads)
    m_capAtLastLiveApply = 0; m_halfEvenFor = 0; m_ladPub.fetch_and(pm::kLadderPubNoNext); m_ladLiftFits = false;   // P667: no carried cap and no evenness from the old graph; P676: no cost step either
    // P721: the new graph keeps the cost ask + pending unless everything starts over (closes the one-tick gap where Auto read ask 0
    // between the landing swap's retire and the next admission tick's re-seed; the re-seed brought the same bits back)
    if (pm::LadderUnpack(pm::LadderWordNewGraph(m_ladWord, level, !AnewWaits())).pos.rung2On) Log(std::format("FG ladder: rung 2 -> normal model ({}: the new graph starts on the normal model) [P498]", rule.where));
    m_ladLandQpc = Qpc();   // P749: the landing clock first, then the serial (the delivery side reads them the other way round)
    m_ladWakeSerial++;   // P745: Auto republishes the cost code within ~50 ms (not up to 1 s)
}
// the next film or the user's own change: nothing given up, nothing held, on the graph that runs too (the break posted before the word, as a new graph's
// reset; the code Auto offered counted from what was given up)
void CPushMpcFilter::StartOver()
{
    pm::step::PostBreak(m_breaks, pm::step::Broke::Anew);
    m_ladMultHoldClear = true; m_ladPub.fetch_and(pm::kLadderPubNoNext); m_ladderReset = true;
    pm::LadderWordNewGraph(m_ladWord, 0);
    m_ladLandQpc = Qpc(); m_ladWakeSerial++;   // P749, P745: as a landing
}
void CPushMpcFilter::LadderEpochOnly(FactsChange& ch)
{
    ch.Open();
    m_ladPub.fetch_and(pm::kLadderPubNoNext); m_ladLiftFits = false;   // CAD-23: the lift fit is republished for the new graph with the cost code
    pm::LadderWordEpochOnly(m_ladWord, m_ladEpochOnlyTo);
    m_ladLandQpc = Qpc();   // P749: the landing clock first, then the serial
    m_ladWakeSerial++;   // P745: Auto republishes the cost code within ~50 ms (not up to 1 s)
}
bool CPushMpcFilter::LadderStore(const pm::LadderCtl& c)
{
    if (pm::LadderCostFreshAsk(c, m_ladCostMem)) m_ladCostSeen = 0;   // P694: before the publish (Auto may answer the fresh ask at once); a failed store: Auto republishes
    if (!pm::LadderWordStore(m_ladWord, m_ladSeen, c.pos, c.cap, c.costAsk, c.costPending)) {   // P681: + the cost ask (m_rungs.ctl owns it)
        const uint64_t now = m_ladWord.load();   // P699: word first, then the marker; an epoch-only bump keeps the ctl (the next tick redoes the step)
        if (!pm::LadderEpochOnlyMove(m_ladSeen, now, m_ladEpochOnlyTo.load())) m_ladderReset = true;
        return false;
    }
    m_rungs.ctl = c; LadCostRemember();   // P683: the cost rung's memory follows every published step
    return true;
}

// Round 6: the armed held-frame route's measured work from pushcore's route block: the hosts' one reader
// (PushMpcRouteCost.h, the mpv engine uses the same one; round 12b adds whether the compose carried line art)
static pm::RouteCost RouteCostOf(const PushCoreStats& st, bool ok) { return pm::RouteCostFromStats(st, ok); }
// e04b: the admission window's cost facts, a pure facts builder (reads its arguments, writes nothing; the tick's gather is the
// carrier): the budget (the share of the source interval a full group may cost), the full / reduced cost ratio, the held-frame
// route's term, the full-group prediction and its fit, the reduced prediction (the move's facts)
struct AdmCostFacts { double budget = 0, ratio = pm::step::kParams.ratioDefault, routeMs = 0, groupFull = -1, predictedFull = -1, reducedPredicted = 0; bool fullFits = false; };
static AdmCostFacts AdmCostFactsOf(const PushCoreStats& st, bool statsOk, double planStepMs, REFERENCE_TIME atpf)
{
    AdmCostFacts f;
    f.budget = (planStepMs > 0 ? planStepMs : double(atpf) / 1e4) * pm::step::kParams.budgetFrac;
    if (st.fullCostWindowMs > 0 && st.reducedCostWindowMs > 0) f.ratio = std::clamp(st.fullCostWindowMs / st.reducedCostWindowMs, pm::step::kParams.ratioMin, pm::step::kParams.ratioMax);
    // round 6: the armed held-frame route's measured work (source repair, hold compose, the test) is GPU time the graph's
    // stage costs do not contain; it is added to every prediction as its own term (it does not scale with the group)
    f.routeMs = pm::RouteMeanMs(RouteCostOf(st, statsOk));
    const bool reducedRecent = st.reducedCostRecentN >= 8 && st.reducedCostRecentMs > 0;
    if (st.fullCostRecentN >= 8 && st.fullCostRecentMs > 0) f.groupFull = st.fullCostRecentMs;
    else if (reducedRecent) f.groupFull = st.reducedCostRecentMs * f.ratio;
    f.predictedFull = f.groupFull > 0 ? f.groupFull + f.routeMs : -1;
    f.fullFits = f.predictedFull > 0 && f.predictedFull <= f.budget;
    f.reducedPredicted = (reducedRecent ? st.reducedCostRecentMs : f.groupFull / f.ratio) + f.routeMs;
    return f;
}
// e04b (F9): AutoLoop's pushcore-stats facts, a pure facts builder (reads its arguments, writes nothing; the tick's stats block
// is the carrier): the deband pass's cost, the NR cut count, the anime upscaler, the route read (valid, cost), the read
// itself, a changed FG backend and the held-drawing share
struct AutoStatsFacts { double debandMs, heldShare; int animeSrModel; uint64_t nrCoreNow; bool nrCoreRead, routeValid, read, fgChanged, heldCounts; pm::RouteCost route; };
static AutoStatsFacts AutoStatsFactsOf(const PushCoreStats& st, bool ok, const pm::step::GraphFacts& g, uint32_t fgRunWas)
{
    AutoStatsFacts f{};
    f.debandMs = ok && st.debandActive ? st.debandMs : -1.0;
    f.nrCoreRead = ok; f.nrCoreNow = f.nrCoreRead ? st.cutGuardCuts : 0;   // W3c-2
    const bool animeSrRuns = pm::step::AnimeSrRuns(ok, st.animeSrModel, double(st.animeSrMs));
    f.animeSrModel = animeSrRuns ? int(st.animeSrModel) : -1;
    f.routeValid = pm::step::RouteReadValid(ok, g);
    f.route = RouteCostOf(st, ok);
    f.read = ok;
    f.fgChanged = st.fgBackend != fgRunWas;
    f.heldCounts = pm::step::HeldShareCounts(st.heldActive != 0, st.heldTested);
    f.heldShare = st.heldRatioPermille / 1000.0;
    return f;
}
// e04b (F19): what pushcore runs (FG method, upscaler, cut guard, its note, subtitle hold, steady logos) as the stats block last
// read it, a pure facts builder on a copy of the last value (kept while the core does not answer); the tick's later blocks read
// it, the stats block carries it into the members other files read
struct AutoRunFacts { uint32_t fgRun, srRun, subtitleState, subtitlePixels, hudState, hudPixels; bool cutGuardRun; std::wstring note; };
static AutoRunFacts AutoRunFactsOf(AutoRunFacts r, const PushCoreStats& st, bool read)
{
    if (!read) return r;
    r.fgRun = st.fgBackend; r.srRun = st.srMethod; r.cutGuardRun = st.cutGuardActive != 0; r.note = Widen(st.fgNote);
    r.subtitleState = st.subtitleHoldState; r.subtitlePixels = st.subtitleHoldPixels;
    r.hudState = st.hudLockState; r.hudPixels = st.hudLockPixels;
    return r;
}
// e04b (F19): the status page's "what runs" text from the run facts, the applied graph and the choice (pure)
static std::wstring RunningTextOf(const AutoRunFacts& r, const PushCoreSettings& applied, const pm::Gpu& labelGpu, const pm::Choice& c)
{
    const pm::FgMethod rm = pm::MethodOf(r.fgRun);
    const int rq = pm::CoreFgQuality(rm, applied);
    std::wstring running = !pm::KnownFg(r.fgRun) || applied.multiplier < 2 ? std::wstring(L"off")
            : std::format(L"{} {}x{}, cut guard {}", pm::FgMethodLabel(rm, labelGpu), std::min<int>(int(applied.multiplier), pm::MaxMultiplier(rm, labelGpu.core)),
                          *pm::QualityName(rm, rq) ? std::wstring(L" ") + pm::QualityName(rm, rq) : std::wstring(), std::wstring(r.cutGuardRun ? L"on" : L"off"));
    if (applied.multiplier >= 2 && pm::KnownFg(r.fgRun) && (r.subtitleState == 1 || r.subtitleState == 2 || r.subtitleState == 3))   // 4 = Auto, nothing holding: nothing to say
        running += r.subtitleState == 1 ? (r.subtitlePixels ? std::format(L", subtitle hold on ({} px held)", r.subtitlePixels) : std::wstring(L", subtitle hold on"))
                 : r.subtitleState == 2 ? std::wstring(L", subtitle hold unavailable") : std::wstring(L", subtitle hold not with this method");
    if (applied.multiplier >= 2 && pm::KnownFg(r.fgRun) && (r.hudState == 1 || r.hudState == 2 || r.hudState == 3))   // 4 = Auto, no still overlay found: nothing to say
        running += r.hudState == 1 ? (r.hudPixels ? std::format(L", steady logos on ({} px)", r.hudPixels) : std::wstring(L", steady logos on"))
                 : r.hudState == 2 ? std::wstring(L", steady logos unavailable") : std::wstring(L", steady logos not with this method");
    if (applied.multiplier >= 2 && r.fgRun <= PUSHCORE_FG_NVOF && applied.heldFrames && applied.heldFrames != PUSHCORE_HELD_FLASH_ONLY)
        running += c.animation ? L", animation: " + c.animNote : std::wstring(applied.heldFrames >= 2 ? L", held frames re-timed" : L", held frames re-timed when found");
    if (!r.note.empty()) running += L" (" + r.note + L")";
    return running;
}
// e04b (F19): the Auto tick's facts, one per tick: the stats part and the run part, both filled at the stats station
struct AutoTickFacts { AutoStatsFacts stats; AutoRunFacts run; };
// e04b (F9): the admission window's locked facts, a pure facts builder (reads its arguments, writes nothing; the gather's
// locked window is the carrier): the swap's overlap and its clock, an old graph still attached, a part A <-> B plan flip, the
// half-step's sources (the live multiplier ceiling from the stats, the running graph k and plan, the ladder epoch)
struct AdmLockedFacts { bool swapOpen, oldAttached, planFlip; double swapMs; int64_t lastSwapQpc; int liveMax, graphK, planK; uint32_t plan, epoch; };
static AdmLockedFacts AdmLockedFactsOf(bool swap, int64_t swapQpc, bool old, int64_t q, uint32_t plan, uint32_t mult, uint32_t lastPlan,
                                       const PushCoreStats& st, bool statsOk, uint64_t ladSeen)
{
    AdmLockedFacts f{};
    f.swapOpen = swap; f.swapMs = swap ? QpcMs(q - swapQpc) : -1; f.lastSwapQpc = swap ? swapQpc : 0;
    f.oldAttached = old;
    f.planFlip = plan != lastPlan; f.plan = plan;
    f.epoch = pm::LadderUnpack(ladSeen).epoch;
    f.liveMax = pm::LadderLiveMultMax(statsOk, st.liveMultiplierMax);
    f.graphK = int(mult); f.planK = int(plan);
    return f;
}
// e04b (F19): the admission tick's facts, one per tick: each part is filled at its station (lock: Poll's locked window; cost:
// Move) and the code below a station reads the part, not the member the carrier writes from it
struct AdmFacts { bool locked = false; AdmLockedFacts lock{}; AdmCostFacts cost; };
// e04b: the half-step's sources (pure): this tick's locked facts, else the last locked tick's (the members the locked branch
// carries; lastOk = their stats were read and their epoch is this tick's)
static pm::LadderHalfSrc HalfSrcOf(const AdmFacts& fx, bool statsOk, int graphK, bool lastOk, int liveMax, bool handover, int planK, bool autoOwns, int evenFor)
{
    if (fx.locked) return { fx.lock.graphK, statsOk, fx.lock.liveMax, fx.lock.oldAttached, autoOwns, evenFor, fx.lock.planK };
    return { graphK, lastOk, liveMax, handover, autoOwns, evenFor, planK };
}
// e04b (F19): the window row's cost and transition facts (the screen gate's inputs), a pure facts builder on a copy of the row:
// this tick's cost facts, or the last locked figures when <= 1 s old; lastCostQpc / plan are this tick's when it had the lock
static pm::AdmCsvRow AdmRowCostOf(pm::AdmCsvRow r, const PushCoreStats& st, bool statsOk, int busyRun, const AdmCostFacts& cf, int64_t q,
                                  int64_t lastCostQpc, double lastPredictedFull, bool swapOpen, bool oldAttached, bool trOpen, int64_t trStart,
                                  int64_t trHo, bool quickPhase, int64_t td, bool straddle, uint32_t plan, int level, double planStepMs)
{
    r.statsOk = statsOk; r.busyRun = busyRun; r.fullRecentMs = st.fullCostRecentMs; r.fullRecentN = int(st.fullCostRecentN);
    r.reducedRecentMs = st.reducedCostRecentMs; r.reducedRecentN = int(st.reducedCostRecentN); r.ratio = cf.ratio; r.routeMs = cf.routeMs;
    r.predictedFull = cf.predictedFull; r.budget = cf.budget;
    r.costAgeMs = lastCostQpc ? QpcMs(q - lastCostQpc) : -1.0;
    const double pf = statsOk ? cf.predictedFull : (r.costAgeMs >= 0 && r.costAgeMs <= 1000.0 ? lastPredictedFull : -1.0);
    r.scr.costKnown = pf > 0; r.scr.costOver = pf > 0 && pf > cf.budget;
    r.swapOpen = swapOpen; r.oldAttached = oldAttached; r.trOpen = trOpen; r.quickPhase = quickPhase;
    r.msSinceSwapStart = trStart ? QpcMs(q - trStart) : -1.0; r.msSinceHandover = trHo ? QpcMs(q - trHo) : -1.0;
    r.msSinceTeardown = td ? QpcMs(q - td) : -1.0;
    r.scr.transition = swapOpen || oldAttached || r.quickPhase || trOpen || (td && r.msSinceTeardown < pm::kScrTeardownMs) || straddle;
    // P456: a straddling window: the expected figure would need the multiplier of the graph that delivered each frame,
    // which the filter does not record: unknown (expected 0), a transition window (never missing, no backstop count)
    if (straddle && r.scr.unknown == pm::ScrUnknown::No) r.scr.unknown = pm::ScrUnknown::Straddle;
    r.scr.expected = r.scr.qpOk && r.scr.unknown == pm::ScrUnknown::No ? pm::ScrExpected(pm::WindowStepMs(plan, level, planStepMs, r.srcStepMs), r.mult, level, r.refreshHz, r.winMs) : 0;
    return r;
}
// W3c-2: a new file (ResetSourceMeasures): the NR cut hold starts again; the Auto tick below runs the hold (pm::NrCutHold)
void CPushMpcFilter::RestartNrHold() { m_nrCut = 0; m_nrNewFile = true; }
// e04b (A): the Auto plan's state, written here by its owner when the graph's life asks (m_autoLock held by the caller).
// The open adopts Auto's choice: the choice, the applied settings, the walk preset, the display and source the plan was made for
void CPushMpcFilter::AdoptOpenPlanLocked(const pm::Settings& u, const pm::Choice& c, const PlanSettings& ps)
{
    m_choice = c; m_applied = ps; LadPubEdit([&](pm::LadderPub& p) { p.walk = pm::policy::Resolve(u.preset).h; }); m_appliedDisplay = m_display; { const pm::Source si = SourceInfo(); m_appliedSrc = { si.fps, si.nCad }; }
    m_planContent = m_contentClass.load() * 2 + (m_contentCg.load() ? 1 : 0); m_holdsDeferredLogged = false; m_holdsSwapRefused = false;
    m_haveChoice = true;
}
// P765: a dropped plan: the swap retry (CAD-14: a drop re-arms a re-ask; S6b: the wait starts here), pending = applied = the running graph
void CPushMpcFilter::DropPlanLocked(bool swapFailed)
{
    if (const uint64_t k = std::hash<std::wstring>{}(GraphKey(m_pending)); swapFailed) m_swapRetry.Fail(k, QpcMs(Qpc())), m_retryWaitEndMs = m_swapRetry.WaitEndMs(); else m_swapRetry.Asked(k, false);
    m_pending = m_runSettings; m_applied = m_runSettings; m_pendingLadCap = 0;
}
// the open's rate re-check kept the plan: the measured rate, the same choice (source_measure.cpp)
void CPushMpcFilter::KeepOpenPlanLocked(double fps, const pm::Choice& c) { m_appliedSrc.fps = fps; m_choice = c; }
// the window's display Auto plans for and the refresh the deliverer paces by (P71: LeadUs), written together (connect, open, every tick)
void CPushMpcFilter::UpdateDisplay(const pm::Display& d) { std::lock_guard<std::mutex> lk(m_autoLock); m_display = d; m_leadHz = d.refreshHz; }
// a seamless swap refused for the holds alone: pending and applied keep the running graph's holds, the refusal with them; the pending plan back (reload.cpp)
CPushMpcFilter::PlanSettings CPushMpcFilter::HoldsKeptLocked(decltype(PushCoreSettings::holdFlags) running) { pm::KeepRunningHolds(m_pending, m_applied, running, m_holdsSwapRefused); return m_pending; }
// FG admission, ported from the fork (PushFps.cpp AdmissionTick, M2c): 250-ms windows of generated frames delivered /
// late (dropped late here, or Deliver returned after half an output interval); step down after two bad windows (or
// four mild ones from full groups); step up when pushcore's measured cost predicts that full groups fit 92 % of the
// source interval in stream time; a flush keeps the level and re-decides it at once from the measured cost.
void CPushMpcFilter::AdmissionTick()
{
    const int64_t q = Qpc();
    const pm::step::Breaks brk = pm::step::BreaksOf(m_breaks.load());
    constexpr double kAgainMs = 40;   // of a window's 250: as long as the ladder may wait for the lock
    const double sinceMs = QpcMs(q - m_admQpc);
    if (m_brkLooked == brk && sinceMs < pm::step::kParams.windowMs) return;   // a new break is looked at at once; one the step could not act on, at the next window
    if (sinceMs < pm::step::kParams.windowMs + kAgainMs && !std::unique_lock<std::mutex>(m_coreLock, std::try_to_lock)) return;   // another thread's call has the lock this moment: the window waits for the next look
    m_brkLooked = brk;
    const bool flushed = brk != m_brkTaken, rateChanged = brk.speed != m_brkTaken.speed;
    const double ladDtMs = m_admQpc ? QpcMs(q - m_admQpc) : 0.0; const bool retryWait = QpcMs(q) < m_retryWaitEndMs.load();   // S6b: the retry wait, read once (ladder tick + window)
    m_admQpc = q;
    const pm::LadderPub ladPub = pm::LadderPubUnpack(m_ladPub.load()); const pm::WalkPolicy ladWalk{ pm::policy::Ref{ ladPub.walk } }; const pm::LadderOrder& ladOrder = pm::policy::OrderOf(ladWalk.v);   // S18 (F-f): Auto's publish, read once per tick
    for (uint32_t i = 0, ran = m_facts.Ran(); i < std::size(pm::step::kWriters); ++i)   // R23: each writer row's first run, one line (which rows a run executed)
        if ((ran & ~m_factsLogged) >> i & 1) { Log(std::format("tick facts: writer row '{}' ran", pm::step::kWriters[i].where)); m_factsLogged |= 1u << i; }
    // P645: a new graph's ladder reset (raised off this thread by NewGraph), then the pending half's tick and the cap sweep;
    // stored only on a change (half off: pending never set, cap 0 -> no store, as before)
    // P648: republish zeros on the consume; the tick's view of level + rung 2 is re-read EVERY tick (the copier's writes win)
    // P659: the word is read FIRST, then the reset consumed (the copier raises the reset before its word): a new graph after this
    // read fails every store of this tick (epoch changed) and re-raises the reset; one read before it sees the reset here
    // P659 (critic): an epoch moved since the last tick's view also resets m_rungs.ctl (a reset consumed against the old word)
    pm::LadderTickTopOut ladTop;
    {
        m_factsSeen = m_facts.Seen();   // R9: the gate before the word (pm::step::kTickFactsRead)
        const uint64_t wNow = m_ladWord.load();
        const uint32_t epochOnlyTo = m_ladEpochOnlyTo.load();   // P699: after the word (the bump stores the marker first)
        const bool resetRaised = m_ladderReset.exchange(false);
        // P683 (B2b-1): starting over clears the cost memory (read after the word: its writer posts before it); then the memory re-seeds the cost
        // fields (identity on a ctl that kept them; after a reset the ask, pending + its timer, taken and dead come back)
        const uint16_t anew = pm::step::BreaksOf(m_breaks.load()).anew;
        const bool srcChanged = m_anewTaken.exchange(anew) != anew;
        if (srcChanged) m_pace.bar = {};   // what failed before bars nothing after it
        // P721: reset (P699: an epoch-only bump is no reset), clear, re-seed, pos + cap from the word, the cost signal (P690: inert
        // unless a cost ask is pending), the tick, the sweep and the publish signal: one pure step (LadderTickTop)
        ladTop = pm::LadderTickTop(m_rungs.ctl, ladWalk, m_ladCostMem, resetRaised, m_ladSeen, wNow, epochOnlyTo, srcChanged,
                                   pm::LadderCostSeenUnpack(m_ladCostSeen.load()), m_trSwapOpen.load(), m_halfGraphK.load(), ladDtMs, retryWait);   // CAD-19: the graph k (P648 landed, P667 lift)
        m_ladSeen = wNow;
        if (ladTop.reset) m_ladHalfPub = 0;   // P663: no frozen half survives a new graph
        m_ladCostMem = ladTop.mem;
        m_rungs.ctl = ladTop.was;
    }
    // F1: the posts are taken AFTER the word read and the reset consume (pm::step::kTickTopRead): a tick that sees a new graph's word sees its post
    const pm::step::Posted posted = pm::step::PostTake(m_admPosted, pm::LadderUnpack(m_ladSeen).epoch);   // a05: what other threads posted since the last tick; R2: a post of a newer graph word than the one read above stays for that graph's tick
    m_admGrace = pm::step::TakePosted(m_ev, m_admGrace, posted);
    if (posted.swapStart) { m_admSwapLogs = 0; m_admSwapWins = 0; m_admSwapLate = 0; }   // P278: the swap's excuse counts start again
    pm::AdmRec rec;   // S2a: the record (log-only); S2b: its entry state is the one the beside-call's entry is given (snap, below)
    {
        pm::LadderCtl nc = ladTop.nc;
        // P683: the cost terms compare against the word just read (P721: a new graph keeps its ask, a source change clears it; a re-seeded ask
        // that differs from the word is published again)
        const bool posOrCap = ladTop.publish;   // P681: the cost ask is in the word too
        const bool landed = m_rungs.ctl.pending && !nc.pending && !nc.halfDead, gaveUp = m_rungs.ctl.pending && !nc.pending && nc.halfDead;
        const pm::LadderCostEnd costEnd = ladTop.costEnd;   // P764: from the transition (a failed lowering sets lowerDead, not costDead)
        const bool costLanded = costEnd.landed, costGaveUp = costEnd.gaveUp;
        const int costAskWas = m_rungs.ctl.costAsk, costTakenWas = m_rungs.ctl.costTaken;   // P756: before the store (it overwrites m_rungs.ctl)
        const bool r2Was = m_rungs.ctl.pos.rung2On; const int capWas = m_rungs.ctl.cap;
        bool stored = true;
        if (posOrCap) stored = LadderStore(nc); else { m_rungs.ctl = nc; LadCostRemember(); }   // P683: the pending timer too
        if (stored) {   // P659: a lost store = a new graph came in: no bookkeeping, no line
        // P648: the pending half's bookkeeping (one line each; the on-screen kit greps "the half-step landed" / "the half-step gave up")
        if (landed || gaveUp) {   // the tick top stored the ctl; GiveUp -> 2X: as a step down (history, grace, hold, change count)
            pm::step::Plan hp; hp.kind = gaveUp ? pm::step::Move::GiveUp : pm::step::Move::HalfLanded; hp.ctl = nc; hp.r2Was = r2Was;
            if (const pm::step::Done d = pm::step::Commit(m_ev, m_pace, m_rungs, hp, q, QpcFreq()); d.grace >= 0) m_admGrace = d.grace;
        }
        if (landed) Log(std::format("FG ladder: the half-step landed at {}x (the cap held) [P648]", capWas));
        if (gaveUp) Log(std::format("FG ladder: the half-step gave up ({}x not applied within {:.0f} s) -> 2X midpoints; no half-step on this graph [P648]", capWas, pm::kHalfPendingMaxMs / 1000.0));
        // P681 (B2a): the per-frame-cost rung's end (the next confirmed bad window takes the frame-rate step after a give-up)
        if (costLanded && ladTop.costSame) {   // P787: a lowering with nothing dearer to build: no rebuild, so no window reset, no hold
            Log(std::format("FG ladder: {} ask lowered without a rebuild (cap code {} -> {}: the dearer code plans the running graph, nothing dearer to build; no retry timer, no hold) [P787]", pm::LadderStepName(ladOrder, costTakenWas, nc.costTaken), costTakenWas, nc.costTaken));
        }
        else if (costLanded) {
            // P707 (orchestrator 12-06): the cheaper plan is judged on fresh windows (no frame-rate step from windows before the landing)
            // P713 (c): no catastrophic step from pre-landing windows (the screen gate starts over too)
            pm::step::Plan cl; cl.kind = pm::step::Move::CostLanded; cl.graceWas = m_admGrace;
            m_admGrace = pm::step::Commit(m_ev, m_pace, m_rungs, cl, q, QpcFreq()).grace;
            // P809: the deband step (code 5) is named as such; codes 1-4 keep the upscaler wording
            if (costEnd.lowering) Log(std::format("FG ladder: {} step landed (recovery: cap code {} -> {}, the dearer per-frame graph runs at the same frame rate; window history cleared [P707]) [P756]", pm::LadderStepName(ladOrder, costTakenWas, nc.costTaken), costTakenWas, nc.costTaken));
            else Log(std::format("FG ladder: {} step landed (cap code {}: the cheaper per-frame graph runs at the same frame rate; window history cleared [P707]) [P681]", pm::LadderStepName(ladOrder, nc.costTaken), nc.costTaken));
        }
        if (costGaveUp && costEnd.lowering) Log(std::format("FG ladder: {} step gave up (recovery: cap code {} did not land; the cheaper graph at code {} keeps running, no new swap; the next lowering waits {:.0f} s (failure {} on this source) [P773], the upscaler step down stays the first rung [P764]) [P756]", pm::LadderStepName(ladOrder, nc.costAsk, costAskWas), costAskWas, nc.costAsk, nc.lowerRetryMs / 1000.0, nc.lowerFails));
        else if (costGaveUp) Log(std::format("FG ladder: {} step gave up (cap code {}: no cheaper graph landed; the ask falls back to code {}) -> the next step down is the frame rate [P681]; the {} step and its lowering come back in {:.0f} s (failure {} on this source) [P787]", pm::LadderStepName(ladOrder, costAskWas), costAskWas, nc.costAsk, pm::LadderStepName(ladOrder, costAskWas), nc.deadRetryMs / 1000.0, nc.deadFails));
        if (nc.costHeld && !ladTop.was.costHeld)   // P795: once per held stretch
            Log(std::format("FG ladder: {} ask lowering waits (cap code {} -> {}: Auto holds the dearer plan back for now; no timer, no failure, re-checked when the hold ends) [P795]", pm::LadderStepName(ladOrder, nc.costTaken, nc.costAsk), nc.costTaken, nc.costAsk));
        if (costEnd.withdrawn)
            Log(std::format("FG ladder: the held {} ask lowering was withdrawn (off full; cap code {} keeps running, no failure) [P795]", pm::LadderStepName(ladOrder, nc.costTaken, costAskWas), nc.costTaken));
        if (pm::LadderCostEndHolds(costEnd)) {   // P773: as a landing: Auto republishes at once (P745) and no rung until it did or 1 s (P749)
            m_ladLandQpc = Qpc();   // the clock first, then the serial (as NewGraph)
            m_ladWakeSerial++;
        }
        }
    }
    const uint64_t presAll = m_delGen, lateAll = m_dropGen + m_lateDelivered, dropAll = m_dropGen;
    uint64_t pres = presAll - m_admGenPresented, late = lateAll - m_admGenLate;
    const uint64_t dropped = dropAll - m_admGenDropped;
    m_admGenPresented = presAll; m_admGenLate = lateAll; m_admGenDropped = dropAll;
    bool lateLoadHit = false;   // P504 TEST ONLY: the knob raised this window's late count (pres + late kept); the frames CSV stays real
    if (LateLoad().on) {
        if (!m_lateLoadT0 && presAll > 0) m_lateLoadT0 = q;
        const uint64_t gen = pres + late, l2 = pm::TestLateInject(late, gen, m_lateLoadT0 ? QpcMs(q - m_lateLoadT0) : -1.0, LateLoad(), m_rung2On.load());
        if (l2 != late) { lateLoadHit = true; late = l2; pres = gen - l2; }
    }
    const uint64_t rawW = m_lateDeliveredRaw - m_admRawAtLast, heldW = m_heldOnTime - m_admHeldAtLast;   // P370: this window, both counts
    m_admRawAtLast = m_lateDeliveredRaw; m_admHeldAtLast = m_heldOnTime;
    // P455: the renderer's own counts for this window (IQualProp of the downstream filter, queried fresh and released at
    // once like P370's poll, which has called the same getters on this thread once per second since P370): read once per
    // window, before any exit, so every delta covers exactly one window. A reset (smaller value) gives no evidence.
    pm::AdmCsvRow row;
    bool straddle = false;
    row.qpcMs = QpcMs(q); row.winMs = m_admQpQpc ? QpcMs(q - m_admQpQpc) : -1.0;
    row.pres = pres; row.late = late; row.dropped = dropped; row.lateRaw = rawW; row.held = heldW;
    row.level = m_fgLevel.load(); row.mult = m_facts->mult.load(); row.refreshHz = m_leadHz.load();
    row.srcStepMs = m_ptsStepMs > 0 ? m_ptsStepMs.load() : double(m_atpf) / 1e4;
    {
        ComPtr<IBaseFilter> d = m_down;
        ComPtr<IQualProp> qp;
        int dr = -1, dp = -1;
        const bool ok = d && SUCCEEDED(d->QueryInterface(IID_IQualProp, reinterpret_cast<void**>(qp.GetAddressOf()))) && qp && SUCCEEDED(qp->get_FramesDrawn(&dr)) && SUCCEEDED(qp->get_FramesDroppedInRenderer(&dp));
        const uint64_t delAll = m_delivered.load(), delW = delAll - m_admDelAtLast;
        m_admDelAtLast = delAll;
        if (ok) {
            if (m_admQpState != 1) Log("FG admission: the renderer has IQualProp counters: a step-down needs the screen to confirm it (frames expected by the clock against drawn + dropped in the renderer) [P455]");
            m_admQpState = 1;
            // P456: stuck (this filter delivered frames, drawn and dropped both still) or reset counters: this window's screen
            // term is unknown (today's rule decides it); kScrUnknownFallback in a row: the stream falls back for good
            if (m_scrCnt.Read(dr, dp, m_State == State_Running ? delW : 0, row.scr))   // paused / stopped: a still count is no evidence
                Log(std::format("FG admission: the renderer's counters stood still or went back for {} windows in a row while this filter delivered frames (drawn {}, dropped {}): step-downs follow the delivery counts alone for this stream (the rule before P455) [P456]",
                    pm::kScrUnknownFallback, dr, dp));
            m_admQpDrawn = dr; m_admQpDropped = dp;
        } else if (d) {
            if (m_admQpState != 0) Log("FG admission: the renderer has no IQualProp counters: step-downs follow the delivery counts alone (the rule before P455) [P455]");
            m_admQpState = 0; m_admQpDrawn = m_admQpDropped = -1; m_scrCnt.Lost();
        }
        m_admQpQpc = q;
        row.qpState = m_admQpState == 1 && m_scrCnt.fallback ? 2 : m_admQpState;   // 2 = counters stuck: fell back (P456)
        // P456: a level / multiplier change since the last window (this tick's own step at its end, a swap or quick handover
        // setting m_facts->mult) means the window straddles it
        straddle = m_scrLastLevel >= 0 && (row.level != m_scrLastLevel || row.mult != m_scrLastMult);
        m_scrLastLevel = row.level; m_scrLastMult = row.mult;
    }
    const char* admAction = nullptr;   // P455: the CSV line's action (set where the tick steps; else derived from the exit)
    using Entry = pm::step::Entry; Entry entry = Entry::NotJudged;   // R22: the tick's entry exit (pm::step::TickDecide's, below)
    auto admCsv = [&](const char* exitWhy, int feed) {
        if (!m_admCsv) return;
        row.grace = m_admGrace; row.histN = m_ev.histN; row.goodRun = m_ev.good; row.backoffS = m_pace.backoffS;
        row.holdUntilLeftMs = m_pace.holdUntil > q ? QpcMs(m_pace.holdUntil - q) : 0.0; row.heldNetOn = m_heldNetOn.load();
        const char* action = admAction ? admAction : feed < 0 ? "reset" : (feed == 2 && std::strncmp(exitWhy, "history pushed", 14) == 0) ? "keep" : "left out";
        rec.flags = RecFlags() | pm::kRecCtl | (flushed ? pm::kRecFlushed : 0) | (rateChanged ? pm::kRecRateChanged : 0) | (ladTop.reset ? pm::kRecLadReset : 0)
            | (pm::LadderNewGraphSince(m_ladSeen, m_ladWord.load()) ? pm::kRecNewGraph : 0) | (entry == Entry::FactsMoved ? pm::kRecFactsMoved : 0) | (retryWait ? pm::kRecRetryWait : 0);   // S2a: a new graph since this tick's view; S6c: the wait as the tick read it
        rec.ladWord = m_ladWord.load(); rec.lad = m_rungs.ctl; rec.scr = m_ev.scr; rec.changes = m_pace.changes; rec.rung2Retrips = m_rungs.rung2.count; rec.costLowerRetrips = m_rungs.lower.count;
        rec.sinceUpMs = m_pace.lastUp ? QpcMs(q - m_pace.lastUp) : -1; rec.sinceDownMs = m_pace.lastDown ? QpcMs(q - m_pace.lastDown) : -1; rec.sinceProbeMs = m_pace.lastProbe ? QpcMs(q - m_pace.lastProbe) : -1;
        pm::AdmRecWrite(m_admCsv, row, rec, action, exitWhy);
        if (QpcMs(q - m_admCsvFlushQpc) > 300.0) { fflush(m_admCsv); m_admCsvFlushQpc = q; }
    };
    // P376 (P375 critic b): the safety net, every window (also when the admission does not judge it), exemption on only
    if (HoldExempt() && m_heldNet.Window(pres, heldW)) {
        m_heldNetOn = m_heldNet.active;
        if (m_heldNet.active) {
            m_heldNetQpc = q; m_heldNetRawAt = m_lateDeliveredRaw; m_heldNetHeldAt = m_heldOnTime;
            Log(std::format("FG admission: held-on-time safety net ON: renderer-held frames over 30 % of the generated frames delivered in {} windows in a row ({:.1f} s; this window {} of {}): held frames count as late again (old rule) for the admission and the Auto cap [P376]",
                pm::kHeldNetEnterWins, 0.25 * pm::kHeldNetEnterWins, heldW, pres));
        } else {
            Log(std::format("FG admission: held-on-time safety net off after {:.1f} s: held frames back at or under 30 % for {} windows in a row; while on: late by the old stamp {}, held on time {} [P376]",
                QpcMs(q - m_heldNetQpc), pm::kHeldNetExitWins, m_lateDeliveredRaw - m_heldNetRawAt, m_heldOnTime - m_heldNetHeldAt));
        }
    }
    // P282: the swap admission trace (trace only, nothing below reads it): one "FG admission trace:" line per window while
    // a seamless swap is open and 2 s past its end, at every exit of this tick (the gate reads atomics, not m_coreLock)
    const bool trOpen = m_trSwapOpen.load();
    const int64_t trStart = m_trSwapQpc.load(), trHo = m_trHandoverQpc.load(), trEnd = m_trEndQpc.load();
    const uint32_t trId = m_trSwapId.load();
    const bool trOn = trId != 0 && pm::SwapTraceSpan(trOpen, (trOpen || !trEnd) ? -1.0 : QpcMs(q - trEnd));
    if (trOn && m_trSeenId != trId) {
        m_trSeenId = trId; m_trLines = 0; m_trRetired = false;
        m_trBuilt.Seed(m_ev.hist, m_ev.histN, m_admGrace, m_fgLevel.load()); m_trDesigned = m_trBuilt;
    }
    const bool trQuick = m_trQuick.load();
    if (trOn && !trOpen && trHo && !m_trRetired) {
        m_trRetired = true; m_trBuilt.NewGraph(); m_trDesigned.NewGraph();
        if (trQuick) m_trBuilt.grace = m_trDesigned.grace = 8;   // P289: the quick retire keeps the quick start's 8 grace windows
    }
    bool trExcused = false, trSevere = false;
    std::string trBusyNote;   // P343: the busy-lock fallback's figures, appended to the trace's reason (trace only)
    // a12: the tick's one decision (pm::step::TickDecide, logic/auto/step/move.h) decides. This side reads the facts when the step asks for
    // them (the entry's try-lock and facts gate first, the stats at Poll, the window's and the move's facts at Move), stores through
    // LadderStore, applies the output (the state, the grace, the landing clock) and writes the counters, lines and rows keyed on the exit
    pm::step::TickFacts tf{ .brk = brk, .m = { ladWalk } };   // S8d: the walk's preset as published (no default)
    rec.graceIn = m_admGrace; rec.histIn = m_ev.histN; rec.goodIn = m_ev.good;   // S2b: the record's entry state (a replay feeds it to the entry)
    // feed: 2 = a judged window (both traces), 1 = a window the real tick lost (as designed only), 0 = left out by the
    // normal rules too (hold excuse), -1 = the history reset (both)
    auto trace = [&](const char* exitWhy, int feed) {
        admCsv(exitWhy, feed);   // P455: every exit of the tick, traced or not
        if (!trOn) return;
        std::string built, designed;
        if (feed == 2) {
            const pm::AdmCf b = m_trBuilt.Window(uint32_t(pres), uint32_t(late));
            built = pm::AdmCfText(b, m_trBuilt.level);
        } else if (feed == 1) built = "window lost (not judged)";
        if (feed >= 1) {
            const pm::AdmCf d = m_trDesigned.Window(uint32_t(pres), uint32_t(late));
            designed = pm::AdmCfText(d, m_trDesigned.level);
        }
        if (feed == 0) built = designed = "left out (hold excuse)";
        if (feed < 0) { m_trBuilt.ResetHistory(); m_trDesigned.ResetHistory(); built = designed = "history reset"; }
        if (m_trLines >= uint32_t(pm::kSwapTraceLines)) return;
        ++m_trLines;
        const std::string why = (trSevere ? std::string("grace window, severe: judged; ") + exitWhy : std::string(exitWhy)) + trBusyNote;
        const char* phase = trQuick ? (trOpen ? "after quick handover" : "after quick retire")
                                    : trOpen ? (trHo ? "after handover" : "before handover") : (trHo ? "after retire" : "after the swap was abandoned");
        Log(pm::SwapTraceLine({ QpcMs(q - trStart), phase, why.c_str(),
            pres, late, dropped, m_fgLevel.load(), m_admGrace, trExcused, built.c_str(), designed.c_str() }));
    };
    int level = m_fgLevel;
    PushCoreStats st = { sizeof(st) };
    bool statsOk = true;
    bool swapOpen = false; double swapMs = -1;   // P278: the swap's overlap (m_facts->swap, m_swapQpc: under m_coreLock)
    bool oldAttached = false;                    // P289: an old graph still attached after a handover (m_facts->old, under m_coreLock)
    bool busyJudged = false; pm::BusySwapPath busyPath = pm::BusySwapPath::NoLiveSwap;   // P351: the busy-lock fallback's swap-excuse path
    AdmFacts fx; AdmCostFacts& cf = fx.cost;   // e04b: the tick's facts (F19); the cost part filled by AdmCostFactsOf at Move, the lines read it by these names
    double& budget = cf.budget; double& ratio = cf.ratio; double& routeMs = cf.routeMs; double& predictedFull = cf.predictedFull; bool& fullFits = cf.fullFits;
    double msSinceHandover = -1; bool screenOn = false;   // Move's facts the lines read
    // R22: the entry's facts (its exits are pm::step::TickEntry's, in the step): a try-lock (the delivery thread never waits for pushcore), then R9's facts gate
    std::unique_lock<std::mutex> lk(m_coreLock, std::defer_lock);
    if ((tf.judged = m_cfg.admission && m_facts->mult >= 2 && !m_facts->reloading && m_facts->mode == Mode::Active)) {
        rec.lock = lk.try_lock(); tf.lock = rec.lock != 0; rec.factsSeen = m_factsSeen; rec.factsNow = m_facts.Seen(); tf.moved = pm::step::FactsMoved(m_factsSeen, uint32_t(rec.factsNow));
    }
    pm::step::MoveFacts& mf = tf.m; mf.q = q; mf.freq = QpcFreq();
    // e04b: phase 1, the facts: the entry on the try-lock and the facts gate (pm::step::TickEntry, once), then the facts that entry
    // admits in the step's order (the stats under the lock or the busy-lock path, the rung-2 poll, then the move's and window's facts)
    int busyRun = m_admBusyRun;
    entry = pm::step::TickEntry(tf.judged, [&] { return tf.lock; }, [&] { return tf.moved; }, busyRun);
    if (entry == Entry::Locked || entry == Entry::BusyJudged) {
      bool fast = m_rung2Avail.load();   // the rung-2 poll's fact (this tick's when polled, else the last poll's)
      {
        if (entry == Entry::Locked) {
            m_admBusyPathLogged = -1;
            if (const Copy c = Told(); m_core && c.of == m_core && c.ok) st = c.st;   // this thread waits for no call
            else { st.fullCostRecentMs = st.reducedCostRecentMs = st.fullCostWindowMs = st.reducedCostWindowMs = -1; statsOk = false; }
            // e04b (F9): the facts (AdmLockedFactsOf, read under m_coreLock, held here); this branch carries them
            fx.lock = AdmLockedFactsOf(m_facts->swap, m_swapQpc, m_facts->old != nullptr, q, m_runSettings.plan, m_runSettings.multiplier, m_admLastPlan, st, statsOk, m_ladSeen);
            fx.locked = true; const AdmLockedFacts& lf = fx.lock;
            swapOpen = lf.swapOpen; swapMs = lf.swapMs; rec.swapAgeMs = swapMs;
            oldAttached = lf.oldAttached;
            m_admLastSwapOpen = swapOpen; m_admLastOldAttached = oldAttached; m_admLastSwapQpc = lf.lastSwapQpc;
            m_admLastLockedQpc = q;   // P343: trace only
            straddle = straddle || lf.planFlip;   // CAD-5: a part A <-> B flip at an equal multiplier straddles too
            m_admLastPlan = lf.plan;   // the window step's plan
            // P663: the half-step's cached sources, taken with the lock (RetireOld clears m_facts->old and sets m_facts->mult under it, so an old graph
            // still attached covers the whole window where these stats describe the new graph while m_facts->mult is the old one's), tagged
            // with the ladder epoch this tick read (a new graph since then = another epoch = not used)
            m_halfStatsOk = statsOk; m_halfHandover = oldAttached; m_halfStatsEpoch = lf.epoch;
            m_halfLiveMax = lf.liveMax;
            m_halfGraphK = lf.graphK; m_halfPlanK = lf.planK;   // CAD-18: the running graph k + its plan (the rung's source)
        } else {
            // P324: the lock stayed busy for pm::step::kBusyJudgeAfter windows in a row (a graph thread blocked in a stage):
            // judged from this thread's own counts (late, dropped) without pushcore's costs, with the swap state from
            // the last window that had the lock, so a step-down is never lost for whole seconds while frames are late
            swapOpen = m_admLastSwapOpen; swapMs = swapOpen && m_admLastSwapQpc ? QpcMs(q - m_admLastSwapQpc) : -1;
            oldAttached = m_admLastOldAttached;
            st.fullCostRecentMs = st.reducedCostRecentMs = st.fullCostWindowMs = st.reducedCostWindowMs = -1; statsOk = false;
            if (busyRun == pm::step::kBusyJudgeAfter) Log(std::format("FG admission: the core lock was busy for {} windows in a row; judging from the delivery counts (no cost figures) until it frees", busyRun));
            // P351 (orchestrator decision; PushMpcAdmission.h BusyLockSwapExcuse): the swap excuse may apply only when the
            // swap's live flags (trace atomics, set without the lock) say a swap is open now, before its handover, with the
            // last locked cost figures at most 1 s old; otherwise unchanged (no excuse: real lateness keeps counting). Only
            // the swap excuse uses this; the overlap rule, the hold excuse and the step-up keep the inputs above
            busyJudged = true;
            const double costAge = m_admLastCostQpc ? QpcMs(q - m_admLastCostQpc) : -1.0;
            busyPath = pm::BusyLockSwapExcuse(trOpen, trHo != 0, trOpen && trStart ? QpcMs(q - trStart) : -1.0, costAge,
                                              m_admLastPredictedFull, m_admLastBudget, uint64_t(pres), uint64_t(late));
            if (m_admBusyPathLogged != int(busyPath)) {   // the first judged busy window and every change of path
                m_admBusyPathLogged = int(busyPath);
                Log(std::format("FG admission: lock busy {} windows: {} (live swap open {}{}{}; last locked full groups {} against budget {}, {} old; {} of {} late)",
                    busyRun, pm::BusySwapPathText(busyPath), trOpen ? "yes" : "no", trOpen && trStart ? std::format(", +{:.0f} ms since start", QpcMs(q - trStart)) : std::string(),
                    trOpen && trHo ? ", handed over" : "",
                    m_admLastPredictedFull > 0 ? std::format("{:.1f} ms", m_admLastPredictedFull) : std::string("none"),
                    m_admLastBudget > 0 ? std::format("{:.1f} ms", m_admLastBudget) : std::string("none"),
                    costAge >= 0 ? std::format("{:.0f} ms", costAge) : std::string("never"), late, pres + late));
            }
            // P343 (P342 item 7, trace only: the judgment above is unchanged, real lateness counts as before): the trace says
            // what this window was judged with and what it did not have: the swap state used (the last locked window's)
            // against the swap's own flags now (the trace atomics, set without the lock), and the last locked cost figures
            if (trOn) {
                const bool liveOpen = m_trSwapOpen.load(); const int64_t liveStart = m_trSwapQpc.load(), liveHo = m_trHandoverQpc.load();
                trBusyNote = std::format(" [lock busy {} windows: judged with the swap state of the last locked window {:.0f} ms ago (swap open {}{}), no live cost figures; swap excuse path: {}; "
                                         "the swap's own flags now: open {}{}{}; last locked full groups predicted {} against budget {}]",
                    busyRun, m_admLastLockedQpc ? QpcMs(q - m_admLastLockedQpc) : -1.0, swapOpen ? "yes" : "no", swapOpen && swapMs >= 0 ? std::format(", +{:.0f} ms", swapMs) : std::string(),
                    pm::BusySwapPathText(busyPath),
                    liveOpen ? "yes" : "no", liveOpen && liveStart ? std::format(", +{:.0f} ms since start", QpcMs(q - liveStart)) : std::string(),
                    liveOpen && liveHo ? std::format(", handover +{:.0f} ms ago", QpcMs(q - liveHo)) : std::string(),
                    m_admLastPredictedFull > 0 ? std::format("{:.1f} ms", m_admLastPredictedFull) : std::string("none"),
                    m_admLastBudget > 0 ? std::format("{:.1f} ms", m_admLastBudget) : std::string("none"));
            }
        }
        if (lk.owns_lock()) lk.unlock();
        if ((tf.statsOk = statsOk)) {   // P497: rung 2 polled from every locked window's stats; a busy-lock window keeps the last value
            const bool avail = tf.r2Avail = pm::Rung2Available(st, true);
            if (avail != fast) Log(std::format("FG ladder: rung 2 (VFG fast model, rate held) {} [P497]", avail ? "available" : "not available on this graph"));
            m_rung2Avail = fast = avail;
        }
      }
    // P663: the half-step from its sources (k = the running graph k; a busy-lock window uses the last locked stats while the
    // ladder epoch is the same). P667: the half is on (pm::step::Avail reads m_ladHalfPub)
    const pm::LadderHalfSrc hs = HalfSrcOf(fx, statsOk, m_halfGraphK.load(), m_halfStatsOk && m_halfStatsEpoch == pm::LadderUnpack(m_ladSeen).epoch, m_halfLiveMax,
                                           m_halfHandover, m_halfPlanK, m_autoOwnsMult.load(), m_halfEvenFor.load());   // CAD-18: the graph k + plan (part B -> part A)
    const int half = pm::LadderHalfFromSrc(m_ladHalfPub, m_rungs.ctl.cap, hs);
    if (half != m_ladHalfPub) Log(std::format("FG ladder: half-step available: {} (applied {}x, live up to {}x{}, Auto owns the multiplier {}, even half for {}x) [P667]",
                                              half > 0 ? std::format("{}x", half) : std::string("none"), hs.appliedMult, hs.liveMultMax, hs.statsOk ? "" : " (stale stats)",
                                              hs.autoOwnsMult ? "yes" : "no", hs.evenFor));
    m_ladHalfPub = half;
    cf = AdmCostFactsOf(st, statsOk, m_planStepMs.load(), m_atpf);   // e04b: the builder; this gather is its carrier
    // P455: the cost inputs of the screen gate and the CSV line (F19: built before the carrier writes below; this tick's cost clock
    // and plan go in as facts, the members hold the last locked tick's)
    row = AdmRowCostOf(row, st, statsOk, busyRun, cf, q, statsOk ? q : m_admLastCostQpc, m_admLastPredictedFull, swapOpen, oldAttached, trOpen,
                       trStart, trHo, m_over.Busy(), m_lastTeardownQpc.load(), straddle, fx.locked ? fx.lock.plan : m_admLastPlan, level, m_planStepMs.load());
    if (statsOk) { m_admLastPredictedFull = predictedFull; m_admLastBudget = budget; m_admLastCostQpc = q; }   // P343: trace; P351: the busy-lock swap excuse
    // round 6 (F5): after a pair held whole, while the measured cost fits (PushMpcAdmission.h HoldExcuse)
    const int64_t wholeHolds = statsOk ? int64_t(st.holdFlashes) : -1;
    const bool holdExcused = m_holdExcuse.Window(wholeHolds, fullFits);
    row.holdExcused = holdExcused;   // P455: the CSV line
    {   // the move's facts (a06 / a07: Plan, the one store, then Commit, in the step)
        const uint32_t landSer = m_ladWakeSerial.load(); const int64_t landQ = m_ladLandQpc.load();   // P749: serial first, then the clock
        mf.level = level; mf.rung2On = m_rung2On.load(); mf.fast = fast;
        mf.halfPub = half; mf.halfFor = hs.appliedMult; mf.graphK = hs.appliedMult; mf.costNext = ladPub.next; mf.anySwapOpen = trOpen || swapOpen;
        mf.landSerial = landSer; mf.pubFor = ladPub.pubFor; mf.sinceLandMs = landQ ? QpcMs(q - landQ) : pm::kPostLandHoldMs;
        mf.liftFits = m_ladLiftFits.load(); mf.fullFits = fullFits; mf.pres = pres; mf.late = late;
        mf.predictedFull = predictedFull; mf.budget = budget; mf.reducedWindowMs = st.reducedCostWindowMs; mf.routeMs = routeMs;
        mf.reducedPredicted = cf.reducedPredicted;
        mf.cut = false;
        if (statsOk) {   // a cheaper picture goes back at a scene cut; without any cut signal it does not wait for one
            const uint64_t meter = m_nrMeterCuts.load(), cuts = meter + st.cutGuardCuts;
            mf.cut = cuts != m_admCuts || (!st.cutGuardActive && !meter); m_admCuts = cuts;
        }
    }
    // a06: the window's facts (pm::step::Classify, logic/auto/step/window.h: the exits in their order, the histories, the suspicion, the screen gate)
    screenOn = m_admQpState == 1 && !m_scrCnt.fallback;   // P456: the screen gate decides (not fallen back)
    msSinceHandover = trHo ? QpcMs(q - trHo) : -1.0;
    pm::step::WindowFacts& wf = tf.w;
    wf.q = q; wf.freq = QpcFreq(); wf.running = m_State == State_Running; wf.w.level = level; wf.grace = m_admGrace;
    wf.w.pres = pres; wf.w.late = late; wf.w.dropped = dropped; wf.w.lateRaw = rawW; wf.scr = row.scr; wf.screenOn = screenOn; wf.lateLoadHit = lateLoadHit;
    wf.w.holdExcused = holdExcused; wf.tooSlow = m_keeps.read() == pm::measure::Keeps::TooSlow;
    wf.swap.open = swapOpen; wf.swap.oldAttached = oldAttached; wf.swap.traceOpen = trOpen; wf.swap.coreMs = swapMs; wf.swap.msSinceStart = trOpen && trStart ? QpcMs(q - trStart) : -1.0; wf.swap.msSinceHandover = msSinceHandover; wf.swap.retryWait = retryWait;
    wf.fullFits = fullFits; wf.busyJudged = busyJudged; wf.busyPath = busyPath;
    }
    // e04b: phase 2, the step's one decision over those facts (P498 (d) / P659: the whole step in one store; a store lost to a new
    // graph: no bookkeeping, hold, count or line, the step's dropped row); then this side applies it
    const pm::step::TickOut o = pm::step::TickDecide(pm::step::TickState{ m_ev, m_pace, m_rungs, busyRun, m_brkTaken }, entry, tf, [&](const pm::step::Plan& p) { return LadderStore(p.ctl); });
    if (lk.owns_lock()) lk.unlock();   // FactsMoved: before its row (Locked: in phase 1)
    if (o.lost.kind == pm::step::Move::Rung2Lost) Log("FG ladder: rung 2 -> normal model (the fast model is not loaded on this graph; level 0 was already sent) [P497]");
    m_ev = o.s.e; m_pace = o.s.p; m_rungs = o.s.r; m_admBusyRun = o.s.busyRun; m_brkTaken = o.s.brk; m_ladBreaks = m_brkTaken.any;
    if (o.grace >= 0) m_admGrace = o.grace;
    if (o.done.landBump) { m_ladLandQpc = Qpc(); m_ladWakeSerial++; }   // P795: the clock first, then the serial (as NewGraph): Auto republishes for the taken ask, no rung until then or 1 s
    if (o.held) level = o.mv.level;
    const bool alone = m_facts->mult < 2 && !m_facts->reloading && m_facts->mode == Mode::Active && m_State == State_Running;   // Auto itself makes no pictures: the film's own ones say whether it is on time
    m_onTimeMs = !alone ? m_ev.good * pm::step::kParams.windowMs : m_keeps.read() == pm::measure::Keeps::InTime ? m_onTimeMs + pm::step::kParams.windowMs : 0;
    if (o.held && o.mv.kind == pm::step::Move::CountUp) ++m_ladGaveBack;   // after the store: Auto plans without the half's cap then
    using pm::step::Move; using pm::step::Exit;
    const pm::step::Plan& mv = o.mv; const pm::step::Window& win = o.win; const pm::LadderCtl& nc = mv.ctl;
    if (o.exit <= Exit::Busy || o.exit == Exit::NotRunning) { trace(o.why, o.feed); return; }   // the entry's exits; not running
    if (o.exit == Exit::Flush) {
        if (o.held && mv.kind == Move::RateRung2) {   // P498 (b): the lower per-frame cost first; a further confirmed bad window takes the FG step-down as usual
            admAction = "down (rate change, rung 2)";
            Log(std::format("FG ladder: playback rate change; full groups measured {:.1f} ms against the new budget {:.1f} ms -> rung 2: the VFG fast model, every generated frame kept (level 3 sent) [P498]",
                predictedFull, budget));
        } else if (o.held && mv.kind == Move::RateDown) {   // P645 (P630 decision 1): backstop-class, one backstop step per level up to the cost-sized target
            admAction = "down (rate change)";
            Log(std::format("FG admission: playback rate change; full groups measured {:.1f} ms against the new budget {:.1f} ms -> {} (reduced predicted {:.1f} ms)",
                predictedFull, budget, level == 1 ? "2X midpoints only (PushFPS reduced groups)" : "no generated frames", mv.reduced));
        } else if (o.held) {   // FlushUp, P645 (P630 decision 2): a held cap lands on the half (cap kept); none: full groups as before
            Log(std::format("FG admission: flush; full groups predicted to fit ({:.1f} of {:.1f} ms) -> {}", predictedFull, budget, nc.pos.halfOn ? "the half-step (cap kept)" : "full groups"));
        } else if (!o.dropped && level > 0) {
            Log(std::format("FG admission: flush; keeping {} (full groups predicted {:.1f} ms, budget {:.1f} ms)", level == 1 ? "2X midpoints" : "no generated frames", predictedFull, budget));
        }
        trace(o.why, o.feed);
        return;
    }
    // the step down (P455: one place for every rule): the step decided and stored, this side writes the line
    auto stepDown = [&](const char* rule) {
        if (mv.kind == Move::Held) {   // P648 / P681 / P749: no step, reset, count or trace row
            if (mv.postLand && m_ladHoldLogged != mf.landSerial) { m_ladHoldLogged = mf.landSerial; Log("FG ladder: a landing or an upscaler give-up came in and Auto has not republished the upscaler step yet -> no rung for up to 1 s [P749/P773]"); }
            // S2b: the record's row (a locked window: a replay carries the busy count through it); not trace(): no swap-trace window
            admAction = "held"; admCsv(mv.postLand ? "held: a landing Auto has not republished yet (no step)" : "held: a ladder step is pending (no step)", 2);
            return;
        }
        if (o.dropped) { trace(o.why, o.feed); return; }
        const uint32_t p = mv.pres, l = mv.late; const int nWin = mv.wins;
        if (mv.kind == Move::Withdrawn) {   // P795: a bad window withdrew a held lowering: no step; the P773 end path
            Log(std::format("FG ladder: {} of {} generated frames late in {:.2f} s -> the held {} ask lowering is withdrawn (cap code {} keeps running, no failure); the next bad window asks the upscaler step first [P795]",
                l, p + l, 0.25 * nWin, pm::LadderStepName(ladOrder, nc.costTaken), nc.costTaken));
            admAction = "down (held lowering withdrawn)";
            trace(o.why, o.feed);
            return;
        }
        if (mv.costReleased)
            Log(std::format("FG ladder: a severe window with the upscaler step pending and its swap open past the {:.0f} ms swap hold -> the next rung is taken; the upscaler step stays pending (give-up after {:.0f} s) [P738]",
                pm::kSwapHoldMaxMs, pm::kCostSwapMaxMs / 1000.0));
        if (mv.kind == Move::CostAsk) {   // P681 (B2a): a fresh cost ask: position and rate unchanged
            Log(std::format("FG ladder: {} of {} generated frames late in {:.2f} s -> {} step asked (cap code {}: a cheaper per-frame graph at the same frame rate; no frame-rate step while it is pending except a severe window past the swap hold [P738], give-up after {:.0f} s) [P681: {}]",
                l, p + l, 0.25 * nWin, pm::LadderStepName(ladOrder, nc.costAsk), nc.costAsk, pm::kCostPendingMaxMs / 1000.0, rule));
            admAction = "down (upscaler step)";
            trace(o.why, o.feed);
            return;
        }
        if (mv.kind == Move::Rung2) {   // P497: rung 2 first where available, the FG step-down last
            Log(std::format("FG ladder: {} of {} generated frames late in {:.2f} s -> rung 2: the VFG fast model, every generated frame kept (level 3 sent; back to the normal model after {:.0f} s clean, re-trips {} [P508]; full groups measured {:.1f} ms, budget {:.1f} ms) [P497: {}]",
                l, p + l, 0.25 * nWin, pm::Rung2UpCleanWinsFor(m_rungs.rung2.count) * 0.25, m_rungs.rung2.count, predictedFull, budget, rule));
            admAction = "down (rung 2)";
            trace(o.why, o.feed);
            return;
        }
        Log(std::format("FG admission: {} of {} generated frames late in {:.2f} s -> {} (next predicted step up after {:.0f} s; full groups measured {:.1f} ms{}, budget {:.1f} ms) [P370: last window late by the old stamp {}, held on time {}; totals {} / {}; exemption {}] [P455: {}; screen this window {} of {} expected frames missing (drawn +{}, dropped in renderer +{}); suspicions held back so far {}]",
            l, p + l, 0.25 * nWin, level == 1 ? "2X midpoints only (PushFPS reduced groups)" : "no generated frames", m_pace.backoffS, predictedFull, routeMs > 0 ? std::format(" with the held-frame route's {:.1f} ms", routeMs) : std::string(), budget,
            rawW, heldW, m_lateDeliveredRaw.load(), m_heldOnTime.load(), HoldExempt() ? (m_heldNetOn.load() ? "on, safety net ON (held frames count)" : "on") : "off (old rule)",
            rule, row.scr.qpOk ? int64_t(row.scr.expected) - int64_t(row.scr.drawn) + int64_t(row.scr.rdrop) : -1, row.scr.expected, row.scr.drawn, row.scr.rdrop, m_scrSuspicionsHeld));
        admAction = "down";
        trace(o.why, o.feed);
    };
    const double swapOpenMs = win.swapOpenMs; const pm::LadderWinPath winPath = win.path;
    if ((trOpen || swapOpen) && winPath == pm::LadderWinPath::Judge && m_admHoldCapLoggedId != trId) {
        m_admHoldCapLoggedId = trId;
        Log(swapOpenMs >= 0.0
            ? std::format("FG admission: {} open for {:.0f} ms, past the {:.0f} ms swap hold: windows judged by the P289 / P302 rules again (severe and late windows count) [P729]",
                  trQuick ? "quick start" : "swap", swapOpenMs, pm::kSwapHoldMaxMs)
            : std::string("FG admission: a swap is open but its age is unknown: no swap hold, windows judged by the P289 / P302 rules [P729]"));
    }
    if (o.exit == Exit::Backstop) {
        row.gate = pm::ScrWhy::Catastrophic;
        stepDown("catastrophic backstop: more than half the frames missing on screen for 2 s (steps even inside a swap)");
        return;
    }
    if (pm::AdmissionOverlapPastCap(oldAttached, msSinceHandover) && m_admOverlapCapLoggedId != trId) {
        // P302 (P299 review 5): an old graph still attached past the cap: its windows are judged normally from here
        m_admOverlapCapLoggedId = trId;
        Log(std::format("FG admission: {} overlap past the {:.0f} ms cap ({:.0f} ms since the handover, old graph still attached): windows judged by the normal rules (the swap hold ended {:.0f} ms after the swap start) [P729]",
            trQuick ? "quick start" : "swap", pm::kOverlapLeftOutCapMs, msSinceHandover, pm::kSwapHoldMaxMs));
        if (trOn) Log(std::format("FG admission trace: overlap cap {:.0f} ms reached, judged normally from here", pm::kOverlapLeftOutCapMs));
    }
    if (o.exit == Exit::Overlap || o.exit == Exit::Grace) { trace(o.why, o.feed); return; }   // P289; a grace window (not severe)
    if (o.exit == Exit::HoldExcuse) {
        // a pair held whole, not a group over the GPU budget: this window is left out (the ones before it are kept); its
        // late frames are counted apart, and it is no clean window for a step up either
        if (m_admExcuseLogs++ < 8)
            Log(std::format("FG admission: {} of {} generated frames late ({} dropped) after a pair held whole (a flash / impact hold) while full groups measured {:.1f} ms fit the budget {:.1f} ms: not counted",
                late, pres + late, dropped, predictedFull, budget));
        trace(o.why, o.feed);
        return;
    }
    if (win.severe) trSevere = true;   // P282: trace only
    if (o.exit == Exit::SwapHold) { trace(o.why, o.feed); return; }   // P726/P729: a swap is open, the ladder takes no step, the window not counted
    if (o.exit == Exit::SwapExcuse) {   // P289: start..handover, <= 3.5 s (P351: a busy-lock window takes the fallback's path)
        trExcused = true;
        // P278 (window.h SwapExcusedBeforeHandover): a new graph opens beside this one (the idle quick graph closes first): its
        // creation work makes a few generated frames late while the measured cost fits; the window is left out (the ones
        // before it are kept), counted apart, and is no clean window for a step up either. A severe window, or one whose cost
        // does not fit, is held by the open swap (SwapHold above); from 3.5 s into the swap (P289) they count
        m_admSwapLate += late; ++m_admSwapWins;
        if (m_admSwapLogs++ < 8)
            Log(std::format("FG admission: {} of {} generated frames late ({} dropped) while the swap's new graph opens, full groups measured {:.1f} ms fit the budget {:.1f} ms: not counted ({} late in {} window(s) of this swap so far){}",
                late, pres + late, dropped, busyJudged ? m_admLastPredictedFull : predictedFull, busyJudged ? m_admLastBudget : budget, m_admSwapLate, m_admSwapWins,
                busyJudged ? " [core lock busy: live swap flags, last locked cost figures]" : ""));
        trace(o.why, o.feed);
        return;
    }
    const bool probing = win.probing, suspicion = win.suspicion, bad = win.bad; const pm::ScrWhy gate = win.gate;
    row.suspicion = suspicion; row.gate = gate; row.probing = probing;
    if (win.kept) {
        ++m_scrSuspicionsHeld;
        if (m_keptGate.Allow(QpcMs(q), 30000.0))
            Log(std::format("FG admission: {} of {} generated frames late, nothing given up: {} (full groups {:.1f} ms, budget {:.1f} ms; screen this window {} of {} expected; kept so far {}, lines held back {})",
                late, pres + late, win.kept, predictedFull, budget, row.scr.drawn, row.scr.expected, m_scrSuspicionsHeld, m_keptGate.TakeHeld()));
    }
    if (pm::step::IsDown(mv.kind)) {
        stepDown(lateLoadHit ? "TEST ONLY PUSHMPC_TEST_LATE_LOAD window: the delivery counts decide (screen gate bypassed) [P504]" : screenOn ? pm::ScrWhyText(gate) : m_admQpState == 1 ? "delivery counts (the renderer's counters stood still: fell back for this stream)" : "delivery counts (the renderer has no IQualProp counters)");
        return;
    }
    const int goodWas = mv.good, takenWas = mv.takenWas, rung2Need = mv.need; const char* why = mv.why;
    if (o.dropped) { trace(o.why, o.feed); return; }
    if (mv.kind == Move::Rung2Up) {   // P497: rung 2 back to the normal model (its cost is not measurable while the fast model runs)
        admAction = "up (rung 2 off)";
        Log(std::format("FG ladder: {:.2f} s clean on rung 2{} -> the normal model, full groups (predicted {:.1f} ms on the fast model, budget {:.1f} ms) [P497]",
            goodWas * 0.25, goodWas >= rung2Need ? "" : " (30 s probe) [P498]", predictedFull, budget));
    } else if (mv.kind == Move::AskLowered) {   // P756 (C1): last in the recovery: the upscaler ask comes down one code; code 1 -> the memory clears
        admAction = "up (upscaler ask lowered)";
        if (nc.costPending) Log(std::format("FG ladder: {:.2f} s clean at full groups -> {} ask lowered one code ({} -> {}: the dearer per-frame graph is asked; a give-up keeps the cheaper graph) [P756]", goodWas * 0.25, pm::LadderStepName(ladOrder, takenWas, nc.costAsk), takenWas, nc.costAsk));
        else Log(std::format("FG ladder: {:.2f} s clean at full groups -> {} ask cleared (code {} -> none: Auto plans without the cap) [P756]", goodWas * 0.25, pm::LadderStepName(ladOrder, takenWas, 0), takenWas));
    } else if (mv.kind == Move::CountUp) {
        admAction = "up (the count)";
        Log(std::format("FG admission: {:.0f} s on time with time to spare -> {} (full groups predicted {:.1f} ms, budget {:.1f} ms)", goodWas * 0.25, nc.pos.halfOn ? "the half-step (cap kept)" : "full groups", predictedFull, budget));
    }
    trace(o.why, o.feed);   // a step up's row, or "history pushed, keep"
}
pm::Choice CPushMpcFilter::DecideNow(const pm::Settings& s, const pm::Display& d)
{
    if (!m_learnedLoaded) LoadLearned();
    PlanRead r; pm::LadderWord w; bool latch;
    { std::lock_guard<std::mutex> lk(m_autoLock); r = PlanReadLocked(); w = LadNow(); latch = m_ladSwapLatch; }
    return pm::Decide(s, SourceInfo(), d, r.costs, r.g, pm::step::State{ r.active, r.fgRun, r.applied, r.rung2Avail, latch, w.costAsk, w.cap }.running());
}
using pm::KnownFg;
using pm::MethodOf;
CPushMpcFilter::PlanSettings CPushMpcFilter::ToCore(const pm::Settings& s, const pm::Choice& c, const pm::Display& d)   // d: the display c was decided on
{
    pm::CoreIn in;   // logic/settings/to_core.h: the one translation, with this filter's facts
    in.display = &d; in.visW = uint32_t(m_visW); in.visH = uint32_t(m_visH);
    in.hdrOut = IsHdrFmt(OutFmtNow().fmt);
    in.srcHdr = InputHdr(); in.displayPeak = dxgiPeak_;
    in.subtitleAutoUnlock = pmu::ReadUnlockMode(pmu::Unlock::SubtitleHoldAuto) != pmu::UnlockMode::Off;
    return pm::ToCore<PlanSettings>(s, c, in);
}
void CPushMpcFilter::PublishNotes(const pm::Settings& s, const pm::Choice& c)
{
    if (!s.enable) { SetNotes(L"off (PushMPC is off)", L"off (PushMPC is off)", L"off (PushMPC is off)", L"off (PushMPC is off)"); return; }
    std::wstring hdr = c.hdrNote;
    const bool hdrFmt = IsHdrFmt(OutFmtNow().fmt);
    if (c.hdr && !hdrFmt && m_facts->mode != Mode::None && !InputHdr()) hdr = L"off for this file (Windows HDR came on after it was opened; reopen the file)";
    // an HDR source: who tone-maps it for this file (decided when the player connected)
    if (InputHdr() && !m_display.hdr) hdr += m_coreToneMap ? L"; tone-mapped to SDR by PushMPC" : L"; tone-mapped to SDR by the renderer";
    std::wstring deband = c.debandNote;
    if (c.deband) {
        const double ms = m_debandMsNow.load();
        deband += std::format(L" ({} strength{})", pm::DebandStrengthStr(pm::DebandStrength(c.debandStrength)),
                              ms > 0 ? std::format(L", {:.2f} ms per frame", ms) : std::wstring());
    }
    SetNotes(c.smootherNote, c.animeSrNote.empty() ? c.sharperNote : c.sharperNote + L"; anime upscaler: " + c.animeSrNote, c.cleanNote, hdr, deband);
}
void CPushMpcFilter::LogChoice(const char* why, const pm::Choice& c)
{
    Log(std::format("Auto ({}): frame generation {} [stopped at: {}]; sharpen {}{}; Neural Rendering {}; SDR to HDR {}; deband {}; animation {}; output {}x{}; predicted {:.1f} ms{} of {:.1f} ms budget; "
        "HDR to SDR {} (connected: {}); display {} {:.3f} Hz HDR {} VRR {} ({}) {}; GPU {} ({}, prior factor {:.1f})",
        why, Narrow(c.smootherNote), Narrow(c.stoppedAt), Narrow(c.sharperNote), c.animeSrNote.empty() ? std::string() : "; anime upscaler: " + Narrow(c.animeSrNote), Narrow(c.cleanNote), Narrow(c.hdrNote), Narrow(c.debandNote + L"; grain removal: " + c.grainNote), Narrow(c.animNote), c.outW, c.outH, c.predictedMs,
        c.routeMs > 0 ? std::format(" (with the armed held-frame route's measured {:.1f} ms)", c.routeMs) : std::string(), c.budgetMs,
        c.toneMapNote.empty() ? "-" : Narrow(c.toneMapNote), !InputHdr() ? "-" : m_coreToneMap ? "PushMPC" : "the renderer",
        Narrow(m_display.name), m_display.refreshHz, m_display.hdr ? "on" : "off", m_display.vrr ? "on" : "off", Narrow(m_display.vrrHow), m_display.fullscreen ? "fullscreen" : "windowed",
        Narrow(m_gpu.name), Narrow(pm::FamilyName(m_gpu.family)), PlannedCosts().card));
}
void CPushMpcFilter::StartAuto()
{
    ShowChoiceOnce();
    if (m_autoThread.joinable()) return;
    m_hAutoStop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    m_autoThread = std::thread([this] { AutoLoop(); });
}
void CPushMpcFilter::StopAuto()
{
    if (m_hAutoStop) SetEvent(m_hAutoStop);
    if (m_autoThread.joinable()) m_autoThread.join();
    { std::lock_guard<std::mutex> lk(m_autoLock); m_film.Rest(); }
    if (m_hAutoStop) { CloseHandle(m_hAutoStop); m_hAutoStop = nullptr; }
    m_live.Stop();
    SaveLearned();
}
// Once a second: the settings (the page or the registry), the window's display (monitor, refresh rate, Windows HDR, VRR),
// the playback rate, what pushcore really runs and the learned costs. A change of the settings, the display or the rate
// applies at once. The count of pictures stays while the film plays without a break, but what a late film gave up comes back once
// there is time to spare (logic/auto/step/count.h); at a seek or a pause another one applies at once. A choice that only the measured costs change (what a picture costs, never the count)
// applies after 10 s on the current graph, at most every 20 s, an upgrade only with 5 % to spare, and an upgrade after which
// the admission (the step-down safety net) had to step down within 10 s is taken back and not tried again for 5 minutes.
// Applying = pushcore_setSettings + the reload path.
void CPushMpcFilter::AutoLoop()
{
    const pm::WhileWaiting word([this](double ms) { return WaitsOn(ms); });
    HWND wnd = nullptr;
    uint32_t tick = 0; pm::step::SettingsSeen settingsSeen;   // E04-16: this run's settings read starts unread
    pm::Settings signalFor = m_appliedSettings.Now();   // the settings this connection's signal was chosen with
    uint64_t lastDelivered = m_delivered.load();
    int64_t lastQpc = Qpc();
    m_ladSwapLatch = false;
    pm::step::Breaks brkTaken = pm::step::BreaksOf(m_breaks.load()); pm::Settings userWas = signalFor;   // the film's breaks Auto has decided with (count.h Since) and the last settings seen
    pm::step::PlanState plan;   // a08: the plan step's own state across ticks (the latch with its clocks, the apply asked while latched, the multiplier hold, the cap read)
    PlanSettings beforeUpgrade = {}; pm::Choice choiceBefore;   // the graph an upgrade replaced and the choice it was
    pm::step::CountHad had;   // the counts this film has run at (given.h)
    pm::LadderWord ladTickWord;   // P667: the tick's one ladder-word read (the cap Decide got: plan.capRead)
    uint32_t rateSeen = m_rateSerial.load(), rateWoke = rateSeen, ladWoke = m_ladWakeSerial.load(), ladSerTick = 0, ladDropSeen = m_planDropSerial.load(), ladBrk = 0, backTaken = m_ladGaveBack.load();   // ladBrk: the breaks the ladder has acted on, as this tick read them; backTaken: the counts it gave back that Auto has decided with
    uint32_t displayWoke = m_displays.Changes(), dropWoke = ladDropSeen;   // displayWoke: another display answer wakes the tick (a plan made from the old one is made again); P773: tickWait's own copy (ladDropSeen moves only in the tick body; comparing it would spin after an early continue)
    // W3c-2: Neural Rendering Auto's cut hold with its cut count (pm::step::NrHoldState): one monotone scene-cut count from per-source deltas (the meter's
    // cut-closed shots; pushcore's cut guard count, which counts only with frame generation: a lower reading = a new core,
    // re-based without adding, so a core reset never swallows a meter cut of the same tick)
    pm::step::NrHoldState nr; nr.meterSeen = m_nrMeterCuts.load(); uint64_t nrCoreNow = 0; bool nrCoreRead = false;
    uint64_t nrCutWoke = nr.meterSeen;   // tickWait's own copy: a meter cut during a hold wakes the tick (no 1 s wait)
    // one tick a second; a playback-rate change wakes it within 50 ms (round 2, F9: it waited up to 1 s on the old graph); P745: so does a
    // ladder new graph / epoch-only landing (the cost code it zeroed is republished at once, not up to 1 s later); P773: and a cost give-up
    // (the same serial) and a P765 plan drop (the replan under the ask comes at once)
    auto tickWait = [&]() {
        for (int i = 0; i < 20; ++i) {
            if (WaitForSingleObject(m_hAutoStop, 50) != WAIT_TIMEOUT) return false;
            const uint32_t rNow = m_rateSerial.load(), lNow = m_ladWakeSerial.load(), dNow = m_planDropSerial.load(), sNow = m_displays.Changes();
            if (pm::AutoTickWakes(rateWoke, rNow, ladWoke, lNow, dropWoke, dNow) || sNow != displayWoke) { rateWoke = rNow; ladWoke = lNow; dropWoke = dNow; displayWoke = sNow; return true; }
            if (const uint64_t cNow = m_nrMeterCuts.load(); cNow != nrCutWoke) { nrCutWoke = cNow; if (nr.hold.state == 1) return true; }   // W3c-2
        }
        return true;
    };
    while (tickWait()) {
        ++tick; m_rendererVp.Look();
        pm::AutoTag recTag;   // S2a: the tick's record row (log-only), written at every exit of the tick; S2a-2: the actions + Decide's inputs
        pm::AtExit recRow{ [&] { RecRow("plan", m_over.Busy() ? pm::kRecQuick : 0, recTag.dec, recTag.Action().c_str(), recTag.why.c_str()); } };
        // a12: the tick's exits are AutoGate's (gates.h). At each gate the host asks it on the facts filled so far (an unfilled fact keeps its
        // passing default) and the tick ends when the exit is at or before that gate; the host's side effects between gates run only on ticks
        // that pass them. The swap retry is filled, ruled and written back (a real exit only) in one m_autoLock hold
        using AX = pm::step::AutoExit; pm::step::AutoFacts af; pm::step::AutoOut o;
        const auto ends = [&](AX x) { std::lock_guard<std::mutex> lk(m_autoLock); af.retry = m_swapRetry; o = pm::step::AutoGate(af); if (o.exit <= x) m_swapRetry = o.retry, m_retryWaitEndMs = o.retry.WaitEndMs(); return o.exit <= x; };
        af.quick = m_over.Busy(); if (ends(AX::Quick)) continue;   // fast start: Auto measures and decides on the full graph, after the handover
        if (!wnd || !IsWindow(wnd)) wnd = pm::PlayerWindow();
        pm::Settings s;
        s = m_appliedSettings.Now();
        if ((settingsSeen = pm::step::SettingsReadStep(settingsSeen, g_settingsSerial.load())).read) s = UserSettings();
        const pm::WalkPolicy ladWalk(pm::policy::Resolve(s.preset)); const pm::LadderOrder& ladOrder = pm::policy::OrderOf(ladWalk.v);   // S18 (F-f): this tick's policy (plan, publish, step names)
        const uint32_t walkWas = std::exchange(m_autoWalkWas, ladWalk.v.h); const bool walkMoved = walkWas != pm::kNoWalk && walkWas != ladWalk.v.h;   // a move clears its reading of the word's ask
        // the artifact meter (shadow mode) samples only while a rule it would key is on Auto
        // W3c-2: and while Neural Rendering is on its Auto (the meter's cut-closed shots are its hold's cut signal at 1x)
        m_artInPlay = pm::step::MeterInPlay(s);
        m_displays.Ask({ wnd, s.vrr, m_gpu.nvidia() });
        const auto seen = m_displays.Latest(); af.display = bool(seen); if (ends(AX::NoDisplay)) continue;   // never waits for the driver (platform/display/reader.h); the open has had an answer
        const pm::Display& d = seen->d;
        AutoTickFacts fx{};   // e04b (F19): the tick's facts (filled at the stats station below)
        {
            // the deband pass's measured cost and what pushcore runs (its own fallback when a method did not start)
            PushCoreStats st = { sizeof(st) };
            bool ok = false;
            { std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__); if (m_core && !m_faulted) ok = m_api->stats(m_core, &st) == PUSHCORE_OK; }
            // e04b (F9, F19): the facts; this block carries them. The run part starts from the last value (this file is the members' one writer)
            fx.run = { m_fgRun, m_srRun, m_subtitleState, m_subtitlePixels, m_hudState, m_hudPixels, m_cutGuardRun, m_fgRunNote };
            fx.stats = AutoStatsFactsOf(st, ok, GraphNow(), fx.run.fgRun); const AutoStatsFacts& sf = fx.stats;
            fx.run = AutoRunFactsOf(fx.run, st, sf.read);
            m_debandMsNow = sf.debandMs;
            nrCoreRead = sf.nrCoreRead; nrCoreNow = sf.nrCoreNow;   // W3c-2
            m_animeSrModelNow = sf.animeSrModel;
            {
                // round 10 ("Count the cost"): the armed held-frame route's measured work, for Decide's own term
                // (Source.route), through pm::RouteWatch (PushMpcAuto.h): counted one share window after the arm, only
                // ever higher while it stays armed, gone at the gate's disarm. Only a read of the running full graph
                // counts: during a reload (its warm-up reports the route not armed) or before the next settings are in,
                // nothing changes, so the rebuild for a new multiplier is never taken for a disarm (the gate itself
                // stays across pushcore_reload).
                const bool valid = sf.routeValid;
                const pm::RouteCost& rc = sf.route;
                pm::RouteWatch::Event ev;
                bool remembered = false; pm::RouteCost term;
                { std::lock_guard<std::mutex> lk(m_routeLock); ev = m_route.Observe(valid, valid && st.routeArmed != 0, rc, QpcMs(Qpc()) / 1000.0); remembered = m_route.Remembered(); term = m_route.Term(); }
                // round 15a: an arm again in this file counts the term an earlier arm measured at once (RouteWatch::Remembered)
                const pm::RouteCost& shown = ev == pm::RouteWatch::Event::Counted && remembered ? term : rc;
                if (ev == pm::RouteWatch::Event::Counted || ev == pm::RouteWatch::Event::Gone) m_qpPollReq = true;   // P370: log-only renderer counters
                if (ev == pm::RouteWatch::Event::Counted) recTag(pm::kActRoute), Log(std::format("Auto: the held-frame route is armed and measured ({:.1f} ms per source frame{}: test {:.2f}, repair {:.2f} x {:.0f} %, hold compose {:.2f} x {:.0f} %{}): Auto decides again with it",
                                                                     pm::RouteMeanMs(shown), remembered ? ", the highest an earlier arm of this file measured (this arm's readings replace it when higher)" : "",
                                                                     std::max(0.0, shown.testMs), std::max(0.0, shown.repairMs), 100.0 * shown.repairShare, std::max(0.0, shown.composeMs), 100.0 * shown.composeShare, shown.lineInCompose ? ", line art in it" : ""));
                else if (ev == pm::RouteWatch::Event::Gone) recTag(pm::kActRoute), Log("Auto: the held-frame route disarmed (no held drawings now): its cost is no longer counted; nothing applies at once");
                else if (ev == pm::RouteWatch::Event::Grew) recTag(pm::kActRoute), Log(std::format("Auto: the held-frame route's measured work grew to {:.1f} ms per source frame (test {:.2f}, repair {:.2f} x {:.0f} %, hold compose {:.2f} x {:.0f} %{}): Auto decides again with it (a lower multiplier applies at once)",
                                                                            pm::RouteMeanMs(rc), std::max(0.0, rc.testMs), std::max(0.0, rc.repairMs), 100.0 * rc.repairShare, std::max(0.0, rc.composeMs), 100.0 * rc.composeShare, rc.lineInCompose ? ", line art in it" : ""));
            }
            if (sf.read) {
                const bool changed = sf.fgChanged;
                const AutoRunFacts& r = fx.run;
                m_fgRun = r.fgRun; m_srRun = r.srRun; m_cutGuardRun = r.cutGuardRun; m_fgRunNote = r.note;
                m_subtitleState = r.subtitleState; m_subtitlePixels = r.subtitlePixels; m_hudState = r.hudState; m_hudPixels = r.hudPixels;
                if (sf.heldCounts) {
                    // the share of held drawings, logged once (Auto's animation signal is ContentDetect's class, PushMpcAuto.h)
                    const double share = sf.heldShare;
                    if (!m_heldLogged && share >= pm::step::kParams.heldShareLogged) {
                        m_heldLogged = true;
                        Log(std::format("held drawings: {:.1f} % of the last {} frames (animation); re-timed spans {}, held frames given no graph pair {}, graph {}x",
                                        share * 100.0, st.heldTested, st.heldSpans, st.heldDropped, st.heldGraphMultiplier));
                    }
                }
                // the method Auto asked for did not start on this GPU: not offered again in this session (pm::step::MethodStruck)
                uint32_t askedFg; { std::lock_guard<std::mutex> lk(m_autoLock); askedFg = m_applied.fgBackend; }
                if (const pm::FgMethod bad = pm::step::MethodStruck({ changed, st.fgFallback != 0, askedFg, st.fgBackend }); bad != pm::FgMethod::Auto) {
                    std::lock_guard<std::mutex> lk(m_autoLock);
                    StrikeGpuLocked(1u << pm::CapOf(bad), L"did not start here (" + fx.run.note + L")");
                    LogW(std::format(L"Auto: {} did not start ({}); pushcore runs {}; not chosen again in this session", pm::FgMethodLabel(bad, m_gpu), fx.run.note,
                                     pm::FgMethodLabel(MethodOf(st.fgBackend), m_gpu)));
                }
            }
            // the upscaler stopped while the file plays: struck too, and the next choice goes in at once (kLostMoved below); no remembered plan brings it back
            if (const auto say = m_lostSr.Take(st, ok); say != pm::step::LostUpscalers::Say::Nothing) {
                if (say == pm::step::LostUpscalers::Say::Replace) {
                    m_rateGraphs.clear(); m_lastUpgradeQpc = 0;
                    std::lock_guard<std::mutex> lk(m_autoLock);
                    StrikeGpuLocked(m_lostSr.struck, pm::step::LostUpscalers::kWhy);
                }
                Log(pm::step::LostUpscalers::Line(say));
            }
            if (std::lock_guard<std::mutex> lk(m_autoLock); m_grainKept.Take(st, ok, m_choice)) Log(m_grainKept.Line());
        }
        LearnCosts(s.preset);
        if (tick % pm::step::kParams.learnedSaveTicks == 0) SaveLearned();
        if (!pm::SameExceptCap(s, userWas)) StartOver(), had = {};   // the user's own change is a break for everything given up, posted before this tick plans (given.h)
        userWas = s;
        const pm::step::Breaks brk = pm::step::BreaksOf(m_breaks.load());
        const bool freed = brk != brkTaken && !had.bar.HoldsAtBreak(QpcMs(Qpc())); int spare = 0; uint32_t backNow = backTaken;   // the film broke, and no count that came back just now has failed
        s.autoCap = 0;
        pm::Source src = SourceInfo();
        {
            // P663: the half-step's Auto-side sources, written every tick (a pinned setting or a display change never leaves a
            // stale yes): Auto owns the multiplier (filter's delivery-cap gate below; Decide's pinned path "pinned values win"),
            // and Decide's own cadence test at the next lower multiplier of the applied ask's GRAPH k, tagged with that graph k
            m_autoOwnsMult = s.smoother == pm::kAuto;
        }
        // CAD-19: the even tag is published at every exit of the tick, after any apply: a new ask's graph k (a lift) is tagged before it
        // lands, so the multiplier rung is there the moment the graph k changes (the delivery side checks it against m_halfGraphK)
        pm::AtExit halfEvenPub{ [&] {
            int k = 0, t = 0, top = 0; { std::lock_guard<std::mutex> lk(m_autoLock); top = m_gpu.core.Max(); k = int(m_applied.multiplier); t = pm::LadderNextLowerMult(k, int(m_applied.plan)); }
            m_halfEvenFor = pm::HalfEvenFor(k, t, d.vrr, d.refreshHz, src.fps, src.cad, src.nCad, top);   // CAD-3b5
        } };
        // P583 (E): until an arm / disarm held pm::kRouteDwellMs, Decide sees the route term Auto last settled on (not the live
        // one), so neither the measured-cost path nor an upgrade at a disarm acts on a state that may flap back
        {
            pm::RouteWatch rw0; { std::lock_guard<std::mutex> lk(m_routeLock); rw0 = m_route; }
            if (pm::step::RouteTermHeld(m_routeDwell, { rw0.Counted(), m_routeSeen.counted, QpcMs(Qpc()) })) src.route = m_routeSeen.term;
        }
        // P258/P264: a content class the running plan was not made with drives a plan change only once settled
        // (pm::ContentSettleGate: held long enough, a running majority of its windows, the image model agreeing when
        // present); until then Decide sees the plan's class, so a passing false reading never fires, and a real step-down
        // for cost is not held up
        int planContent; { std::lock_guard<std::mutex> lk(m_autoLock); planContent = m_planContent; }
        const int contentKey = src.contentClass * 2 + (src.contentCg ? 1 : 0);
        pm::ContentSettleGate::Verdict verdict; int gateKey;   // the gate's facts, read once (the verdict's numbers are the line's and the status box's)
        { std::lock_guard<std::mutex> g(m_settleMx); gateKey = m_settle.Key(); verdict = m_settle.Evaluate(planContent / 2 == 0); }
        const pm::step::SettleOut so = pm::step::SettleTick(m_settleLogged, { contentKey, planContent, gateKey, verdict.settled, verdict.stamp });
        const bool contentChange = so.change;
        pm::OsdNowItem osdPicture;   // P836: the status box's picture check (the settle gate's own numbers)
        if (so.picture == pm::step::SettlePicture::Measure) osdPicture.kind = pm::OsdNow::PictureMeasure;
        if (so.picture == pm::step::SettlePicture::Check) osdPicture = { pm::OsdNow::PictureCheck, verdict.heldSec, verdict.needSec, Widen(pushmpc::content::ClassName(contentKey / 2)) };
        if (so.seeKey != contentKey) { src.contentClass = so.seeKey / 2; src.contentCg = (so.seeKey & 1) != 0; }
        if (so.line)   // once per class change and verdict
            recTag(pm::kActSettle), Log(std::format("Auto: content change to {}{} {}: held {:.1f} s of {:.0f} s needed ({}), {:.0f} % of its windows agree (need {:.0f} %), image model {}",
                            pushmpc::content::ClassName(contentKey / 2), (contentKey & 1) ? " (rendered 3D CG)" : "", verdict.settled ? "passed" : "withheld",
                            verdict.heldSec, verdict.needSec, verdict.firstDecision ? "first decision" : verdict.modelPresent ? "later change" : "later change, cues only",
                            100.0 * verdict.share, 100.0 * pm::kContentSettleShare,
                            verdict.modelPresent ? std::format("present, {} ({} readings)", verdict.modelAgrees ? "agrees" : "disagrees", verdict.modelReadings) : std::string("absent")));
        pm::Choice c;
        {
            PlanRead pr; pm::Choice runs; pm::step::Since since;   // the graph's facts, read once under the lock (the same read DecideNow makes); Auto's last word on the count and what happened since
            bool nrRunning = false, nrInput = false;   // W3c-2: the running graph's NR; an input change (as inputsBase below, read before Decide)
            UpdateDisplay(d);   // P71: the deliverer's lead follows the window's display (a move, a mode change)
            { std::lock_guard<std::mutex> lk(m_autoLock); pr = PlanReadLocked();
              nrRunning = pr.active && pr.applied.nr != 0;
              const int moved = pm::SourceMoved(src, m_appliedSrc); runs = m_choice;
              since = { .broke = freed, .user = !pm::SameExceptCap(s, m_appliedSettings.Now()), .screen = !(d == m_appliedDisplay), .cadence = (moved & (pm::kFpsMoved | pm::kSeenMoved)) != 0, .drawn = contentChange };
              nrInput = pm::step::InputMoved(s, m_appliedSettings.Now(), d, m_appliedDisplay, (pm::SourceMoved(src, m_appliedSrc) & pm::kFpsMoved) != 0, pm::step::CapChange::Apart); }   // the cap is re-resolved below: its change is no NR input
            std::string nrLine;   // written below, after the latch's lines (the order of the log as it was)
            {
                // W3c-2: Neural Rendering Auto's switch-off for measured hand-drawn animation waits for the next scene cut
                // (pm::NrCutHold), with the class Decide sees (after the settle override above: an unsettled reading never
                // starts a hold). No cut signal (the meter not sampling, no frame generation): the hold lasts until the next
                // input change or new file. A rebuild for another reason during the hold keeps NR on (the plan is made with
                // it); the hold still ends at the next counted cut.
                const pm::step::NrHoldOut nh = pm::step::NrHoldTick(nr, { m_nrNewFile.exchange(false), m_nrMeterCuts.load(), nrCoreRead, nrCoreNow, s.cleanUp == pm::kNrAuto && pr.g.has(pm::kCapNr),
                                                                          s.nrPreset, src.contentClass, src.contentCg, nrRunning, nrInput });
                src.nrCut = nh.nrCut; m_nrCut = src.nrCut;
                if (nh.nrCut != nh.was) {   // W4e: the menu word (Subtle ... Maximum, or Off / Custom once it left the presets)
                    const std::string nrWord = Narrow(pm::NrPageLabel(pm::NrPageIndex(s.cleanUp, s.nrPreset)));
                    recTag(pm::kActNrHold), nrLine = (src.nrCut == 1 ? std::format("Auto: Neural Rendering {}: hand-drawn animation measured: stays on until the next scene cut ({} cuts counted so far)", nrWord, nr.cuts)
                        : src.nrCut == 2 ? std::format("Auto: Neural Rendering {}: scene cut ({} counted): switched off now (hand-drawn animation; until a settings change or the next file)", nrWord, nr.cuts)
                        : nh.was == 1 ? std::format("Auto: Neural Rendering {}: the hold ended before a cut (the class changed, an input changed, Neural Rendering stopped or left the presets, or Auto is off): no switch-off", nrWord)
                                   : std::format("Auto: Neural Rendering {}: the switch-off ended (an input changed, Neural Rendering left the presets or Auto is off): decided again", nrWord));
                }
            }
            // a08: the tick's plan. The facts are read once here; pm::step::PlanTick (logic/auto/step/plan.h) runs the swap latch, the multiplier hold, the lift trial,
            // the cap read, Decide and the next cost code; the stores another thread reads and the lines follow. The step calls nothing of the filter
            const int64_t lq = Qpc();
            // P765: the copier dropped the last plan at its swap start (the ask moved): nothing of it runs or is in flight (no latch
            // rebuild, no upgrade to watch, no apply on this epoch); the step clears the asked stamp before the latch reads it
            const uint32_t ds = m_planDropSerial.load(); const bool dropped = ds != ladDropSeen;
            if (dropped) { ladDropSeen = ds; m_lastUpgradeQpc = 0; m_ladAppliedEpoch = -1; m_ladAppliedAsk = 0; }
            ladSerTick = m_ladWakeSerial.load();   // P749: the landing serial BEFORE the word read (published with the cost code)
            ladBrk = m_ladBreaks.load();   // before the word: a break the ladder has acted on shows in it
            ladTickWord = LadNow(); if (walkMoved) { ladTickWord.costAsk = 0; ladTickWord.costPending = false; m_ladAskActed = 0; }   // P659/P667: ONE read of the word per tick; S18: no old-order code under a new order
            had.Ladder(ladTickWord.cap > 0 || ladTickWord.pos.level > 0, QpcMs(lq)); backNow = m_ladGaveBack.load();
            spare = since.spare = s.smoother != pm::kAuto ? 0 : backNow != backTaken && ladTickWord.cap <= 0 ? had.most : had.Spare(runs.multiplier, QpcMs(lq), m_onTimeMs.load());
            const pm::step::PlanFacts pf{ lq, QpcFreq(), ladTickWord.pos, ladTickWord.cap, ladTickWord.costAsk, ladTickWord.costPending, m_lastTeardownQpc.load(), dropped, m_trSwapOpen.load(),
                                          m_ladMultHoldClear.exchange(false), m_ladHeldAsk, pr.active, pr.fgRun, pr.rung2Avail, pr.applied };
            const pm::step::PlanOut po = pm::step::PlanTick(plan, pf, { s, src, d, pr.costs, pr.g, ladWalk, since, runs });
            m_ladSwapLatch = plan.latch;
            if (po.latchEv == pm::kLatchYield) { recTag(pm::kActLatchClear), Log("FG ladder: swap latch cleared (the upscaler step is pending and goes first; no latch rebuild was in flight) [P681]"); }
            if (po.latchEv == pm::kLatchSet) { recTag(pm::kActLatchSet), Log(std::format("FG ladder: live rung held {:.0f} s (summed over re-entries) -> Auto costs the running tier without rung 2 (the swap to a cheaper graph runs behind it) [P603/P607]", po.liveOnMs / 1000.0)); }
            if (po.latchEv == pm::kLatchCleared) { recTag(pm::kActLatchClear), Log(std::format("FG ladder: swap latch cleared ({}) [P603]", po.retired ? "the swap retired" : "the live rung ended with no swap open or asked")); }
            if (!nrLine.empty()) Log(nrLine);
            if (po.holdMoved) recTag(pm::kActMultHold), Log(std::format("FG ladder: multiplier hold {} (the upscaler step does not raise the frame rate) [P707]", plan.hold.latched ? std::format("at {}x", plan.hold.latched) : std::string("cleared")));
            if (m_ladLiftFits.exchange(po.liftFits) != po.liftFits && ladTickWord.cap > 0) Log(std::format("FG ladder: the half's lift {} on Auto's measured costs (no ladder cap; cap {}x) [CAD-22]", po.liftFits ? "fits" : "does not fit", ladTickWord.cap));
            if (plan.capRead.raw != po.capRawWas) recTag(pm::CapJustTightened(plan.capRead.raw, po.capRawWas) ? pm::kActCapSet : pm::kActCapLift);   // S3b: the ladder's half-step cap move (its lines are the delivery side's [P648/P645])
            s.autoCap = plan.capRead.resolved;
            c = po.choice; recTag.In(settingsSeen.serial, po.asked, src, d, uint32_t(m_filmSeen.at / 1000), c);   // P707: the settings copy Decide saw (the hold in it)
            m_ladPub = pm::LadderPubPack({ ladSerTick, ladWalk.v.h, po.costNext });   // S18: serial (P749), handle and code in one store
        }
        PublishNotes(s, c);
        // the live lines of the page: rate, GPU time, what runs (method, quality, cut guard), VRR, where Auto stopped
        const int64_t q = Qpc();
        const uint64_t del = m_delivered.load();
        const double fps = (del - lastDelivered) / std::max(1e-3, QpcMs(q - lastQpc) / 1000.0);
        lastDelivered = del; lastQpc = q;
        const double interval = 1000.0 / std::max(1.0, src.fps);
        const std::wstring gpu = m_gpuMsNow > 0 ? std::format(L"GPU {:.1f} ms per source frame ({:.0f} % of {:.1f} ms)", m_gpuMsNow, 100.0 * m_gpuMsNow / interval, interval) : L"GPU time not measured yet";
        PushCoreSettings applied;
        pm::Gpu labelGpu; labelGpu.family = pm::kFamUnknown;   // P654: the method's name on this GPU (DirectML VFG off NVIDIA)
        { std::lock_guard<std::mutex> lk(m_autoLock); applied = m_applied; labelGpu.core = m_gpu.core; if (m_gpuKnown) labelGpu.family = m_gpu.family; }
        const std::wstring running = m_facts->mode == Mode::Active ? RunningTextOf(fx.run, applied, labelGpu, c) + m_grainKept.Status() : std::wstring(L"not running");   // e04b (F19)
        ComposeOsd(s, c, d, src, applied, labelGpu, q, fps, osdPicture);
        pm::OsdSources screen; screen.vrrKnown = d.vrrKnown; screen.vrr = d.vrr; if (const auto screens = m_screens.load()) screen.film = screens->Film();
        const std::wstring film = pm::OsdFilmText(screen);
        SetLive(std::format(L"{:.1f} fps out ({:.3f} fps source){}\r\n{}\r\nFrame generation: {}; {}\r\n{} at {:.2f} Hz{}; VRR: {} ({}){}\r\nAuto stopped at: {}\r\nDropped frames: {} generated, {} real{}",
            fps, src.fps, m_fgLevel > 0 ? (m_fgLevel == 1 ? L", GPU busy: 2x for now" : L", GPU busy: no generated frames for now") : L"", gpu,
            running + m_lostSr.Status(), m_gpu.name.empty() ? std::wstring(L"GPU unknown") : m_gpu.name + L" (" + pm::FamilyName(m_gpu.family) + L")",
            d.name, d.refreshHz, d.hdr ? L", Windows HDR on" : L"", d.vrr ? L"on" : L"off", d.vrrHow, film.empty() ? film : L"; " + film,
            c.stoppedAt.empty() ? L"-" : c.stoppedAt, m_dropGen.load(), m_dropReal.load(), c.batteryNote.empty() ? std::wstring() : L"\r\n" + c.batteryNote));

        af.graph = GraphNow(); af.legacy = LegacyMode(); af.health = m_health.load();   // no new swap during an output-health incident
        af.dropped = m_planDropSerial.load() != ladDropSeen; if (ends(AX::Dropped)) continue;   // P765: a drop since this tick's top (bumped before the pending flag cleared): the next tick clears its state first
        // e04b: phase 1 reads the tick's inputs once (the shared ones in ONE Auto-lock hold); phase 2 (pm::step::AutoTick, logic/auto/step/tick.h,
        // pure) runs inside that hold with ONE AutoGate ask; then apply by exit: the member writes past each exit, the lines, the plan
        pm::step::AutoTickIn<PlanSettings> in; in.s = s; in.d = d; in.next = ToCore(s, c, d); in.c = c; in.beforeUpgrade = beforeUpgrade; in.freed = freed || spare;
        af.tickWord = ladTickWord;   // P667/P757/S2d: staleness from the two words (the second, LadNow, read last in the hold below)
        pm::RouteWatch rw; { std::lock_guard<std::mutex> lk(m_routeLock); rw = m_route; }
        const bool hdrFmt = IsHdrFmt(OutFmtNow().fmt);
        // The signal (HDR10 or SDR) is agreed with the renderer when the player connects. A change of the user's that needs the other one opens the film again;
        // SDR to HDR off needs none: an HDR10 connection carries the SDR picture (delivery.cpp)
        if (settingsSeen.read && s.enable && !af.legacy && (s.sdrToHdr != signalFor.sdrToHdr || s.hdrToSdr != signalFor.hdrToSdr)) {
            signalFor = s;
            if (InputHdr() ? !d.hdr && !m_cfg.hdrPushFps && c.coreToneMap != m_coreToneMap : c.hdr && !hdrFmt) { Log("the setting needs another signal than this connection's"); if (RequestReopen(true)) continue; }
        }
        in.rateSerial = m_rateSerial.load(); in.rateSeen = rateSeen; const int rateKey = int(std::lround(m_rate.load() * 100.0));
        PlanSettings recall;   // R-RATE1 (P718): the graph this rate ran before
        if (const RateGraph* rg = pm::RateGraphRecall(m_rateGraphs, rateKey, s, d)) { recall = { rg->graph, pm::PlanOf(rg->choice) }; in.recall = &recall; in.recallChoice = rg->choice; }
        in.walk = ladWalk; in.ladAskActed = m_ladAskActed; in.ladHeldAsk = m_ladHeldAsk; in.ladSwapLatch = m_ladSwapLatch; in.capKeepFor = m_capKeepFor; in.liveMax = m_halfLiveMax; in.animeMethod = PUSHCORE_SR_METHOD_PMML;
        in.routeKind = m_routeSeen.Check(rw); in.routeCounted = rw.Counted(); in.dwell = m_routeDwell; in.nowMs = QpcMs(q);
        af.swapOpen = m_trSwapOpen.load(); af.appliedEpoch = m_ladAppliedEpoch; af.appliedAsk = m_ladAppliedAsk; af.latched = plan.hold.latched; af.contentChange = contentChange;
        af.capRaw = plan.capRead.raw; af.capResolved = plan.capRead.resolved;
        const auto keyed = [&](const PlanSettings& n, bool up) {   // the graph key's facts (CAD-11 retry key; a failed upgrade's bar)
            pm::step::TickKey k{ std::hash<std::wstring>{}(GraphKey(n)) }; const auto it = up ? m_failedUpgrades.find(GraphKey(n)) : m_failedUpgrades.end();
            k.failed = it != m_failedUpgrades.end(); k.sinceFailedMs = k.failed ? QpcMs(q - it->second) : 0.0; return k; };
        const int64_t lateAdopt = m_lateAdoptQpc.load(); int64_t upStart = 0; pm::step::AutoTickOut<PlanSettings> t;
        // the upgrade watch's and the cost clock's members: this thread's own, read before the hold like lateAdopt (no other writer)
        const int64_t upWas = m_lastUpgradeQpc, costAt = m_lastCostChangeQpc; const std::wstring upKey = m_lastUpgradeKey;
        {
            std::lock_guard<std::mutex> lk(m_autoLock);
            in.cur = m_applied; in.appliedS = m_appliedSettings.Now(); in.appliedD = m_appliedDisplay; in.runChoice = m_choice;
            in.moved = pm::SourceMoved(src, m_appliedSrc) | (in.cur.sr && m_lostSr.Has(in.cur.srMethod) ? pm::kLostMoved : 0); in.nrDue = pm::NrCutDue(nr.hold.state, in.cur.nr != 0);   // CAD-7; W3c-2: NR's switch-off released at a cut
            upStart = pm::UpgradeWatchStart(upWas, lateAdopt, GraphKey(in.cur) == upKey);
            af.upArmed = upStart != 0; af.upSinceMs = QpcMs(q - upStart);   // an upgrade the GPU could not hold: back, and blocked for 5 minutes
            af.cost.sinceGraphMs = QpcMs(q - m_graphQpc); af.cost.costChanged = costAt != 0; af.cost.sinceCostMs = QpcMs(q - costAt);
            // E04-8/9: after the running graph (its writers hold this lock), what its writers store after it: the refused holds' flag, the word (last)
            in.holdsSwapOk = pm::reload::HoldsOnlyRoute(m_cfg.seamlessReload, LegacyMode(), m_holdsSwapRefused) == pm::reload::HoldsStep::Swap;
            af.retry = m_swapRetry; af.nowWord = LadNow(); af.upPos = af.nowWord.pos; in.af = af;
            t = pm::step::AutoTick(in, keyed); af = t.af; o = t.o;
            m_swapRetry = o.retry; m_retryWaitEndMs = o.retry.WaitEndMs();   // check 2: the retry's read, rule and write-back in one hold
        }
        if (o.exit == AX::Stale) continue;
        // Auto has decided with this break: from here on the count is held again. While the half's cap stands, not before the ladder has seen the break too: it lifts the cap
        if (brk != brkTaken && !(ladTickWord.cap > 0 && ladBrk != brk.any)) brkTaken = brk;
        backTaken = backNow;
        m_lastUpgradeQpc = upStart;
        const PlanSettings& cur = in.cur; PlanSettings& next = t.next; const bool inputs = af.inputs, inputsBase = af.inputsBase;
        // a12: the plan an exit hands over (o.plan), applied by its member list (side-effects.md) for Back and Next; the graph, the choice and
        // the content key are the host's values. The apply's cost-seen word is stored before m_pending is published (LadderStore zeroes it)
        const auto applyPlan = [&](const PlanSettings& g) {
            const pm::step::AutoPlan& p = o.plan; const bool nx = p.set == pm::step::AutoPlanSet::Next;
            if (o.costChanged) m_lastCostChangeQpc = q;
            m_ladAppliedEpoch = p.appliedEpoch; m_ladAppliedAsk = p.appliedAsk;   // P690: an apply on this epoch; P694: under the pending ask (its rebuild is outstanding)
            if (nx) m_ladCostSeen = p.seenWord;
            { std::lock_guard<std::mutex> lk(m_autoLock); m_pending = g; m_applied = g; m_choice = c; m_pendingLadCap = p.cap; m_pendingLadAsk = p.pendAsk; m_pendingLadPend = p.pend;   // P667, P765: the plan's ask
              if (nx) m_planUser = p.user, m_pendingLadEpoch = p.pendEpoch, m_planContent = src.contentClass * 2 + (src.contentCg ? 1 : 0);
              if (p.holdsFresh) m_holdsDeferredLogged = false, m_holdsSwapRefused = false; }   // P464: the cap alone is no reason to try the hold flags' swap again; E04-17: in the hold beside m_pending / m_applied
            if (!nx || p.noSwap) m_noSwapOnce = p.noSwap;   // P259 (Back: in place only with no generated frames left); a display change rebuilds in place
            m_holdsOnlyPending = p.holdsOnly;
            m_settingsPending = true; SetEvent(m_hSubmit);
        };
        if (o.exit == AX::UpgradeBack) {
            const int lvl = af.upPos.level;
            m_failedUpgrades[m_lastUpgradeKey] = q;
            const bool inPlace = o.plan.noSwap;
            recTag(pm::kActUpgradeFailed), Log(std::format("Auto: the upgrade to {} did not hold (frame generation had to step down{}): back to {}, not tried again for 5 minutes; {}", Narrow(m_lastUpgradeKey), lvl == 0 ? " to rung 2, the VFG fast model [P498]" : "", Narrow(GraphKey(beforeUpgrade)),
                inPlace ? "rebuilt in place (no generated frames now: no second graph beside it)" : lvl == 0 ? "through a seamless swap when one can open (full groups on the VFG fast model meanwhile) [P501]" : "through a seamless swap when one can open (the 2X midpoints run meanwhile)"));
            m_lastUpgradeQpc = 0;
            // P259: a step back from an upgrade the GPU could not hold rebuilt in place (no second graph). P333: only with no
            // generated frames left (level 2); at the 2X midpoints the GPU has room for the swap (run r3-07: the in-place
            // rebuild cost a second native upscaler create and about 1.3 s at the source rate)
            OsdWhyIs(pm::OverWhy(m_filmSeen.loaded));   // P814b: the change line's reason (the window starts when the step back shows)
            c = choiceBefore; had.Failed(int(beforeUpgrade.multiplier)); applyPlan(beforeUpgrade);
            continue;
        }
        // past UpgradeBack: the part every later exit runs, in the tick's order
        c = t.c; pm::AtExit takeRoute{ [&] { if (o.routeTake) m_routeSeen.Take(rw); } };   // a12: the reading taken as seen when the exit says so (after the exit's logs)
        // P820: the ladder's why names its step (pm::LadderStepName; a lowering is one code, so a lowered ask k undoes step k + 1); held here, as routeWhy
        std::string ladWhy, nrWhy;   // W4e: nrWhy holds the Neural Rendering switch-off why (the menu word)
        if (!inputsBase && t.askInput)
            ladWhy = af.askLowered ? std::format("the FG ladder's recovery: the {} ask lowered one code (dearer per-frame plan, same multiplier) [P756]", pm::LadderStepName(ladOrder, in.ladAskActed, ladTickWord.costAsk))
                                   : std::format("the FG ladder's {} step (cheaper per-frame plan, same multiplier) [P690]", pm::LadderStepName(ladOrder, ladTickWord.costAsk));
        m_ladAskActed = t.ladAskActed; m_capKeepFor = t.capKeepFor; if (t.held.cleared) m_capKeepLogged = false;
        if (t.held.kept & pm::kKeptUpscaler) { recTag(pm::kActKept); if (!m_capKeepLogged) { m_capKeepLogged = true; Log(std::format("Auto: delivery cap {}x still in force: the upscaler stays as it runs (no switch to the anime upscaler at {}x for now) [P464]", s.autoCap, cur.multiplier)); } }
        if (t.held.kept & pm::kKeptRaise) { recTag(pm::kActKept); if (!m_capKeepLogged) { m_capKeepLogged = true; Log(std::format("Auto: delivery cap {}x still in force: no raise of the frame generation quality or the upscaling level at {}x for now [P461]", s.autoCap, cur.multiplier)); } }
        const pm::KeepOut<PlanSettings>& st = t.st;
        if (st.kept & pm::kKeptQuality) recTag(pm::kActKept), Log(std::format("Auto: delivery cap {}x: the multiplier alone changes ({}x -> {}x); quality q{} t{} lite{} and VSR level {} kept as they run (the plan wanted q{} t{} lite{} level {}) [P461]",
                        s.autoCap, cur.multiplier, next.multiplier, cur.vfgQuality, cur.fgTier, cur.fgLite, cur.srQuality, st.wanted.vfgQuality, st.wanted.fgTier, st.wanted.fgLite, st.wanted.srQuality));
        if (st.kept & 7u) recTag(pm::kActKept), Log(std::format("Auto: delivery cap {}x: {}x -> {}x; kept as they run:{}{}{} [P464]", s.autoCap, cur.multiplier, next.multiplier,
                                  (st.kept & 1u) ? std::format(" upscaler m{} asr{} (the plan wanted m{} asr{})", cur.srMethod, cur.animeSrModel, st.wanted.srMethod, st.wanted.animeSrModel) : std::string(),
                                  (st.kept & 2u) ? std::format(" cut guard {} (wanted {})", cur.cutGuard, st.wanted.cutGuard) : std::string(),
                                  (st.kept & 4u) ? std::format(" holds {} (wanted {})", cur.holdFlags, st.wanted.holdFlags) : std::string()));
        if (st.kept) m_capKeepLogged = false;
        if (inputs) { std::lock_guard<std::mutex> lk(m_autoLock); m_appliedSettings.Take(s); m_appliedDisplay = d; m_appliedSrc = { src.fps, src.nCad }; }
        rateSeen = t.rateSeen;
        if (inputsBase) { HdrLightFor(t.cTake, d.hdr); if (d.hdr) ConfigureMpcVr(); }   // the boost needs no rebuild
        // the display's reported peak changes with its mode (some monitors): re-applied when the reader's answer moved
        float pk = 0, fl = 0; const float was = dxgiPeak_, wasFull = dxgiFull_;
        ItmDisplay(pk, fl);
        if (was > 0 && (std::fabs(dxgiPeak_ - was) >= 1.0f || std::fabs(dxgiFull_ - wasFull) >= 1.0f)) {
            Log(std::format("display peak changed: DXGI MaxLuminance {:.0f} -> {:.0f}, MaxFullFrameLuminance {:.0f} -> {:.0f}", was, dxgiPeak_, wasFull, dxgiFull_));
            SetItm(t.cTake, t.cTake.hdr && hdrFmt && !InputHdr());
            if (d.hdr) ConfigureMpcVr();
        }
        // round 10 ("Count the cost"): the route counted (armed and measured) or gone (the gate disarmed) since the choice Auto last settled
        // on: decided again now (pm::RouteWatch's arm / disarm is the only hysteresis); round 12: a grown counted term applies a lower
        // multiplier now, whole; P583 (E): an arm / disarm counts only after pm::kRouteDwellMs in that state (an input change decides at once)
        m_routeDwell = t.dwell;
        if (t.dwellHeld) { recTag(pm::kActRouteDwell); if (!m_routeDwellLogged) { m_routeDwellLogged = true; Log(std::format("Auto: held-frame route {} {:.1f} s ago: counted for Auto after {:.0f} s in that state [P583]", in.routeCounted ? "armed" : "disarmed", (QpcMs(q) - m_routeDwell.sinceMs) / 1000.0, pm::kRouteDwellMs / 1000.0)); } }
        else if (t.dwellOk) m_routeDwellLogged = false;
        const bool routeDue = af.routeDue, routeGrew = t.routeGrew;
        const std::string routeWhy = routeDue ? (in.routeCounted ? std::format("held-frame route armed: its measured {:.1f} ms counted", pm::RouteMeanMs(src.route))
                                                                 : std::string("held-frame route disarmed: its cost no longer counted"))
                                   : routeGrew ? std::format("held-frame route's measured work grew to {:.1f} ms", pm::RouteMeanMs(src.route)) : std::string();
        // P258 / P260: a change of the hold flags alone is kept as it runs (no rebuild mid-play) unless the seamless swap can take it
        if (t.hk.kept && !m_holdsDeferredLogged) {
            m_holdsDeferredLogged = true;
            recTag(pm::kActKept), Log(std::format("Auto: holds {} -> {} need a graph rebuild: kept as they run until the next rebuild (no rebuild mid-play for them alone)", cur.holdFlags, t.hk.wanted));
        }
        if (routeGrew && !af.growStep) {
            recTag(pm::kActReCost), Log(std::format("Auto: the held-frame route's measured work grew to {:.1f} ms (counted before: {:.1f} ms): frame generation still fits {}x{}",
                            pm::RouteMeanMs(src.route), m_routeSeen.ms, cur.multiplier,
                            t.growSame ? "; the choice stays" : "; the rest of the new choice waits for the regular decide"));
        }
        // round 15a: the route disarmed since the choice Auto settled on: that choice stays, nothing applies at once (a due NR switch-off goes on)
        if (o.exit == AX::RouteStays) {
            recTag(pm::kActRoute), LogChoice("held-frame route disarmed: its cost no longer counted; the choice stays", in.runChoice);
            recTag(pm::kActRoute), Log("Auto: the disarm applies nothing at once: a higher multiplier waits for a seek or a pause, or for time to spare where the film had it, better pictures for the measured-cost path (20 s after this cost change), an arm again counts this file's measured route cost at once");
            if (o.costChanged) m_lastCostChangeQpc = q;
            continue;
        }
        const pm::KeepOut<PlanSettings>& rk = t.rk;   // P583 (E): a route switch re-decides the multiplier only
        if (rk.kept) recTag(pm::kActKept), Log(std::format("Auto ({}): only the multiplier is re-decided ({}x -> {}x{}); quality q{} t{} lite{}, VSR level {} and holds {} kept as they run (the plan wanted q{} t{} lite{} level {} holds {}) [P583]",
                        routeWhy, cur.multiplier, rk.mult, rk.mult != rk.wanted.multiplier ? std::format("; the plan's {}x waits: Neural Rendering's switch-off at the scene cut changes nothing else", rk.wanted.multiplier) : std::string(),
                        cur.vfgQuality, cur.fgTier, cur.fgLite, cur.srQuality, cur.holdFlags, rk.wanted.vfgQuality, rk.wanted.fgTier, rk.wanted.fgLite, rk.wanted.srQuality, rk.wanted.holdFlags));
        if (o.exit == AX::SameLeave) {   // P718: the same-graph tick always ends here
            m_ladCostSeen = o.ladSeenWord; m_ladHeldAsk = o.heldAsk;   // P690 (B2b-2a): Auto's view under the pending ask (P694: + applied)
            if (routeDue) recTag(pm::kActReCost), LogChoice((routeWhy + "; the choice stays").c_str(), c);
            std::lock_guard<std::mutex> lk(m_autoLock); m_choice = c; m_planContent = src.contentClass * 2 + (src.contentCg ? 1 : 0);
            if (o.sameStore) m_rateGraphs[rateKey] = { cur, c, s, d };   // R-RATE1: the graph this rate holds (steady, full groups), for a later return to this rate
            continue;
        }
        // P795: the plan differs from the running graph now: a held answer from an earlier tick is taken back (the pending timer runs again)
        if (o.ladSeen == pm::step::LadderSeenAct::Unhold) m_ladHeldAsk = 0;
        if (uint64_t sv = m_ladCostSeen.load(), nv = pm::LadderCostSeenPack(pm::LadderCostSeenUnheld(pm::LadderCostSeenUnpack(sv))); o.ladSeen == pm::step::LadderSeenAct::Unhold && nv != sv)
            m_ladCostSeen.compare_exchange_strong(sv, nv);   // never over a fresh ask's zero (the delivery side's P694 store)
        if (o.exit == AX::Lateral) {   // P583 (E): a lateral trade applies only on an input change, a content settle, or over budget
            if (m_lateralLoggedKey != GraphKey(next)) {
                m_lateralLoggedKey = GraphKey(next);
                recTag(pm::kActKept), Log(std::format("Auto: {} -> {} is a lateral trade (frame generation quality and upscaling level move opposite ways): kept as it runs; only an input change, a content settle or over budget applies one [P583]", Narrow(GraphKey(cur)), Narrow(GraphKey(next))));
            }
            { std::lock_guard<std::mutex> lk(m_autoLock); m_planContent = src.contentClass * 2 + (src.contentCg ? 1 : 0); }
            continue;
        }
        const bool up = af.up, heldEnd = af.heldEnd;
        if (o.exit == AX::UpgradeHeld) { recTag(pm::kActKept); if (m_upHeldKey != GraphKey(next)) m_upHeldKey = GraphKey(next), Log(std::format("Auto: the plan {}x ({}) is an upgrade over the running {}x and waits while the FG ladder {}{}: kept as it runs until the ladder is back at full groups [P501/P667/P756]", next.multiplier, Narrow(GraphKey(next)), cur.multiplier, ladTickWord.pos.level > 0 ? std::format("is off full groups (level {})", ladTickWord.pos.level) : std::string(ladTickWord.pos.rung2On ? "carries the load on rung 2" : "runs the half-step"), inputs || heldEnd ? " (its only input, a cap or ask change, does not lift the hold)" : "")); continue; } else m_upHeldKey.clear();   // S3b: tagged every tick, logged once per held plan
        // CAD-11: a plan whose swap was refused or failed waits for its back-off (pm::step::SwapRetry); a display change is never held
        const pm::step::ApplyPath path = t.path; const int tries = o.retry.tries;
        if (o.retryGate == pm::step::SwapRetry::Gate::Due) Log(std::format("Auto: the plan {} is asked again: its seamless swap was refused or failed {}x and the back-off ran out (try {} of {})", Narrow(GraphKey(next)), tries, tries + 1, pm::step::SwapRetry::kTries));
        if (o.exit == AX::RetryHold) {
            recTag(pm::kActKept);
            if (const uint64_t lk2 = af.retryKey + uint64_t(tries); m_swapHeldLogged != lk2) m_swapHeldLogged = lk2, Log(std::format("Auto: the plan {} waits: {} seamless swap was refused or failed {}x ({}); the running graph plays on", Narrow(GraphKey(next)), o.retry.key == af.retryKey ? "its" : "a failed plan's (frame generation holds its rate until the retry),", tries, tries >= pm::step::SwapRetry::kTries ?"no further try until Auto plans something else" : "tried again after the back-off"));
            continue;
        }
        if (o.exit == AX::RouteBarred) {
            recTag(pm::kActUpgradeFailed), Log(std::format("Auto ({}): the upgrade to {} did not hold within the last 5 minutes: the choice stays ({})", routeWhy, Narrow(GraphKey(next)), Narrow(GraphKey(cur))));
            continue;
        }
        if (o.exit != AX::Apply) continue;   // the measured-cost path waits
        if (path == pm::step::ApplyPath::Grow) {
            recTag(pm::kActReCost), Log(std::format("Auto: the held-frame route's measured work grew to {:.1f} ms (counted before: {:.1f} ms): frame generation steps down to {}x {} (was {}x {})",
                            pm::RouteMeanMs(src.route), m_routeSeen.ms, next.multiplier, Narrow(pm::QualityName(pm::step::FgOf(next).fgMethod, pm::step::FgOf(next).fgQuality)), cur.multiplier, Narrow(pm::QualityName(pm::step::FgOf(cur).fgMethod, pm::step::FgOf(cur).fgQuality))));
        } else if (path == pm::step::ApplyPath::NrCut) {
            nrWhy = std::format("Neural Rendering {}: hand-drawn animation, off at the scene cut", Narrow(pm::NrPageLabel(pm::NrPageIndex(s.cleanUp, s.nrPreset))));
        } else if (path == pm::step::ApplyPath::HeldEnd) {
            ladWhy =std::format("the FG ladder's recovery: a held {} ask lowering lands now that Auto's hold ended (no measured-cost wait) [P809]", pm::LadderStepName(ladOrder, pm::LadderDown(ladOrder, ladTickWord.costAsk), ladTickWord.costAsk));
        }
        // OSD-M2: the one decision record names this switch for the log and the on-screen change line (no second chain); its input flags as the tick read them
        pm::AutoWhyIn whyIn;
        whyIn.inputs = inputs; whyIn.inputsBase = inputsBase; whyIn.ask = t.askInput; whyIn.askLowered = af.askLowered;
        whyIn.settings = !(s == in.appliedS); whyIn.capChanged = s.autoCap != in.appliedS.autoCap;
        whyIn.capDown = s.autoCap != 0 && (in.appliedS.autoCap == 0 || s.autoCap < in.appliedS.autoCap);
        whyIn.display = af.displayMoved; whyIn.battery = d.battery != in.appliedD.battery; whyIn.onBattery = d.battery; whyIn.vrr = d.vrr != in.appliedD.vrr;
        whyIn.rate = in.rateSerial != in.rateSeen; whyIn.rateRecalled = t.recalled;
        whyIn.path = path; whyIn.routeCounted = in.routeCounted; whyIn.foreign = m_filmSeen.loaded;
        whyIn.contentChange = contentChange; whyIn.contentClass = src.contentClass; whyIn.lateral = af.lateral; whyIn.up = up; whyIn.down = pm::IsUpgrade(next, cur);
        const pm::AutoWhy rec = pm::AutoWhyOf(whyIn);
        const char* why = rec.dyn == pm::AutoWhyDyn::Route ? routeWhy.c_str() : rec.dyn == pm::AutoWhyDyn::Nr ? nrWhy.c_str() : rec.dyn == pm::AutoWhyDyn::Ladder ? ladWhy.c_str() : rec.log;
        OsdWhyIs(rec.osd, rec.what);
        const bool back = had.Back(int(cur.multiplier), int(next.multiplier)); had.Moved(int(cur.multiplier), int(next.multiplier), QpcMs(q));
        if (back && !inputs) had.Returned(QpcMs(q));
        if (pm::UpgradeWatchArms(up, inputs, heldEnd, back)) { beforeUpgrade = cur; choiceBefore = in.runChoice; beforeUpgrade.nr = pm::NrRevertNr(nr.hold.state, cur.nr != 0) ? cur.nr : 0; m_lastUpgradeQpc = q; m_lastUpgradeKey = GraphKey(next); } else m_lastUpgradeQpc = 0;   // W3c-3: a revert never turns NR back on after the cut
        SetItm(c, c.hdr && hdrFmt && !InputHdr());
        LogChoice(why, c); recTag(pm::kActApply, why);
        Log(std::format("Auto: applying {} (was {})", Narrow(GraphKey(next)), Narrow(GraphKey(cur))));
        if (plan.latch && !plan.askQ) plan.askQ = Qpc();   // P607 (R-b): the swap was asked; it holds the latch until it opens / retires
        m_live.box.Brief();
        applyPlan(next);
    }
}
