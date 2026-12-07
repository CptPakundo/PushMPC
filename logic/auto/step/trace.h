// pm::step trace reader: one line of the admission's per-window CSV (filter-adm-<pid>.csv, 51 columns, header
// pm::kAdmCsvHeader in the filter) -> the facts it holds, the state the window left behind, and the recorded action.
// Strict: a malformed field rejects the whole row with a reason; the header line (repeated when runs append) is no row.
// Plain C++17, no I/O: the caller reads the file.
#pragma once
#include "types.h"
#include <cerrno>
#include <cstdlib>
#include <string>
#include <string_view>

namespace pm::step {

// the state columns: written AFTER the window's decision (grace after its decrement etc.)
struct TraceState { int grace = 0, histN = 0, probing = 0, goodRun = 0, suspicion = -1; double backoffS = 0, holdUntilLeftMs = 0; };
struct TraceRow {
    WindowSample w; CostFacts cost; SwapFacts swap; TraceState after;
    int qpOk = 0, costKnown = 0, costOver = 0; double missPct = 0;   // derived screen columns as recorded
    std::string gate, action, why;
};
enum class TraceLine : uint8_t { Row, Header, Reject };
struct TraceParse { TraceLine kind = TraceLine::Reject; TraceRow row; std::string reject; };

inline constexpr int kTraceColumns = 51;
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
    if (!t.i(scrUnknown) || t.pos <= t.s.size() || scrUnknown < 0 || scrUnknown > 3) { out.reject = t.err.empty() ? "scr_unknown: bad last column" : t.err; return out; }
    if (expected < 0 || drawn < 0 || rdrop < 0) { out.reject = "negative screen count"; return out; }
    w.scr.expected = uint32_t(expected); w.scr.drawn = uint32_t(drawn); w.scr.rdrop = uint32_t(rdrop);
    w.scr.known = r.qpOk != 0; w.scr.unknown = ScrUnknown(scrUnknown);
    out.kind = TraceLine::Row;
    return out;
}

}  // namespace pm::step
