// step: the stepper's trace reader (tests/contract/step_trace.h) and the sufficiency replay of the admission window classifier
// (the exits of AdmissionTick, routes/dshow/src/facts_builder.cpp; the filter's source line 5709 at b27e7cc, in order) over recorded filter-adm CSV traces.
// Module = the self-test on embedded rows (identity, reject, known answer, seeded fault). One judge per question (R41): tool step_replay
// <list file> judges the live apply only (the same classifier over every listed trace: matched / mismatched / undetermined with the missing
// input, per folder, and the missing multiplier write); tool step_modes <list file> judges the reload and the late take-over (how each process ends).
#include "logic_test.h"
#include "step_trace.h"
#include "step_seq.h"
#include "logic/auto/step/types.h"
#include "logic/auto/step/film.h"
#include "logic/auto/step/gates.h"
#include "logic/auto/step/keeps.h"
#include "logic/auto/step/admission.h"
#include "logic/auto/step/tick.h"
#include "logic/auto/cadence.h"   // kFpsMoved, kSeenMoved (CapOnlyInput's rows)
#include "logic/settings/stored.h"
#include "platform/store/policy_files.h"
#include "routes/dshow/src/PushMpcSettings.h"   // S14: pm::LoadSettings, the one reader (binds the policy set)
#include "engine/include/pushmpc/pm_data_root.h"   // DataPath, EnvW   // S12: the user policy files' loader
#include "platform/store/own_root.h"   // S12-S18: this run's own registry root and data folder
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {
using pm::step::TraceRow;
enum class Cls { NotJudged, LeftOut, Judged, Undetermined, Contradicts };   // Contradicts (R26): the record's gate flag differs from its words (never a recorded class)
struct Verdict { Cls cls; const char* missing = ""; };

Cls Recorded(const TraceRow& r)
{
    if (r.action == "reset" || r.action.rfind("down (rate change", 0) == 0) return Cls::NotJudged;
    return r.action == "left out" ? Cls::LeftOut : Cls::Judged;
}
// F36: a step-down's Commit sets the grace to graceDown (move.h, down()) in its own row; a withdrawn lowering sets none
bool OwnDown(const TraceRow& r) { return r.after.grace == pm::step::kParams.graceDown && r.action.rfind("down", 0) == 0 && r.action.find("withdrawn") == std::string::npos; }
pm::ScrWin Scr(const TraceRow& r)
{
    pm::ScrWin s; s.expected = r.w.scr.expected; s.drawn = r.w.scr.drawn; s.rdrop = r.w.scr.rdrop; s.qpOk = r.qpOk != 0;
    s.costKnown = r.costKnown != 0; s.costOver = r.costOver != 0; s.transition = r.swap.transition; s.unknown = r.w.scr.unknown;
    return s;
}
pm::ScreenGate Gate(const pm::step::TraceRec& t)   // the record's 8-window screen gate (newest first)
{
    pm::ScreenGate g;
    for (int i = 0; i < t.scrN; ++i) { const pm::step::TraceScr& w = t.scr[i]; g.h[i] = { w.expected, w.drawn, w.rdrop, (w.bits & 1) != 0, (w.bits & 2) != 0, (w.bits & 4) != 0, (w.bits & 8) != 0, pm::ScrUnknown(w.bits >> 4) }; }
    g.n = t.scrN; return g;
}
// S8d: the walk's preset has no default; these rows walk Visuals' order (the record holds no preset: no move is replayed)
pm::WalkPolicy VisWalk() { return pm::WalkPolicy(pm::policy::Resolve("visuals")); }
pm::step::TickFacts VisFacts() { return { .m = { VisWalk() } }; }
// the tick's two phases with the facts as set: the entry (the host's TickEntry), then the decision with a store that holds unless told (n counts the stores)
pm::step::TickOut Tick(pm::step::TickState s, pm::step::TickFacts f, bool hold = true, int* n = nullptr)
{
    const pm::step::Entry e = pm::step::TickEntry(f.judged, [&] { return f.lock; }, [&] { return f.moved; }, s.busyRun);
    return pm::step::TickDecide(s, e, f, [&](const pm::step::Plan&) { if (n) ++*n; return hold; });
}
// a row with the record (flags kRecCtl) goes through the tick's one entry (pm::step::TickDecide, a12: the filter's own decision): its entry exits (R22: the facts gate included), the flush, the window. The mode / flush / running / new-graph flags,
// the lock, the gate's two words (R26; its flag only cross-checks), the core's swap age, the entry grace and the screen gate come from the
// record. graceAbove = the seeded fault's knob (0 = the code's "grace > 0"); busyRun = the busy-lock windows in a row, carried from row to
// row as the host carries it (-1 unknown: chain start or a gap). The move is not replayed: the record holds no move facts (MoveFacts)
Verdict ClassifyRec(const TraceRow& r, const TraceRow* prev, int graceAbove, int& busyRun)
{
    const pm::step::TraceRec& x = r.rec; using pm::step::Entry; using pm::step::Exit;
    // F36: capture 0 writes no row for a held (locked) window: a row 2+ windows after the previous window row starts with the busy run unknown
    const int busyWas = !(x.flags & pm::kRecCapture2) && prev && r.w.winMs > 0 && std::lround((r.w.nowMs - prev->w.nowMs) / r.w.winMs) >= 2 ? -1 : busyRun;
    pm::step::TickState s; pm::step::TickFacts f = VisFacts(); s.busyRun = busyWas;
    f.judged = (x.flags & pm::kRecAdmOn) && r.w.mult >= 2 && !(x.flags & pm::kRecReloading) && (x.flags & pm::kRecActive);
    f.lock = x.lock != 0; f.moved = x.hasGate && x.factsSeen >= 0 && pm::step::FactsMoved(uint32_t(x.factsSeen), uint32_t(x.factsNow));   // R26: the gate's compare on its recorded words (-1: not reached)
    f.brk.any = (x.flags & pm::kRecFlushed) != 0; f.w.running = (x.flags & pm::kRecRunning) != 0;
    s.e.scr = Gate(x);   // recorded after this window's push: taken back (the step pushes it again), or the row before where a step reset it at the exit
    bool gateBlind = false;
    if (s.e.scr.n > 0) { for (int i = 0; i + 1 < s.e.scr.n; ++i) s.e.scr.h[i] = s.e.scr.h[i + 1]; --s.e.scr.n; }
    else if (prev && prev->rec.has) s.e.scr = Gate(prev->rec);
    else gateBlind = r.w.scr.qpState == 1 && r.w.level < 2 && pm::ScrMissFrac(Scr(r)) > 0.50;
    s.e.histN = x.histIn; s.e.good = x.goodIn;
    f.w.grace = x.graceIn - graceAbove; f.w.w = r.w; f.w.swap = r.swap; f.w.swap.coreMs = x.swapAgeMs; f.w.swap.retryWait = (x.flags & pm::kRecRetryWait) != 0; f.w.scr = Scr(r); f.w.screenOn = r.w.scr.qpState == 1;
    f.w.fullFits = r.cost.predictedFull > 0 && r.cost.predictedFull <= r.cost.budget;
    const pm::step::TickOut o = Tick(s, f);
    busyRun = o.s.busyRun;
    if ((o.entry == Entry::FactsMoved) != ((x.flags & pm::kRecFactsMoved) != 0)) return { Cls::Contradicts };   // the flag: a cross-check only
    // F26: capture 0 (before kRecCapture2) took the entry state before the tick top's Commits: a grace the replay cannot reach is an input
    // the record lacks (capture 2 judges it); F36: against the record's grace (not the seeded fault's), a step-down's own grace excepted
    if (!(x.flags & pm::kRecCapture2) && r.after.grace > x.graceIn - int(o.win.graceUsed) && !OwnDown(r)) return { Cls::Undetermined, "entry grace (capture 0: set after the record)" };   // the window's own effect
    if (o.exit == Exit::NotJudged) return { Cls::NotJudged };
    if (o.exit == Exit::FactsMoved) return { Cls::LeftOut };
    if (o.entry != Entry::Locked && busyWas < 0) { busyRun = -1; return { Cls::Undetermined, "busy run (chain start or a gap of unwritten windows)" }; }
    if (o.exit == Exit::Busy) return { Cls::LeftOut };
    if (o.exit == Exit::Flush || o.exit == Exit::NotRunning) return { Cls::NotJudged };
    if (gateBlind) return { Cls::Undetermined, "screen gate history (8 windows)" };
    if (o.exit == Exit::Backstop) return { Cls::Judged };
    if (o.exit == Exit::Overlap || o.exit == Exit::HoldExcuse || o.exit == Exit::Grace) return { Cls::LeftOut };
    if (r.cost.busyRun >= 3) return { Cls::Undetermined, "busy-lock swap path inputs" };
    if (o.exit != Exit::Judged) return { Cls::LeftOut };
    if (x.flags & pm::kRecNewGraph) return { Cls::Undetermined, "new graph in the window (a step's store may be lost)" };
    return { Cls::Judged };
}
// an old line without the record: the facts it lacks are inferred, undetermined where blind (mode flags, the lock, the core's swap age, the gate)
Verdict Classify(const TraceRow& r, const TraceRow* prev, int graceAbove = 0, int* busyRun = nullptr)
{
    if (r.w.mult < 2) return { Cls::NotJudged };
    if (int none = -1; r.rec.has && (r.rec.flags & pm::kRecCtl)) return ClassifyRec(r, prev, graceAbove, busyRun ? *busyRun : none);
    if (Recorded(r) == Cls::NotJudged) return { Cls::Undetermined, "mode flags / flush / running / new-graph event" };
    if (r.why.rfind("skipped: the core lock was busy", 0) == 0) return { Cls::Undetermined, "core lock state" };
    const uint64_t pres = r.w.pres, late = r.w.late;
    if (r.w.scr.qpState == 1 && r.w.level < 2 && pm::ScrMissFrac(Scr(r)) > 0.50) return { Cls::Undetermined, "screen gate history (8 windows)" };
    if (pm::AdmissionOverlapLeftOut(r.swap.oldAttached, r.swap.open, r.swap.msSinceHandover)) return { Cls::LeftOut };
    if (r.w.holdExcused && late > 0) return { Cls::LeftOut };
    if (!prev) return { Cls::Undetermined, "previous row (chain start)" };
    // F26: a raise is a step in the window or an event between windows (a new graph's grace); an old line cannot tell them apart
    if (r.after.grace > prev->after.grace && !OwnDown(r)) return { Cls::Undetermined, "entry grace (set between windows, not in an old line)" };
    if (prev->after.grace > graceAbove && !pm::GraceSevere(pres, late)) return { Cls::LeftOut };
    if (r.cost.busyRun >= 3) return { Cls::Undetermined, "busy-lock swap path inputs" };
    if (r.swap.open && !r.swap.oldAttached && r.cost.predictedFull > 0 && r.cost.predictedFull <= r.cost.budget && late > 0 && !pm::GraceSevere(pres, late)) return { Cls::Undetermined, "core swap age" };
    if (r.swap.open) return r.swap.traceOpen && r.swap.msSinceStart >= pm::kSwapHoldMaxMs ? Verdict{ Cls::Judged } : Verdict{ Cls::Undetermined, "core swap age" };
    if (pm::LadderWindowPath(false, r.w.level, false, r.swap.traceOpen, pm::LadderSwapOpenAgeMs(r.swap.traceOpen, r.swap.msSinceStart, false, -1.0)) == pm::LadderWinPath::SwapHold) return { Cls::LeftOut };
    return { Cls::Judged };
}
// identity: the parsed row written again by the filter's own line writer = the original line, byte for byte
std::string Rewrite(const TraceRow& r)
{
    pm::AdmCsvRow o;
    o.qpcMs = r.w.nowMs; o.winMs = r.w.winMs; o.level = r.w.level; o.mult = r.w.mult; o.srcStepMs = r.w.srcStepMs; o.refreshHz = r.w.refreshHz;
    o.pres = r.w.pres; o.late = r.w.late; o.dropped = r.w.dropped; o.lateRaw = r.w.lateRaw; o.held = r.w.heldOnTime; o.qpState = r.w.scr.qpState; o.scr = Scr(r);
    o.statsOk = r.cost.statsOk; o.busyRun = r.cost.busyRun; o.fullRecentMs = r.cost.fullRecentMs; o.fullRecentN = r.cost.fullRecentN;
    o.reducedRecentMs = r.cost.reducedRecentMs; o.reducedRecentN = r.cost.reducedRecentN; o.ratio = r.cost.ratio; o.routeMs = r.cost.routeMs;
    o.predictedFull = r.cost.predictedFull; o.budget = r.cost.budget; o.costAgeMs = r.cost.ageMs;
    o.swapOpen = r.swap.open; o.oldAttached = r.swap.oldAttached; o.quickPhase = r.swap.quickPhase; o.trOpen = r.swap.traceOpen;
    o.msSinceSwapStart = r.swap.msSinceStart; o.msSinceHandover = r.swap.msSinceHandover; o.msSinceTeardown = r.swap.msSinceTeardown;
    o.holdExcused = r.w.holdExcused; o.heldNetOn = r.w.heldNetOn; o.grace = r.after.grace; o.histN = r.after.histN; o.probing = r.after.probing;
    o.goodRun = r.after.goodRun; o.backoffS = r.after.backoffS; o.holdUntilLeftMs = r.after.holdUntilLeftMs; o.suspicion = r.after.suspicion;
    o.gate = pm::ScrWhy::No;
    for (int g = 0; g <= int(pm::ScrWhy::Unknown); ++g) if (r.gate == pm::ScrWhyText(pm::ScrWhy(g))) o.gate = pm::ScrWhy(g);
    pm::AdmRec x; const pm::step::TraceRec& t = r.rec; const pm::step::TraceLad& l = t.lad;   // S2a: the record tail, when the line has one
    x.ev = t.ev.c_str(); x.flags = t.flags; x.swapAgeMs = t.swapAgeMs; x.lock = t.lock; x.graceIn = t.graceIn; x.histIn = t.histIn; x.goodIn = t.goodIn; x.ladWord = t.ladWord;
    x.lad = { { l.level, l.rung2On, l.halfOn }, l.cap, l.pending, l.pendingMs, l.halfDead, l.halfRetrips, l.msSinceHalfUp, l.liftedCap, l.costPending, l.costPendingMs,
              l.costAsk, l.costTaken, l.costDead, l.lowerDead, l.lowerFails, l.lowerRetryMs, l.deadFails, l.deadRetryMs, l.costHeld, l.costWithdrawn };
    x.sinceUpMs = t.sinceUpMs; x.sinceDownMs = t.sinceDownMs; x.sinceProbeMs = t.sinceProbeMs; x.changes = t.changes; x.rung2Retrips = t.rung2Retrips; x.costLowerRetrips = t.costLowerRetrips;
    x.scr = Gate(t); x.dec = t.hasDec ? t.dec : nullptr; x.factsSeen = t.factsSeen; x.factsNow = t.factsNow;   // S2a-2, R26
    char buf[2048];
    const int n = pm::AdmCsvLine(buf, sizeof buf, o, r.action.c_str(), r.why.c_str(), t.has ? &x : nullptr);
    std::string s = n > 0 ? std::string(buf, size_t(n) < sizeof buf ? size_t(n) : sizeof buf - 1) : std::string();
    if (t.has && !t.hasGate && !s.empty()) {   // a line from before R26: no facts_gate (written after scr_hist, before Decide's inputs)
        size_t k = s.size() - 1; for (int i = (t.hasDec ? pm::kDecIn : 0) + 1; i > 0; --i) k = s.rfind(',', k - 1);
        const size_t e = s.find(',', k + 1); s.erase(k, (e == std::string::npos ? s.size() - 1 : e) - k);
    }
    for (int cut = t.hasDec && !s.empty() ? pm::kDecIn - t.decN : 0; cut > 0; --cut) { const size_t k = s.rfind(','); s.erase(k, s.size() - 1 - k); }   // a line from before out_graph: as read
    return s;
}
struct Tally;
int ReplayRc(const Tally& all, const Tally& fault);
struct Tally { bool quiet = false; int rows = 0, plans = 0, matched = 0, mismatched = 0, undetermined = 0, rejected = 0, identityFail = 0, leftRec = 0, leftRep = 0, gateRows = 0; std::map<std::string, int> missing, mism;
    int byCap[2][5] = {};   // S2d: per capture (kRecCapture2: 0 older, 1 S2b's): window rows, matched, mismatched, undetermined; R35 lacks
    std::string trace; std::map<std::string, std::string> odd;   // F26: each row that fails, "<trace>:<line no>" -> what failed (the known file's key)
};
const char* ClsName(Cls c) { static const char* n[] = { "not judged", "left out", "judged", "undetermined", "contradicts" }; return n[int(c)]; }
// one trace's lines through the reader + classifier (the chain restarts at a header line)
void Replay(const std::vector<std::string>& lines, Tally& t, int graceAbove = 0)
{
    TraceRow prev; bool havePrev = false; int busy = 0;   // a header starts a process: no busy run yet
    // R35: a plan row that applies Decide's multiplier (out_mult, dec[15]) other than the facts' one asks a write of the facts' multiplier; a later row
    // whose mult column is that value carries it, a later apply replaces it; one still open at a header or the trace's end = a write the record lacks
    uint32_t want = 0; int wantCap = 0, wantLn = 0, ln = 0; double wantMs = 0, lastMs = 0, swapAge = -1;   // S2d: a lack counts in its plan row's capture
    const auto odd = [&](int at, std::string what) { t.odd.emplace(t.trace + ":" + std::to_string(at), std::move(what)); };
    const auto lacks = [&] {   // F26: the last window row's swap still open = the write is in flight at the end, not lacking; F36: an old trace's swap
        // opened after the plan row and younger than the swap hold (a hung or older swap is a lack)
        if (want && !wantCap && swapAge >= 0 && swapAge < pm::kSwapHoldMaxMs && lastMs - swapAge >= wantMs) { ++t.undetermined; ++t.missing["apply in flight at the end (swap open)"]; want = 0; }
        if (want) { ++t.mismatched; ++t.byCap[wantCap][4]; ++t.mism["a write the record lacks: an applied multiplier the facts never took"]; odd(wantLn, "lacks the write of " + std::to_string(want)); want = 0; } };
    for (const std::string& line : lines) {
        ++ln;
        if (line.empty()) continue;
        const pm::step::TraceParse p = pm::step::ParseTraceLine(line);
        if (p.kind == pm::step::TraceLine::Header) { lacks(); havePrev = false; busy = 0; swapAge = -1; continue; }
        if (p.kind == pm::step::TraceLine::Reject) { ++t.rejected; ++t.missing["row rejected: " + p.reject]; havePrev = false; busy = -1; continue; }
        const std::string raw = !line.empty() && line.back() == '\r' ? line.substr(0, line.size() - 1) : line;   // text-mode CRLF
        if (const std::string w = Rewrite(p.row); w != raw + "\n") {
            odd(ln, "identity: wrote " + w.substr(0, w.size() - 1));
            if (++t.identityFail <= 2 && !t.quiet) std::printf("identity: read  %s\n          wrote %s", raw.c_str(), w.c_str());
        }
        if (want && p.row.w.mult == want) want = 0;
        if (const pm::step::TraceRec& x = p.row.rec; x.has && x.ev != "win") {
            if (x.ev == "plan" && x.hasDec && x.decN > 15 && p.row.action.find("apply") != std::string::npos) want = x.dec[15] >= 1 && uint32_t(x.dec[15]) != p.row.w.mult ? uint32_t(x.dec[15]) : 0, wantCap = (x.flags & pm::kRecCapture2) != 0, wantLn = ln, wantMs = p.row.w.nowMs;
            t.plans += x.ev == "plan"; continue;
        }   // S2b: a 1 s Auto tick (R45: and Stop's end mark) is no window: not `prev`, the chain goes on
        ++t.rows;
        const Verdict v = Classify(p.row, havePrev ? &prev : nullptr, graceAbove, &busy); int* const c = t.byCap[(p.row.rec.flags & pm::kRecCapture2) != 0]; ++c[0];
        t.leftRec += Recorded(p.row) == Cls::LeftOut; t.leftRep += v.cls == Cls::LeftOut; t.gateRows += p.row.rec.hasGate;
        if (v.cls == Cls::Undetermined) { ++t.undetermined; ++c[3]; ++t.missing[v.missing]; }
        else if (v.cls == Recorded(p.row)) ++t.matched, ++c[1];
        else { ++t.mismatched; ++c[2]; ++t.mism[p.row.action + " / " + p.row.why.substr(0, 60)]; odd(ln, std::string("recorded ") + ClsName(Recorded(p.row)) + ", replayed " + ClsName(v.cls) + " (" + p.row.why.substr(0, 60) + ")"); }
        prev = p.row; havePrev = true; lastMs = p.row.w.nowMs; swapAge = pm::LadderSwapOpenAgeMs(p.row.swap.traceOpen, p.row.swap.msSinceStart, p.row.swap.open, p.row.rec.swapAgeMs);
    }
    lacks();
}
// green = every row read, written back as read and matched, and the seeded fault seen
int ReplayRc(const Tally& all, const Tally& fault) { return all.identityFail || all.mismatched || all.rejected || fault.matched >= all.matched ? 1 : 0; }
const char* kHeader = pm::kAdmCsvHeader;
static_assert(pm::kDecIn == pm::step::kTraceDecColumns);
// embedded rows (real lines from a recorded trace, notes-close3): a not-judged reset, a grace window left out, a judged keep
const char* kReset = "4463686.935,283.8,0,4,41.708,144.000,0,0,0,0,0,1,1,0,5,0,0.0,-1,0,-1.00,0,-1.00,0,-1.00,0.00,-1.00,-1.00,0,0,-1,0,0,0,0,-1,-1,-1,0,0,0,2,0,0,0,1.0,0,-1,no,reset,\"not judged: admission off, single multiplier, reloading or not active (history reset)\",0";
const char* kGrace = "4463945.220,258.3,0,5,41.708,144.000,1,0,0,0,0,1,1,0,7,0,0.0,1,0,10.31,1,-1.00,0,2.20,0.00,-1.00,38.37,0,0,0,0,0,1,0,-1,-1,-1,1,0,0,7,0,0,0,1.0,0,-1,no,left out,\"grace window, left out (not severe)\",3";
const char* kKeep = "4465972.544,258.5,0,5,41.708,144.000,25,0,0,0,0,1,1,31,31,0,0.0,1,0,11.68,49,-1.00,0,2.20,0.00,11.68,38.37,1,0,0,0,0,1,0,-1,-1,-1,1,0,0,0,1,0,1,1.0,0,0,transition,keep,\"history pushed, keep\",0";
// S2a: a hand-written record line (kKeep + the tail: ev win with the whole ctl, two screen windows)
const std::string kRec = std::string(kKeep) + ",win,269,12.5,1,0,3,1,4294967552,0,1,0,3,1,250.0,0,1,-1.0,0,0,0.0,2,1,0,0,0,0.0,0,0.0,0,0,1250.0,-1.0,500.0,4,1,0,2,31/31/0/11;30/31/1/9";
}  // namespace

