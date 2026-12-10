// step: the stepper's trace reader (tests/contract/step_trace.h) and the sufficiency replay of the admission window classifier
// (the exits of AdmissionTick, filter/src/PushMpcFilter.cpp:5709 at b27e7cc, in order) over recorded filter-adm CSV traces.
// Module = the self-test on embedded rows (identity, reject, known answer, seeded fault); tool step_replay <list file> =
// the same classifier over every listed trace: matched / mismatched / undetermined (with the missing input) per folder.
#include "logic_test.h"
#include "step_trace.h"
#include "logic/auto/step/types.h"
#include "filter/src/PushMpcAdmission.h"
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <vector>

namespace {
using pm::step::TraceRow;
enum class Cls { NotJudged, LeftOut, Judged, Undetermined };
struct Verdict { Cls cls; const char* missing = ""; };

Cls Recorded(const TraceRow& r)
{
    if (r.action == "reset" || r.action.rfind("down (rate change", 0) == 0) return Cls::NotJudged;
    return r.action == "left out" ? Cls::LeftOut : Cls::Judged;
}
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
// a row with the record (flags kRecCtl) goes through the real step (pm::step::Classify): the mode / flush / running / new-graph flags, the lock, the
// core's swap age, the entry grace and the screen gate come from the record; this side keeps only the exits the loop takes before the step (multiplier,
// mode, busy skip, flush). graceAbove = the seeded fault's knob (0 = the code's "grace > 0"); busyRun = the record's busy-lock windows in a row up to
// this one (lock 0 rows since the last lock 1; -1 unknown)
Verdict ClassifyRec(const TraceRow& r, const TraceRow* prev, int graceAbove, int busyRun)
{
    const pm::step::TraceRec& x = r.rec;
    if (!(x.flags & pm::kRecAdmOn) || (x.flags & pm::kRecReloading) || !(x.flags & pm::kRecActive)) return { Cls::NotJudged };
    if (x.lock == 0 && busyRun < pm::kAdmBusyJudgeAfter) return busyRun < 0 ? Verdict{ Cls::Undetermined, "busy run (chain start)" } : Verdict{ Cls::LeftOut };
    if ((x.flags & pm::kRecFlushed) || !(x.flags & pm::kRecRunning)) return { Cls::NotJudged };
    pm::step::Evidence e; pm::step::Pace p; pm::step::WindowFacts f;
    e.scr = Gate(x);   // recorded after this window's push: taken back (the step pushes it again), or the row before where a step reset it at the exit
    if (e.scr.n > 0) { for (int i = 0; i + 1 < e.scr.n; ++i) e.scr.h[i] = e.scr.h[i + 1]; --e.scr.n; }
    else if (prev && prev->rec.has) e.scr = Gate(prev->rec);
    else if (r.w.scr.qpState == 1 && r.w.level < 2 && pm::ScrMissFrac(Scr(r)) > 0.50) return { Cls::Undetermined, "screen gate history (8 windows)" };
    e.histN = x.histIn; e.good = x.goodIn;
    f.grace = x.graceIn - graceAbove; f.w = r.w; f.swap = r.swap; f.swap.coreMs = x.swapAgeMs; f.scr = Scr(r); f.screenOn = r.w.scr.qpState == 1;
    f.fullFits = r.cost.predictedFull > 0 && r.cost.predictedFull <= r.cost.budget;
    using pm::step::WinClass;
    const WinClass k = pm::step::Classify(e, p, f).cls;
    if (k == WinClass::Backstop) return { Cls::Judged };
    if (k == WinClass::Overlap || k == WinClass::HoldExcuse || k == WinClass::Grace) return { Cls::LeftOut };
    if (r.cost.busyRun >= 3) return { Cls::Undetermined, "busy-lock swap path inputs" };
    if (k != WinClass::Judged) return { Cls::LeftOut };
    if (x.flags & pm::kRecNewGraph) return { Cls::Undetermined, "new graph in the window (a step's store may be lost)" };
    return { Cls::Judged };
}
// an old line without the record: the facts it lacks are inferred, undetermined where blind (mode flags, the lock, the core's swap age, the gate)
Verdict Classify(const TraceRow& r, const TraceRow* prev, int graceAbove = 0, int busyRun = -1)
{
    if (r.w.mult < 2) return { Cls::NotJudged };
    if (r.rec.has && (r.rec.flags & pm::kRecCtl)) return ClassifyRec(r, prev, graceAbove, busyRun);
    if (Recorded(r) == Cls::NotJudged) return { Cls::Undetermined, "mode flags / flush / running / new-graph event" };
    if (r.why.rfind("skipped: the core lock was busy", 0) == 0) return { Cls::Undetermined, "core lock state" };
    const uint64_t pres = r.w.pres, late = r.w.late;
    if (r.w.scr.qpState == 1 && r.w.level < 2 && pm::ScrMissFrac(Scr(r)) > 0.50) return { Cls::Undetermined, "screen gate history (8 windows)" };
    if (pm::AdmissionOverlapLeftOut(r.swap.oldAttached, r.swap.open, r.swap.msSinceHandover)) return { Cls::LeftOut };
    if (r.w.holdExcused && late > 0) return { Cls::LeftOut };
    if (!prev) return { Cls::Undetermined, "previous row (chain start)" };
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
    x.scr = Gate(t); x.dec = t.hasDec ? t.dec : nullptr;   // S2a-2
    char buf[2048];
    const int n = pm::AdmCsvLine(buf, sizeof buf, o, r.action.c_str(), r.why.c_str(), t.has ? &x : nullptr);
    return n > 0 ? std::string(buf, size_t(n) < sizeof buf ? size_t(n) : sizeof buf - 1) : std::string();
}
struct Tally { bool quiet = false; int rows = 0, plans = 0, matched = 0, mismatched = 0, undetermined = 0, rejected = 0, identityFail = 0; std::map<std::string, int> missing, mism; };
// one trace's lines through the reader + classifier (the chain restarts at a header line)
void Replay(const std::vector<std::string>& lines, Tally& t, int graceAbove = 0)
{
    TraceRow prev; bool havePrev = false; int busy = 0;   // a header starts a process: no busy run yet
    for (const std::string& line : lines) {
        if (line.empty()) continue;
        const pm::step::TraceParse p = pm::step::ParseTraceLine(line);
        if (p.kind == pm::step::TraceLine::Header) { havePrev = false; busy = 0; continue; }
        if (p.kind == pm::step::TraceLine::Reject) { ++t.rejected; ++t.missing["row rejected: " + p.reject]; havePrev = false; busy = -1; continue; }
        const std::string raw = !line.empty() && line.back() == '\r' ? line.substr(0, line.size() - 1) : line;   // text-mode CRLF
        if (const std::string w = Rewrite(p.row); w != raw + "\n" && ++t.identityFail <= 2 && !t.quiet)
            std::printf("identity: read  %s\n          wrote %s", raw.c_str(), w.c_str());
        if (p.row.rec.has && p.row.rec.ev == "plan") { ++t.plans; continue; }   // S2b: a 1 s Auto tick is no window: not `prev`, the chain goes on
        ++t.rows;
        if (p.row.rec.has && p.row.rec.lock >= 0) busy = p.row.rec.lock ? 0 : busy < 0 ? -1 : busy + 1;
        const Verdict v = Classify(p.row, havePrev ? &prev : nullptr, graceAbove, busy);
        if (v.cls == Cls::Undetermined) { ++t.undetermined; ++t.missing[v.missing]; }
        else if (v.cls == Recorded(p.row)) ++t.matched;
        else { ++t.mismatched; ++t.mism[p.row.action + " / " + p.row.why.substr(0, 60)]; }
        prev = p.row; havePrev = true;
    }
}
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
    Tally t; Replay({ kHeader, kReset, plan, kGrace }, t);
    CHECK_EQ(t.rows, 2); CHECK_EQ(t.plans, 1); CHECK_EQ(t.matched, 1); CHECK_EQ(t.undetermined, 1); CHECK_EQ(t.identityFail, 0); CHECK_EQ(t.rejected, 0);
    // seeded fault: one grace window fewer (entry grace 7 still leaves it out, so seed on a row entered with grace 1)
    const auto g = pm::step::ParseTraceLine(kGrace), k = pm::step::ParseTraceLine(kKeep);
    CHECK(Classify(k.row, &k.row).cls == Cls::Judged);   // entry grace 0 (the keep row's own state before it)
    TraceRow one = k.row; one.after.grace = 1;
    CHECK(Classify(g.row, &one).cls == Cls::LeftOut);
    CHECK(Classify(g.row, &one, 1).cls == Cls::Judged);
    CHECK(Classify(pm::step::ParseTraceLine(kRec).row, nullptr).cls == Cls::Judged);   // S2b: the record's entry grace 0 needs no previous row
}

