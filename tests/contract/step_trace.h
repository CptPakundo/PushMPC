// pm::step trace reader: one line of the admission's per-window CSV (filter-adm-<pid>.csv, 51 columns, header
// pm::kAdmCsvHeader in the filter) -> the facts it holds, the state the window left behind, and the recorded action.
// S2a: a record line carries the tail pm::kAdmRecTail after scr_unknown (TraceRec; ev win | plan); old lines read as before.
// S2a-2: a plan row may add Decide's inputs after scr_hist (the last 17 names of pm::kAdmRecTail, kTraceDecColumns values; TraceRec::dec).
// Strict: a malformed field rejects the whole row with a reason; the header line (repeated when runs append) is no row.
// Plain C++17, no I/O: the caller reads the file.
#pragma once
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

namespace pm::step {

// the renderer's own counts for one window (the screen evidence)
enum class ScrUnknown : uint8_t { No, Stuck, Reset, Straddle };
struct Screen { uint32_t expected = 0, drawn = 0, rdrop = 0; bool known = false; ScrUnknown unknown = ScrUnknown::No; int qpState = -1; };

// one 250 ms admission window: delivery counts and the window's own facts
struct WindowSample {
    double nowMs = 0, winMs = -1;
    int level = 0; uint32_t mult = 0; double srcStepMs = 0, refreshHz = 0;
    uint64_t pres = 0, late = 0, dropped = 0, lateRaw = 0, heldOnTime = 0;
    Screen scr;
    bool holdExcused = false, heldNetOn = false;
};
// the core's measured costs as the window saw them (today's stats; later the measurement account)
struct CostFacts {
    int statsOk = -1, busyRun = 0;
    double fullRecentMs = -1; int fullRecentN = 0; double reducedRecentMs = -1; int reducedRecentN = 0;
    double ratio = -1, routeMs = 0, predictedFull = -1, budget = -1, ageMs = -1;
};
// the seamless swap / quick start as the window saw it (-1 = no such moment)
struct SwapFacts {
    bool open = false, oldAttached = false, quickPhase = false, traceOpen = false, transition = false;
    double msSinceStart = -1, msSinceHandover = -1, msSinceTeardown = -1;
    uint32_t landSerial = 0;
};

// the state columns: written AFTER the window's decision (grace after its decrement etc.)
struct TraceState { int grace = 0, histN = 0, probing = 0, goodRun = 0, suspicion = -1; double backoffS = 0, holdUntilLeftMs = 0; };
// the record tail (S2a): the event flags, the core's swap age + lock, the state at the tick's entry, the ladder ctl, the screen history
struct TraceLad { int level = 0; bool rung2On = false, halfOn = false; int cap = 0; bool pending = false; double pendingMs = 0; bool halfDead = false;
                  int halfRetrips = 0; double msSinceHalfUp = -1; int liftedCap = 0; bool costPending = false; double costPendingMs = 0; int costAsk = 0, costTaken = 0;
                  bool costDead = false, lowerDead = false; int lowerFails = 0; double lowerRetryMs = 0; int deadFails = 0; double deadRetryMs = 0; bool costHeld = false, costWithdrawn = false; };
struct TraceScr { uint32_t expected = 0, drawn = 0, rdrop = 0; int bits = 0; };   // bits: qpOk 1, costKnown 2, costOver 4, transition 8, unknown << 4
struct TraceRec {
    bool has = false; std::string ev; int flags = 0; double swapAgeMs = -1; int lock = -1, graceIn = -1, histIn = -1, goodIn = -1; uint64_t ladWord = 0; TraceLad lad;
    double sinceUpMs = -1, sinceDownMs = -1, sinceProbeMs = -1; int changes = 0, rung2Retrips = 0, costLowerRetrips = 0, scrN = 0; TraceScr scr[8];
    bool hasDec = false; double dec[17] = {};   // S2a-2 (kTraceDecColumns)
};
struct TraceRow {
    WindowSample w; CostFacts cost; SwapFacts swap; TraceState after;
    int qpOk = 0, costKnown = 0, costOver = 0; double missPct = 0;   // derived screen columns as recorded
    std::string gate, action, why;
    TraceRec rec;   // has = false on an old 51-column line
};
enum class TraceLine : uint8_t { Row, Header, Reject };
struct TraceParse { TraceLine kind = TraceLine::Reject; TraceRow row; std::string reject; };

inline constexpr int kTraceColumns = 51, kTraceRecColumns = 38, kTraceDecColumns = 17;   // CAD-18: + out_graph (a 16-value line still reads: the loop stops at its end)
inline constexpr std::string_view kTraceHeaderStart = "qpc_ms,win_ms,level,mult,";

namespace detail {
struct Cursor {
    std::string_view s; size_t pos = 0; int col = 0; std::string err;
    bool next(std::string_view& f) {   // next comma-separated field (unquoted)
        if (pos > s.size()) return fail("missing column");
        const size_t e = s.find(',', pos);
        f = s.substr(pos, e == std::string_view::npos ? std::string_view::npos : e - pos);
        pos = e == std::string_view::npos ? s.size() + 1 : e + 1; ++col;
        return true;
    }
    bool fail(const char* what) { if (err.empty()) err = "column " + std::to_string(col + 1) + ": " + what; return false; }
    bool d(double& v) {
        std::string_view f; if (!next(f)) return false;
        if (f.empty()) return fail("empty number");
        const std::string t(f); char* end = nullptr; errno = 0; v = std::strtod(t.c_str(), &end);
        return (end == t.c_str() + t.size() && errno == 0) || fail("not a number");
    }
    template <class T> bool i(T& v) {
        std::string_view f; if (!next(f)) return false;
        if (f.empty()) return fail("empty integer");
        const std::string t(f); char* end = nullptr; errno = 0; const long long x = std::strtoll(t.c_str(), &end, 10);
        if (end != t.c_str() + t.size() || errno != 0) return fail("not an integer");
        if (x < 0 && T(-1) > T(0)) return fail("negative count");
        v = T(x); return true;
    }
    bool b(bool& v) { int x = 0; if (!i(x)) return false; if (x != 0 && x != 1) return fail("flag not 0/1"); v = x; return true; }
    bool str(std::string& v) { std::string_view f; if (!next(f)) return false; v = std::string(f); return true; }
};
inline bool ParseRec(Cursor& c, TraceRec& x)
{
    TraceLad& l = x.lad; std::string hist;
    x.has = c.str(x.ev) && c.i(x.flags) && c.d(x.swapAgeMs) && c.i(x.lock) && c.i(x.graceIn) && c.i(x.histIn) && c.i(x.goodIn) && c.i(x.ladWord)
        && c.i(l.level) && c.b(l.rung2On) && c.b(l.halfOn) && c.i(l.cap) && c.b(l.pending) && c.d(l.pendingMs) && c.b(l.halfDead) && c.i(l.halfRetrips)
        && c.d(l.msSinceHalfUp) && c.i(l.liftedCap) && c.b(l.costPending) && c.d(l.costPendingMs) && c.i(l.costAsk) && c.i(l.costTaken) && c.b(l.costDead)
        && c.b(l.lowerDead) && c.i(l.lowerFails) && c.d(l.lowerRetryMs) && c.i(l.deadFails) && c.d(l.deadRetryMs) && c.b(l.costHeld) && c.b(l.costWithdrawn)
        && c.d(x.sinceUpMs) && c.d(x.sinceDownMs) && c.d(x.sinceProbeMs) && c.i(x.changes) && c.i(x.rung2Retrips) && c.i(x.costLowerRetrips) && c.i(x.scrN) && c.str(hist);
    for (int i = 0; x.has && c.pos <= c.s.size() && i < kTraceDecColumns; ++i) { x.has = c.d(x.dec[i]); x.hasDec = true; }   // S2a-2: all or none
    if (!x.has) return false;
    if (c.pos <= c.s.size()) return c.fail("too many columns");
    if (x.ev != "win" && x.ev != "plan") return c.fail("ev not win/plan");
    if (x.scrN < 0 || x.scrN > 8) return c.fail("scr_n out of 0..8");
    std::string_view h = hist; int n = 0;   // "e/d/r/bits;..." newest first, scr_n entries
    while (!h.empty() && n < 8) {
        const size_t e = h.find(';'); const std::string one(h.substr(0, e)); unsigned a = 0, b = 0, d = 0; int bits = 0, used = 0;
        if (std::sscanf(one.c_str(), "%u/%u/%u/%d%n", &a, &b, &d, &bits, &used) != 4 || used != int(one.size())) return c.fail("scr_hist: bad window");
        x.scr[n++] = { a, b, d, bits };
        h = e == std::string_view::npos ? std::string_view() : h.substr(e + 1);
    }
    return (n == x.scrN && h.empty()) || c.fail("scr_hist: count differs from scr_n");
}
}  // namespace detail

inline TraceParse ParseTraceLine(std::string_view line)
{
    TraceParse out;
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.remove_suffix(1);
    if (line.substr(0, kTraceHeaderStart.size()) == kTraceHeaderStart) { out.kind = TraceLine::Header; return out; }
    // why is quoted and may hold commas: split at the first '"' and at the last "\"," (no quote inside why is written)
    const size_t q0 = line.find('"'), q1 = line.rfind("\",");
    if (q0 == std::string_view::npos || q0 == 0 || q1 == std::string_view::npos || q1 <= q0 || line[q0 - 1] != ',') { out.reject = "why: not a quoted field"; return out; }
    TraceRow& r = out.row;
    detail::Cursor c{ line.substr(0, q0 - 1) };
    WindowSample& w = r.w; CostFacts& k = r.cost; SwapFacts& s = r.swap; TraceState& a = r.after;
    int expected = 0, drawn = 0, rdrop = 0, scrUnknown = 0;
    const bool ok = c.d(w.nowMs) && c.d(w.winMs) && c.i(w.level) && c.i(w.mult) && c.d(w.srcStepMs) && c.d(w.refreshHz)
        && c.i(w.pres) && c.i(w.late) && c.i(w.dropped) && c.i(w.lateRaw) && c.i(w.heldOnTime) && c.i(w.scr.qpState) && c.i(r.qpOk)
        && c.i(expected) && c.i(drawn) && c.i(rdrop) && c.d(r.missPct)
        && c.i(k.statsOk) && c.i(k.busyRun) && c.d(k.fullRecentMs) && c.i(k.fullRecentN) && c.d(k.reducedRecentMs) && c.i(k.reducedRecentN)
        && c.d(k.ratio) && c.d(k.routeMs) && c.d(k.predictedFull) && c.d(k.budget) && c.i(r.costKnown) && c.i(r.costOver) && c.d(k.ageMs)
        && c.b(s.open) && c.b(s.oldAttached) && c.b(s.quickPhase) && c.b(s.traceOpen) && c.d(s.msSinceStart) && c.d(s.msSinceHandover)
        && c.d(s.msSinceTeardown) && c.b(s.transition) && c.b(w.holdExcused) && c.b(w.heldNetOn)
        && c.i(a.grace) && c.i(a.histN) && c.i(a.probing) && c.i(a.goodRun) && c.d(a.backoffS) && c.d(a.holdUntilLeftMs) && c.i(a.suspicion)
        && c.str(r.gate) && c.str(r.action);
    if (!ok) { out.reject = c.err; return out; }
    if (c.pos <= c.s.size()) { out.reject = "too many columns before why"; return out; }
    if (r.action.empty()) { out.reject = "empty action"; return out; }
    r.why = std::string(line.substr(q0 + 1, q1 - q0 - 1));
    detail::Cursor t{ line.substr(q1 + 2) }; t.col = kTraceColumns - 1;
    if (!t.i(scrUnknown) || scrUnknown < 0 || scrUnknown > int(ScrUnknown::Straddle)) { out.reject = t.err.empty() ? "scr_unknown: bad column" : t.err; return out; }
    if (t.pos <= t.s.size() && !detail::ParseRec(t, r.rec)) { out.reject = t.err; return out; }   // S2a: the record tail
    if (expected < 0 || drawn < 0 || rdrop < 0) { out.reject = "negative screen count"; return out; }
    w.scr.expected = uint32_t(expected); w.scr.drawn = uint32_t(drawn); w.scr.rdrop = uint32_t(rdrop);
    w.scr.known = r.qpOk != 0; w.scr.unknown = ScrUnknown(scrUnknown);
    out.kind = TraceLine::Row;
    return out;
}

}  // namespace pm::step