LOGIC_MODULE(step)
{
    using pm::step::TraceLine;
    CHECK(pm::step::ParseTraceLine(kHeader).kind == TraceLine::Header);
    for (const std::string l : { kReset, kGrace, kKeep, kRec.c_str() }) {   // identity: parse -> the filter's writer -> the same bytes
        const auto p = pm::step::ParseTraceLine(l);
        CHECK(p.kind == TraceLine::Row && p.row.rec.has == (l == kRec));
        CHECK_EQ(Rewrite(p.row), std::string(l) + "\n");
    }
    // seeded malformed rows: each rejected with a reason
    std::string bad = kKeep; bad.replace(bad.find(",25,"), 4, ",2x,");
    for (const std::string& l : { bad, std::string(kKeep).substr(0, std::string(kKeep).find(",\"")) + ",\"x\"", std::string("1,2,\"x\",0"), kRec + ";1/1/1/1" }) {
        const auto p = pm::step::ParseTraceLine(l);
        CHECK(p.kind == TraceLine::Reject && !p.reject.empty());
    }
    // known answer: grace (entry grace 2 from the reset row) left out; the reset row undetermined (mode flags unrecorded); keep judged
    // S2b: a plan row (the 1 s Auto tick, through the filter's own writer as AutoLoop writes it) between them changes nothing
    pm::AutoTag tag; tag(pm::kActLatchSet); tag(pm::kActApply, "over \"budget\""); tag.dec[4] = 23.976;   // S2a-2: tags + Decide's inputs
    pm::AdmRec pr; pr.ev = "plan"; pr.flags = pm::kRecAdmOn | pm::kRecActive | pm::kRecRunning; pr.dec = tag.dec; char pb[2048];
    const std::string plan(pb, size_t(pm::AdmCsvLine(pb, sizeof pb, pm::AdmCsvRow{}, tag.Action().c_str(), tag.why.c_str(), &pr)) - 1);
    const auto pp = pm::step::ParseTraceLine(plan);
    CHECK(pp.row.action == "apply|latch set" && pp.row.why == "over 'budget'" && pp.row.rec.hasDec && pp.row.rec.dec[4] == 23.976 && pp.row.rec.dec[0] == -1);
    // F26: the real kGrace (after-grace 7) follows kReset (after 2): its grace was posted between the two lines, so its entry is unknown;
    // kGrace1 = the same window with after-grace 1 (entered with the reset row's 2) is the known answer
    std::string kGrace1 = kGrace; kGrace1.replace(kGrace1.find(",0,0,7,0,0,0,1.0,"), 17, ",0,0,1,0,0,0,1.0,");
    Tally t, gt; Replay({ kHeader, kReset, plan, kGrace1 }, t); Replay({ kHeader, kReset, kGrace }, gt);
    CHECK_EQ(t.rows, 2); CHECK_EQ(t.plans, 1); CHECK_EQ(t.matched, 1); CHECK_EQ(t.undetermined, 1); CHECK_EQ(t.identityFail, 0); CHECK_EQ(t.rejected, 0);
    CHECK(gt.undetermined == 2 && gt.missing["entry grace (set between windows, not in an old line)"] == 1);
    // a plan row from before out_graph (16 decision values) reads as 16 and is written back as 16; 15 is no row
    const std::string plan16 = plan.substr(0, plan.rfind(',')), plan15 = plan16.substr(0, plan16.rfind(','));
    const auto p16 = pm::step::ParseTraceLine(plan16);
    CHECK(p16.kind == TraceLine::Row && p16.row.rec.decN == 16 && pp.row.rec.decN == 17 && Rewrite(p16.row) == plan16 + "\n" && Rewrite(pp.row) == plan + "\n");
    CHECK(pm::step::ParseTraceLine(plan15).kind == TraceLine::Reject);
    // the tool's rc: green on these rows with the fault seen; a planted mismatch (the grace window recorded as kept) and a rejected row end 1
    std::string kept = kGrace1; kept.replace(kept.find("left out,"), 8, "keep");
    Tally t16, seen, tm, tr; seen.matched = -1;   // seen = a fault's tally that matched fewer rows
    Replay({ kHeader, kReset, plan16, kGrace }, t16); Replay({ kHeader, kReset, kept }, tm); Replay({ kHeader, kReset, plan15, kGrace }, tr);
    CHECK_EQ(t16.identityFail, 0); CHECK_EQ(t16.plans, 1); CHECK_EQ(ReplayRc(t, seen), 0); CHECK_EQ(ReplayRc(t, t), 1);
    CHECK_EQ(tm.mismatched, 1); CHECK_EQ(ReplayRc(tm, seen), 1); CHECK_EQ(tr.rejected, 1); CHECK_EQ(ReplayRc(tr, seen), 1);
    // R35: an apply to 2 whose multiplier the facts never take (the writer's call missing) is mismatched; a row at 2 after it carries the write
    tag.dec[15] = 2; pm::AdmCsvRow r4, r2; r4.mult = 4; r2.mult = 2;
    const auto rec = [&](const pm::AdmCsvRow& r, const char* a) { char b[2048]; return std::string(b, size_t(pm::AdmCsvLine(b, sizeof b, r, a, "", &pr)) - 1); };
    Tally lack, took; Replay({ kHeader, rec(r4, "apply"), kReset }, lack); Replay({ kHeader, rec(r4, "apply"), rec(r2, "hold") }, took);
    CHECK_EQ(lack.mismatched, 1); CHECK_EQ(took.mismatched, 0); CHECK_EQ(took.identityFail, 0);
    // S2d: each row and lack counts in its own capture (kRecCapture2 4096: flags 269 -> 4365); the plan rows above are older
    std::string kRec2 = kRec; kRec2.replace(kRec2.find(",win,269,"), 9, ",win,4365,"); Tally cap; Replay({ kHeader, kRec, kRec2 }, cap);
    CHECK(cap.byCap[0][0] == 1 && cap.byCap[1][0] == 1 && lack.byCap[0][4] == 1 && lack.byCap[1][4] == 0);
    // seeded fault: one grace window fewer (seeded on a row entered with grace 1)
    const auto g = pm::step::ParseTraceLine(kGrace1), k = pm::step::ParseTraceLine(kKeep);
    CHECK(Classify(k.row, &k.row).cls == Cls::Judged);   // entry grace 0 (the keep row's own state before it)
    TraceRow one = k.row; one.after.grace = 1;
    CHECK(Classify(g.row, &one).cls == Cls::LeftOut);
    CHECK(Classify(g.row, &one, 1).cls == Cls::Judged);
    // R22: the replay runs the tick's one entry path, the facts gate included: the same record with the gate's flag (1024) is left out
    std::string moved = kRec; moved.replace(moved.find(",win,269,"), 9, ",win,1293,");
    moved.replace(moved.find("keep,\"history pushed, keep\""), 27, "left out,\"skipped: the graph's facts moved since this tick's top (this window is lost)\"");
    moved += ",257/257";   // R26: the gate's words (a scope open at the tick top): the replay's own compare leaves it out; written back in place
    CHECK(Classify(pm::step::ParseTraceLine(moved).row, nullptr).cls == Cls::LeftOut && Rewrite(pm::step::ParseTraceLine(moved).row) == moved + "\n");
    // R26: the flag is a cross-check only: words that say moved without the flag, or the flag on words that say not moved, contradict
    CHECK(Classify(pm::step::ParseTraceLine(kRec + ",257/257").row, nullptr).cls == Cls::Contradicts);
    CHECK(Classify(pm::step::ParseTraceLine(kRec).row, nullptr).cls == Cls::Judged && Classify(pm::step::ParseTraceLine(kRec + ",-1/-1").row, nullptr).cls == Cls::Judged);   // S2b: entry grace 0 needs no previous row; no gate words or -1/-1 (not reached): not moved
    CHECK(Classify(pm::step::ParseTraceLine(moved.substr(0, moved.rfind(',')) + ",256/256").row, nullptr).cls == Cls::Contradicts);
    // F36 (critic of F26): a step-down's own grace (graceDown) is no unknown entry: a not-severe step-down in a grace window is mismatched on an
    // old line and on a capture-0 record; the seeded fault leaves a record entered with grace 0 judged; a busy run is unknown only across a gap
    // of 2+ windows; an apply open at the end is in flight only while its swap is younger than the swap hold; capture 2 keeps its grace rise
    const auto sub = [](std::string s, const std::string& a, const std::string& b) { s.replace(s.find(a), a.size(), b); return s; };
    const std::string down = sub(kGrace, ",0,0,7,0,0,0,1.0,0,-1,no,left out,\"grace window, left out (not severe)\"", ",0,0,2,0,0,0,1.0,0,-1,no,down,\"stepped down\"");
    const std::string keep = ",1,0,0,0,1,0,1,1.0,0,0,transition,keep,\"history pushed, keep\"", busy = sub(sub(kRec, ",win,269,12.5,1,", ",win,269,12.5,0,"), "keep,\"history pushed, keep\"", "left out,\"skipped: the core lock was busy (this window is lost)\"");
    const auto at = [&](double ms) { return sub(busy, "4465972.544,", std::format("{:.3f},", 4465972.544 + ms)); };
    const std::string open = sub(kRec, ",38.37,1,0,0,0,0,1,0,-1,-1,-1,", ",38.37,1,0,0,1,0,1,1,4000,-1,-1,");
    Tally od, cd, fz, bz, bg, hung, young, nf;
    Replay({ kHeader, kReset, kGrace1, down }, od); Replay({ kHeader, sub(sub(kRec, ",win,269,12.5,1,0,", ",win,269,12.5,1,1,"), keep, ",1,0,0,2,1,0,1,1.0,0,0,transition,down,\"stepped down\"") }, cd);
    Replay({ kHeader, kRec }, fz, 1); Replay({ kHeader, at(0), at(258.5), at(517) }, bz); Replay({ kHeader, at(0), at(258.5), at(775.5) }, bg);
    Replay({ kHeader, rec(r4, "apply"), open }, hung); Replay({ kHeader, rec(r4, "apply"), sub(open, ",1,1,4000,", ",1,1,100,") }, young);
    Replay({ kHeader, sub(kRec2, keep, ",1,0,0,5,1,0,1,1.0,0,0,transition,keep,\"history pushed, keep\"") }, nf);
    CHECK_EQ(od.mismatched, 1);
    CHECK_EQ(cd.mismatched, 1);
    CHECK(fz.matched == 1 && fz.undetermined == 0);
    CHECK_EQ(bz.mismatched, 1);
    CHECK(bg.missing["busy run (chain start or a gap of unwritten windows)"] == 1);
    CHECK_EQ(hung.byCap[0][4], 1);
    CHECK(young.byCap[0][4] == 0 && young.missing["apply in flight at the end (swap open)"] == 1);
    CHECK(nf.matched == 1 && nf.undetermined == 0);
}

// State -> Running: one row per fact's rule. Running = method, quality, multiplier, rung 2, cost code, floor, NR size
LOGIC_MODULE(step_state)
{
    using Out = std::array<int, 7>;
    const uint32_t vfg = PUSHCORE_FG_VFG, pf = PUSHCORE_FG_PUSHFLOW, dg = PUSHCORE_FG_DLSSG, none = PUSHCORE_FG_NONE;
    struct Row { const char* id; bool active; uint32_t fgRun, backend, mult; bool nr, avail, latch; int ask, cap; Out want; };
    const Row rows[] = {
        { "no graph: nothing runs", false, vfg, vfg, 4, true, true, true, 5, 3, { 0, -1, 0, 0, 0, 0, -1 } },
        { "VFG, rung 2, cost code", true, vfg, vfg, 4, true, true, false, 5, 3, { 1, 2, 4, 1, 5, 0, 6 } },
        { "the latch: no rung 2, the cap is the floor", true, vfg, vfg, 4, false, true, true, 0, 3, { 1, 2, 4, 0, 0, 3, -1 } },
        { "PushFlow's own tier", true, pf, pf, 2, false, false, false, 0, 0, { 3, 1, 2, 0, 0, 0, -1 } },
        { "DLSS-G FG Lite", true, dg, dg, 3, false, false, false, 0, 0, { 2, pm::kDlssgLiteQ, 3, 0, 0, 0, -1 } },
        { "nothing generates: no tier, NR stays", true, none, vfg, 4, true, true, false, 0, 0, { 0, -1, 0, 0, 0, 0, 6 } },
        { "multiplier 1: no method", true, vfg, vfg, 1, false, false, false, 0, 0, { 0, 2, 1, 0, 0, 0, -1 } } };
    const auto flat = [](const pm::Running& r) { return Out{ r.fgRunningMethod, r.fgRunningQ, r.fgRunningMult, int(r.rung2Loaded), r.ladderUpCap, r.countFloor, r.nrRunningSize }; };
    for (const Row& w : rows) {
        PushCoreSettings a{}; a.multiplier = w.mult; a.fgBackend = w.backend; a.vfgQuality = 2; a.fgTier = 1; a.fgLite = 1; a.nr = w.nr; a.nrSize = 6;
        const pm::Running r = pm::step::State{ w.active, w.fgRun, a, w.avail, w.latch, w.ask, w.cap }.running();
        Out lift = w.want; lift[3] = lift[5] = 0;   // the half's lift: neither rung 2 nor the floor
        if (flat(r) != w.want || flat(pm::step::LiftTrial(r)) != lift) std::printf("  step state: %s\n", w.id);
        CHECK(flat(r) == w.want && flat(pm::step::LiftTrial(r)) == lift);
    }
}