// State -> Running: one row per fact's rule. Running = guard, method, quality, multiplier, rung 2, cost code, floor, NR size
LOGIC_MODULE(step_state)
{
    using Out = std::array<int, 8>;
    const uint32_t vfg = PUSHCORE_FG_VFG, pf = PUSHCORE_FG_PUSHFLOW, dg = PUSHCORE_FG_DLSSG, none = PUSHCORE_FG_NONE;
    struct Row { const char* id; bool active; uint32_t fgRun, backend, mult, cutGuard; bool nr, avail, latch; int ask, cap; Out want; };
    const Row rows[] = {
        { "no graph: the guard only", false, vfg, vfg, 4, 3, true, true, true, 5, 3, { 1, 0, -1, 0, 0, 0, 0, -1 } },
        { "VFG, rung 2, cost code", true, vfg, vfg, 4, 3, true, true, false, 5, 3, { 1, 1, 2, 4, 1, 5, 0, 6 } },
        { "the latch: no rung 2, the cap is the floor", true, vfg, vfg, 4, 2, false, true, true, 0, 3, { 0, 1, 2, 4, 0, 0, 3, -1 } },
        { "PushFlow's own tier", true, pf, pf, 2, 0, false, false, false, 0, 0, { 0, 3, 1, 2, 0, 0, 0, -1 } },
        { "DLSS-G FG Lite", true, dg, dg, 3, 0, false, false, false, 0, 0, { 0, 2, pm::kDlssgLiteQ, 3, 0, 0, 0, -1 } },
        { "nothing generates: no tier, NR stays", true, none, vfg, 4, 3, true, true, false, 0, 0, { 1, 0, -1, 0, 0, 0, 0, 6 } },
        { "multiplier 1: no method", true, vfg, vfg, 1, 3, false, false, false, 0, 0, { -1, 0, 2, 1, 0, 0, 0, -1 } } };
    const auto flat = [](const pm::Running& r) { return Out{ r.guardFlowRunning, r.fgRunningMethod, r.fgRunningQ, r.fgRunningMult, int(r.rung2Loaded), r.ladderUpCap, r.ladderFloor, r.nrRunningSize }; };
    for (const Row& w : rows) {
        PushCoreSettings a{}; a.multiplier = w.mult; a.fgBackend = w.backend; a.cutGuard = w.cutGuard; a.vfgQuality = 2; a.fgTier = 1; a.fgLite = 1; a.nr = w.nr; a.nrSize = 6;
        const pm::Running r = pm::step::State{ w.active, w.fgRun, a, w.avail, w.latch, w.ask, w.cap }.running();
        Out lift = w.want; lift[4] = lift[6] = 0;   // the half's lift: neither rung 2 nor the floor
        if (flat(r) != w.want || flat(pm::step::LiftTrial(r)) != lift) std::printf("  step state: %s\n", w.id);
        CHECK(flat(r) == w.want && flat(pm::step::LiftTrial(r)) == lift);
    }
}