// The moves as data (a05 to a07). A row = a hand ladder row of routes/dshow/tools/auto_test.cpp: its start ctl, its chain of calls and the
// fields its check asserts, with the hand row's own numbers. The calls go through the pure moves and a store that holds:
//   D fast half cost [k=graph k] [b backstop] [r cost release] [o a swap is open] = LadderCtlDown -> PlanDown
//   U fast half cost [nofit] [nocut] [good=clean windows] [full=share of the budget] [ran=ms since it went, on time before that] [o] = a landed code's way back
//     (LadderCostLower), the count's (LadderCtlFlushUp) -> PlanUp, its clean count and clocks open, at a cut
//   B level = LadderCtlBackstopTo, F [nofit] = LadderCtlFlushUp -> PlanFlush (nofit: without the cap the plan does not fit);  T mult ms signal [xN] [retry base] = LadderCtlTick
//   (signal letters: o swap opened, s same graph, l landed, h held, w a failed swap's retry wait, - none);  S field=value.. = a field the hand row sets;
//   N epoch = LadderCtlReseed(LadderCtlNewGraph(), LadderCostMemOf(ctl, {}, epoch)).  want: field=value, field!=value, field<value,
//   kind=<Move>, moved=1/0 (the last call changed the position). A raw RungAvail{fast, half, cost} is halfPub = half at graph k 8.
// The rows' names are the hand checks' titles they replaced. The same moves around Auto's answer, a new graph and the cost memory, and the
// predicates beside them, are tests/contract/step_cost.cpp's.
namespace {
struct Fld { const char* name; double (*get)(const pm::LadderCtl&); void (*set)(pm::LadderCtl&, double); };
#define FLD(n, m) { #n, [](const pm::LadderCtl& c) { return double(c.m); }, [](pm::LadderCtl& c, double v) { c.m = decltype(c.m)(v); } }
const Fld kFld[] = { FLD(level, pos.level), FLD(rung2On, pos.rung2On), FLD(halfOn, pos.halfOn), FLD(cap, cap), FLD(pending, pending), FLD(pendingMs, pendingMs),
    FLD(halfDead, halfDead), FLD(liftedCap, liftedCap), FLD(costPending, costPending), FLD(costPendingMs, costPendingMs), FLD(costAsk, costAsk), FLD(costTaken, costTaken),
    FLD(costDead, costDead), FLD(costHeld, costHeld), FLD(costWithdrawn, costWithdrawn), FLD(lowerDead, lowerDead), FLD(lowerFails, lowerFails), FLD(deadFails, deadFails),
    FLD(deadRetryMs, deadRetryMs) };
#undef FLD
const char* const kMoveName[] = { "None", "Held", "Withdrawn", "CostAsk", "Rung2", "Down", "Rung2Up", "AskLowered", "CountUp", "RateRung2", "RateDown", "FlushUp", "GiveUp", "HalfLanded", "CostLanded", "Rung2Lost" };
struct MoveRow { const char* id, *start, *ops, *want; };
bool RunMoveRow(const MoveRow& w)
{
    using namespace pm::step;
    Rungs r; Evidence e; Pace p; Move kind = Move::None; pm::LadderPos before; bool ok = true;
    const auto field = [&](const std::string& t, bool set) {
        const size_t at = t.find_first_of("=!<"), val = t.find_first_of("=<");
        if (at == std::string::npos) { ok = false; return; }
        const std::string name = t.substr(0, at); const double v = std::atof(t.c_str() + val + 1); double got = 0; bool found = false;
        if (!set && name == "kind") { ok = ok && t.substr(val + 1) == kMoveName[int(kind)]; return; }
        if (!set && name == "moved") { got = !(r.ctl.pos == before); found = true; }
        for (const Fld& f : kFld) if (name == f.name) { found = true; if (set) f.set(r.ctl, v); else got = f.get(r.ctl); }
        ok = ok && found && (set || (t[at] == '!' ? got != v : t[at] == '<' ? got < v : got == v));
    };
    const auto fields = [&](std::istringstream& in, bool set) { for (std::string t; in >> t;) field(t, set); };
    std::istringstream start(w.start), ops(w.ops), want(w.want); fields(start, true);
    for (std::string op; std::getline(ops, op, ';');) {
        std::istringstream in(op); std::string o; in >> o;
        if (o == "S") { fields(in, true); continue; }
        if (o == "N") { uint32_t ep = 0; in >> ep; r.ctl = pm::LadderCtlReseed(pm::LadderCtlNewGraph(), pm::LadderCostMemOf(r.ctl, {}, ep)); continue; }
        if (o == "T") {
            int mult = 0, n = 1; double ms = 0, base = pm::kCostLowerRetryMs; std::string sig;
            in >> mult >> ms >> sig;
            for (std::string x; in >> x;) { if (x[0] == 'x') n = std::atoi(x.c_str() + 1); else base = std::atof(x.c_str()); }
            const auto has = [&](char c) { return sig.find(c) != std::string::npos; };
            for (int i = 0; i < n; ++i) r.ctl = pm::LadderCtlTick(r.ctl, VisWalk(), mult, ms, { has('o'), has('s'), has('l'), has('h'), has('w') }, base);
            continue;
        }
        before = r.ctl.pos;
        MoveFacts f{ VisWalk() }; f.q = 1000000000; f.freq = 1000.0; f.level = r.ctl.pos.level; f.rung2On = r.ctl.pos.rung2On; f.halfFor = f.graphK = 8; f.liftFits = f.fullFits = true;
        Plan m;
        if (o == "D" || o == "U") {
            bool back = false, rel = false; if (o == "U") e.good = 100000;
            in >> f.fast >> f.halfPub >> f.costNext;
            for (std::string x; in >> x;) {
                if (x == "b") back = true; else if (x == "r") rel = true; else if (x == "o") f.anySwapOpen = true;
                else if (x == "nofit") f.liftFits = false; else if (x == "nocut") f.cut = false; else if (x.rfind("good=", 0) == 0) e.good = std::atoi(x.c_str() + 5);
                else if (x.rfind("full=", 0) == 0) f.budget = 10, f.predictedFull = 10 * std::atof(x.c_str() + 5), f.fullFits = f.predictedFull <= f.budget; else if (x.rfind("ran=", 0) == 0) p.bar.Ran(kParams.countSpareMs), p.bar.Gone(double(f.q) - std::atof(x.c_str() + 4));
                else if (x.rfind("k=", 0) == 0) f.halfFor = f.graphK = std::atoi(x.c_str() + 2); else ok = false;
            }
            m = o == "D" ? PlanDown(e, r, f, back, rel) : PlanUp(e, p, r, f);
        }
        else if (o == "B") { int to = 0; in >> to; f.rateChanged = true; f.budget = 10.0; f.predictedFull = 100.0; f.reducedPredicted = to == 1 ? 5.0 : 50.0; m = PlanFlush(e, p, r, f); }
        else if (o == "F") { std::string x; in >> x; f.liftFits = x != "nofit"; m = PlanFlush(e, p, r, f); }
        else ok = false;
        kind = m.kind;
        if (kind != Move::None && kind != Move::Held) r.ctl = m.ctl;   // the store holds
    }
    fields(want, false);
    return ok;
}
}  // namespace
LOGIC_MODULE(step_move)
{
    const MoveRow rows[] = {
        { "P667 order: fast model first", "", "D 1 4 0", "rung2On=1 halfOn=0 cap=0 kind=Rung2" },
        { "P667 order: the half second, landed at 4x", "", "D 1 4 0;D 1 4 0;T 4 250 -", "halfOn=1 rung2On=0 cap=4 pending=0" },
        { "P667 order: 2X third keeps the cap", "", "D 1 4 0;D 1 4 0;T 4 250 -;D 1 4 0 k=4", "level=1 cap=4 kind=Down" },
        { "P667 order: no fast model, the half first", "", "D 0 4 0;T 4 250 -", "halfOn=1 cap=4 pending=0" },
        { "P667 order / never: no half, 2X second", "", "D 1 0 0;D 1 0 0", "level=1 halfOn=0 cap=0" },
        { "P667 flush: a held cap survives the backstop", "", "D 0 4 0;T 4 250 -;B 1", "level=1 cap=4 kind=RateDown" },
        { "P667 flush: the flush lands on the half with the cap", "", "D 0 4 0;T 4 250 -;B 1;F nofit", "halfOn=1 cap=4 kind=FlushUp" },
        { "P667 flush: no cap, full groups", "", "D 0 4 0;T 4 250 -;B 1;S cap=0;F", "halfOn=0 level=0 cap=0" },
        { "P667 lift window: a break lifts the half's cap where the plan without it fits", "", "D 0 4 0;T 4 250 -;F", "cap=0 liftedCap=4 halfOn=0 kind=FlushUp" },
        { "P667 lift window: the lift landed", "", "D 0 4 0;T 4 250 -;F;T 8 250 -", "liftedCap=0" },
        { "P673 no fast: the first step asks the cheaper graph", "", "D 0 4 3", "costPending=1 costAsk=3 level=0 rung2On=0 halfOn=0 cap=0 pending=0 kind=CostAsk" },
        { "P673 no fast: cost 0, the half", "", "D 0 4 0", "halfOn=1 cap=4" },
        { "a15 S8b: the half with a code published, no fast -> 2X, no ask (cost unreachable off full)", "halfOn=1 cap=4", "D 0 4 2", "kind=Down level=1 costPending=0" },
        { "a15 S8b: 2X with a code published -> none, no ask", "level=1", "D 0 0 2", "kind=Down level=2 costPending=0" },
        { "P673 fast: rung 2 first", "", "D 1 4 3", "rung2On=1 costPending=0" },
        { "P673 fast: then the cost ask, rung 2 kept", "", "D 1 4 3;D 1 4 3", "costPending=1 rung2On=1 halfOn=0" },
        { "P673 fast: landed", "", "D 1 4 3;D 1 4 3;T 8 250 l", "costPending=0 costTaken!=0 level=0 rung2On=1 halfOn=0" },
        { "P673 fast: then the half", "", "D 1 4 3;D 1 4 3;T 8 250 l;D 1 4 3", "halfOn=1 cap=4 pending=1 costPending=0" },
        { "P673 fast: not taken, asks again", "", "D 1 4 3;D 1 4 3;T 8 250 l;S costTaken=0;D 1 4 3", "costPending=1 halfOn=0" },
        { "P673 pinned: rung 2", "", "D 1 4 0", "rung2On=1" },
        { "P673 pinned: then the half", "", "D 1 4 0;D 1 4 0", "halfOn=1 cap=4 costPending=0" },
        { "P673 pinned: cost published, the cost ask at step 2", "", "D 1 4 0;D 1 4 3", "costPending=1 halfOn=0" },
        { "P673 pending: holds at full", "", "D 0 4 3;D 0 4 3", "level=0 rung2On=0 halfOn=0 costPending=1 cap=0 kind=Held" },
        { "P673 pending: holds on rung 2", "", "D 1 4 3;D 1 4 3;D 1 4 3", "level=0 rung2On=1 halfOn=0 cap=0 kind=Held" },
        { "P673 pending: holds at 2X", "", "D 0 4 3;S level=1;D 0 4 3", "level=1 rung2On=0 halfOn=0" },
        { "P498 f: the backstop takes 2X at once, with the fast model and a cheaper code free", "", "D 1 4 3 b", "level=1 rung2On=0 halfOn=0 costPending=0 kind=Down" },
        { "P673 pending: the backstop steps", "", "D 1 4 3;D 1 4 3;D 1 4 3 b;T 8 250 -", "level=1 rung2On=0 costPending=1 costPendingMs=250" },
        { "P673 pending: the rate change steps to 2X", "", "D 1 4 3;D 1 4 3;B 1;T 8 250 -", "level=1 rung2On=0 costPending=1 costPendingMs=250" },
        { "P673 pending: the rate change steps to none", "", "D 0 4 3;B 2;T 8 250 -", "level=2 rung2On=0 costPending=1 costPendingMs=250" },
        { "P673 pending: not pending, the half", "", "D 1 4 3;D 1 4 3;S costPending=0 costTaken=3;D 1 4 3", "halfOn=1" },
        { "P673 give-up: 9.75 s still pending", "", "D 0 4 3;T 8 250 - x39", "costPending=1 costDead=0" },
        { "P673 give-up: 9.75 s holds the step", "", "D 0 4 3;T 8 250 - x39;D 0 4 3", "level=0 rung2On=0 halfOn=0" },
        { "P673 give-up: 10 s dead", "", "D 0 4 3;T 8 250 - x40", "costDead=1 costPending=0" },
        { "P673 give-up: the half next", "", "D 0 4 3;T 8 250 - x40;D 0 4 3", "halfOn=1 cap=4" },
        { "P673 give-up: an opened swap waits past 10 s", "", "D 0 4 3;T 8 250 - x39;T 8 250 o", "costPending=1" },
        { "P673 give-up: an opened swap gives up at 30 s", "", "D 0 4 3;T 8 250 - x39;T 8 250 o x81", "costPending=0 costDead=1" },
        { "P673 give-up: the same graph at once", "", "D 0 4 3;T 8 250 s", "costDead=1" },
        { "P673 give-up: after a backstop, level and cap kept", "", "D 0 4 3;D 0 4 3 b;S cap=4 pending=0;T 8 250 s", "costDead=1 level=1 cap=4" },
        { "P673 give-up: landed after a backstop", "", "D 0 4 3;D 0 4 3 b;S cap=4 pending=0;T 8 250 l", "costTaken!=0 level=1 cap=4" },
        { "P673 give-up: both timers independent", "", "D 0 4 3;D 0 4 3 b;S cap=4 level=0 rung2On=0 halfOn=1 pending=1 pendingMs=1000;T 8 250 s", "costDead=1 pending=1 pendingMs=1250 cap=4 halfDead=0" },
        { "P676 several steps: a tighter code asks again", "costTaken=2", "D 0 4 3", "costPending=1 costAsk=3 halfOn=0" },
        { "P676 several steps: the same code, the half", "costTaken=2", "D 0 4 2", "costPending=0 halfOn=1" },
        { "DR-L2 NR Performance: past deband with code 6 published, the walk asks nr.size", "costTaken=5", "D 0 4 6", "costPending=1 costAsk=6 halfOn=0 kind=CostAsk" },
        { "P676 ask after the pending: landed keeps the cap", "", "D 0 4 3;T 8 250 l", "costTaken=3 costAsk=3 costPending=0" },
        { "P676 ask after the pending: a give-up withdraws it", "", "D 0 4 3;T 8 250 s", "costDead=1 costAsk=0" },
        { "P676 ask after the pending: a later give-up keeps the landed code", "costTaken=2 costAsk=2", "D 0 4 3;T 8 250 s", "costDead=1 costAsk=2 costTaken=2" },
        { "P721 T2: no up-step while the cost step is pending", "level=1 costPending=1 costAsk=4", "F", "level=1 rung2On=0 halfOn=0 cap=0 pending=0 kind=None" },
        { "P721 T2: nothing pending, the break's way up moves", "level=1 costAsk=4", "F", "moved=1 kind=FlushUp" },
        { "P681 delivery: the published code is asked", "", "D 0 0 3", "costPending=1 costAsk=3 level=0 rung2On=0 halfOn=0" },
        { "P681 delivery: cost 0, no ask; with neither rung 2X (P591)", "", "D 0 0 0", "costPending=0 level=1" },
        { "P764: a failed lowering survives the new graph as lowering dead", "costAsk=3 costTaken=3", "U 0 0 0;T 2 10000 -;N 30", "lowerDead=1 costDead=0" },
        { "P764: a later overload still asks a cheaper code first", "costAsk=3 costTaken=3", "U 0 0 0;T 2 10000 -;N 30;D 0 4 4", "costPending=1 costAsk=4 costTaken<4 moved=0" },
        { "P764: a dead cost rung takes the next rung", "costAsk=3 costTaken=3", "U 0 0 0;T 2 10000 -;N 30;S costDead=1;D 0 4 4", "costPending=0 moved=1" },
        { "P773: after the give-up the republished code is asked first", "costAsk=3 costTaken=3", "U 0 0 0;T 2 10000 -;D 0 4 4", "costPending=1 costAsk=4 moved=0" },
        { "P773: the stale code takes a frame-rate rung", "costAsk=3 costTaken=3", "U 0 0 0;T 2 10000 -;D 0 4 3", "costPending=0 moved=1" },
        { "P787: a down ask", "costAsk=3 costTaken=3", "D 0 4 4", "costPending=1 costAsk=4" },
        { "P787: a down ask's same graph gives up", "costAsk=3 costTaken=3", "D 0 4 4;T 2 250 s", "costDead=1 costAsk=3" },
        { "P795: a down ask's held same graph gives up", "costAsk=3 costTaken=3", "D 0 4 4;T 2 250 sh", "costDead=1 costPending=0 costAsk=3 costHeld=0" },
        { "P795: a held lowering waits", "costAsk=3 costTaken=3", "U 0 0 0;T 2 250 sh x80", "costPending=1 costHeld=1 costPendingMs=0 costAsk=2 costTaken=3 lowerDead=0 lowerFails=0 costDead=0" },
        { "P795: a bad window while held withdraws it", "costAsk=3 costTaken=3", "U 0 0 0;T 2 250 sh x80;D 0 4 4", "costPending=0 costAsk=3 costTaken=3 costWithdrawn=1 moved=0 lowerFails=0 lowerDead=0 kind=Withdrawn" },
        { "P795: the next bad window asks code 4", "costAsk=3 costTaken=3", "U 0 0 0;T 2 250 sh x80;D 0 4 4;D 0 4 4", "costPending=1 costAsk=4 level=0 rung2On=0 halfOn=0 kind=CostAsk" },
        { "P795: off full the backstop steps", "costAsk=3 costTaken=3", "U 0 0 0;T 2 250 sh x80;D 0 0 0 b", "level!=0" },
        { "P795: off full the tick withdraws", "costAsk=3 costTaken=3", "U 0 0 0;T 2 250 sh x80;D 0 0 0 b;T 2 250 sh", "costPending=0 costAsk=3 costWithdrawn=1 lowerFails=0" },
        { "P787 b: a down ask times out", "costAsk=2 costTaken=2", "D 0 4 3;T 2 10000 -", "costDead=1 deadFails=1 deadRetryMs=30000 costAsk=2" },
        { "P733 stuck swap: no cost code while the swap is open", "", "D 0 0 3 o", "costPending=0 moved=1" },
        { "P733 stuck swap: a pending ask holds", "costAsk=4 costPending=1 costPendingMs=500", "D 0 0 0", "moved=0 costPending=1" },
        { "P733 stuck swap: the backstop steps", "costAsk=4 costPending=1 costPendingMs=500", "D 0 0 0 b", "moved=1" },
        { "P738: a severe window releases the hold", "costAsk=4 costPending=1 costPendingMs=500", "D 0 0 3 o r", "moved=1 costPending=1 costAsk=4" },
        { "P738: an ordinary window holds", "costAsk=4 costPending=1 costPendingMs=500", "D 0 0 3 o", "moved=0" },
        { "P738: a pending half holds even released", "costAsk=4 costPending=1 costPendingMs=500 pending=1", "D 0 0 3 o r", "moved=0" },
        { "P624 W7 / P629 B: rung 2 stays on while the half is pending", "rung2On=1", "D 1 4 0", "pending=1 cap=4 rung2On=1 halfOn=1" },
        { "P624 W4: a new graph clears the landed half, its cap and the pending state", "", "D 0 4 0;T 4 250 -;N 1", "cap=0 halfOn=0 level=0 pending=0 halfDead=0" },
        { "P624 W7: the landing ends rung 2", "rung2On=1", "D 1 4 0;T 4 250 -", "halfOn=1 rung2On=0" },
        { "P629 B: a backstop during a pending half clears the cap", "rung2On=1", "D 1 4 0;D 1 4 0 b", "cap=0 pending=0 level=1" },
        { "P630 1: the rate change during a pending half clears the cap", "rung2On=1", "D 1 4 0;B 2", "level=2 cap=0 pending=0" },
        { "P630 1: a landed half keeps its cap at 2X", "halfOn=1 cap=4", "B 1", "level=1 cap=4" },
        { "P630 2: the flush up with a held cap lands on the half", "level=1 cap=4", "F nofit", "halfOn=1 cap=4" },
        { "P630 2: the flush up with no cap lands on full", "level=2", "F", "level=0 rung2On=0 halfOn=0 cap=0" },
        // the user, 12-12: frames give way before the anime upscaler (Prefer visuals; code 7, behind the frames); 12-05: every change of the rate is seen
        { "a8.order.walk: every picture step in front taken: the count goes, the anime upscaler is not asked", "costTaken=6", "D 0 0 7", "level=1 costPending=0 kind=Down" },
        { "a8.order.walk: then the last made pictures", "costTaken=6", "D 0 0 7;D 0 0 7", "level=2 costPending=0 kind=Down" },
        { "a8.order.walk: only then the anime upscaler", "costTaken=6", "D 0 0 7;D 0 0 7;D 0 0 7", "level=2 costPending=1 costAsk=7 kind=CostAsk" },
        { "a8.order.walk: nothing left: held", "level=2 costTaken=7", "D 0 0 0", "level=2 costPending=0 kind=Held" },
        { "a8.order.walk: back: the frames wait while the upscaler is out", "level=2 costTaken=7 costAsk=7", "F", "level=2 kind=None" },
        { "a8.order.walk: back: the anime upscaler first", "level=2 costTaken=7 costAsk=7", "U 0 0 0", "level=2 costPending=1 costAsk=6 kind=AskLowered" },
        { "a8.order.walk: back: then the frames at a break", "level=2 costTaken=6 costAsk=6", "F", "level=0 kind=FlushUp" },
        { "S6b: inside a failed swap's retry wait the pending half neither counts, gives up (10 s) nor lands (applied = cap); rung 2 stays", "rung2On=1", "D 1 4 0;T 8 250 w x40;T 4 250 w", "pending=1 pendingMs=0 halfDead=0 cap=4 rung2On=1" },
        { "S6b: after the wait the half's clock runs from 0 (2.75 s: still pending)", "rung2On=1", "D 1 4 0;T 8 250 w x40;T 8 250 - x11", "pending=1 pendingMs=2750 halfDead=0" },
    };
    for (const MoveRow& w : rows) {
        const bool ok = RunMoveRow(w);
        if (!ok) std::printf("  step move: %s\n", w.id);
        CHECK(ok);
    }
    // the count's way back while the film plays (PlanUp), on a graph of 8x with its half at 4x: the level, the cap (the half is on), what the U op is told, the move
    const struct { int level, cap; const char* told; pm::step::Move want; const char* id; } ups[] = {
        { 1, 0, "", pm::step::Move::None, "a long clean run raises no count whose cost nobody knows" },
        { 1, 0, "full=0.99", pm::step::Move::CountUp, "measured, inside the budget: full groups" },
        { 1, 0, "full=1.01", pm::step::Move::None, "measured, over it" },
        { 2, 0, "ran=61000", pm::step::Move::CountUp, "with no made picture nothing is measured: a film that had been on time gets its try after a minute" },
        { 2, 0, "ran=59000", pm::step::Move::None, "... not sooner" },
        { 0, 4, "", pm::step::Move::CountUp, "the half lifts where Auto's plan without it fits" },
        { 0, 4, "nofit", pm::step::Move::None, "... and stays where it does not" },
        { 1, 0, "full=0.5 good=79", pm::step::Move::None, "twenty seconds, not less" },
        { 1, 0, "full=0.5 good=80", pm::step::Move::CountUp, "at a cut" },
        { 1, 0, "full=0.5 good=159 nocut", pm::step::Move::None, "without a cut not yet" },
        { 1, 0, "full=0.5 good=160 nocut", pm::step::Move::CountUp, "it does not wait for one for ever" },
        { 2, 0, "ran=61000 anime", pm::step::Move::AskLowered, "the anime upscaler is out: it comes first" },
        { 1, 0, "full=0.5 o", pm::step::Move::None, "beside a swap nothing" },
    };
    for (const auto& w : ups) {
        const std::string told = w.told; const size_t anime = told.find("anime"); std::string start = "level=" + std::to_string(w.level) + (w.cap ? " halfOn=1 cap=4" : ""), want = std::string("kind=") + kMoveName[int(w.want)];
        if (anime != told.npos) start += " costTaken=7 costAsk=7";
        want += w.want == pm::step::Move::CountUp ? " level=0 halfOn=0 cap=0" : " level=" + std::to_string(w.level) + " cap=" + std::to_string(w.cap);
        CHECK_MSG(RunMoveRow({ w.id, start.c_str(), ("U 0 4 0 " + told.substr(0, anime)).c_str(), want.c_str() }), "the count's way back: %s", w.id);
    }
    // the half's and the re-trip count's stateless helpers: the answer and the wanted one
    const auto halfK = [](int k) { return pm::LadderHalfMult(k, true, true, true); }; const auto pub = [](int prev, int cap, int k) { return pm::LadderHalfPublished(prev, cap, k, true, true, true); };
    const auto sent = [](pm::LadderPos p) { return pm::LadderSentWord(pm::LadderPack({ 7, p }), true); };
    Rules(lt_counts_, "step helper", {
        { "P613 L2: 8x under a delivery cap at 4, no ladder cap: no half (it would change nothing)", pm::LadderHalfAvail(4, 4, 0), 0 },
        { "P613 L2: at 8x the half is offered", pm::LadderHalfAvail(4, 8, 0), 4 }, { "P613 L2: held under the ladder cap", pm::LadderHalfAvail(4, 4, 4), 4 },
        { "P613 L3: the half of 8x", halfK(8), 4 }, { "P613 L3: the half of 4x (what a recomputed half would be)", halfK(4), 2 },
        { "P613 L3: the published half stays while the ladder cap holds (applied 4x)", pub(4, 4, 4), 4 }, { "P613 L3: with the cap off it follows k", pub(2, 0, 8), 4 },
        { "P591: no half of 2x", halfK(2), 0 }, { "P591: no half of an odd part A (7x)", halfK(7), 0 },
        { "CAD-18: part B (graph 5x, plan 4x): the plan", pm::LadderHalfFromSrc(0, 0, { 5, true, 5, false, true, 5, 4 }), 4 }, { "CAD-18: part A at 4x: 2x", pm::LadderHalfMult(4, true, true, true, 4), 2 },
        { "CAD-18: part B of an even graph (6x, plan 4x): the plan, not the half; a pinned multiplier none", pm::LadderHalfMult(6, true, true, true, 4) + 10 * pm::LadderHalfMult(5, false, true, true, 4), 4 },
        { "P591: a multiplier change that is not the ladder cap's going on or off is no ladder step", pm::LadderMultStep(8, 6, 0, 0) + pm::LadderMultStep(8, 4, 4, 4) + pm::LadderMultStep(8, 8, 0, 4) + pm::LadderMultStep(4, 6, 4, 4), 0 },
        { "P591: the half sends level 0 (a multiplier, not a level)", sent({ 0, false, true }), 0 }, { "P591: level 2 as it is", sent({ 2, false, false }), 2 },
        { "P591: no swap behind a live rung within 3 s of a retire", pm::SwapRungAllowed(true, pm::kSwapBehindLiveMs, false, 2999.0), 0 }, { "P591: 3 s after it there may be one", pm::SwapRungAllowed(true, pm::kSwapBehindLiveMs, false, 3000.0), 1 },
        { "P511: another rung-2 entry never counts", pm::Rung2RetripsAtOtherEntry(0, 1000.0), 0 }, { "P511: it keeps a count under 30 s old", pm::Rung2RetripsAtOtherEntry(2, 29999.0), 2 },
        { "P511: a count from a return 30 s ago is dropped", pm::Rung2RetripsAtOtherEntry(2, 30000.0), 0 }, { "P511: never returned: dropped", pm::Rung2RetripsAtOtherEntry(3, -1.0), 0 }, { "P511: the count's top stays", pm::Rung2RetripsAtOtherEntry(pm::kRung2RetripsCap, 10.0), pm::kRung2RetripsCap },
    }, __FILE__, __LINE__);
    // a05: what other threads post to the tick (f<n> a grace at least n, n<n> a new graph with grace n, c the counts only, s a swap's start), folded in
    // their order and taken at the tick top from histN 3, good 5 and the grace given. For a14: these rows carry the new graph's reset
    // (auto_test's AdmissionNewGraph / AdmShadow::NewGraph rows) and Run's, the seek's and the activation's grace
    using namespace pm::step;
    struct PostRow { const char* name; const char* posts; int grace; int histN, good, graceWant; bool swap = false; };
    const PostRow posts[] = {
        { "nothing posted: the state stays", "", 1, 3, 5, 1 },
        { "Run: at least 2", "f2", 0, 3, 5, 2 }, { "Run keeps a longer grace", "f2", 6, 3, 5, 6 },
        { "activation: 8", "f8", 2, 3, 5, 8 }, { "a seek after the activation keeps 8", "f8 f2", 0, 3, 5, 8 },
        { "new graph: counts start over, grace 2", "n2", 0, 0, 0, 2 }, { "new graph: a longer grace ends", "n2", 7, 0, 0, 2 },
        { "swap retire: the retire's 8, then the new graph's 2", "f8 n2", 5, 0, 0, 2 },
        { "quick retire: 8 and the counts", "f8 c", 1, 0, 0, 8 }, { "quick retire, admission off: 8 only", "f8", 1, 3, 5, 8 },
        { "a seek on a new graph", "n2 f2", 0, 0, 0, 2 }, { "activation after a reload", "n2 f8", 0, 0, 0, 8 },
        { "counts only keep the grace", "c", 4, 0, 0, 4 }, { "a swap's start touches nothing of the state and is kept through the fold", "s n2 f8", 3, 0, 0, 8, true }, { "two new graphs are one", "n2 f8 n2", 3, 0, 0, 2 },
    };
    const auto runPosts = [](const PostRow& w) {
        uint64_t word = 0; std::istringstream ps(w.posts);
        for (std::string p; ps >> p;) {
            const int n = std::atoi(p.c_str() + 1);
            word = PostedPack(PostFold(PostedUnpack(word), p[0] == 'f' ? PostGrace(n) : p[0] == 'n' ? PostOf(RuleOf(Graph::Reload), n) : p[0] == 's' ? PostSwapStart() : PostOf(RuleOf(Graph::QuickRetire), n)));
        }
        Evidence e; e.histN = 3; e.good = 5;
        const int g = TakePosted(e, w.grace, PostedUnpack(word));
        return e.histN == w.histN && e.good == w.good && g == w.graceWant && PostedUnpack(word).swapStart == w.swap;
    };
    for (const PostRow& w : posts) {
        const bool ok = runPosts(w);
        if (!ok) std::printf("  step post: %s\n", w.name);
        CHECK(ok);
    }
    CHECK(!runPosts({ "planted: a floor before a new graph must not survive it", "f8 n2", 0, 0, 0, 8 }) && !runPosts({ "planted: a new graph is no swap's start", "n2", 0, 0, 0, 2, true }));
    // R1: the count rule a new graph carries, one row per site, written from the table of the ruling (not from kGraphRules): does the ladder
    // start over, and what the take leaves of histN 3, good 5 and grace 5 when the new graph's grace is 2
    struct SiteRow { const char* name; Graph g; bool ladder; int histN, good, grace; bool carry = false; };   // carry: lands the cap the live apply carried
    const SiteRow sites[] = {
        { "swap retire", Graph::SwapRetire, true, 0, 0, 2 }, { "reload", Graph::Reload, true, 0, 0, 2 }, { "live multiplier change", Graph::LiveMult, true, 0, 0, 2 },
        { "quick retire: the activation's grace stays", Graph::QuickRetire, true, 0, 0, 5 }, { "quick retire, admission off: all stays", Graph::QuickRetireOff, true, 3, 5, 5 },
        { "handover: history and grace kept to the retire", Graph::Handover, true, 3, 5, 5 }, { "live FG change under the upscaler step", Graph::LiveFgUnderStep, true, 3, 5, 5 },
        { "the ladder's own half-step keeps the ladder and lands the cap it carried", Graph::HalfStep, false, 0, 0, 2, true }, { "late reload take-over keeps the ladder", Graph::LateTakeOver, false, 0, 0, 2 },
    };
    CHECK(std::size(sites) == std::size(kGraphRules));
    for (const SiteRow& w : sites) {
        Evidence e; e.histN = 3; e.good = 5;
        const int g = TakePosted(e, 5, PostOf(RuleOf(w.g), 2));
        const bool ok = RuleOf(w.g).ladder == w.ladder && RuleOf(w.g).carry == w.carry && e.histN == w.histN && e.good == w.good && g == w.grace;
        if (!ok) std::printf("  step site: %s\n", w.name);
        CHECK(ok);
    }
    // F1: a new graph is one event. Rows: a writer order (P post, R raise the ladder reset, W move the word) and a tick-top order (w read
    // the word, r consume the reset, p take the posts); every interleaving of the three and three (20), then two ticks at rest. The old
    // graph leaves histN 3, good 5, grace 0. A row holds when the first tick that reads the new word has the ladder reset, both counts
    // at 0 and a grace above 0, and no later tick resets the ladder again, in every interleaving; strict = that grace is the posted 2
    // (R2, asked of a row that holds: a post is keyed by its graph word, a tick that read the old word leaves it).
    // The pieces are the host's own: PostFold, TakePosted, LadderTickTopReset, LadderWordNewGraph
    struct OrderRow { const char* name; const char* writer; const char* tick; bool holds; };
    const OrderRow orders[] = {
        { "the order in use", kNewGraphWrite, kTickTopRead, true },
        { "the order before: reset, word, post against posts, word, reset", "RWP", "pwr", false },
        { "the writer's new order alone (the tick still takes the posts first)", kNewGraphWrite, "pwr", false },
        { "the tick's new order alone (the post still comes after the word)", "RWP", kTickTopRead, false },
        { "the word before the reset: the new graph's next tick is reset a second time", "PWR", kTickTopRead, false },
    };
    const auto runOrder = [](const OrderRow& w, int& failed, int& notStrict) {
        failed = notStrict = 0;
        for (int mask = 0; mask < 64; ++mask) {   // bit i set: slot i is the writer's next action, else the tick's
            int bits = 0; for (int i = 0; i < 6; ++i) bits += mask >> i & 1;
            if (bits != 3) continue;
            std::atomic<uint64_t> word = pm::LadderPack({}); std::atomic<uint64_t> post = 0; bool raised = false;
            const uint32_t epochWas = pm::LadderUnpack(word.load()).epoch;
            Evidence e; e.histN = 3; e.good = 5; int grace = 0; uint64_t seen = word.load();
            uint64_t wNow = seen; bool gotReset = false; Posted got; bool judged = false, ok = true, strict = true, again = false;
            const auto tickAct = [&](char a) {
                if (a == 'w') wNow = word.load(); else if (a == 'r') { gotReset = raised; raised = false; } else got = PostTake(post, pm::LadderUnpack(wNow).epoch);
            };
            const auto tickEnd = [&] {   // the rest of the tick: the ladder top's verdict, the take, one window (a grace window is left out, another one counts)
                const bool reset = pm::LadderTickTopReset(gotReset, seen, wNow, 0); seen = wNow;
                grace = TakePosted(e, grace, got);
                if (judged) again = again || reset;
                else if (pm::LadderUnpack(wNow).epoch != epochWas) { judged = true; ok = reset && e.histN == 0 && e.good == 0 && grace > 0; strict = grace == 2; }
                if (grace > 0) { --grace; e.histN = 0; } else { ++e.histN; ++e.good; }
            };
            int wi = 0, ti = 0;
            for (int i = 0; i < 6; ++i) {
                if (mask >> i & 1) {
                    const char a = w.writer[wi++];
                    if (a == 'P') PostAdd(post, PostOf(RuleOf(Graph::Reload), 2), epochWas + 1); else if (a == 'R') raised = true; else pm::LadderWordNewGraph(word, 0);
                } else { tickAct(w.tick[ti++]); if (ti == 3) tickEnd(); }
            }
            for (int rest = 0; rest < 2; ++rest) { for (int i = 0; i < 3; ++i) tickAct(w.tick[i]); tickEnd(); }
            if (!judged || !ok || again) ++failed; else if (!strict) ++notStrict;
        }
    };
    for (const OrderRow& w : orders) {
        int failed = 0, notStrict = 0; runOrder(w, failed, notStrict);
        std::printf("  step order: %s: %d of 20 fail, %d more with the grace one window short\n", w.name, failed, notStrict);
        CHECK((failed == 0) == w.holds && !(w.holds && notStrict));
    }
    {   // R2: the key. A post of graph word 5 stays for a tick that read word 4, with the floors folded into it; the tick on word 5 takes all; an older key is taken
        std::atomic<uint64_t> w = 0;
        PostAdd(w, PostGrace(8), 4); PostAdd(w, PostOf(RuleOf(Graph::Reload), 2), 5); PostAdd(w, PostGrace(3), 4);
        const Posted early = PostTake(w, 4); const bool left = !early.reset && early.graceFloor == 0 && w.load() != 0;
        const Posted t = PostTake(w, 5); const bool took = t.reset && t.graceSet == 2 && t.graceFloor == 3 && w.load() == 0;
        PostAdd(w, PostGrace(2), 3); const bool older = PostTake(w, 7).graceFloor == 2 && w.load() == 0;
        CHECK(left && took && older);
    }
    CHECK(!RunMoveRow({ "planted: a wrong number is seen", "", "D 0 4 3", "costAsk=2" }) && !RunMoveRow({ "planted: an unknown field is seen", "", "D 0 4 3", "costAsks=3" }));
}