// The moves as data (a05 to a07): a row = the inputs of a hand ladder row of filter/tools/auto_test.cpp (its avail and its chain of
// LadderCtlDown calls), sent through PlanDown and a store that holds, with that row's own numbers. Hand rows covered so far, for a14:
// "ladder cost rung (P673 no fast)", "(P673 fast)" (its first two steps), "(P673 pinned)"
LOGIC_MODULE(step_move)
{
    using pm::step::Move;
    struct Row { const char* id; bool fast; int cost, steps; Move kind; int rung2On; bool halfOn; int cap; bool costPending; int costAsk; };   // rung2On -1: the hand row does not say
    const Row rows[] = {
        { "P673 no fast: the first step asks the cheaper per-frame graph", false, 3, 1, Move::CostAsk, 0, false, 0, true, 3 },
        { "P673 no fast, no code published: the half", false, 0, 1, Move::Rung2, 0, true, 4, false, 0 },
        { "P673 fast: rung 2 first", true, 3, 1, Move::Rung2, 1, false, 0, false, 0 },
        { "P673 fast: then the cost ask, rung 2 kept", true, 3, 2, Move::CostAsk, 1, false, 0, true, 3 },
        { "P673 pinned: rung 2, then the half", true, 0, 2, Move::Rung2, -1, true, 4, false, 0 } };
    for (const Row& w : rows) {
        pm::step::Rungs r; pm::step::Evidence e; pm::step::Plan m;
        for (int i = 0; i < w.steps; ++i) {
            pm::step::MoveFacts f; f.level = r.ctl.pos.level; f.rung2On = r.ctl.pos.rung2On; f.fast = w.fast; f.halfPub = 4; f.halfFor = f.graphK = 8; f.costNext = w.cost;
            m = pm::step::PlanDown(e, r, f, false, false); r.ctl = m.ctl;   // the store holds
        }
        const pm::LadderCtl& c = r.ctl;
        const bool ok = m.kind == w.kind && (w.rung2On < 0 || c.pos.rung2On == (w.rung2On != 0)) && c.pos.halfOn == w.halfOn && c.cap == w.cap && c.costPending == w.costPending
            && c.costAsk == w.costAsk && c.pos.level == 0;
        if (!ok) std::printf("  step move: %s\n", w.id);
        CHECK(ok);
    }
}