// a08 / C05-27: the Auto tick's plan step (pm::step::PlanTick) on data rows = step_seq.cpp, subject latch (RunSeq); this module
// keeps the plan step's table-wide checks (the cost walk, the built-in policies)
LOGIC_MODULE(step_plan)
{
    // a15: the cost walk is the policy's down order (both built-ins) over the code map. Known answer (P676 / P801 / P809): the
    // smallest code above the taken one whose plan is cheaper at the same FG plan; every set of cheaper codes x every taken code
    for (const auto preset : { "visuals", "smoothness" }) {
        const pm::LadderOrder& o = pm::policy::OrderOf(preset);
        int bad = 0;
        const int top = int(o.states.size()) - 1;   // the built-ins' down chain (mirror up: no other state)
        for (int mask = 0; mask < 1 << top; ++mask) for (int taken = 0; taken <= top; ++taken) {
            pm::Choice base; base.multiplier = 4; base.predictedMs = 10.0; base.costCode = taken;
            int want = 0; for (int k = taken + 1; k <= top && !want; ++k) if (mask >> (k - 1) & 1) want = k;
            const int got = pm::LadderCostNext(o, base, 2, [&](int k) { pm::Choice t = base; if (mask >> (k - 1) & 1) t.predictedMs = 9.0; return t; });
            bad += got != want;
        }
        pm::Choice b2; b2.multiplier = 4; b2.predictedMs = 10.0;   // a cheaper plan at another multiplier saves nothing: passed through
        const int moved = pm::LadderCostNext(o, b2, 2, [&](int k) { pm::Choice t = b2; t.predictedMs = 9.0; t.multiplier = k < 5 ? 3 : 4; return t; });
        if (!o.ok || bad || moved != 5) std::printf("  step plan: a15 cost walk (%s): ok %d, %d of %d differ, other multiplier -> %d\n", preset,int(o.ok), bad, (1 << top) * (top + 1), moved);
        CHECK(o.ok && bad == 0 && moved == 5);
    }
    // a8.order: what each preset gives up, in its order, by name; "|" = behind the 2X midpoints, "||" = behind no made pictures at all
    const auto named = [](const char* preset) {
        const pm::LadderOrder& o = pm::policy::OrderOf(preset); std::string s; int level = 0;
        for (int k = pm::LadderDown(o, 0); k > 0; k = pm::LadderDown(o, k)) { for (; level < pm::LadderLevel(o, k); ++level) s += "|"; const pm::CostState* c = pm::LadderAt(o, k); s += o.rungs[size_t(c->via)].type + " "; }
        return s;
    };
    CHECK_EQ(named("visuals"), std::string("upscale.level upscale.level upscale.level deband nr.size nr.size ||upscale.anime "));      // a8.order.visuals
    CHECK_EQ(named("smoothness"), std::string("upscale.anime upscale.level upscale.level upscale.level deband nr.size nr.size "));   // a8.order.smooth: as it was
    CHECK(pm::LadderCode(pm::policy::OrderOf("visuals"), "upscale.anime:off") == 7 && pm::LadderCode(pm::policy::OrderOf("smoothness"), "upscale.anime:off") == 1 && pm::LadderCode(pm::policy::OrderOf("visuals"), "upscale.anime:none") == -1);
    // S8b W1: the start report names a built-in that fails (never silent)
    auto bytes = [](std::string_view id) { for (auto& f : pm::policy::builtin::kFiles) if (std::string_view(f.id) == id) return std::string(f.bytes); return std::string(); };
    const std::string rep = pm::LadderOrderReport();
    if (rep != "ok") std::printf("  step plan: S8b report \"%s\"\n", rep.c_str());
    CHECK(rep == "ok");
    // S12 (DR-P1 P1, replaces S10's in-memory row): a user policy FILE reaches the walk. A third policy (Prefer visuals with deband's
    // down block after fg.multiplier) in a scratch data folder's policy\user, selected by its id through the stored settings, then
    // edited (deband back in place) with no rebuild: the loader reads it again. Every code cheaper, the next code from taken 0..7 at full frames
    namespace fs = std::filesystem;
    std::optional<pm::test::OwnRoot> mine(std::in_place, L"policy");   // S12-S18: a registry root and data folder of their own
    const fs::path root = mine->data;
    std::error_code ec; fs::create_directories(root / "policy" / "user", ec);
    const auto own = [](std::string b) { for (const auto& [a, z] : { std::pair<std::string, std::string>{ "\"id\": \"visuals\"", "\"id\": \"s12\"" }, { "\"readOnly\": true", "\"readOnly\": false" } }) b.replace(b.find(a), a.size(), z); return b; };
    std::string third = bytes("visuals"); const std::string db = "    {\"block\": \"deband\"},\n", fm = "    {\"block\": \"fg.multiplier\"},\n";
    third.erase(third.rfind(db), db.size()); third.insert(third.rfind(fm) + fm.size(), db);
    std::string got, report;
    for (const std::string& file : { own(third), own(bytes("visuals")) }) {
        std::ofstream(root / "policy" / "user" / "s12.json", std::ios::binary) << file;
        report += pm::policy_files::Load(pm::DataPath(L"policy")) + " ";
        const pm::Settings s = pm::stored::Read([](const char* n) { return pm::stored::Value{ std::string_view(n) == "AutoPreset" ? L"s12" : L"" }; });
        for (int taken = 0; taken <= 7; ++taken) {
            pm::Choice b; b.multiplier = 4; b.predictedMs = 10.0; b.costCode = taken;
            got += std::to_string(pm::LadderCostNext(pm::policy::OrderOf(s.preset), b, 0, [&](int) { pm::Choice t = b; t.predictedMs = 9.0; return t; }));
        }
    }
    // S13 (P1's rest): a rejected user file stays an entry and falls back to ITS basedOn: a Prefer smoothness copy with a limit on a
    // choice type (it fails after its header was read) resolves to smoothness, not to the default visuals; the report names it
    std::string bad = bytes("smoothness");
    for (const auto& [a, z] : { std::pair<std::string, std::string>{ "\"id\": \"smoothness\"", "\"id\": \"s13s\"" }, { "\"readOnly\": true", "\"readOnly\": false" }, { "\"limits\": []", "\"limits\": [{\"type\": \"fg.method\", \"ceiling\": 0, \"floor\": 1}]" } }) bad.replace(bad.rfind(a), a.size(), z);
    std::ofstream(root / "policy" / "user" / "s13s.json", std::ios::binary) << bad;
    const std::string badRep = pm::policy_files::Load(pm::DataPath(L"policy")), badTo = pm::policy::IdOf(pm::policy::Resolve("s13s"));
    if (badTo != "smoothness" || badRep.find("s13s") == std::string::npos) std::printf("  step plan: S13 broken file s13s resolves to %s (want smoothness; report %s)\n", badTo.c_str(), badRep.c_str());
    CHECK(badTo == "smoothness" && badRep.find("s13s") != std::string::npos);
    // S14: THE Windows loader binds the user's files: the stored preset (a scratch registry root) names a user file of this data folder;
    // pm::LoadSettings -> OrderOf walks THAT file's order (the S12 third policy, id s14), not Prefer visuals'
    std::string t14 = own(third); t14.replace(t14.find("\"id\": \"s12\""), std::string("\"id\": \"s12\"").size(), "\"id\": \"s14\"");
    std::ofstream(root / "policy" / "user" / "s14.json", std::ios::binary) << t14;
    HKEY k14 = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, pm::Root().c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &k14, nullptr) == ERROR_SUCCESS) { RegSetValueExW(k14, L"AutoPreset", 0, REG_SZ, (const BYTE*)L"s14", DWORD(4 * sizeof(wchar_t))); RegCloseKey(k14); }
    const pm::Settings u14 = pm::LoadSettings();
    std::string got14;
    for (int taken = 0; taken <= 7; ++taken) {
        pm::Choice b; b.multiplier = 4; b.predictedMs = 10.0; b.costCode = taken;
        got14 += std::to_string(pm::LadderCostNext(pm::policy::OrderOf(u14.preset), b, 0, [&](int) { pm::Choice t = b; t.predictedMs = 9.0; return t; }));
    }
    if (got14 != "12345000") std::printf("  step plan: S14 loader: got %s (want 12345000; stored preset %s)\n", got14.c_str(), u14.preset.c_str());
    CHECK(got14 == "12345000");
    // S15 (DR-P2 P2a): the cost walk is the policy's state table, built from the data. X: Prefer visuals + a lineart.hold block after
    // nr.size (one more rung: 9 states, parsed). U: Prefer visuals with its own up list (level, anime, deband, nr.size taken back in
    // that order): down to the bottom by the order's next down, then up by LadderCostLower to the top, each state named by the tiers
    // Decide's CostTier reads. S: U without nr.size's up block (it would strand nr.size: a parse error naming it). L: U + lineart.hold in
    // both lists (past the ladder word's 32 states: a parse error naming the limit). Pack: asks 0..7 pack where they always did
    {
        const auto nStates = [](const pm::LadderOrder& o) { return int(o.states.size()); };
        const auto tiers = [](const pm::LadderOrder& o, int code) { std::string t; for (auto& r : o.rungs) t += std::to_string(pm::CostTier(o, r.type, code)); return t; };
        const std::string nr = "    {\"block\": \"nr.size\"},\n", more = "    {\"block\": \"lineart.hold\"},\n";
        const std::string upS = "[{\"block\": \"fg.on\"}, {\"block\": \"fg.multiplier\"}, {\"block\": \"upscale.level\"}, {\"block\": \"upscale.anime\"}, {\"block\": \"deband\"}";
        const std::string upU = upS + ", {\"block\": \"nr.size\"}]", upL = upS + ", {\"block\": \"nr.size\"}, {\"block\": \"lineart.hold\"}]";
        std::string x = bytes("visuals"); x.insert(x.rfind(nr) + nr.size(), more);
        const auto file = [&](const std::string& id, std::string body, const std::string& up) {
            for (const auto& [a, z] : { std::pair<std::string, std::string>{ "\"id\": \"visuals\"", "\"id\": \"" + id + "\"" }, { "\"readOnly\": true", "\"readOnly\": false" }, { "\"up\": \"mirror\"", "\"up\": " + up } }) body.replace(body.find(a), a.size(), z);
            std::ofstream(root / "policy" / "user" / (id + ".json"), std::ios::binary) << body;
        };
        file("s15u", bytes("visuals"), upU); file("s15s", bytes("visuals"), upS + "]"); file("s15l", x, upL);
        pm::policy_files::Load(pm::DataPath(L"policy"));
        pm::Choice b; b.multiplier = 4; b.predictedMs = 10.0;
        const auto cheaper = [&](int) { pm::Choice t = b; t.predictedMs = 9.0; return t; };
        const auto nextFrom = [&](const pm::LadderOrder& o, int code) { b.costCode = code; return pm::LadderCostNext(o, b, 2, cheaper); };
        const pm::LadderOrder ox = pm::LadderOrderParse(bytes("types"), x);
        std::string xw; for (int k = 0, n = 0; n < 40; ++n) { k = nextFrom(ox, k); xw += std::to_string(k) + " "; if (!k) break; }
        std::printf("  S15 X: ok %d, states %d, err %s, down %s\n", int(ox.ok), nStates(ox), ox.err.c_str(), xw.c_str());
        const pm::WalkPolicy pu(pm::policy::Resolve("s15u")); const pm::LadderOrder& ou = pm::policy::OrderOf(pu.v);
        int bottom = 0; for (int n = 0; n < 40; ++n) { const int k = nextFrom(ou, bottom); if (!k) break; bottom = k; }
        pm::LadderCtl c; c.costTaken = c.costAsk = bottom; std::string uw = tiers(ou, bottom);
        for (int n = 0; n < 40; ++n) { c.pos.level = pm::LadderLevel(ou, c.costTaken); c = pm::LadderCostLower(c, pu); if (!c.costPending) { uw += " top"; break; } uw += " " + tiers(ou, c.costAsk); c.costTaken = c.costAsk; c.costPending = false; }
        std::printf("  S15 U up: %s (id %s)\n", uw.c_str(), pm::policy::IdOf(pu.v).c_str());
        const pm::policy::Entry* es = pm::policy::Find(pm::policy::Current(), "s15s"); const pm::policy::Entry* el = pm::policy::Find(pm::policy::Current(), "s15l");
        std::printf("  S15 S: ok %d, err %s\n  S15 L: ok %d, err %s\n", es ? int(es->order.ok) : -1, es ? es->order.err.c_str() : "none", el ? int(el->order.ok) : -1, el ? el->order.err.c_str() : "none");
        std::string counts; for (const auto& e : pm::policy::Current().entries) counts += " " + e.id + " " + std::to_string(nStates(e.order));
        std::printf("  S15 states:%s\n", counts.c_str());
        bool packOk = true;
        for (int a = 0; a < 8; ++a) for (int p = 0; p < 2; ++p) { pm::LadderWord w; w.costAsk = a; w.costPending = p != 0; packOk = packOk && pm::LadderPack(w) == ((uint64_t(a) << 2) | (uint64_t(p) << 5)) && pm::LadderUnpack(pm::LadderPack(w)).costAsk == a; }
        const bool xOk = ox.ok && nStates(ox) == 9 && xw == "1 2 3 4 5 6 7 8 0 ", uOk = pm::policy::IdOf(pu.v) == "s15u" && uw == "3121 2121 1121 0121 0120 0020 0010 top";
        const bool sOk = es && !es->order.ok && es->order.err.find("nr.size") != std::string::npos, lOk = el && !el->order.ok && el->order.err.find("holds 32") != std::string::npos;
        CHECK(packOk); CHECK(xOk); CHECK(uOk); CHECK(sOk); CHECK(lOk);
        // S16 (DR-P2 P2b): U's first lowering is a state the closure appended after the down chain (its index RISES, its depth falls).
        // Every site compares depths: the give-up is a lowering's (lowerDead), Same / Held fire, the end is a lowering, the ask reads
        // lowered, the hold latched by the down ask does not re-latch, and the bottom (deeper, lower index) stays available after it landed
        {
            const auto dep = [&](int k) { const pm::CostState* s = pm::LadderAt(ou, k); return s ? s->depth : -1; };
            pm::LadderCtl t; t.costTaken = t.costAsk = bottom; t.pos.level = pm::LadderLevel(ou, bottom);
            const pm::LadderCtl lo = pm::LadderCostLower(t, pu);
            const bool s16Pre = lo.costPending && lo.costAsk > bottom && dep(lo.costAsk) >= 0 && dep(lo.costAsk) < dep(bottom);
            pm::LadderCostSig same, held, land; same.sameGraph = true; held.held = true; land.landed = true;
            const pm::LadderCtl g = pm::LadderCtlTick(lo, pu, 2, pm::kCostPendingMaxMs, {}), l = pm::LadderCtlTick(lo, pu, 2, 250.0, land);
            const bool endG = pm::LadderCostEnded(lo, g, pu).lowering, endL = pm::LadderCostEnded(lo, l, pu).lowering;
            pm::LadderMultHold h0; const pm::LadderMultHold h1 = pm::LadderMultHoldTick(h0, pu, bottom, true, 4, 0.0), h2 = pm::LadderMultHoldTick(h1, pu, lo.costAsk, true, 2, 1000.0);
            const bool s16Tick = g.lowerDead && !g.costDead, s16Same = pm::LadderCostLowerSame(lo, pu, same), s16Held = pm::LadderCostLowerHeld(lo, pu, held);
            const bool s16End = endG && endL, s16Asked = pm::LadderAskLowered(pu, lo.costAsk, bottom, true), s16Hold = h1.latched == 4 && h2.latched == 4;
            const bool s16Avail = l.costTaken == lo.costAsk && pm::LadderAvailNow(l, { pu, false, 0, bottom }).cost == bottom;
            std::printf("  S16 U indices: bottom %d ask %d avail-code %d; depths %d %d\n", bottom, lo.costAsk, bottom, dep(bottom), dep(lo.costAsk));
            std::printf("  S16 U lowering: tick lowerDead %d costDead %d, same %d, held %d, end %d%d, asked %d, hold latched %d, avail %d\n", int(g.lowerDead), int(g.costDead),
                        int(s16Same), int(s16Held), int(endG), int(endL), int(s16Asked), h2.latched, int(s16Avail));
            CHECK(s16Pre); CHECK(s16Tick); CHECK(s16Same); CHECK(s16Held); CHECK(s16End); CHECK(s16Asked); CHECK(s16Hold); CHECK(s16Avail);
            // S16c (P2c): a move is named from its two states (the rung whose tier differs), not from the code above the ask nor from
            // the taken code alone: U's up walk names the rungs its data's up list takes back, in order (labels from the types data);
            // Prefer visuals' chain names stay what `ask + 1` named
            std::string names;
            for (int f = bottom, n = 0; f > 0 && n < 40; ++n) { const int t = pm::LadderUp(ou, f); if (t < 0) break; names += std::string(pm::LadderStepName(ou, f, t)) + "|"; f = t; }
            const bool s16Name = names == "Upscaling level|Upscaling level|Upscaling level|Anime upscaler|Deband|Neural Rendering size|Neural Rendering size|";
            const pm::LadderOrder& ov = pm::policy::OrderOf("visuals"); bool s16NameVis = true;
            for (int k = 0; k + 1 < int(ov.states.size()); ++k) s16NameVis = s16NameVis && std::string(pm::LadderStepName(ov, k + 1, k)) == pm::LadderStepName(ov, k + 1) && std::string(pm::LadderStepName(ov, pm::LadderDown(ov, k), k)) == pm::LadderStepName(ov, k + 1);
            std::printf("  S16c U up names: %s\n", names.c_str());
            CHECK(s16Name); CHECK(s16NameVis);
        }   // S16
        // S18 (DR-P1 P3): a handle change mid-ladder. A = s14 (deband past the cost walk), B = Prefer visuals: different down orders,
        // equal per type up to code 3, apart from code 4 (A: nr.size given up, B: deband). A walked to 4 and asks 5; the handle moves to B.
        // The tick clears the ask and re-seeds taken as B's longest down prefix the running graph holds (3): B's next rung is Deband
        {
            const pm::WalkPolicy pa(pm::policy::Resolve("s14")), pv(pm::policy::Resolve("visuals")); const pm::LadderOrder& ov = pm::policy::OrderOf(pv.v);
            pm::LadderCostMem m; m.taken = 4; m.ask = 5; m.pending = true; m.walk = pa.v.h; pm::LadderWord w; w.costAsk = 5; w.costPending = true; const uint64_t now = pm::LadderPack(w);
            const pm::LadderTickTopOut o = pm::LadderTickTop(pm::LadderCtlReseed({}, m), pv, m, false, now, now, 0, false, {}, false, 2, 250.0);
            const int next = nextFrom(ov, o.nc.costTaken);
            const std::string s18 = "S18 switch taken " + std::to_string(o.nc.costTaken) + " ask " + std::to_string(o.nc.costAsk) + " pending " + std::to_string(int(o.nc.costPending)) + " next " + pm::LadderStepName(ov, o.nc.costTaken, next);
            std::printf("  %s (A %s)\n", s18.c_str(), pm::policy::IdOf(pa.v).c_str());
            CHECK(s18 == "S18 switch taken 3 ask 3 pending 0 next Deband");
        }   // S18
    }   // S15
    mine.reset(); pm::policy_files::Load(pm::DataPath(L"policy"));
    if (got != "1234500012345600") std::printf("  step plan: S12 file policy: selected by id, then edited: got %s (want 1234500012345600; loads %s)\n", got.c_str(), report.c_str());
    CHECK(got == "1234500012345600");
}

// a08: a yes / no rule of the tick on data rows: the rule's answer for the row's facts, and the expected one
namespace {
struct YesNoRow { const char* id; bool got, want; };
bool YesNoOk(const YesNoRow& w) { return w.got == w.want; }
}  // namespace
// The count a film gave up (pm::step::FilmCount). script: "<second><what>": a number = Auto applied that lower count, b = a seek, a pause or another
// speed, u = the user's own change; then the most the film takes
LOGIC_MODULE(step_cap)
{
    const struct { const char* id, *script; int most; } counts[] = {
        { "a8.count.clean60: ten minutes without a break raise nothing", "10:4 610:", 4 }, { "it only goes lower", "10:4 20:2 30:3", 2 }, { "no made pictures is a count too", "10:1", 1 },
        { "a8.count.seek: a seek or a pause gives it back", "10:4 70:b", 0 }, { "with nothing given up a seek changes nothing", "10:b", 0 },
        { "a8.bar: given up again 9 s after it came back: no seek within a minute brings it back", "10:4 70:b 79:4 80:b 138:b", 4 }, { "a8.bar: a minute later one does", "10:4 70:b 79:4 140:b", 0 },
        { "late.bar: the second time in a row 2 minutes", "10:4 70:b 79:4 140:b 145:4 264:b", 4 }, { "late.bar: at a break never more than 5 minutes, however often it failed", "10:4 70:b 79:4 140:b 145:4 270:b 275:4 520:b 525:4 826:b", 0 },
        { "a8.bar: given up again 11 s after it: no bar", "10:4 70:b 81:4 82:b", 0 }, { "a8.bar: the user's own change passes it", "10:4 70:b 79:4 80:u", 0 },
        { "lad2.bar: and ends it", "10:4 70:b 79:4 80:u 95:4 96:b", 0 },
    };
    for (const auto& w : counts) {
        pm::step::FilmCount c; std::istringstream in(w.script);
        for (std::string t; in >> t;) {
            const size_t at = t.find(':'); const double ms = std::atof(t.c_str()) * 1000.0; const std::string what = t.substr(at + 1);
            if (what == "b" || what == "u") c.Back(ms, what == "u"); else if (!what.empty()) c.Give(std::atoi(what.c_str()), ms);
        }
        if (c.most != w.most) std::printf("  step cap: %s: %d\n", w.id, c.most);
        CHECK_EQ(c.most, w.most);
    }
    {   // the film's breaks (given.h): every kind moves the one count, each reader compares with what it has acted on
        std::atomic<uint64_t> word{ 0 }; using namespace pm::step; const Breaks was = BreaksOf(word);
        PostBreak(word, Broke::Stand); const Breaks seek = BreaksOf(word); PostBreak(word, Broke::Speed); const Breaks speed = BreaksOf(word); PostBreak(word, Broke::Anew); const Breaks anew = BreaksOf(word);
        CHECK(seek != was && seek.speed == was.speed && seek.anew == was.anew && speed != seek && speed.speed != seek.speed && speed.anew == was.anew && anew != speed && anew.anew != speed.anew && anew.speed == speed.speed);
        word = 0x0000FFFFFFFFFFFFull; PostBreak(word, Broke::Speed);   // a count that runs over touches no other
        CHECK(BreaksOf(word) == (Breaks{ 0, 0, 0 }));
    }
    {   // a count Auto itself went back up to (CountHad): failed within ten seconds a break does not bring it back for a minute; failed later it does, but the film itself waits all the same
        for (const auto& [failed, barred] : { std::pair{ 9.0, true }, std::pair{ 11.0, false } }) { pm::step::CountHad h; h.Moved(8, 4, 0); CHECK(h.Back(4, 8) && !h.Back(4, 9) && !h.Back(8, 4)); h.Returned(100e3); h.Ladder(false, 101e3); h.Ladder(true, (100 + failed) * 1e3); const double at = (100 + failed) * 1e3; CHECK(h.bar.HoldsAtBreak(at + 59e3) == barred && !h.bar.HoldsAtBreak(at + 61e3) && h.bar.Holds(at + 59e3) && !h.bar.Holds(at + 61e3)); }
    }
    // the next lower count (NextCount): k, the highest that could fit, the counts that pace evenly
    const struct { const char* id; int k, top; const char* even; int want; } next[] = {
        { "lad2.count: 3x goes to 2x", 3, 2, "2", 2 }, { "5x: the highest even one below it", 5, 4, "4 2", 4 }, { "one that paces unevenly is passed", 6, 5, "3 2", 3 }, { "none even: two", 5, 4, "", 2 },
        { "above what could fit: passed", 8, 3, "7 6 5 4 3 2", 3 }, { "two cannot fit either: none made", 3, 1, "2", 1 }, { "2x: none made", 2, 1, "", 1 },
    };
    for (const auto& w : next) {
        const int got = pm::step::NextCount(w.k, w.top, [&](int t) { return std::string(w.even).find(char('0' + t)) != std::string::npos; });
        if (got != w.want) std::printf("  step cap: %s: %d\n", w.id, got);
        CHECK_EQ(got, w.want);
    }
    // a8.film, lad2.film: a late film in a host without the windows (step/film.h), 24 fps. script: <seconds>:<film's share of the clock's speed>:<work ms, -1 not timed>[:<every tenth frame's>];
    // <seconds>?<pictures in 100 that did not come, of those the route waits for>; b a seek, p<s> a pause of so long that nobody names, u the user's own change, m the step given, r refused, o what came back has opened, w: may the step
    // come back now; c: may the made pictures; k the count that runs. k made pictures (0: the user's own count); can: the types the route can still move, one word a step; "+" before them: a step asked for is
    // given at once and the film goes on. hz: the screen's (0: not known, -1: it follows the film)
    const char* const anime = "upscale.anime";
    const struct { const char* id, *preset; int k; const char* can, *script, *want; double hz = 0; } films[] = {
        { "a8.film.order: frames give way before the anime upscaler", "visuals", 4, anime, "20:.8:50", "x2 x1 upscale.anime" },
        { "a8.film.order: Prefer smoothness gives the model first, then frames", "smoothness", 4, anime, "5:.8:50 r 9:.8:50", "upscale.anime refused x2 x1" },
        { "lad2.film.order: what the list names before the frames goes first, where the route can move it", "visuals", 4, "+upscale.level upscale.level deband upscale.anime", "60:.8:50", "upscale.level upscale.level deband x2 x1 upscale.anime (nothing left to give up)" },
        { "lad2.film.order: Prefer smoothness: the anime upscaler, the level, deband, then frames", "smoothness", 2, "+upscale.level deband upscale.anime", "60:.8:50", "upscale.anime upscale.level deband x1 (nothing left to give up)" },
        { "a8.film.fits: late, the work fits: no step", "visuals", 4, anime, "20:.8:20", "(its measured work fits the film's time: nothing given up)" },
        { "a8.film.unmeasured: late, nothing timed: no step", "visuals", 4, anime, "20:.8:-1", "(nothing measured here yet: nothing given up)" },
        { "a8.film.keeps: work over the frame's time on a film that keeps up", "visuals", 4, anime, "20:1:50", "" },
        { "lad2.film.count: 3x goes to 2x, not to none", "visuals", 3, "", "5:.8:50", "x2" },
        { "lad2.film.count: a screen that follows the film: the highest that could fit", "visuals", 5, "", "5:.8:50", "x3", -1 },
        { "lad2.film.count: 6x on 144 Hz: 4x paces unevenly", "visuals", 6, "", "5:.8:50", "x3", 144 },
        { "lad2.film.count: 5x on 240 Hz: only 2x is even", "visuals", 5, "", "5:.8:45", "x2", 240 },
        { "a8.film.count: ten seconds without a late picture raise nothing, a seek does", "visuals", 4, "", "4:.8:50 10:1:20 k b", "x2 still:x2 seek:x4" },
        { "lad2.film.count: a pause brings it back too", "visuals", 4, "", "4:.8:50 10:1:20 k p5 1:1:20 k", "x2 still:x2 still:x4" },
        { "late.film: twenty seconds on time with less to do bring it back by themselves, not sooner", "visuals", 4, "", "4:.8:50 3:1:40 18:1:20 c k 12:1:20 c k", "x2 back:no still:x2 back:x4 still:x4" },
        { "late.film: a little too heavy, the rest costs the same: never", "visuals", 4, "", "4:.9:46 30:1:12 c 600:1:12 c", "x2 back:no back:no" },
        { "late.film: on time before it: a stall, tried again after a minute", "visuals", 4, "", "40:1:30 2.7:.8:50 30:1:20 c 40:1:20 c", "x2 back:no back:x4" },
        { "late.film: ... one try: what fails then waits for the measured time to spare", "visuals", 4, "", "40:1:30 2.7:.8:50 70:1:20 c 4:.8:50 600:1:12 c", "x2 back:x4 x2 back:no" },
        { "late.film: a second time it is judged by what it takes then, not by the first", "visuals", 4, "", "4:.8:50 3:1:40 30:1:24 c 15.5:1:24 3.2:.8:50 3:1:40 100:1:24 c", "x2 back:x4 x2 back:x4" },
        { "late.film: as far as there is room, in one change: 4x goes at 1x, and 2x comes back", "visuals", 4, "", "4:.8:60 4:.8:45 3:1:20 40:1:12 c", "x2 x1 back:x2", 48 },
        { "late.film: what the list names behind the frames first", "visuals", 2, "+upscale.anime", "4:.8:50 4:.8:50 3:1:40 30:1:8 c w 30:1:8 c", "x1 upscale.anime back:no upscale.anime back:x2" },
        { "a8.film.bar: the count that failed at once stays away a minute", "visuals", 4, "", "4:.8:50 10:1:20 b 4:.8:50 50:1:50 b 20:1:50 b", "x2 seek:x4 x2 seek:x2 seek:x4" },
        { "lad2.film.bar: the user's own change passes it", "visuals", 4, "", "4:.8:50 10:1:20 b 4:.8:50 10:1:20 b u", "x2 seek:x4 x2 seek:x2 user:x4" },
        { "lad2.film.model: a little too heavy: out once, not back while the rest costs the same", "visuals", 1, anime, "5:.9:46 m 30:1:12 w 270:1:12 w", "upscale.anime given no no" },
        { "lad2.film.model: the load that made it late is gone: back after 20 s", "visuals", 1, anime, "5:.8:50 m 10:1:20 w 20:1:8 w", "upscale.anime given no upscale.anime" },
        { "lad2.film.model: a twentieth late is the most while it may come back", "visuals", 1, anime, "5:.8:50 m 10:1:20 30:1:8:50 w", "upscale.anime given no" },
        { "lad2.film.bar: failed right after it opened, however long that took: away 5 minutes", "visuals", 1, anime, "5:.8:50 m 10:1:20 20:1:8 w 15:1:8 o 5:.8:50 m 5:1:20 200:1:8 w 120:1:8 w",
          "upscale.anime given upscale.anime (its measured work fits the film's time: nothing given up) upscale.anime given no upscale.anime" },
        { "lad2.film.model: not measured here: at a seek, not by the clock", "visuals", 1, anime, "9?60 m 300?0 w b w", "upscale.anime given no seek:x1 upscale.anime" },
        { "lad2.film.back: what stands behind the frames comes back before them", "visuals", 2, "+upscale.anime", "9:.8:50 30:1:20 b w b", "x1 upscale.anime (its measured work fits the film's time: nothing given up) seek:x1 upscale.anime seek:x2" },
        { "lad2.film.late: 30 of 100 waited for did not come", "visuals", 1, anime, "9?30", "upscale.anime" },
        { "lad2.film.late: 20 of 100 are not late", "visuals", 1, anime, "30?20", "" },
        { "a8.film.own: the user's own count and no model", "visuals", 0, "", "10:.8:50", "(nothing left to give up)" },
        { "hdr.film.last: HDR goes behind the made pictures, once", "visuals", 2, "+hdr", "5:.8:50 5:.8:50 20:.8:50", "x1 hdr (nothing left to give up)" },
        { "hdr.film.last: ... and behind the model; a seek brings those back, HDR never", "visuals", 1, "+upscale.anime hdr", "5:.8:50 5:.8:50 b w 400:1:8 w b w", "upscale.anime hdr seek:x1 upscale.anime no seek:x1 no" },
        { "hdr.film.last: a film in time keeps it", "visuals", 1, "+hdr", "60:1:20", "" },
    };
    for (const auto& w : films) {
        using pm::step::LateFilm; LateFilm film(pm::policy::OrderOf(w.preset)); std::istringstream in(w.script); std::string got; double t = 100, media = 0;
        if (w.hz) film.Shown(std::fabs(w.hz), 24, w.hz < 0);
        const bool gives = *w.can == '+'; std::map<std::string, int, std::less<>> can; { std::istringstream c(w.can + gives); for (std::string x; c >> x;) ++can[x]; }
        if (can.count("hdr")) film.Last("hdr");
        const auto runs = [&](std::string_view type, int) { const auto f = can.find(type); return f != can.end() && f->second > 0; };
        const auto say = [&](const std::string& s) { got += (got.empty() ? "" : " ") + s; };
        std::string back;
        const auto judged = [&] {   // true: a step was asked for and the script goes on
            const auto g = film.Judge(t, w.k ? w.k : 1, runs);
            if (g == LateFilm::Gives::Pictures) say("x" + std::to_string(film.Most(w.k)));
            if (g == LateFilm::Gives::Step) { say(film.Step()); if (!gives) return true; --can[film.Step()]; film.StepGiven(t); }
            if (const char* why = film.Kept()) say(std::string("(") + why + ")");
            return false;
        };
        for (std::string op; in >> op;) {
            if (op == "b" || op == "u") { film.Break(t, op == "u" ? pm::step::Broke::Anew : pm::step::Broke::Stand); say((op == "u" ? "user:x" : "seek:x") + std::to_string(film.Most(w.k))); media += 100; }
            else if (op == "c") say(film.CountBack(t, w.k) ? "back:x" + std::to_string(film.Most(w.k)) : "back:no");
            else if (op == "k") say("still:x" + std::to_string(film.Most(w.k)));
            else if (op == "m") { --can[film.Step()]; film.StepGiven(t); say("given"); }
            else if (op == "r") { film.Refused(t); say("refused"); }
            else if (op == "w") { back = film.StepBack(t); say(back.empty() ? "no" : back); }
            else if (op == "o") ++can[back];
            else if (op[0] == 'p') t += std::atof(op.c_str() + 1);
            else if (double s = 0, missing = 0; std::sscanf(op.c_str(), "%lf?%lf", &s, &missing) == 2) {
                int n = 0; double miss = 0;
                for (const double until = t + s; t < until; t += 1 / 24.0, media += 1 / 24.0, ++n) { miss += missing / 100; const bool came = miss < 1; if (!came) miss -= 1; film.Waited(came, t, int64_t(media * 1e7)); if (judged()) break; }
            }
            else {
                double speed = 1, ms = 0, tenth = 0; int n = 0; if (std::sscanf(op.c_str(), "%lf:%lf:%lf:%lf", &s, &speed, &ms, &tenth) < 4) tenth = ms;
                for (const double until = t + s; t < until; t += 1 / 24.0 / speed, media += 1 / 24.0) {
                    film.Work(++n % 10 ? ms : tenth, 1000 / 24.0); film.Picture({ .handoff = int64_t(t * 1e7) }, int64_t(media * 1e7));
                    if (judged()) break;
                }
            }
        }
        if (got != w.want) std::printf("  step cap: %s: %s\n", w.id, got.c_str());
        CHECK(got == w.want);
    }
    // a late film whose host has a plan (LateFilm::HostPlan), 24 fps on 120 Hz, 50 ms of work measured (waits: only that pictures did not come). plan: the share of the budget with
    // at most 1, 2, ... pictures, "3=2": it makes two there
    const struct { const char* id; int k; bool waits; const char* plan, *want; } plans[] = {
        { "hosts1.plan: the first even count that fits, not the one the time guesses", 5, false, ".3 .6 .7 .9 1.4", "x2" },
        { "hosts1.plan: 8x: 5x paces evenly and fits", 8, false, ".2 .3 .4 .5 .6 .7 1.1 1.2", "x5" },
        { "hosts1.plan: 5x does not fit, 2x does", 8, false, ".2 .3 .4 .5 1.1 1.2 1.2 1.2", "x2" },
        { "hosts1.plan: at most three, and it makes two", 5, true, ".3 .6 2=.6 2=.9 2=.9", "x2" },
        { "hosts1.plan: none fits: none made", 5, false, ".9 1.1 1.2 1.3 1.4", "x1" },
        { "hosts1.plan: by the plan what runs fits: it does not know why the film is late, the measured time guesses", 5, false, ".1 .2 .3 .4 .5", "x2" },
        { "hosts1.plan: the same, nothing timed: half", 8, true, ".1 .2 .3 .4 .5 .6 .7 .8", "x2" },
        { "hosts1.plan: no plan", 5, false, "", "x2" },
    };
    for (const auto& w : plans) {
        using pm::step::LateFilm; std::vector<LateFilm::HostPlan> at;
        { std::istringstream in(w.plan); for (std::string x; in >> x;) { const size_t e = x.find('='); at.push_back({ e == x.npos ? int(at.size()) + 1 : std::atoi(x.c_str()), std::atof(x.c_str() + (e == x.npos ? 0 : e + 1)) }); } }
        LateFilm film(pm::policy::OrderOf("visuals")); film.Shown(120, 24, false); double t = 100, media = 0; std::string got;
        for (int i = 0; i < 24 * 20 && got.empty(); ++i, media += 1 / 24.0) {
            if (w.waits) t += 1 / 24.0, film.Waited(false, t, int64_t(media * 1e7)); else t += 1 / 24.0 / .8, film.Work(50, 1000 / 24.0), film.Picture({ .handoff = int64_t(t * 1e7) }, int64_t(media * 1e7));
            if (film.Judge(t, w.k, [](std::string_view, int) { return false; }, [&](int most) {
                LateFilm::HostPlan p; for (int k = std::min(most, int(at.size())); k > 0; --k) if (p = at[size_t(k) - 1]; p.load <= 1) break;   // Auto's: the highest that fits, one picture at the least
                return p; }) == LateFilm::Gives::Pictures) got = "x" + std::to_string(film.Most(w.k));
        }
        if (got != w.want) std::printf("  step cap: %s: %s\n", w.id, got.c_str());
        CHECK(got == w.want);
    }
    {   // Auto takes pictures for the anime upscaler while the film is measured as drawn, every other minute for an hour, and the film is always on time: they come back, a longer wait each time
        using pm::step::LateFilm; LateFilm film(pm::policy::OrderOf("visuals")); film.Shown(120, 24, false); int k = 5, ups = 0, most = 0;
        for (int i = 0; i < 24 * 3600; ++i) {
            const double t = 100 + i / 24.0; const bool drawn = std::fmod(t, 120) < 60; if (drawn) k = 3;
            film.Work(20, 1000 / 24.0); film.Picture({ .handoff = int64_t(t * 1e7) }, int64_t(i / 24.0 * 1e7));
            const auto plan = [&](int n) { return LateFilm::HostPlan{ std::min(n, drawn ? 3 : 5), .5 }; }; (void)film.Judge(t, k, [](std::string_view, int) { return false; }, plan);
            if (film.CountBack(t, k, plan)) k = film.Top(), ++ups;
            most = std::max(most, k);
        }
        CHECK_MSG(ups > 0 && ups <= 8 && most == 5, "a film that is drawn every other minute: its pictures come back %d times in an hour, x%d at most", ups, most);
        pm::step::CountHad had; had.Moved(4, 8, 0); had.Returned(100e3); had.Moved(8, 5, 130e3); CHECK(had.most == 8 && had.bar.Holds(189e3) && !had.Spare(5, 189e3, 1e6) && had.Spare(5, 191e3, 1e6) == 8 && !had.Spare(8, 191e3, 1e6) && !had.Spare(5, 191e3, 19e3));   // MPC's
    }
    {   // the plan makes the same count with cheaper pictures, but the host cannot take them: asked once, then the made pictures go
        using pm::step::LateFilm; LateFilm film(pm::policy::OrderOf("smoothness")); film.Shown(120, 24, false); double t = 100, media = 0; std::string got;
        for (int i = 0; i < 24 * 12; ++i, media += 1 / 24.0) {
            t += 1 / 24.0 / .8; film.Work(50, 1000 / 24.0); film.Picture({ .handoff = int64_t(t * 1e7) }, int64_t(media * 1e7));
            const auto g = film.Judge(t, 5, [](std::string_view, int) { return false; }, [&](int most) { return LateFilm::HostPlan{ most, .9, most == 5 ? -1 : 0 }; });
            if (g == LateFilm::Gives::Step) got += film.Step() + " ", film.StepGiven(t); else if (g == LateFilm::Gives::Pictures) { got += "x" + std::to_string(film.Most(5)); break; }
        }
        CHECK_MSG(got == "fg.quality x2", "cheaper pictures nobody can make: %s", got.c_str());
    }
    {   // pushcore's pictures, waited for (Kodi, VLC): a model that still loads is not judged for 10 s of the clock, then the warm-up and one window; the log names what was measured.
        // However slowly the film crawls: in its own time the verdict came the later, the later the film is. While nothing plays none of the 10 s are spent (stands: once, at picture 120), and a
        // disk that hands over a second of film at once, every so often (bursts), gives nothing up: its pictures are asked for too late, or its film stands
        const struct { const char* id; double each, stands, bursts, waited, from, to; } paces[] = { { "at the film's pace", 1 / 24.0, 0, 0, 41, 13, 14 }, { "a picture a second", 1, 0, 0, 41, 17, 20 },
            { "the window stands still for 20 s", 1 / 24.0, 20, 0, 41, 33, 34 }, { "bursts, 2 s apart", 0, 0, 2, 5, -2, 0 }, { "bursts, 4 s apart", 0, 0, 4, 41, -2, 0 } };
        for (const auto& w : paces) {
            pm::step::LateFilm film; film.Restart(5, true); double t = 100, at = -1;
            for (int i = 1; i < 2400 && at < 0; ++i) {
                film.Waited(false, t, int64_t(i / 24.0 * 1e7), w.waited, 1000 / 24.0); if (film.Judge(t, 1, [](std::string_view, int) { return true; }) == pm::step::LateFilm::Gives::Step) at = t - 100;
                t += w.each + (i == 120 ? w.stands : 0) + (i % 24 == 0 ? w.bursts : 0);
            }
            CHECK_MSG(at > w.from && at < w.to, "a new graph's pictures never come, %s: something gives way after %.1f s", w.id, at); if (at > 0) CHECK(film.Counts().find("did not come") != std::string::npos);
        }
    }
    {   // a picture that did not come says something of the work here only where it had its time (VLC, whose player may ask late): waited for nearly a source picture's time, the count goes; a moment only, never
        for (const double waited : { 41.0, 5.0 }) {
            pm::step::LateFilm film; film.Shown(120, 24, false); bool gave = false; std::string why;
            for (int i = 0; i < 24 * 30 && !gave; ++i) { film.Waited(false, 100 + i / 24.0, int64_t(i / 24.0 * 1e7), waited, 1000 / 24.0); gave = film.Judge(100 + i / 24.0, 5, [](std::string_view, int) { return false; }) == pm::step::LateFilm::Gives::Pictures; if (const char* w = film.Kept()) why = w; }
            CHECK_MSG(gave == (waited > 40) && (gave || why.find("asked for too late") != std::string::npos), "a missing picture waited for %.0f ms: gives way %d, %s", waited, int(gave), why.c_str());
        }
    }
    // R3: the one keep step (pm::Keep) on the facts of one tick: the row, the running graph, the plan, the cap now / applied / the keep is armed
    // for, the kind's event, a due NR switch-off; want: the kept bits, the plan after, the cap the keep is armed for. rtx = RTX VSR (method 0,
    // level 4, cut guard 1, holds 72), anime = the anime upscaler (method 6, model 2, level 2, cut guard 3, holds 78); the last number is the
    // FG quality. For a14: these rows replace auto_test's hand checks of CapJustTightened and the two cap keeps (the rows kCapStep and kCapHeld of keeps.h)
    {
        struct PS : PushCoreSettings { uint32_t plan = 0; };
        const auto mk = [](uint32_t mult, bool anime, uint32_t q) {
            PS p{}; p.multiplier = mult; p.sr = 1; p.srMethod = anime ? 6u : 0u; p.animeSrModel = anime ? 2u : 0u; p.srFamily = anime ? 0u : 1u; p.srQuality = anime ? 2u : 4u;
            p.vfgQuality = q; p.cutGuard = anime ? 3u : 1u; p.holdFlags = anime ? 78u : 72u; return p;
        };
        const auto srOff = [](PS p) { p.sr = 0; return p; };
        const auto nrOn = [](PS p) { p.nr = 1; return p; };
        const auto asRtx = [](PS p) { p.srMethod = 0; p.animeSrModel = 0; p.srFamily = 1; p.srQuality = 4; return p; };
        const auto lv = [](PS p, uint32_t level) { p.srQuality = level; return p; };
        const auto asKept = [](PS p) { p.cutGuard = 1; p.holdFlags = 72; return p; };
        const auto eq = [](const PS& a, const PS& b) {
            return a.multiplier == b.multiplier && a.srMethod == b.srMethod && a.animeSrModel == b.animeSrModel && a.srFamily == b.srFamily && a.srQuality == b.srQuality && a.vfgQuality == b.vfgQuality && a.cutGuard == b.cutGuard && a.holdFlags == b.holdFlags && a.nr == b.nr;
        };
        const pm::Settings s{}; const pm::Choice running = [] { pm::Choice r; r.fgProvider = "push.flow"; return r; }();
        struct Kind { const pm::CapKeep* cap; const pm::GraphKeep* graph; };   // the row of one of the two tables
        struct KeepRow { const char* name; Kind kind; PS cur, next; int cap, capApplied, keepFor; bool due, nrDue; unsigned kept; PS want; int keepForWant; bool lost = false; };
        const Kind CapHeld{ &pm::kCapHeld, nullptr }, CapStep{ &pm::kCapStep, nullptr }, Route{ nullptr, &pm::kRouteKeep }, NrOff{ nullptr, &pm::kNrOffKeep };
        const KeepRow keeps[] = {
            { "cap step 8x -> 4x: quality, upscaler, cut guard and holds stay as they run", CapStep, mk(8, false, 1), mk(4, true, 2), 4, 0, 0, false, false, 15u, mk(4, false, 1), 4 },

            { "a lower cap is a step too", CapStep, mk(8, false, 1), mk(4, true, 2), 4, 7, 7, false, false, 15u, mk(4, false, 1), 4 },
            { "the same cap: the plan is free", CapStep, mk(8, false, 1), mk(4, true, 2), 4, 4, 0, false, false, 0u, mk(4, true, 2), 0 },
            { "a wider cap: free", CapStep, mk(8, false, 1), mk(4, true, 2), 8, 7, 0, false, false, 0u, mk(4, true, 2), 0 },
            { "the cap gone: free", CapStep, mk(8, false, 1), mk(4, true, 2), 0, 7, 0, false, false, 0u, mk(4, true, 2), 0 },
            { "never a cap: free", CapStep, mk(8, false, 1), mk(4, true, 2), 0, 0, 0, false, false, 0u, mk(4, true, 2), 0 },
            { "cap step, nothing differs: nothing kept, the keep is not armed", CapStep, mk(8, false, 1), mk(4, false, 1), 4, 0, 0, false, false, 0u, mk(4, false, 1), 0 },
            { "cap step without an upscaler: cut guard and holds only", CapStep, srOff(mk(8, false, 1)), srOff(mk(4, true, 1)), 4, 0, 0, false, false, 6u, asKept(srOff(mk(4, true, 1))), 4 },
            { "while the cap stays: no switch to the anime upscaler, the FG quality stays with it", CapHeld, mk(4, false, 1), mk(4, true, 2), 4, 4, 4, false, false, 1u, asRtx(mk(4, true, 1)), 4 },
            { "while the cap stays: away from the anime upscaler (lighter) is free", CapHeld, mk(4, true, 1), mk(4, false, 1), 4, 4, 4, false, false, 0u, mk(4, false, 1), 4 },
            { "while the cap stays: the same anime model is free", CapHeld, mk(4, true, 1), mk(4, true, 1), 4, 4, 4, false, false, 0u, mk(4, true, 1), 4 },
            { "while the cap stays: an FG quality raise waits", CapHeld, mk(4, false, 1), mk(4, false, 2), 4, 4, 4, false, false, 16u, mk(4, false, 1), 4 },
            { "while the cap stays: lowering stays free", CapHeld, mk(4, false, 1), mk(4, false, 0), 4, 4, 4, false, false, 0u, mk(4, false, 0), 4 },
            { "no keep armed: the raise is free", CapHeld, mk(4, false, 1), mk(4, false, 2), 4, 4, 0, false, false, 0u, mk(4, false, 2), 0 },
            { "a moved cap ends the keep", CapHeld, mk(4, false, 1), mk(4, false, 2), 0, 4, 4, false, false, 0u, mk(4, false, 2), 0 },
            { "route switch: the running graph, the multiplier alone re-decided", Route, mk(8, false, 1), mk(6, true, 2), 0, 0, 0, true, false, 32u, mk(6, false, 1), 0 },
            { "route switch under a due NR switch-off: no raise rides it, NR goes off", Route, nrOn(mk(4, false, 1)), nrOn(mk(6, true, 2)), 0, 0, 0, true, true, 32u, mk(4, false, 1), 0 },
            { "no route switch this tick: the plan stays", Route, mk(8, false, 1), mk(6, true, 2), 0, 0, 0, false, false, 0u, mk(6, true, 2), 0 },
            { "NR switch-off alone: the running graph minus NR", NrOff, nrOn(mk(8, false, 1)), nrOn(mk(4, true, 2)), 0, 0, 0, true, true, 32u, mk(8, false, 1), 0 },
            { "no NR switch-off due: the plan stays", NrOff, nrOn(mk(8, false, 1)), nrOn(mk(4, true, 2)), 0, 0, 0, false, false, 0u, nrOn(mk(4, true, 2)), 0 },
            { "while the cap stays: a VSR level raise (1 -> 4) waits (P624 Left c)", CapHeld, lv(mk(4, false, 1), 1), mk(4, false, 1), 4, 4, 4, false, false, 16u, lv(mk(4, false, 1), 1), 4 },
            { "cap step while the running upscaler is struck: its replacement goes in, the rest stays (R-fix1b)", CapStep, mk(8, false, 1), mk(4, true, 2), 4, 0, 0, false, false, 14u, asKept(mk(4, true, 1)), 4, true },
        };
        const auto runKeep = [&](const KeepRow& w, pm::Choice& c) {
            PS next = w.next;
            pm::KeepFacts<PS> f{ w.cur, running, s }; f.cap = w.cap; f.capApplied = w.capApplied; f.capKeepFor = w.keepFor; f.animeMethod = 6u; f.due = w.due; f.nrDue = w.nrDue; f.lost = w.lost;
            const pm::KeepOut<PS> o = w.kind.cap ? pm::Keep(*w.kind.cap, f, next, c) : pm::Keep(*w.kind.graph, f, next, c);
            return o.kept == w.kept && o.capKeepFor == w.keepForWant && o.cleared == (w.keepFor && !w.keepForWant) && eq(next, w.want);
        };
        for (const KeepRow& w : keeps) {
            pm::Choice c; const bool ok = runKeep(w, c);
            if (!ok) std::printf("  step keep: %s\n", w.name);
            CHECK(ok);
        }
        pm::Choice c0, c1, c2; c1.holdFlags = 78; c1.nr = true;
        CHECK(runKeep(keeps[0], c1) && c1.holdFlags == 72 && c1.srLevel == 4 && c1.fgQuality == 1 && runKeep(keeps[18], c2) && c2.fgProvider == running.fgProvider);   // the choice follows the kept plan; a graph keep keeps the running provider
        KeepRow planted = keeps[0]; planted.kept = 7u;
        CHECK(!runKeep(planted, c0));
    }
}