LOGIC_TOOL(step_replay)   // step_replay <file listing one trace path per line>: coverage per folder + totals
{
    if (argc < 1) { std::printf("usage: step_replay <list file>\n"); return 2; }
    std::ifstream list(argv[0]);
    std::map<std::string, Tally> per; std::map<std::string, std::string> dates; Tally all, fault; fault.quiet = true;
    for (std::string path; std::getline(list, path);) {
        if (!path.empty() && path.back() == '\r') path.pop_back();
        if (path.empty()) continue;
        std::ifstream f(path, std::ios::binary);
        if (!f) { std::printf("cannot read %s\n", path.c_str()); return 2; }
        std::vector<std::string> lines;
        for (std::string l; std::getline(f, l);) lines.push_back(l);
        const std::filesystem::path fp(path);
        const std::string folder = fp.parent_path().string();
        std::error_code ec; const auto wt = std::filesystem::last_write_time(fp, ec);
        if (!ec) dates[folder] = std::format("{:%Y-%m-%d}", std::chrono::clock_cast<std::chrono::system_clock>(wt));
        per[folder].quiet = true; Replay(lines, per[folder]); Replay(lines, all); Replay(lines, fault, 1);
    }
    std::printf("folder | run date (file time) | rows | matched | mismatched | undetermined | rejected | identity fails\n");
    for (auto& [k, t] : per) std::printf("%s | %s | %d | %d | %d | %d | %d | %d\n", k.c_str(), dates[k].c_str(), t.rows, t.matched, t.mismatched, t.undetermined, t.rejected, t.identityFail);
    std::printf("TOTAL rows %d plan_rows %d matched %d mismatched %d undetermined %d rejected %d identity_fails %d\n", all.rows, all.plans, all.matched, all.mismatched, all.undetermined, all.rejected, all.identityFail);
    std::printf("SEEDED FAULT (one grace window fewer): matched %d (was %d)\n", fault.matched, all.matched);
    std::printf("undetermined by missing input:\n");
    for (auto& [k, n] : all.missing) std::printf("  %d  %s\n", n, k.c_str());
    std::printf("mismatches by recorded action / why:\n");
    for (auto& [k, n] : all.mism) std::printf("  %d  %s\n", n, k.c_str());
    return all.identityFail || fault.matched >= all.matched ? 1 : 0;
}