// a08: the Auto tick's small gates (logic/auto/step/gates.h), one table per gate
namespace {
constexpr uint32_t kFgA = 1, kFgB = 2, kFgNone = ~0u;   // two core method ids and one no method has
struct MethodRow { const char* id; pm::step::MethodFacts f; bool struck; };
bool RunMethodRow(const MethodRow& w) { return pm::step::MethodStruck(w.f) == (w.struck ? pm::MethodOf(w.f.asked) : pm::FgMethod::Auto); }
struct RouteTick { double ms; bool counted, seen; };
struct RouteRow { const char* id; std::vector<RouteTick> ticks; bool held; };
bool RunRouteRow(const RouteRow& w)
{
    pm::RouteDwell d; bool held = false;
    for (const RouteTick& t : w.ticks) held = pm::step::RouteTermHeld(d, { t.counted, t.seen, t.ms });
    return held == w.held;
}
struct SettleRow { const char* id; pm::step::SettleFacts f; uint64_t logged[2]; int seeKey; bool change, line; pm::step::SettlePicture picture; };
bool RunSettleRow(const SettleRow& w)
{
    uint64_t logged[2] = { w.logged[0], w.logged[1] };
    const pm::step::SettleOut o = pm::step::SettleTick(logged, w.f);
    return o.seeKey == w.seeKey && o.change == w.change && o.line == w.line && o.picture == w.picture && (!o.line || logged[w.f.settled ? 1 : 0] == w.f.stamp);
}
struct NrTick { uint64_t meter; bool coreRead; uint64_t core; int cls; bool running, input, newFile; };
struct NrRow { const char* id; pm::NrPreset preset; std::vector<NrTick> ticks; int nrCut; uint64_t cuts; };
bool RunNrRow(const NrRow& w)
{
    pm::step::NrHoldState st; pm::step::NrHoldOut o;
    for (const NrTick& t : w.ticks) o = pm::step::NrHoldTick(st, { t.newFile, t.meter, t.coreRead, t.core, true, w.preset, t.cls, false, t.running, t.input });
    return o.nrCut == w.nrCut && st.cuts == w.cuts;
}
}  // namespace
LOGIC_MODULE(step_gates)
{
    using pm::step::SettlePicture;
    const pm::NrPreset bal = pm::NrPreset::Balanced;
    const MethodRow methods[] = {
        { "another method runs after a fallback: struck for this session", { true, true, kFgA, kFgB }, true },
        { "the running method did not move", { false, true, kFgA, kFgB }, false },
        { "moved, but no fallback", { true, false, kFgA, kFgB }, false },
        { "the asked method is the one that runs", { true, true, kFgB, kFgB }, false },
        { "the ask names no method", { true, true, kFgNone, kFgB }, false },
    };
    const RouteRow routes[] = {
        { "an arm 3 s old the choice did not count: Decide sees the settled term", { { 0, false, false }, { 1000, true, false }, { 4000, true, false } }, true },
        { "9.999 s in that state: still the settled term", { { 0, false, false }, { 1000, true, false }, { 10999, true, false } }, true },
        { "10 s in that state: the live term", { { 0, false, false }, { 1000, true, false }, { 11000, true, false } }, false },
        { "the choice counted it already: the live term", { { 0, false, false }, { 1000, true, true } }, false },
        { "a flap back starts the 10 s again", { { 0, true, false }, { 9000, false, false }, { 10000, true, false }, { 19000, true, false } }, true },
        { "a disarm 3 s old against a choice that counted the route", { { 0, true, true }, { 11000, true, true }, { 14000, false, true } }, true },
    };
    const SettleRow settles[] = {
        { "the plan's class: nothing", { 2, 2, 2, true, 5 }, { 0, 0 }, 2, false, false, SettlePicture::None },
        { "still measuring: the measuring item", { 0, 0, 0, false, 1 }, { 0, 0 }, 0, false, false, SettlePicture::Measure },
        { "a change not settled: Decide sees the plan's class, the check item, one line", { 2, 6, 2, false, 5 }, { 0, 0 }, 6, false, true, SettlePicture::Check },
        { "the same verdict again: no second line", { 2, 6, 2, false, 5 }, { 5, 0 }, 6, false, false, SettlePicture::Check },
        { "settled: the change passes, its own line", { 2, 6, 2, true, 5 }, { 5, 0 }, 2, true, true, SettlePicture::None },
        { "the gate judges another class: the plan's class, no line", { 2, 6, 4, true, 5 }, { 0, 0 }, 6, false, false, SettlePicture::None },
        { "back to measuring: the measuring item, never the check", { 0, 6, 0, false, 7 }, { 0, 0 }, 6, false, true, SettlePicture::Measure },
    };
    const NrRow nrs[] = {
        { "hand-drawn measured while NR runs: held on", bal, { { 0, false, 0, 1, true, false, false } }, 1, 0 },
        { "the meter's cut releases", bal, { { 0, false, 0, 1, true, false, false }, { 1, false, 0, 1, true, false, false } }, 2, 1 },
        { "the core's cut count releases", bal, { { 0, true, 5, 1, true, false, false }, { 0, true, 6, 1, true, false, false } }, 2, 6 },
        { "a new core's lower count is no cut", bal, { { 0, true, 5, 1, true, false, false }, { 0, true, 2, 1, true, false, false } }, 1, 5 },
        { "a count not read is no cut", bal, { { 0, true, 5, 1, true, false, false }, { 0, false, 9, 1, true, false, false } }, 1, 5 },
        { "an input change ends the hold", bal, { { 0, false, 0, 1, true, false, false }, { 0, false, 0, 1, true, true, false } }, 0, 0 },
        { "the class left hand-drawn before the cut", bal, { { 0, false, 0, 1, true, false, false }, { 0, false, 0, 3, true, false, false } }, 0, 0 },
        { "Maximum runs on hand-drawn: no hold", pm::NrPreset::Maximum, { { 0, false, 0, 1, true, false, false } }, 0, 0 },
        { "a new file starts over (the count stays)", bal, { { 0, false, 0, 1, true, false, false }, { 1, false, 0, 1, true, false, false }, { 1, false, 0, 1, true, false, true } }, 1, 1 },
    };
    for (const MethodRow& w : methods) { const bool ok = RunMethodRow(w); if (!ok) std::printf("  step gates, method: %s\n", w.id); CHECK(ok); }
    for (const RouteRow& w : routes) { const bool ok = RunRouteRow(w); if (!ok) std::printf("  step gates, route: %s\n", w.id); CHECK(ok); }
    for (const SettleRow& w : settles) { const bool ok = RunSettleRow(w); if (!ok) std::printf("  step gates, settle: %s\n", w.id); CHECK(ok); }
    for (const NrRow& w : nrs) { const bool ok = RunNrRow(w); if (!ok) std::printf("  step gates, NR: %s\n", w.id); CHECK(ok); }
    // the tick's yes / no rules: the input change (its two readers differ in one argument: whether the cap's change counts), the route
    // watch's read, the meter in play
    using pm::step::CapChange; using pm::FgMethod;
    const auto in = [](int cap, bool enable, double hz, bool fps, CapChange c) { pm::Settings a, s; s.autoCap = cap; s.enable = enable; pm::Display d, ad; d.refreshHz = hz; ad.refreshHz = 60.0; return pm::step::InputMoved(s, a, d, ad, fps, c); };
    const auto alone = [](int cap, bool enable) { pm::Settings a, s; s.autoCap = cap; s.enable = enable; pm::Display d; return pm::step::CapAlone(s, a, d, d); };
    const auto only = [](bool capAlone, bool ask, int moved) { return pm::step::CapOnlyInput(capAlone, ask, moved); };
    const auto meter = [](bool enable, int nr, int deband, pm::VsrStyle v, pm::HdrBoost b) { pm::Settings s; s.enable = enable; s.cleanUp = nr; s.deband = deband; s.vsrStyle = v; s.hdrBoost = b; return pm::step::MeterInPlay(s); };
    const pm::VsrStyle vStd = pm::VsrStyle::Standard; const pm::HdrBoost bOff = pm::HdrBoost::Off;
    const auto held = [](bool armed, double ms, pm::LadderPos p) { return pm::UpgradeDidNotHold(armed, ms, p); };
    const auto late = [](int64_t up, int64_t ad, bool same) { return pm::UpgradeWatchStart(up, ad, same) == ad; };
    const auto mv = [](uint32_t mult, uint32_t backend, uint32_t q, uint32_t sr, uint32_t srQ, bool grow) { PushCoreSettings c{}, n{}; c.multiplier = 3; c.vfgQuality = 1; c.sr = 1; c.srQuality = 3; n.multiplier = mult; n.fgBackend = backend; n.vfgQuality = q; n.sr = sr; n.srQuality = srQ; return pm::step::PlanMoveOf(c, n, grow); };
    const auto& K = pm::step::kParams; const auto cw = [&K](double g, bool cc, double cs, bool up, double pred, bool failed, double fs, bool freed = false) { return pm::step::CostPathWaits({ g, cc, cs, up, pred, 100.0, failed, fs, freed }); };
    const auto hk = [](bool inputs, bool swap, uint32_t mult) { PushCoreSettings c{}, n{}; c.multiplier = 3; c.holdFlags = 1; n.multiplier = mult; n.holdFlags = 9; const pm::HoldsKeepOut o = pm::HoldsKeep(c, n, inputs, swap); return std::pair{ o, n.holdFlags }; };
    const double mid = (pm::step::kParams.upgradeWatchFromMs + pm::step::kParams.upgradeWatchMs) / 2;
    // a10: the tick's one entry (pm::step::TickDecide): the window's facts as set, judged with the lock unless named; exit, reason and trace feed
    const auto tick = [](bool judged, bool flushed, bool running, int grace, uint64_t pres, uint64_t late, bool hold) { pm::step::TickFacts f = VisFacts(); f.judged = f.lock = judged; f.brk.any = flushed; f.w.running = running; f.w.grace = grace; f.w.w.pres = pres; f.w.w.late = late; f.w.w.holdExcused = hold; f.m.pres = pres; f.m.late = late; return Tick({}, f); };
    const auto is = [](const pm::step::TickOut& o, pm::step::Exit x, const char* why, int feed) { return o.exit == x && o.feed == feed && std::string_view(o.why ? o.why : "") == why; };
    using pm::step::Exit;
    // a10 (S2b): the Auto tick's exits (pm::step::AutoGate): the facts as named, the rest at their passing defaults
    using AX = pm::step::AutoExit; const auto og = [](auto set) { pm::step::AutoFacts f; set(f); return pm::step::AutoGate(f); }; const auto ag = [&](auto set) { return og(set).exit; };
    const auto upBack = [](pm::step::AutoFacts& f) { f.upArmed = true; f.upSinceMs = (pm::step::kParams.upgradeWatchFromMs + pm::step::kParams.upgradeWatchMs) / 2; f.upPos.level = 1; };
    const auto retry = [](pm::step::AutoFacts& f, uint64_t key, double nowMs) { f.retry.Fail(7, 0); f.retryKey = key; f.retryNowMs = nowMs; };   // plan 7's swap failed at 0
    const auto nrKeep = [] { for (int m = 0; m < 16; ++m) { const bool i = m & 1, r = m & 2, g = m & 4, n = m & 8; if (pm::step::NrKeepDue(i, r, g, n) != (n && !i && !r && !g)) return false; } return true; };
    // the apply rule for a grown route term (RouteGrowthApplies): a lower multiplier, or a lower FG quality at the same multiplier and method
    const auto grCh = [](int m, pm::FgMethod f, int q, int sr) { pm::Choice c; c.multiplier = m; c.fgMethod = f; c.fgQuality = q; c.srLevel = sr; return c; };
    const pm::Choice grR = grCh(5, FgMethod::Vfg, 2, 4), grD0 = grCh(5, FgMethod::Dlssg, 0, 4), grDl = grCh(5, FgMethod::Dlssg, pm::kDlssgLiteQ, 4);
    // P455 (g): the per-window admission CSV line's columns (a quoted reason with a comma counts once) against its header's
    const auto csvCols = [] {
        pm::AdmCsvRow r; r.scr.expected = 60; r.scr.drawn = 52; r.scr.qpOk = r.scr.costKnown = r.scr.costOver = true; r.gate = pm::ScrWhy::CostAndScreen; r.suspicion = 1;
        char buf[1024]; const int len = pm::AdmCsvLine(buf, sizeof buf, r, "down", "history pushed, judged");
        const auto cols = [](const char* s) { int c = 1; bool inQ = false; for (; *s && *s != '\n'; ++s) { if (*s == '"') inQ = !inQ; else if (*s == ',' && !inQ) ++c; } return c; };
        return len > 0 && len < int(sizeof buf) && cols(pm::kAdmCsvHeader) == 51 && cols(buf) == 51;
    };
    const auto scrExp = [](int level) { return pm::ScrExpected(33.367, 8, level, 240.0, 250.0); };   // P455 (e): 29.97 x 8 at 240 Hz, 250 ms windows
    const auto memoAsk = [](bool nrAuto, bool runs, bool off, int64_t file, int left) { bool spent = false; const int r = pm::NrMemoAsk(nrAuto, runs, off, file, left, &spent); return r + 10 * spent; };   // + 10: spent
    const auto memoStart = [](int state, int64_t of, int64_t file, bool nrAuto, int left) { bool spent = false; const int r = pm::NrMemoStart(state, of, file, nrAuto, left, &spent); return r + 10 * spent; };
    const YesNoRow yn[] = {
        { "auto: the gates in the loop's order", ag([](auto&) {}) == AX::Apply && ag([](auto& f) { f.quick = true; f.display = false; }) == AX::Quick && ag([](auto& f) { f.dropped = true; f.nowWord.epoch = 1; }) == AX::Dropped && ag([&](auto& f) { f.nowWord.epoch = 1; upBack(f); }) == AX::Stale && ag([](auto& f) { f.lateral = f.up = true; f.tickWord.pos.level = 1; }) == AX::Lateral, true },
        { "auto: a raise whose only input is a cap lift (the ladder's or the delivery's) waits at level 1; on rung 2 it passes, past a failed upgrade's bar and the cost wait (P624 W2, P640 3)", [&] { const auto l = [&](int level) { return ag([&](auto& f) { f.up = f.inputs = f.inputsBase = f.capOnlyInput = f.capAlone = f.failed = f.cost.up = f.cost.failed = true; f.partSame = false; f.tickWord.pos = f.nowWord.pos = { level, level == 0, false }; }); }; return l(1) == AX::UpgradeHeld && l(0) == AX::Apply; }(), true },
        { "auto: a lateral trade stays as it runs; an input, a content settle or over budget applies it (P583)", [&] { const auto l = [&](auto set) { return ag([&](auto& f) { f.lateral = true; set(f); }); }; return l([](auto&) {}) == AX::Lateral && l([](auto& f) { f.inputs = true; }) == AX::Apply && l([](auto& f) { f.contentChange = true; }) == AX::Apply && l([](auto& f) { f.overNow = true; }) == AX::Apply; }(), true },
        { "auto: the NR keep is the NR cut path (all 16 input cases)", nrKeep(), true },
        // c02b (C02-3): the NR cut hold's gates (W3c), out of auto_test
        { "NR cut hold: the switch-off is due only released (2) with NR still running (W3c-2)", pm::NrCutDue(2, true) && !pm::NrCutDue(2, false) && !pm::NrCutDue(1, true) && !pm::NrCutDue(0, true) && !pm::NrCutDue(0, false), true },
        { "NR cut hold: no multiplier raise rides a due switch-off; a step-down applies (W3c-3)", pm::NrDueRouteMultiplier(true, 3, 4) == 3 && pm::NrDueRouteMultiplier(true, 4, 3) == 3 && pm::NrDueRouteMultiplier(true, 3, 3) == 3 && pm::NrDueRouteMultiplier(false, 3, 4) == 4 && pm::NrDueRouteMultiplier(false, 4, 3) == 3, true },
        { "grace: a severe window (6 late and more than half) still counts", pm::GraceSevere(6, 7) && pm::GraceSevere(5, 6) && !pm::GraceSevere(4, 5) && !pm::GraceSevere(8, 7), true },
        { "Deliver-stall line (P302): a quick start's overlap and a swap each by their name", pm::SwapSpanTag(true, 412.4) == ", quick start +412 ms" && pm::SwapSpanTag(false, 1862.0) == ", swap +1862 ms", true },
        { "NR cut hold: a did-not-hold revert never brings NR back once released (W3c-3)", !pm::NrRevertNr(2, true) && !pm::NrRevertNr(2, false) && pm::NrRevertNr(1, true) && pm::NrRevertNr(0, true) && !pm::NrRevertNr(0, false), true },
        { "auto: the route's failed-upgrade bar only on the route path, the cost wait only on the regular path", ag([](auto& f) { f.routeDue = f.failed = true; f.partSame = false; }) == AX::RouteBarred && ag([](auto& f) { f.partSame = false; }) == AX::CostWaits && ag([](auto& f) { f.routeDue = true; f.partSame = false; }) == AX::Apply && ag([](auto& f) { f.inputs = f.failed = true; f.partSame = false; }) == AX::Apply, true },
        // S2d: the four gates AutoGate now rules from the loop's facts; S2e: the swap retry from a copy of its state
        { "auto: stale when the word's epoch, cap or cost ask moved since the tick's read; equal words pass", ag([](auto& f) { f.nowWord.epoch = 1; }) == AX::Stale && ag([](auto& f) { f.nowWord.cap = 4; }) == AX::Stale && ag([](auto& f) { f.nowWord.costAsk = 2; }) == AX::Stale && ag([](auto& f) { f.tickWord = f.nowWord = { 7, { 1, true, false }, 4, 2, true }; }) == AX::Apply, true },
        { "auto: an upgrade did not hold only when watched, inside the window, on a live rung", ag(upBack) == AX::UpgradeBack && ag([&](auto& f) { upBack(f); f.upArmed = false; }) == AX::Apply && ag([&](auto& f) { upBack(f); f.upPos.level = 0; }) == AX::Apply, true },
        // a12: the host asks AutoGate at each gate on the facts filled so far: an exit is ruled by the facts up to its gate, and an early exit hands the retry back as read
        { "auto: an exit is ruled by the facts up to its gate (later gates' facts change nothing) and an early exit returns the retry unchanged (a12)", [&] {
            const auto late = [&](pm::step::AutoFacts& f) { f.same = f.up = f.routeDue = f.failed = true; f.partSame = false; retry(f, 7, 4999); };
            pm::step::SwapRetry s7; s7.Fail(7, 0); const pm::step::AutoOut q = og([&](auto& f) { late(f); f.quick = true; });
            return q.exit == AX::Quick && q.retry == s7 && ag([&](auto& f) { late(f); f.nowWord.epoch = 1; }) == AX::Stale && ag([&](auto& f) { late(f); upBack(f); f.upPos.level = 2; }) == AX::UpgradeBack
                && ag([&](auto& f) { late(f); f.display = false; }) == AX::NoDisplay && ag(late) == AX::SameLeave; }(), true },
        // e04b: the tick past its stations (pm::step::AutoTick, one AutoGate ask on the full facts)
        { "auto tick: an input change takes the rate as seen and ends on the same graph (e04b)", [&] {
            struct TP : PushCoreSettings { uint32_t plan = 0; }; pm::step::AutoTickIn<TP> in; in.s.autoCap = 2; in.rateSerial = 3; in.rateSeen = 1;
            const auto t = pm::step::AutoTick(in, [](const TP&, bool) { return pm::step::TickKey{}; });
            return t.af.inputs && t.af.rateSame && t.rateSeen == 3 && t.o.exit == AX::SameLeave; }(), true },
        { "auto tick: the applied plan's upscaler is struck: an input beside the ladder ask (the seamless swap), not a settings input (R-fix1b)", [&] {
            struct TP : PushCoreSettings { uint32_t plan = 0; }; pm::step::AutoTickIn<TP> in; in.next.srMethod = PUSHCORE_SR_METHOD_FSR; in.next.sr = in.cur.sr = 1;
            const auto run = [&](int moved) { in.moved = moved; return pm::step::AutoTick(in, [](const TP&, bool) { return pm::step::TickKey{}; }); };
            const auto t = run(pm::kLostMoved), u = run(0);
            return t.af.inputs && !t.af.inputsBase && t.next.srMethod == PUSHCORE_SR_METHOD_FSR && !u.af.inputs; }(), true },
        { "auto tick: a new graph after the tick's word read (the word's epoch moved, an input change with it) ends stale, the retry as read (e04b)", [&] {
            struct TP : PushCoreSettings { uint32_t plan = 0; }; pm::step::AutoTickIn<TP> in; in.s.autoCap = 2; in.af.nowWord.epoch = 1; in.af.retry.Fail(7, 0);
            const auto t = pm::step::AutoTick(in, [](const TP&, bool) { return pm::step::TickKey{ 7 }; });
            return t.o.exit == AX::Stale && t.o.retry == in.af.retry; }(), true },
        { "auto tick: a refused holds-only swap writes the running holds and the refusal at once: a tick that reads the holds keeps them, no swap (E04-14)", [&] {
            PushCoreSettings pend{}, app{}, next{}; pend.holdFlags = app.holdFlags = next.holdFlags = 5; bool refused = false; pm::KeepRunningHolds(pend, app, 3u, refused);
            const auto k = pm::HoldsKeep(app, next, false, !refused); return pend.holdFlags == 3 && k.kept && !k.swap && next.holdFlags == 3; }(), true },
        { "settings read: the first tick after create reads, the serial as at create (an Auto run starts unread) (E04-16)", [] { const auto r = pm::step::SettingsReadStep(pm::step::SettingsSeen{}, 0); return r.read && r.serial == 0 && r.sinceRead == 0; }(), true },
        { "settings read: a save between create and StartAuto or during the run (the serial moved) reads at the next visit (E04-16)", [] { const auto r = pm::step::SettingsReadStep(pm::step::SettingsSeen{ 5, 0 }, 6); return r.read && r.serial == 6; }(), true },
        { "settings read: StopAuto/StartAuto: the new run reads at its first visit though the serial did not move (E04-16)", [] { const auto a = pm::step::SettingsReadStep(pm::step::SettingsSeen{}, 5); return a.read && !pm::step::SettingsReadStep(a, 5).read && pm::step::SettingsReadStep(pm::step::SettingsSeen{}, 5).read; }(), true },
        { "settings read: another writer without a serial bump is read settingsReadTicks visits after the last read, not before (E04-16)", [] { pm::step::SettingsSeen v{ 5, 0 }; for (uint32_t i = 1; i < pm::step::kParams.settingsReadTicks; ++i) if ((v = pm::step::SettingsReadStep(v, 5)).read) return false; return pm::step::SettingsReadStep(v, 5).read; }(), true },
        { "auto: the same graph always ends the tick", ag([](auto& f) { f.same = true; }) == AX::SameLeave && ag([](auto& f) { f.same = f.inputs = true; }) == AX::SameLeave, true },
        { "auto: an upgrade waits off full; a held lowering's end is a cap-only input (held at level > 0 only)", ag([](auto& f) { f.up = f.tickWord.pos.rung2On = true; }) == AX::UpgradeHeld && ag([](auto& f) { f.up = f.tickWord.pos.halfOn = true; }) == AX::UpgradeHeld && ag([](auto& f) { f.up = true; f.tickWord.pos.level = 1; }) == AX::UpgradeHeld && ag([](auto& f) { f.up = f.inputs = true; f.tickWord.pos.level = 1; }) == AX::Apply && ag([](auto& f) { f.up = f.heldEnd = true; f.tickWord.pos.level = 1; }) == AX::UpgradeHeld && ag([](auto& f) { f.up = f.heldEnd = f.tickWord.pos.rung2On = true; }) == AX::Apply, true },
        // S6a (user card 12-13 14:5x "Hold steady"): inside the back-off another plan that moves the FG multiplier (a13: the 2x cap plan, a Grow step) waits too
        { "auto: a refused swap's plan waits its back-off, then is asked again (no cost wait); inside the back-off any plan moving the multiplier waits too, and an upgrade's step back that moves it waits unless no generated frames are left (S6b, S6c); an input change, a display move, another plan at the same multiplier, the back-off's end or the last try frees it", [&] {
            const auto other = [&](auto& f) { retry(f, 8, 4999); f.multiplierMoves = true; }; const auto out = [](pm::step::AutoFacts& f) { f.retry.Fail(7, 5000); f.retry.Fail(7, 15000); f.retryKey = 8; f.retryNowMs = 15001; f.multiplierMoves = true; };
            return ag([&](auto& f) { retry(f, 7, 4999); }) == AX::RetryHold && ag([&](auto& f) { retry(f, 7, 5000); f.partSame = false; }) == AX::Apply && ag([](auto& f) { f.partSame = false; }) == AX::CostWaits && ag([&](auto& f) { retry(f, 7, 4999); f.inputsBase = true; }) == AX::Apply && ag([&](auto& f) { retry(f, 7, 4999); f.displayMoved = true; }) == AX::Apply && ag([&](auto& f) { retry(f, 8, 4999); }) == AX::Apply
                && ag(other) == AX::RetryHold && ag([&](auto& f) { other(f); f.growStep = true; }) == AX::RetryHold && ag([&](auto& f) { other(f); f.capOnlyInput = f.inputsBase = true; }) == AX::RetryHold && ag([&](auto& f) { other(f); f.retryNowMs = 5000; }) == AX::Apply
                && ag([&](auto& f) { other(f); f.inputsBase = true; }) == AX::Apply && ag([&](auto& f) { other(f); f.displayMoved = true; }) == AX::Apply && ag([&](auto& f) { other(f); upBack(f); f.upBackMoves = true; }) == AX::RetryHold && ag([&](auto& f) { other(f); upBack(f); f.upBackMoves = true; f.upPos.level = 2; }) == AX::UpgradeBack && ag([&](auto& f) { retry(f, 8, 0); out(f); }) == AX::Apply; }(), true },
        { "auto: the output carries the retry state after its gate, its gate, the due plan's hand-over and the cost-path stamp (S3a)", [&] { using G = pm::step::SwapRetry::Gate; pm::step::SwapRetry s7; s7.Fail(7, 0); const auto h = og([&](auto& f) { retry(f, 7, 4999); }), d = og([&](auto& f) { retry(f, 7, 5000); f.partSame = false; }), r = og([&](auto& f) { retry(f, 7, 4999); f.inputsBase = true; }); const auto c = [&](auto set) { return og(set).costChanged; }; return h.retryGate == G::Hold && h.retry == s7 && d.retryGate == G::Due && d.retry.asked && !d.costChanged && r.retryGate == G::None && r.retry == pm::step::SwapRetry{} && c(upBack) && c([](auto& f) { f.gone = true; }) && c([](auto& f) { f.routeDue = true; f.partSame = false; }) && c([](auto& f) { f.growStep = true; }) && c([](auto& f) { f.nrDue = true; }) && c([](auto& f) { f.partSame = false; f.cost.sinceGraphMs = 1e9; }) && !c([](auto& f) { f.partSame = false; }) && !c([](auto& f) { f.heldEnd = true; }) && !c([](auto&) {}); }(), true },
        { "auto: the output carries the route take: a growth nothing decides or Decide keeps, a disarm that stays, a route due on the same graph or a kept lateral, a barred route, an apply (S3b)", [&] { const auto t = [&](auto set) { return og(set).routeTake; }; return t([](auto& f) { f.grown = true; f.partSame = false; }) && t([](auto& f) { f.grown = f.smootherAuto = true; f.partSame = false; }) && !t([](auto& f) { f.partSame = false; }) && t([](auto& f) { f.gone = true; }) && t([](auto& f) { f.same = f.routeDue = true; }) && !t([](auto& f) { f.same = true; }) && t([](auto& f) { f.lateral = f.routeDue = true; }) && !t([](auto& f) { f.lateral = true; }) && t([](auto& f) { f.routeDue = f.failed = true; }) && t([](auto&) {}) && !t(upBack); }(), true },
        { "auto: the output carries the ladder's cost-seen word and held ask: stored on the same graph (held only when the holds made it same), a held answer taken back once the plan differs, none before (S3b)", [&] { using L = pm::step::LadderSeenAct; const auto same = [](bool pre) { return [pre](pm::step::AutoFacts& f) { f.same = true; f.tickWord.epoch = 5; f.tickWord.costAsk = 2; f.tickWord.costPending = true; f.nowWord = f.tickWord; f.preHoldSame = pre; }; }; const auto h = og(same(false)), s = og(same(true)), a = og([](auto&) {}), b = og(upBack); return h.ladSeen == L::Store && h.heldAsk == 2 && h.ladSeenWord == pm::LadderCostSeenPack({ 5, 2, true, false, true }) && s.ladSeen == L::Store && s.heldAsk == 0 && s.ladSeenWord == pm::LadderCostSeenPack({ 5, 2, true, false, false }) && a.ladSeen == L::Unhold && a.heldAsk == 0 && b.ladSeen == L::None; }(), true },
        { "auto: the output carries the same-graph store: the running graph for this rate, only with no input, the rate as seen, no live rung, no cap, no cost ask, no latched hold (S3c)", [&] { const auto st = [&](auto set) { return og([&](pm::step::AutoFacts& f) { f.same = f.rateSame = true; set(f); f.nowWord = f.tickWord; }).sameStore; }; return st([](auto&) {}) && !st([](auto& f) { f.inputs = true; }) && !st([](auto& f) { f.rateSame = false; }) && !st([](auto& f) { f.tickWord.pos.level = 1; }) && !st([](auto& f) { f.tickWord.cap = 4; }) && !st([](auto& f) { f.tickWord.costAsk = 2; }) && !st([](auto& f) { f.latched = 2; }) && !og([](auto& f) { f.rateSame = true; }).sameStore; }(), true },
        { "auto: the output carries the exit's plan: back to the graph before the upgrade (in place at level 2), the apply's plan with its ladder terms and cost-seen word, the choice on the same graph, the content key on a kept lateral, none on a wait (S3c)", [&] { using S = pm::step::AutoPlanSet; const auto w = [](pm::step::AutoFacts& f) { f.tickWord = f.nowWord = { 6, {}, 0, 3, true }; }; const auto b = og([&](auto& f) { w(f); upBack(f); f.upPos.level = 2; }).plan, a = og([&](auto& f) { w(f); f.capRaw = f.capResolved = 4; f.planUser = f.displayMoved = f.inputsBase = f.holdsViaSwap = true; }).plan, a2 = og([](auto& f) { f.capRaw = 4; f.capResolved = 3; f.inputsBase = f.capAlone = true; }).plan;
            return b.set == S::Back && b.appliedEpoch == 6 && b.appliedAsk == 3 && b.pendAsk == 3 && b.pend && b.noSwap && b.pendEpoch == 0 && b.seenWord == 0 && !b.user && !b.holdsFresh && !b.holdsOnly && b.cap == 0 && a.set == S::Next && a.appliedEpoch == 6 && a.pendEpoch == 6 && a.appliedAsk == 3 && a.seenWord == pm::LadderCostSeenPack({ 6, 3, false, true }) && a.cap == 4 && a.user && a.noSwap && a.holdsFresh && a.holdsOnly && a2.cap == 0 && !a2.holdsFresh && !a2.noSwap && a2.appliedAsk == 0 && a2.seenWord == pm::LadderCostSeenPack({ 0, 0, false, false }) && og([](auto& f) { f.same = true; }).plan.set == S::Choice && og([](auto& f) { f.lateral = f.up = true; f.tickWord.pos.level = 1; f.nowWord = f.tickWord; }).plan.set == S::Content && og([](auto& f) { f.partSame = false; }).plan == pm::step::AutoPlan{} && og(upBack).plan.noSwap == false; }(), true },
        { "auto: the input terms the host and AutoGate read: cap-only for a cap-only input, a lowered ask alone or a held end; fresh for an input other than the cap alone", [] { const auto it = [](auto set) { pm::step::AutoFacts f; set(f); const pm::step::InputTerms t = pm::step::InputTermsOf(f); return t.capOnly * 2 + t.fresh; }; return it([](auto&) {}) == 0 && it([](auto& f) { f.capOnlyInput = f.inputsBase = true; }) == 2 && it([](auto& f) { f.askLowered = true; }) == 2 && it([](auto& f) { f.askLowered = f.inputsBase = true; }) == 1 && it([](auto& f) { f.heldEnd = true; }) == 2; }(), true },
        // S6c (user card 12-13 14:5x "Hold steady": the FG level steady until the retry finishes): what a held plan leaves due, the step back's own move fact, the watch's clock
        { "auto: inside the wait a route switch, a growth step-down or an NR cut that moves the multiplier is held with nothing taken (no route reading, no cost stamp, no plan), so the same facts apply after the back-off; an NR cut that keeps it and a route gone with nothing else due are no FG change and pass (S6c)", [&] {
            const auto in = [&](double now, auto set) { return og([&](pm::step::AutoFacts& f) { retry(f, 8, now); f.multiplierMoves = true; set(f); }); };
            const auto held = [](const pm::step::AutoOut& o) { return o.exit == AX::RetryHold && !o.routeTake && !o.costChanged && o.plan.set == pm::step::AutoPlanSet::None; };
            const auto done = [](const pm::step::AutoOut& o) { return o.exit == AX::Apply && o.routeTake && o.costChanged && o.plan.set == pm::step::AutoPlanSet::Next; };
            const auto r = [](auto& f) { f.routeDue = true; }; const auto g = [](auto& f) { f.grown = f.smootherAuto = f.growStep = true; }; const auto n = [](auto& f) { f.nrDue = true; }; const auto gn = [](auto& f) { f.gone = f.nrDue = true; };
            return held(in(4999, r)) && held(in(4999, g)) && held(in(4999, n)) && held(in(4999, gn)) && done(in(5000, r)) && done(in(5000, g)) && done(in(5000, n)) && done(in(5000, gn))
                && ag([&](auto& f) { retry(f, 8, 4999); n(f); }) == AX::Apply && in(4999, [](auto& f) { f.gone = true; }).exit == AX::RouteStays; }(), true },
        { "auto: inside the wait the step back waits only when it moves the multiplier (PlanMoveOf, the plan half's fact); the watch's clock stops for the wait, so a watch that would end inside it steps back after it (S6c)", [&] {
            const auto w = [&](double now, double since, bool moves) { return ag([&](pm::step::AutoFacts& f) { retry(f, 8, now); f.upArmed = true; f.upSinceMs = since; f.upPos.level = 1; f.upBackMoves = moves; }); };
            return w(4000, mid, false) == AX::UpgradeBack && w(4000, mid, true) != AX::UpgradeBack && w(9000, 12000, true) == AX::UpgradeBack && w(6000, 7000, true) != AX::UpgradeBack && w(9000, 12000, false) != AX::UpgradeBack; }(), true },
        { "replay: a recorded window inside a failed swap's retry wait (record flag kRecRetryWait) is left out as the filter left it; the same window without the flag is judged (S6c)", [] {
            const auto v = [](int extra) { TraceRow r; r.w.mult = 2; r.w.pres = 10; r.rec.has = true; r.rec.flags = pm::kRecAdmOn | pm::kRecActive | pm::kRecRunning | pm::kRecCtl | extra; r.rec.lock = 1; r.rec.graceIn = r.rec.histIn = r.rec.goodIn = 0; int busy = 0; return Classify(r, nullptr, 0, &busy).cls; };
            return v(pm::kRecRetryWait) == Cls::LeftOut && v(0) == Cls::Judged; }(), true },
        // S6b (user card 12-13 14:5x "Hold steady"): a failed swap's retry wait holds the ladder as an open swap does, uncapped (the back-off bounds it)
        { "tick: inside a failed swap's retry wait a bad window is left out (no step, no store, not counted); the catastrophic backstop still steps first", [] {
            const auto run = [](bool wait, bool cat, int& n) { pm::step::TickState s; s.e.histN = 1; s.e.hist[0] = { 10, 10 }; pm::step::TickFacts f = VisFacts(); f.judged = f.lock = true; f.w.running = true; f.w.screenOn = cat; f.w.w.pres = f.w.w.late = 10; f.w.scr.costKnown = f.w.scr.costOver = true; f.w.swap.retryWait = wait;
                const pm::ScrWin miss{ 28, 7, 0, true }; if (cat) { for (int i = 0; i < pm::kScrWins; ++i) s.e.scr.Push(miss); f.w.scr = miss; } n = 0; return Tick(s, f, true, &n); };
            int nw = 0, nj = 0, nb = 0; const pm::step::TickOut w = run(true, false, nw), j = run(false, false, nj), b = run(true, true, nb);
            return w.exit == Exit::SwapHold && nw == 0 && w.s.e.histN == 1 && std::string_view(w.why ? w.why : "") == "left out: a failed swap's retry waits, the ladder takes no step [S6b]"
                && j.exit == Exit::Judged && nj == 1 && b.exit == Exit::Backstop && nb == 1; }(), true },
        { "tick: not judged before the flush (history reset)",is(tick(false, true, true, 0, 10, 0, false), Exit::NotJudged, "not judged: admission off, single multiplier, reloading or not active (history reset)", -1), true },
        { "tick: the flush before the window (a flushed tick that is not running is a flush)", is(tick(true, true, false, 0, 10, 0, false), Exit::Flush, "flush or rate change (history reset)", -1), true },
        { "tick: a grace window left out (not severe); a late window after a held pair left out apart (feed 0)", is(tick(true, false, true, 2, 10, 1, false), Exit::Grace, "grace window, left out (not severe)", 2) && is(tick(true, false, true, 0, 10, 1, true), Exit::HoldExcuse, "left out: hold excuse", 0), true },
        { "tick: a clean judged window at full groups keeps", is(tick(true, false, true, 0, 10, 0, false), Exit::Judged, "history pushed, keep", 2), true },
        { "tick: the rung-2 poll: rung 2 off where the fast model is not loaded, only from a locked window's stats and only when on (S3c)", [] { const auto p = [](bool stats, bool avail, bool on) { pm::step::TickState s; s.r.ctl.pos.rung2On = on; pm::step::TickFacts f = VisFacts(); f.judged = f.lock = true; f.statsOk = stats; f.r2Avail = avail; f.m.q = 5; return Tick(s, f); }; const auto l = p(true, false, true); return l.lost.kind == pm::step::Move::Rung2Lost && l.lost.r2Was && !l.s.r.ctl.pos.rung2On && l.s.r.rung2Change == 5 && p(false, false, true).lost.kind == pm::step::Move::None && p(true, true, true).lost.kind == pm::step::Move::None && p(true, false, false).lost.kind == pm::step::Move::None; }(), true },
        { "tick: a held rung-2-lost store turns the move's rung 2 off (e04b: the host read the word before the store): the rate-change step down after it was not on rung 2", [] { pm::step::TickState s; s.r.ctl.pos.rung2On = true; pm::step::TickFacts f = VisFacts(); f.judged = f.lock = f.statsOk = f.m.rung2On = true; f.brk = { 1, 1 }; f.r2Avail = f.m.fast = false; f.m.predictedFull = 30.0; f.m.budget = 10.0; f.m.reducedPredicted = 9.0; f.m.q = 5; f.m.freq = 1000.0; const pm::step::TickOut o = Tick(s, f); return o.lost.kind == pm::step::Move::Rung2Lost && o.mv.kind == pm::step::Move::RateDown && !o.mv.r2Was; }(), true },
        { "tick: the store (a12): a held move Commits (the grace set); a lost one keeps the plan's state without Commit and writes its dropped row; a lost poll store goes on; a keep never stores; a grace window takes one", [] {
            using pm::step::Exit; int n = 0;
            pm::step::TickFacts f = VisFacts(); f.judged = f.lock = true; f.brk = { 1, 1 }; f.m.predictedFull = 30.0; f.m.budget = 10.0; f.m.reducedPredicted = 9.0; f.m.q = 5; f.m.freq = 1000.0;
            const pm::step::TickOut held = Tick({}, f, true, &n); const int nHeld = n; n = 0;
            const pm::step::TickOut lost = Tick({}, f, false, &n); const int nLost = n; n = 0;
            pm::step::TickState r2; r2.r.ctl.pos.rung2On = true; f.statsOk = true; f.r2Avail = false;
            const pm::step::TickOut poll = Tick(r2, f, false, &n); const int nPoll = n; n = 0;
            f.brk = { 1, 0 }; f.statsOk = false; const pm::step::TickOut keep = Tick({}, f, true, &n);
            return held.mv.kind == pm::step::Move::RateDown && held.held && nHeld == 1 && held.s.p.changes == 1 && held.grace == pm::step::kParams.graceDown && std::string_view(held.why) == "playback rate change: stepped down (history reset)"
                && lost.dropped && !lost.held && nLost == 1 && lost.s.brk == pm::step::Breaks{} && lost.s.p.changes == 0 && lost.grace == -1 && lost.feed == -1 && std::string_view(lost.why) == "rate change step dropped: a new graph came in"
                && nPoll == 2 && poll.lost.kind == pm::step::Move::None && poll.exit == Exit::Flush && poll.dropped
                && n == 0 && keep.exit == Exit::Flush && !keep.held && !keep.dropped
                && Tick({}, [] { pm::step::TickFacts g = VisFacts(); g.judged = g.lock = true; g.w.running = true; g.w.grace = 2; g.w.w.pres = 10; g.w.w.late = 1; return g; }()).grace == 1; }(), true },
        { "tick: a Held move never reaches the store, on each way to Held (post-land, pending step, pending cost ask; after a held poll store only the poll's); without a hold the same bad window stores once (S4c)", [] {
            using pm::step::Move; pm::step::TickFacts f = VisFacts(); f.judged = f.lock = true; f.w.running = true; f.w.w.pres = f.w.w.late = 10; f.w.scr.costKnown = f.w.scr.costOver = true;   // with hist[0] late too: two bad windows over the budget
            const auto run = [&](auto set, int& n) { pm::step::TickState s; s.e.histN = 1; s.e.hist[0] = { 10, 10 }; pm::step::TickFacts g = f; set(s, g); n = 0; return Tick(s, g, true, &n); };
            const auto held = [&](auto set) { int n; const pm::step::TickOut o = run(set, n); return n == 0 && o.exit == Exit::Judged && o.mv.kind == Move::Held && !o.why && !o.held && !o.dropped; };
            int nc, np; const pm::step::TickOut c = run([](auto&, auto&) {}, nc), p = run([](auto& s, auto& g) { s.r.ctl.pending = s.r.ctl.pos.rung2On = true; g.statsOk = true; g.r2Avail = false; }, np);
            return held([](auto&, auto& g) { g.m.landSerial = 1; g.m.sinceLandMs = 0.0; }) && held([](auto& s, auto&) { s.r.ctl.pending = true; }) && held([](auto& s, auto&) { s.r.ctl.costPending = true; })
                && nc == 1 && c.held && np == 1 && p.lost.kind == Move::Rung2Lost && p.mv.kind == Move::Held && !p.held; }(), true },
        { "input: nothing moved", in(0, true, 60.0, false, CapChange::Counts), false },
        { "input: the cap alone moved, read where the cap counts (the apply half)", in(3, true, 60.0, false, CapChange::Counts), true },
        { "input: the cap alone moved, read where it is apart (the NR hold)", in(3, true, 60.0, false, CapChange::Apart), false },
        { "input: a setting moved beside the cap", in(3, false, 60.0, false, CapChange::Apart), true },
        { "input: the display moved", in(0, true, 120.0, false, CapChange::Apart), true },
        { "input: the source's rate moved", in(0, true, 60.0, true, CapChange::Apart), true },
        { "cap only input: the cap alone moved, no ask, no source move", only(alone(3, true), false, 0), true },
        { "cap only input: a ladder ask beside it", only(alone(3, true), true, 0), false },
        { "cap only input: the source's rate moved beside it", only(alone(3, true), false, pm::kFpsMoved), false },
        { "cap only input: the seen cadence alone moved beside it", only(alone(3, true), false, pm::kSeenMoved), false },
        { "cap only input: a setting moved beside the cap (not the cap alone)", only(alone(3, false), false, 0), false },
        { "anime upscaler: runs", pm::step::AnimeSrRuns(true, 3, 2.5), true },
        { "anime upscaler: the stats did not answer", pm::step::AnimeSrRuns(false, 3, 2.5), false },
        { "anime upscaler: no model of the table", pm::step::AnimeSrRuns(true, uint32_t(pm::kAnimeSrModels), 2.5), false },
        { "anime upscaler: no time measured", pm::step::AnimeSrRuns(true, 3, 0.0), false },
        { "held share: counts from the floor of tested frames", pm::step::HeldShareCounts(true, pm::step::kParams.heldShareMinTested), true },
        { "held share: the test does not run on this graph", pm::step::HeldShareCounts(false, pm::step::kParams.heldShareMinTested), false },
        { "held share: one frame below the floor", pm::step::HeldShareCounts(true, pm::step::kParams.heldShareMinTested - 1), false },
        { "route read: the running full graph counts", pm::step::RouteReadValid(true, { true, false, false, false }), true },
        { "route read: the stats did not answer", pm::step::RouteReadValid(false, { true, false, false, false }), false },
        { "route read: not active", pm::step::RouteReadValid(true, { false, false, false, false }), false },
        { "route read: during a reload", pm::step::RouteReadValid(true, { true, true, false, false }), false },
        { "route read: settings pending", pm::step::RouteReadValid(true, { true, false, true, false }), false },
        { "route read: a fault", pm::step::RouteReadValid(true, { true, false, false, true }), false },
        { "route growth: 10x -> 5x applies", pm::RouteGrowthApplies(10u, 5u), true },
        { "route growth: 10x -> 10x does not", pm::RouteGrowthApplies(10u, 10u), false },
        { "route growth: 5x -> 6x does not", pm::RouteGrowthApplies(5u, 6u), false },
        { "route growth: 2x -> 1x applies", pm::RouteGrowthApplies(2u, 1u), true },
        { "route growth: VFG, a lower quality at the same multiplier", pm::RouteGrowthApplies(grR, grCh(5, FgMethod::Vfg, 1, 4)), true },
        { "route growth: VFG, a higher quality", pm::RouteGrowthApplies(grCh(5, FgMethod::Vfg, 1, 4), grR), false },
        { "route growth: the same quality", pm::RouteGrowthApplies(grR, grR), false },
        { "route growth: a VSR change alone", pm::RouteGrowthApplies(grR, grCh(5, FgMethod::Vfg, 2, 2)), false },
        { "route growth: a lower multiplier", pm::RouteGrowthApplies(grR, grCh(4, FgMethod::Vfg, 2, 4)), true },
        { "route growth: another method", pm::RouteGrowthApplies(grR, grCh(5, FgMethod::PushFlow, 1, 4)), false },
        { "route growth: DLSS-G -> FG Lite", pm::RouteGrowthApplies(grD0, grDl), true },
        { "route growth: FG Lite -> DLSS-G", pm::RouteGrowthApplies(grDl, grD0), false },
        { "route growth: PushFlow, a lower quality", pm::RouteGrowthApplies(grCh(5, FgMethod::PushFlow, 2, 4), grCh(5, FgMethod::PushFlow, 0, 4)), true },
        { "meter: nothing it would key is on Auto", meter(true, pm::kNrCustom, pm::kOff, vStd, bOff), false },
        { "meter: Neural Rendering on its Auto", meter(true, pm::kNrAuto, pm::kOff, vStd, bOff), true },
        { "meter: deband on Auto", meter(true, pm::kOff, pm::kAuto, vStd, bOff), true },
        { "meter: the upscaler's style on Auto", meter(true, pm::kOff, pm::kOff, pm::VsrStyle::Auto, bOff), true },
        { "meter: the HDR boost on Auto", meter(true, pm::kOff, pm::kOff, vStd, pm::HdrBoost::Auto), true },
        { "meter: PushMPC off", meter(false, pm::kNrAuto, pm::kAuto, pm::VsrStyle::Auto, pm::HdrBoost::Auto), false },
        { "upgrade watch: off full on a level inside the window", held(true, mid, { 1, false, false }), true },
        { "upgrade watch: rung 2 inside the window", held(true, mid, { 0, true, false }), true },
        { "upgrade watch: the half inside the window", held(true, mid, { 0, false, true }), true },
        { "upgrade watch: at full groups", held(true, mid, { 0, false, false }), false },
        { "upgrade watch: at the window's start", held(true, pm::step::kParams.upgradeWatchFromMs, { 1, false, false }), false },
        { "upgrade watch: at the window's end", held(true, pm::step::kParams.upgradeWatchMs, { 1, false, false }), false },
        { "upgrade watch: no upgrade watched", held(false, mid, { 1, false, false }), false },
        { "upgrade watch: a late take-over of the same graph restarts it", late(100, 200, true), true },
        { "upgrade watch: a late take-over of another graph does not", late(100, 200, false), false },
        { "upgrade watch: a take-over before the upgrade does not", late(200, 100, true), false },
        { "upgrade watch: no upgrade, nothing to restart", late(0, 200, true), false },
        { "upgrade watch: an upgrade arms it", pm::UpgradeWatchArms(true, false, false), true },
        { "upgrade watch: not with an input change", pm::UpgradeWatchArms(true, true, false), false },
        { "upgrade watch: not at the held ask's end", pm::UpgradeWatchArms(true, false, true), false },
        { "VS memo, W4h: asked with 2 re-adds left or none passed (a file's first add)", memoAsk(true, true, true, 5, 2) == 1 && memoAsk(true, true, true, 5, -1) == 1, true },
        { "VS memo, W4h: fewer re-adds: not asked, spent (the mid-shot switch-off)", memoAsk(true, true, true, 5, 1) == 10 && memoAsk(true, true, true, 5, 0) == 10, true },
        { "VS memo, W4h: not asked, not spent: NR off Auto, NR not running, the pick on, no known file", memoAsk(false, true, true, 5, 2) + memoAsk(true, false, true, 5, 2) + memoAsk(true, true, false, 5, 2) + memoAsk(true, true, true, -1, 2) == 0, true },
        { "VS memo, W4h: an instance starts with the same file's state", memoStart(1, 5, 5, true, -1) == 1 && memoStart(2, 5, 5, true, 0) == 2 && memoStart(1, 5, 5, true, 1) == 1, true },
        { "VS memo, W4h: another or no known file, or NR off Auto: from 0", memoStart(1, 5, 6, true, -1) + memoStart(1, -1, -1, true, -1) + memoStart(1, 5, 5, false, -1) == 0, true },
        { "VS memo, W4h: a hold with no re-add left is dropped, spent", memoStart(1, 5, 5, true, 0) == 10, true },
        { "upgrade watch: no upgrade, no watch", pm::UpgradeWatchArms(false, false, false), false },
        { "rate recall: a rate this playback ran before, hold latched once", pm::RateRecallAsks(true, true, true, 0, 1), true },
        { "rate recall: no input change", pm::RateRecallAsks(false, true, true, 0, 1), false },
        { "rate recall: the rate did not move", pm::RateRecallAsks(true, false, true, 0, 1), false },
        { "rate recall: other settings or display", pm::RateRecallAsks(true, true, false, 0, 1), false },
        { "rate recall: under a cost ask", pm::RateRecallAsks(true, true, true, 4, 1), false },
        { "rate recall: the hold latched", pm::RateRecallAsks(true, true, true, 0, 2), false },
        { "route: a switch is due, nothing taken", pm::step::RouteVerdictsOf(true, false, true, false, false).due && !pm::step::RouteVerdictsOf(true, false, true, false, false).take, true },
        { "route: a growth under Smoother Auto is decided", pm::step::RouteVerdictsOf(false, true, true, false, false).grew, true },
        { "route: a growth under a fixed Smoother is taken", pm::step::RouteVerdictsOf(false, true, false, false, false).take, true },
        { "route: a growth under a forced multiplier is taken", pm::step::RouteVerdictsOf(false, true, true, true, false).take, true },
        { "lateral: q1 L3 -> q0 L4 at one multiplier and method, no upgrade", mv(3, 0, 0, 1, 4, false).lateral && !mv(3, 0, 0, 1, 4, false).up, true },
        { "lateral: a growth step is neither lateral nor up", mv(3, 0, 0, 1, 4, true).lateral || mv(3, 0, 0, 1, 4, true).up, false },
        { "lateral: not at another multiplier (a multiplier move, S6a; one multiplier is none)", mv(4, 0, 0, 1, 4, false).lateral || !mv(4, 0, 0, 1, 4, true).multiplier || mv(3, 2, 0, 1, 4, false).multiplier, false },
        { "lateral: not to another method", mv(3, 2, 0, 1, 4, false).lateral, false },
        { "lateral: the trade back too (q1 L3 -> q2 L2)", mv(3, 0, 2, 1, 2, false).lateral, true },
        { "lateral: not one-sided (q0 L3, q1 L4, q2 L3), not both the same way (q2 L4, q0 L2)", mv(3, 0, 0, 1, 3, false).lateral || mv(3, 0, 1, 1, 4, false).lateral || mv(3, 0, 2, 1, 3, false).lateral || mv(3, 0, 2, 1, 4, false).lateral || mv(3, 0, 0, 1, 2, false).lateral, false },
        { "lateral: not without the upscaler", mv(3, 0, 0, 0, 4, false).lateral, false },
        { "up: a higher FG quality alone", mv(3, 0, 2, 1, 3, false).up, true },
        { "cost waits: none at every bound (graph, cost change, budget share, failed bar)", cw(K.graphWaitMs, true, K.costChangeWaitMs, true, 100.0 * K.upgradeBudgetFrac, true, K.failedUpgradeBarMs), false },
        { "cost waits: a young graph", cw(K.graphWaitMs - 1, false, 0, false, 0, false, 0), true },
        { "cost waits: a recent cost change", cw(K.graphWaitMs, true, K.costChangeWaitMs - 1, false, 0, false, 0), true },
        { "cost waits: no cost change yet, no failed try", cw(K.graphWaitMs, false, 0, true, 0, false, 0), false },
        { "cost waits: an upgrade over the budget's share", cw(K.graphWaitMs, false, 0, true, 100.0 * K.upgradeBudgetFrac + 1, false, 0), true },
        { "cost waits: no upgrade, over the share and barred, goes", cw(K.graphWaitMs, false, K.costChangeWaitMs, false, 100, true, 0), false },
        { "cost waits: an upgrade whose try failed, barred", cw(K.graphWaitMs, false, 0, true, 0, true, K.failedUpgradeBarMs - 1), true },
        { "cost waits: a count that a break lets move goes at once, on a young graph after a cost change", cw(0, true, 0, true, 0, false, 0, true), false },
        { "cost waits: ... not one whose try failed a moment ago", cw(0, true, 0, true, 0, true, 1, true), true },
        { "auto tick: at a break a plan of another count goes at once, one that moves the quality alone waits its time: one new graph per seek (count.h)", [&] {
            struct TP : PushCoreSettings { uint32_t plan = 0; }; pm::step::AutoTickIn<TP> in; in.af.cost.costChanged = true; in.cur.multiplier = in.next.multiplier = 4; in.cur.vfgQuality = 1; in.next.vfgQuality = 0; in.freed = true;
            const auto run = [&] { return pm::step::AutoTick(in, [](const TP&, bool) { return pm::step::TickKey{}; }).o.exit; };
            const AX quality = run(); in.next.multiplier = 5; const AX count = run(); in.freed = false; return quality == AX::CostWaits && count == AX::Apply && run() == AX::CostWaits; }(), true },
        { "holds swap fresh: an input other than the cap alone", pm::step::HoldsSwapFresh(true, false), true },
        { "holds swap fresh: not without an input", pm::step::HoldsSwapFresh(false, false), false },
        { "holds swap fresh: not for the cap alone", pm::step::HoldsSwapFresh(true, true), false },
        { "route: a disarm with nothing else due keeps the choice; a switch or a due NR switch-off does not", pm::step::RouteVerdictsOf(false, false, true, false, false, true, false).stays && !pm::step::RouteVerdictsOf(true, false, true, false, false, false, false).stays && !pm::step::RouteVerdictsOf(false, false, true, false, false, true, true).stays, true },
        { "ladder ask lowered: pending and below the acted ask; not unpending, equal or raised", pm::LadderAskLowered(VisWalk(), 1, 2, true) && !pm::LadderAskLowered(VisWalk(), 1, 2, false) && !pm::LadderAskLowered(VisWalk(), 2, 2, true) && !pm::LadderAskLowered(VisWalk(), 3, 2, true), true },
        { "apply path: the route's switch (no input), a growth, NR's cut (no input), a held lowering, in that order; else the regular way", pm::step::ApplyPathOf(false, true, true, true, true) == pm::step::ApplyPath::Route && pm::step::ApplyPathOf(true, true, true, true, true) == pm::step::ApplyPath::Grow &&
          pm::step::ApplyPathOf(false, false, false, true, true) == pm::step::ApplyPath::NrCut && pm::step::ApplyPathOf(true, false, false, true, true) == pm::step::ApplyPath::HeldEnd && pm::step::ApplyPathOf(true, true, false, false, false) == pm::step::ApplyPath::None && pm::step::ApplyPathOf(false, false, false, false, false) == pm::step::ApplyPath::None, true },
        { "route dwell: an unsettled switch or disarm is held; not once settled, beside an input, or for a growth", pm::step::RouteDwellHolds(false, false, true) && !pm::step::RouteDwellHolds(true, false, true) && !pm::step::RouteDwellHolds(false, true, true) && !pm::step::RouteDwellHolds(false, false, false), true },
        { "holds alone: through the swap, unchanged", hk(false, true, 3).first.swap && hk(false, true, 3).second == 9, true },
        { "holds alone, no swap: kept as they run", hk(false, false, 3).first.kept && hk(false, false, 3).second == 1, true },
        { "holds alone beside an input change: nothing", hk(true, false, 3).first.kept || hk(true, false, 3).first.swap, false },
        { "holds and a higher multiplier: nothing", hk(false, false, 4).first.kept || hk(false, false, 4).first.swap, false },
        { "route: a growth or a disarm beside an input change is neither decided, taken nor kept", pm::step::RouteVerdictsOf(false, true, true, false, true).grew || pm::step::RouteVerdictsOf(false, true, true, false, true).take || pm::step::RouteVerdictsOf(false, false, true, false, true, true, false).stays, false },
        { "screen gate: the clock expects 60 frames a window at level 0", scrExp(0) == 60, true },
        { "screen gate: 15 at level 1 (the 2X midpoints)", scrExp(1) == 15, true },
        { "screen gate: 7 or 8 at level 2 (source frames only)", scrExp(2) == 7 || scrExp(2) == 8, true },
        { "admission CSV: a line has as many columns as the header (51)", csvCols(), true },
    };
    for (const YesNoRow& w : yn) { if (!YesNoOk(w)) std::printf("  step gates: %s\n", w.id); CHECK(YesNoOk(w)); }
    CHECK(!YesNoOk({ "planted", in(3, true, 60.0, false, CapChange::Apart), true }) && !YesNoOk({ "planted", pm::step::RouteReadValid(true, { true, false, false, true }), true }));
    CHECK(!YesNoOk({ "planted", meter(true, pm::kNrCustom, pm::kOff, vStd, bOff), true }));
    // planted: a wrong expectation is seen in every table
    CHECK(!RunMethodRow({ "planted", { true, true, kFgB, kFgB }, true }) && !RunRouteRow({ "planted", { { 0, false, false }, { 1000, true, false }, { 11000, true, false } }, true }));
    CHECK(!RunSettleRow({ "planted", { 2, 6, 4, true, 5 }, { 0, 0 }, 2, true, false, SettlePicture::None }) && !RunNrRow({ "planted", bal, { { 0, true, 5, 1, true, false, false }, { 0, true, 2, 1, true, false, false } }, 2, 5 }));
}

// each trace of a list file (one path per line) as its lines; false = a listed trace is unreadable (said)
template <class F> bool ForEachTrace(const char* list, F fn)
{
    std::ifstream in(list);
    for (std::string path; std::getline(in, path);) {
        if (!path.empty() && path.back() == '\r') path.pop_back();
        if (path.empty()) continue;
        std::ifstream f(path, std::ios::binary);
        if (!f) { std::printf("cannot read %s\n", path.c_str()); return false; }
        std::vector<std::string> lines;
        for (std::string l; std::getline(f, l);) lines.push_back(l);
        fn(std::filesystem::path(path), lines);
    }
    return true;
}
LOGIC_TOOL(step_replay)   // step_replay <file listing one trace path per line>: coverage per folder + totals; F26: each failing row by "<trace>:<line no>"
{
    if (argc < 1) { std::printf("usage: step_replay <list file>\n"); return 2; }
    std::map<std::string, Tally> per; std::map<std::string, std::string> dates; Tally all, fault; fault.quiet = true;
    if (!ForEachTrace(argv[0], [&](const std::filesystem::path& fp, const std::vector<std::string>& lines) {
        const std::string folder = fp.parent_path().string();
        std::error_code ec; const auto wt = std::filesystem::last_write_time(fp, ec);
        if (!ec) dates[folder] = std::format("{:%Y-%m-%d}", std::chrono::clock_cast<std::chrono::system_clock>(wt));
        all.trace = fp.generic_string(); per[folder].quiet = true; Replay(lines, per[folder]); Replay(lines, all); Replay(lines, fault, 1);
    })) return 2;
    for (auto& [k, what] : all.odd) std::printf("NEW %s %s\n", k.c_str(), what.c_str());
    std::printf("ROWS failing %zu\n", all.odd.size());
    std::printf("folder | run date (file time) | rows | matched | mismatched | undetermined | rejected | identity fails\n");
    for (auto& [k, t] : per) std::printf("%s | %s | %d | %d | %d | %d | %d | %d\n", k.c_str(), dates[k].c_str(), t.rows, t.matched, t.mismatched, t.undetermined, t.rejected, t.identityFail);
    std::printf("TOTAL rows %d plan_rows %d matched %d mismatched %d undetermined %d rejected %d identity_fails %d\n", all.rows, all.plans, all.matched, all.mismatched, all.undetermined, all.rejected, all.identityFail);
    std::printf("LEFT OUT windows: recorded %d, replayed through the tick's path %d; rows with the facts gate's words %d\n", all.leftRec, all.leftRep, all.gateRows);
    for (int c = 0; c < 2; ++c) { const int* b = all.byCap[c]; std::printf("BY CAPTURE %s: rows %d matched %d mismatched %d (window rows %d, R35 lacks %d) undetermined %d\n", c ? "new (entry state after the tick top's Commits, held rows)" : "old", b[0], b[1], b[2] + b[4], b[2], b[4], b[3]); }
    std::printf("SEEDED FAULT (one grace window fewer): matched %d (was %d)\n", fault.matched, all.matched);
    std::printf("undetermined by missing input:\n");
    for (auto& [k, n] : all.missing) std::printf("  %d  %s\n", n, k.c_str());
    std::printf("mismatches by recorded action / why:\n");
    for (auto& [k, n] : all.mism) std::printf("  %d  %s\n", n, k.c_str());
    return ReplayRc(all, fault);
}
// step_modes <list file> (R41): the reload and the late take-over, judged by how each process (a header starts one) ends: on its last window row
// with the record the reload is over and the mode active again (R36's reds never end: their reloading / not-active rows run to the trace's end).
// Per process: window rows, the episodes seen (reloading rows; not-active rows after the first active one), the end; rc 1 = a process ends stuck,
// 3 = no episode ended anywhere (the door did not run: rc 0 says one did). R45: a last window row inside an episode followed by Stop's end mark
// with it over (reload over, mode active: the green state, seen at Stop) is "in flight at Stop", rc 4 (never green, never red); no mark = as before.
// R49: a reload is one from its drain on (kRecDraining); an end mark with the drain bit = Stop cut it there: "abandoned at Stop", rc 4 too
LOGIC_TOOL(step_modes)
{
    if (argc < 1) { std::printf("usage: step_modes <list file>\n"); return 2; }
    int stuck = 0, ended = 0, flight = 0; constexpr int kRel = pm::kRecReloading | pm::kRecDraining, kEp = kRel | pm::kRecActive;   // (flags & kEp) == active: no episode
    const bool read = ForEachTrace(argv[0], [&](const std::filesystem::path& fp, const std::vector<std::string>& lines) {
        int win = 0, rel = 0, idle = 0, last = 0, mark = -1; bool open = false, on = false;   // mark: the end row's flags; -1 = none (all bits: never "over")
        const auto end = [&] {
            const char* how = !win ? "not judged (no window row with the record)" : mark >= 0 && (mark & pm::kRecDraining) ? "abandoned at Stop: the end mark has a drain Stop cut"
                : (last & kEp) != pm::kRecActive && (mark & kEp) == pm::kRecActive ? "in flight at Stop: the end mark has it over and the mode active" : (last & kRel) ? "STUCK: ends reloading"
                : !(last & pm::kRecActive) ? "STUCK: ends not active" : rel || idle ? "episode ended" : "no episode";
            stuck += how[0] == 'S'; ended += how[0] == 'e'; flight += how[0] == 'i' || how[0] == 'a';
            std::printf("%s: windows %d, reloading rows %d, not-active rows after activation %d: %s\n", fp.string().c_str(), win, rel, idle, how);
            win = rel = idle = last = 0; mark = -1; on = false;
        };
        for (const std::string& line : lines) {
            const pm::step::TraceParse p = pm::step::ParseTraceLine(line);
            if (p.kind == pm::step::TraceLine::Header) { if (open) end(); open = true; continue; }
            const pm::step::TraceRec& x = p.row.rec;
            if (p.kind != pm::step::TraceLine::Row || !x.has || x.ev == "plan") continue;
            if (x.ev == "end") { mark = x.flags; continue; }   // a window row after it (Stop, then run again) drops it
            const bool act = x.flags & pm::kRecActive;
            open = true; ++win; rel += (x.flags & kRel) != 0; idle += on && !act; on |= act; last = x.flags; mark = -1;
        }
        if (open) end();
    });
    return !read ? 2 : stuck ? 1 : flight ? 4 : ended ? 0 : 3;
}
