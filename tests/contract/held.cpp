// Module "held": the held-frame contract table tests/data/held.txt (grammar in its head), one CHECK per row named by its
// id, through the held-frame module's rules (logic/picture): the multipliers, the Retimer (Push, Next), the source ring, the
// hold compose's snapshot ring, the repair steps, the drain, the plan hand-off, the route gate and the cadence lock.
#include "logic_test.h"
#include "step_seq.h"
#include "../row_table.h"
#include <algorithm>
#include <cmath>
#include <vector>
#include "../../logic/picture/HeldFrames.h"
#include "../../logic/picture/HeldQueue.h"
#include "../../logic/picture/HoldDefer.h"
#include "../../logic/picture/HoldPlan.h"
#include "engine/src/stages/held_queue.h"
#include <deque>
#include <map>
#include <set>

const SeqSubjects& HeldSubjects();   // held_seq.cpp

namespace held_rows {
using namespace pushmpc::held;
using Fields = std::vector<double>;
static std::string B(bool b) { return b ? "1" : "0"; }
static std::string Hundredths(double v) { return std::isnan(v) ? "nan" : std::to_string(std::lround(v * 100)); }
static AnimMode M(double v) { return AnimMode(int(v)); }
static Fields Split(const std::string& c) { Fields v; std::istringstream p(c); for (std::string x; std::getline(p, x, ':');) v.push_back(std::stod(x)); return v; }
// A case's hand-built repair groups from field `from` on, 6 fields each: d0:pairFrom:d1:t:cells:<the one 255 cell of a mask of n>
static std::vector<RepairGroup> Groups(const Fields& e, size_t from, size_t n) {
    std::vector<RepairGroup> v;
    for (size_t i = from; i + 6 <= e.size(); i += 6) { RepairGroup g; g.d0 = uint64_t(e[i]); g.pairFrom = uint64_t(e[i + 1]); g.d1 = uint64_t(e[i + 2]); g.t = float(e[i + 3]); g.cells = uint32_t(e[i + 4]); g.mask.assign(n, 0); if (size_t(e[i + 5]) < n) g.mask[size_t(e[i + 5])] = 255; v.push_back(g); }
    return v;
}
template <class V> static std::string Join(const V& v) { std::string o; for (const auto& x : v) o += (o.empty() ? "" : "/") + std::to_string(x); return o.empty() ? "-" : o; }
// The replay kinds' tail: <letter><number> params into P, the rest (reporter letters) returned
static std::string Params(rows::Cells& in, std::map<char, double>& P) { std::string rep; for (std::string op; in.Next(op);) if (op[0] >= 'a' && op[0] <= 'z') P[op[0]] = std::stod(op.substr(1)); else rep += op; return rep; }
// The fixed-answer case lists: per rule its minimum ':' fields and the answer of one case
static const std::map<std::string, std::pair<size_t, std::string (*)(const Fields&)>> kCases = {
    { "eager", { 7, [](const Fields& e) { return B(EagerLowWanted(e[0] != 0, uint32_t(e[1]), e[2] != 0, e[3] != 0, e[4] != 0, e[5] != 0, uint64_t(e[6]))); } } },
    { "shed", { 6, [](const Fields& e) { return B(HoldShed(e[0] != 0, e[1], e[2], e[3], uint32_t(e[4]), e[5])); } } },
    { "want", { 3, [](const Fields& e) { return B(HoldRepairWanted(e[0] != 0, M(e[1]), M(e[2]))); } } },
    { "rmode", { 2, [](const Fields& e) { return std::to_string(int(RepairModeOf(M(e[0]), M(e[1])))); } } },
    { "camafter", { 4, [](const Fields& e) { HoldPlan p; p.camDx = float(e[0]); p.camDy = float(e[1]); p.camScale = float(e[2]); CameraAfterLayIn(p, float(e[3])); return Hundredths(p.camDx) + ":" + Hundredths(p.camDy) + ":" + Hundredths(p.camScale); } } },
    { "camev", { 3, [](const Fields& e) { return B(CameraOnlyEvidence(e[0] != 0, M(e[1]), M(e[2]))); } } },
    { "mid", { 2, [](const Fields& e) { const MidpointPlan p = PlanMidpoints(float(e[0]) / float(e[1]), e.size() > 2 ? int(e[2]) : 2); return std::to_string(p.calls) + ":" + std::to_string(p.t) + ":" + std::to_string(int(p.side[1])); } } },
    { "ends", { 7, [](const Fields& e) { return Join(CascadeEnds(Groups(e, 1, 0), uint64_t(e[0]))); } } },
    { "rgate", { 4, [](const Fields& e) { return std::to_string(int(RepairGate(e[0] != 0, e[1] != 0, e[2] != 0, e[3] != 0))); } } },
    { "content", { 4, [](const Fields& e) { return B(ContentGate(uint32_t(e[0]), e[1] != 0, size_t(e[2]), e[3])); } } },
    { "layok", { 2, [](const Fields& e) { return B(LayInAllowed(e[0] != 0, e[1] != 0)); } } },
    { "noise", { 2, [](const Fields& e) { NoiseFloor n; for (int i = 0; i < int(e[1]); ++i) n.Push(float(e[0])); return Hundredths(n.Threshold()); } } },
    { "layin", { 2, [](const Fields& e) { RepairGroup g; g.whole = e[1] != 0; return B(LayInPartFor(M(e[0]), g)); } } },
    { "drawn", { 3, [](const Fields& e) { const DrawnPush d = DrawnEvidencePush(e[0] != 0, e[1] != 0, e[2] != 0); return B(d.evidence) + B(d.partial); } } },
    { "armed", { 4, [](const Fields& e) { return B(RouteArmed(e[0] != 0, uint32_t(e[1]), e[2] != 0, e[3] != 0)); } } },
    { "mover", { 3, [](const Fields& e) {
        const uint32_t part = uint32_t(kMinGroupShare * 160 * 90) + 1; RegionFrame r; r.changed.assign(160 * 90, 0); r.motion.assign(160 * 90, 0);
        for (int i = 0; i < int(e[0] * part + e[1]); ++i) r.motion[size_t(i)] = PackMotion(0, 2);
        for (int i = 0; i < int(e[2] * part); ++i) r.motion[size_t(i) * 7] = PackMotion(i % 9 - 4, i / 9 % 9 - 4);
        return B(RepeatHasMover(r, part)); } } },
    { "moved", { 3, [](const Fields& e) { DiffStats d; d.cells = uint32_t(e[0]); d.blocks = uint32_t(e[1]); d.blocksMoved = uint32_t(e[2]); d.valid = true; return Hundredths(d.movedShare()); } } },
    { "deadline", { 5, [](const Fields& e) { return B(DeadlineLeftMs(e[0], e[1], e[2] != 0, e[3], e[4], e.size() > 5 ? e[5] : 0.0) <= 0); } } },
    { "margin", { 2, [](const Fields& e) { return Hundredths(ReleaseMarginMs(e[0], uint32_t(e[1]))); } } },
    { "tready", { 4, [](const Fields& e) { return B(TransientReady(uint64_t(e[0]), e[1] != 0, e[2] != 0, uint64_t(e[3]))); } } },
    { "twait", { 4, [](const Fields& e) { return B(TransientReadMustWait(e[0] != 0, e[1] != 0, size_t(e[2]), size_t(e[3]))); } } },
    { "await", { 3, [](const Fields& e) { return B(ArmedReadMustWait(e[0] != 0, size_t(e[1]), size_t(e[2]))); } } },
    { "amode", { 5, [](const Fields& e) { return std::string(1, "WLN"[int(ArmedReadModeOf(e[0] != 0, e[1] != 0, e[2] != 0, size_t(e[3]), size_t(e[4])))]); } } },
    { "lead", { 4, [](const Fields& e) { bool cap = false; const double l = DeadlineLeadMs(e[0], e[1], size_t(e[2]), e[3], &cap); return Hundredths(l) + ":" + B(cap); } } },
};
// The shot op grammar: one op on frames v (marks mk) over [a, b]: f a one-frame flash (its two steps big), c a cut, v a
// discontinuity, s a strobe frame, m a mark only; the live feed's value ops (x): ~ drift, = set / + add the mean, l the live
// numbers from the means (the old test's feed model), D diff, S share, K skip
static void Shot(std::vector<FrameStat>& v, std::vector<char>& mk, char op, size_t a, size_t b, const Fields& x) {
    for (size_t i = a; i <= b && i < v.size(); ++i) {
        if (op == '~') v[i].mean += float(x[0]) * std::sin(float(x[1]) * float(i));
        if (op == '=' || op == '+') v[i].mean = (op == '+' ? v[i].mean : 0.f) + float(x[0]);
        if (op == 'D') v[i].diff = float(x[0]);
        if (op == 'S') v[i].share = x[0];
        if (op == 'K') v[i].skip = float(x[0]);
        if (op == 'l' && i > 0) {
            const float step = std::fabs(v[i].mean - v[i - 1].mean);
            v[i].valid = true; v[i].diff = 4.f + step; v[i].share = step >= 8.f ? 1.0 : 0.15;
            v[i].skip = i >= 2 ? 6.f + std::fabs(v[i].mean - v[i - 2].mean) : std::nanf("");
        }
        if (op == 'f') { v[i].mean = 200.f; for (size_t k = i; k <= i + 1 && k < v.size(); ++k) { v[k].diff = 100.f; v[k].share = 1.0; v[k].moved = 0.9; } }
        if (op == 'c') { v[i].share = 0.8; v[i].diff = 40.f; }
        if (op == 'v') v[i].valid = false;
        if (op == 's') { v[i].diff = 10.f; v[i].moved = 0.3; }
        if (op == 'f' || op == 's' || op == 'm') mk[i] = 1;
    }
}
// The value noise of the painted backgrounds: one hash per cell in [0, 1], smooth between the cells; float as the pictures it draws
static float Hash01(int x, int y, uint32_t seed) {
    uint32_t h = uint32_t(x * 73856093) ^ uint32_t(y * 19349663) ^ (seed * 83492791u);
    h ^= h >> 13; h *= 0x5bd1e995u; h ^= h >> 15;
    return float(h & 1023u) / 1023.f;
}
static float Noise(float x, float y, uint32_t seed) {
    const int x0 = int(std::floor(x)), y0 = int(std::floor(y)); const float fx = x - float(x0), fy = y - float(y0);
    const float sx = fx * fx * (3 - 2 * fx), sy = fy * fy * (3 - 2 * fy);
    const float a = Hash01(x0, y0, seed), b = Hash01(x0 + 1, y0, seed), c = Hash01(x0, y0 + 1, seed), d = Hash01(x0 + 1, y0 + 1, seed);
    return (a * (1 - sx) + b * sx) * (1 - sy) + (c * (1 - sx) + d * sx) * sy;
}
// One cell of a page of words in thin strokes: its 4 x 4 pixels averaged, as the GPU pass does
static double PageCell(int x, int y, double ink, double paper, uint32_t seed) {
    double acc = 0;
    for (int Y = y * 4; Y < y * 4 + 4; ++Y) for (int X = x * 4; X < x * 4 + 4; ++X)
        acc += Hash01(X / 24, Y / 20, seed) > 0.45f && (Y % 20) < 12 && ((X % 5) < 2 || (Y % 6) < 2) ? ink : paper;
    return acc / 16.0;
}
// One layer of a painted clip (the clip grammar in the table head): its shape, its words by letter, its value words in order
struct Layer {
    char shape; Fields at; std::map<char, Fields> words; std::vector<std::pair<char, Fields>> value;
    double P(char c, size_t i, double d) const { const auto it = words.find(c); return it != words.end() && i < it->second.size() ? it->second[i] : d; }
    int Tick(char c, size_t i, int f) const { const int n = int(std::floor((P(c, i, 1) * f + P(c, i + 2, 0)) / P(c, i + 1, 1))), m = int(P(c, i + 3, 0)); return m ? n % m : n; }
    int Step(int f) const { return Tick('n', 0, f); }
    double Origin(char axis, int f) const { const auto it = words.find(axis); return P(axis, 0, 0) + P(axis, 1, 0) * (it != words.end() && it->second.size() > 2 ? Tick(axis, 2, f) : Step(f)); }
    bool Kept(int f) const { return Step(f) == Step(f - 1) && Origin('x', f) == Origin('x', f - 1) && Origin('y', f) == Origin('y', f - 1); }   // the drawing and the place of f - 1
    bool Shown(int f) const { return f >= P('f', 0, 0) && f <= P('f', 1, 1e9) && (!words.count('o') || Step(f) % 2); }
    bool Covers(double u, double v) const {
        if (shape == 'B') return u >= at[0] && u < at[1] && v >= at[2] && v < at[3];
        const double eu = shape == 'O' ? (u - at[0]) / at[2] : 0, ev = shape == 'O' ? (v - at[1]) / at[3] : 0;
        return eu * eu + ev * ev < 1.0;
    }
    float Paint(double u, double v, int f, float under) const {
        double o = 0;
        for (const auto& [c, x] : value) {
            if (c == '+') return std::min(x.size() > 2 ? float(x[2]) : 1e9f, under + float(x[0] + (x.size() > 1 ? x[1] * Step(f) : 0)));
            if (c == '=') o += x[0];
            if (c == 's') o += x[0] * std::sin(x[1] * u + x[2] * v) * (x.size() > 4 ? std::cos(x[3] * u + x[4] * v) : 1.0);
            if (c == 'c') o += x[0] * std::cos(x[1] * u + x[2] * v);
            if (c == 'k') o += x[0] * ((int(std::floor(u / x[1])) + int(std::floor(v / x[2]))) % 2);
            const float a = float(x[0]), fo = float(o), fu = float(u), fv = float(v);   // the words summed in float
            if (c == 'v') o = fo + a * (x.size() > 2 ? Noise(fu / float(x[2]), fv / float(x[2]), uint32_t(x[1])) : Hash01(int(u), int(v), uint32_t(x[1])));
            if (c == 'q') o = fo + a * std::sin(float(u * v) * float(x[1]) + float(x.size() > 2 ? x[2] * Step(f) : 0.0));
            if (c == 'd') o = fo + a * std::sin(fu * float(x[1])) * std::cos(fv * float(x[2]));
            if (c == 'r') o = fo + a * fu;
            if (c == 't') o += PageCell(int(u), int(v), x[0], x[1], uint32_t(x[2]));
        }
        return float(o);
    }
};
// The reporter C (and H): the distinct shares of the cells asked about that are covered, on the frames that keep the layer / draw it new
struct Cover {
    std::set<int> share[2]; std::set<uint64_t> spans;
    template <class On> void Add(bool kept, const std::set<size_t>& cells, On&& on) {
        const size_t hit = size_t(std::count_if(cells.begin(), cells.end(), on)), all = cells.size();
        share[kept ? 0 : 1].insert(hit == 0 ? 0 : hit == all ? 100 : std::clamp(int(std::lround(100.0 * double(hit) / double(all))), 1, 99));
    }
    std::string Text() const { return "h" + Join(share[0]) + " d" + Join(share[1]) + (spans.empty() ? "" : " @" + Join(spans)); }
};
// The clip rule's words and the ':' fields each needs at least: shapes, layer words, value words, reporters
static const std::map<char, size_t> kClipWords = { { 'A', 0 }, { 'B', 4 }, { 'O', 4 }, { 'n', 1 }, { 'x', 1 }, { 'y', 1 }, { 'f', 2 }, { 'o', 0 },
    { '=', 1 }, { 's', 3 }, { 'c', 3 }, { 'k', 3 }, { '+', 1 }, { '?', 1 }, { 'N', 3 }, { 'M', 6 }, { 'K', 2 }, { 'p', 0 }, { 'C', 3 },
    { 'v', 2 }, { 'q', 2 }, { 'r', 1 }, { 'd', 3 }, { 't', 3 }, { 'H', 4 }, { 'T', 1 }, { 'P', 2 } };
// The host's whole-frame numbers for IsHeld: the cell means against the frame before
static DiffStats GridDiff(const CellGrid& a, const CellGrid& b) {
    DiffStats d; d.valid = true; d.cells = uint32_t(b.v.size());
    for (size_t i = 0; i < b.v.size(); ++i) { const double c = std::fabs(double(b.v[i]) - double(a.v[i])); d.sumQ += uint32_t(c * 16.0 + 0.5); for (int k = 0; k < 4; ++k) d.over[k] += c > double(kOverCodes[k]); }
    return d;
}
}   // namespace held_rows
using namespace held_rows;

// The one trace expander of the replay rows: (<unit>)<n> repeats the unit to n frames (nested), any other char as it is.
static std::string Expand(const std::string& t, size_t& i) {
    std::string out;
    while (i < t.size() && t[i] != ')') {
        if (t[i] != '(') { out += t[i++]; continue; }
        const std::string unit = Expand(t, ++i); size_t n = 0;
        const size_t frames = std::stoul(t.substr(++i), &n); i += n;
        for (size_t j = 0; j < frames && !unit.empty(); ++j) out += unit[j % unit.size()];
    }
    return out;
}

static std::string HeldRow(const std::string& rule, rows::Cells& in) {
    using namespace pushmpc::held;
    auto u = [&in] { uint32_t v = 0; in >> v; return v; };
    auto miss = [&in] { in.Mark("missing column"); return std::string(); };   // a ':' field or an op's part absent
    auto s = [](auto v) { return std::to_string(v); };
    std::string out; auto put = [&out](const std::string& x) { out += (out.empty() ? "" : " ") + x; };
    if (rule == "span" || rule == "call") { const uint32_t g = u(), k = u(), cap = u(); return s(rule == "span" ? SpanMultiplier(g, k, cap) : CallMultiplier(g, k, cap)); }
    if (rule == "build") { const uint32_t k = u(), cap = u(); return s(BuildMultiplier(k, cap)); }
    if (rule == "batch") { const uint32_t p = u(), done = u(), ready = u(); return s(int(HoldBatchReady(p != 0, done, ready))); }
    if (rule == "gate") { for (std::string b; in.Next(b);) put(s(int(PlanGateDeadline(b[0] == '1', b[1] == '1', b[2] == '1', b[3] == '1')))); return out; }
    if (rule == "seq") {   // a run of the shared sequence runner (step_seq.h)
        std::string subject, script; in >> subject; std::getline(in.s, script);
        const std::string why = RunSeq(HeldSubjects(), { subject, "", script, "" });
        return why.empty() ? "ok" : why;
    }
    if (rule == "plan") {
        PlanView v; uint64_t seq = 0; std::string f, q, d; in >> seq >> f >> q >> d; if (!in.bad.empty()) return out;
        auto has = [&f](char c) { return f.find(c) != std::string::npos; };
        v.havePlan = has('p'); v.repairedAhead = has('a'); v.anyQueued = q != "-"; v.anyDone = d != "-";
        v.lastQueued = v.anyQueued ? std::stoull(q) : 0; v.lastDone = v.anyDone ? std::stoull(d) : 0;
        return s(int(PlanReady(seq, has('f'), has('c'), v, has('l'))));
    }
    if (rule == "ring") {
        SourceRing ring;
        for (std::string op; in.Next(op);)
            if (op == "0") ring.Reset(); else if (op[0] == '+') ring.Put(std::stoull(op.substr(1))); else put(s(ring.Find(std::stoull(op.substr(1)))));
        return out;
    }
    if (rule == "snap") {
        SnapshotRing ring{ int(u()) };
        for (std::string op; in.Next(op);) {
            const int n = op[0] == 'r' ? 0 : int(in.Lead(op.substr(1)));
            if (op[0] == '+') put(s(ring.Acquire(uint64_t(n)))); else if (op[0] == 'r') ring.Release();
            else if (op[0] == 'c') ring.Composed(n, std::stoull(op.substr(op.find('@') + 1)));
            else put(s(ring.ReadDone(n)) + (ring.Pending(n) ? ":P:" : ":-:") + s(ring.JobOf(n)));
        }
        return out;
    }
    if (rule == "drain") {
        DrainGate g;
        for (std::string op; in.Next(op);)
            if (op == "S") g.Start(); else if (op == "E") g.End(); else if (op == "h") put(s(int(g.HoldsSubmits()))); else put(std::string(1, "DBO"[int(g.Step(std::stoull(op)))]));
        return out;
    }
    if (rule == "low") {   // one LowSpanPolicy fed ops (grammar in the table head)
        LowSpanPolicy p;
        for (std::string op; in.Next(op);) {
            const Fields e = op.size() > 1 ? Split(op.substr(1)) : Fields{};
            if (e.size() < size_t(op[0] == 'o' ? 6 : op[0] == 'c' ? 4 : std::string("fwr").find(op[0]) != std::string::npos)) return miss();
            if (op[0] == 'f') for (int i = 0; i < int(e[0]); ++i) p.Frame();
            else if (op[0] == 'w') { int n = 0; for (int i = 0; i < int(e[0]); ++i) { p.Frame(); n += p.WantRelease(true); } put(s(n)); }
            else if (op[0] == 'o') put(std::string(1, "DML"[int(p.RouteOverBudget(e[0] != 0, e[1], e[2], e[3], e[4], e[5] != 0))]));
            else if (op[0] == 'c') put(B(p.WantCreate(e[0] != 0, e[1] != 0, e[2] != 0, uint64_t(e[3]))));
            else if (op[0] == 'C') p.Created();
            else if (op[0] == 'r') put(B(p.WantRelease(e[0] != 0)));
            else put(s(op[0] == 'n' ? uint64_t(p.RecentDrops()) : p.LowSpans()));
        }
        return out;
    }
    if (rule == "queue") {   // the one queue replay (grammar in the table head): feed, planner, gate, release slots, a tick each
        std::string gate; std::map<char, double> P; in >> gate; const std::string rep = Params(in, P);
        if (gate != "old" && gate != "ready" && gate != "drain" && gate != "tr") return "no gate '" + gate + "'";
        const uint64_t n = uint64_t(P['n']), s0 = uint64_t(P['s']); std::set<uint64_t> plans, ahead; std::deque<uint64_t> queue; std::map<uint64_t, int> inAt;
        uint64_t next = s0, sent = 0; int64_t planned = int64_t(s0) - 1 - int64_t(P['b']); double nextPlan = P['p'], lastSent = 0, late = 0, head = -1;
        bool stalled = false, early = false; size_t maxQ = 0; int worst = 0; DrainGate g;
        for (int t = 0; t < int(P['t']) && (n == 0 || sent < n); ++t) {
            for (int j = 0; j < int(P['r']) && queue.size() < size_t(P['c']) && (n == 0 || next < s0 + n); ++j) { inAt[next] = t; queue.push_back(next++); }
            const int64_t lastQ = int64_t(next) - 1; const bool final = n != 0 && next == s0 + n;
            if (final) g.Start();
            for (const int64_t bound = final ? lastQ : lastQ - int64_t(P['a']); planned < bound && (P['p'] == 0 || t >= nextPlan); nextPlan += P['p']) plans.insert(uint64_t(++planned));
            maxQ = std::max(maxQ, queue.size());
            for (int k = 0; (P['k'] == 0 || k < int(P['k'])) && !queue.empty(); ++k) {
                const uint64_t q = queue.front(); PlanView w; w.havePlan = plans.count(q) != 0; w.repairedAhead = ahead.count(q) != 0;
                w.anyQueued = true; w.lastQueued = uint64_t(lastQ); w.anyDone = planned >= 0; w.lastDone = uint64_t(std::max<int64_t>(planned, 0));
                const bool past = DeadlineLeftMs(double(t) - P['o'], P['l'], true, lastSent, P['i'] * double(q - s0 + 1)) <= 0;
                if (!(gate == "old" ? (w.havePlan ? uint64_t(lastQ) >= q + kCascadeLookahead : q > uint64_t(lastQ))
                      : gate == "tr" ? TransientReady(q, final, w.anyDone, w.lastDone)
                      : PlanReady(q, final, true, w, gate == "drain" && PlanGateDeadline(final, false, g.On(), g.On() && past)))) break;
                if (!past && planned < int64_t(q)) early = true;   // released without its plan before its deadline
                if (head < 0) head = t;
                late = std::max(late, double(t) - P['l'] - lastSent); worst = std::max(worst, t - inAt[q]);
                lastSent = P['i'] * double(q - s0 + 1); queue.pop_front(); ++sent;
                if (ahead.erase(q)) continue;
                if (plans.erase(q) && plans.erase(q + 1)) ahead.insert(q + 1);   // the cascade: q + 1 first, from its own plan
            }
            stalled = stalled || (t > int(P['w']) && sent + uint64_t(P['d']) < uint64_t(t));
        }
        for (char c : rep)
            put(c == 'S' ? (stalled ? "stall" : "none") : c == 'Q' ? (maxQ <= size_t(P['m']) ? "qok" : "q" + s(maxQ)) : c == 'N' ? s(sent)
                : c == 'H' ? s(int(head)) : c == 'L' ? Hundredths(late) : c == 'E' ? B(early) : s(worst));
        return out;
    }
    if (rule == "results") {   // the one result-ring replay (grammar in the table head): feed, GPU answers, the head's reads, a tick each
        std::string read; std::map<char, double> P; in >> read; const std::string rep = Params(in, P);
        if (read != "armed" && read != "pair") return "no read '" + read + "'";
        struct Slot { int in = -1, v = -1; };   // the tick its result came in (-1: not yet), the frame it holds
        const int n = int(P['n']), z = std::max(1, int(P['z'])), g = int(P['g']), b = int(P['b']); const bool fin = P['f'] != 0, dl = P['x'] != 0;
        std::vector<Slot> ring(static_cast<size_t>(z)); std::vector<TransientRead> tr(static_cast<size_t>(n)); std::deque<int> pending; std::string got;
        int next = 0, ahead = int(P['h']), waits = 0, unknown = 0, reads = 0, last = -1, outs = 0; bool ordered = true;
        auto add = [&](int t, bool ready) { ring[size_t(next % z)] = { ready ? t : -1, next }; pending.push_back(next++); };
        for (int i = 0; i < int(P['q']); ++i) add(0, P['e'] != 0 && i % int(P['e']) == 0);
        for (int t = 0; t < int(P['t']) && outs < n; ++t, ahead = 0) {
            if (next < n && pending.size() < size_t(P['c'])) add(t, false);
            if (g && t % g == 0) for (auto& r : ring) if (r.in < 0) r.in = t;   // the GPU answers every g ticks
            while (!pending.empty()) {
                const int f = pending.front(); const Slot& r = ring[size_t(f % z)]; const bool in1 = r.in >= 0 && t >= r.in, in2 = in1 && t >= r.in + b;
                const char m = read == "pair" ? (TransientReadMustWait(fin, dl, pending.size(), size_t(z)) ? 'W' : 'L') : "WLN"[int(ArmedReadModeOf(fin, dl, ahead == 0, pending.size(), size_t(z)))];
                std::string o;
                if (read == "pair") {
                    auto r1 = [&](DiffStats& x, bool w) { if (!w && !in1) return false; ++reads; x.valid = true; x.sumMean = uint64_t(r.v); return true; };
                    auto r2 = [&](DiffStats& x, bool w) { if (!w && !in2) return false; x.valid = true; x.sumQ = uint64_t(r.v); return true; };
                    DiffStats d, d2; bool have2 = false;
                    if (!ReadTransientPair(tr[size_t(f)], true, true, m == 'W', r1, r2, d, d2, have2)) break;
                    o = s(d.sumMean) + ":" + (have2 ? s(d2.sumQ) : "-");
                } else if (!in1 && m == 'L') break;
                else { unknown += !in1 && m == 'N'; o = (!in1 && m == 'N' ? "n" : "") + s(r.v); }
                waits += m == 'W' && !in2; ordered = ordered && f == outs && r.v == f; ++outs; ++ahead; last = t;
                got += (got.empty() ? "" : ",") + o; pending.pop_front();
            }
        }
        for (char c : rep)
            put(c == 'G' ? got : c == 'O' ? B(ordered && outs == n) : c == 'W' ? s(waits) : c == 'U' ? s(unknown) : c == 'R' ? s(reads) : s(last));
        return out;
    }
    if (rule == "feed") {   // the core's held queue with the planner's book and the source repair's keys, fed ops (grammar in the table head)
        struct Job { uint64_t seq = 0, epoch = 0; bool plan = false; };
        pushmpc::core::HeldQueue q; pushmpc::core::PlanBook<Job, int> b; pushmpc::core::SpanKeys key; key.rgb.assign(3, key.kNone);
        const uint32_t k = u(), cap = u(); q.retimer.Configure(k, cap); RouteGate onTwos; for (int i = 1; i <= 600; ++i) onTwos.Push(true, i % 2 == 0);
        auto list = [](const auto& c, auto&& name) { std::string o; for (const auto& v : c) o += (o.empty() ? "" : "/") + name(v); return o.empty() ? std::string("-") : o; };
        auto seqOf = [&s](const auto& v) { return s(v.seq); }; auto keyOf = [&s](const auto& v) { return s(v.first); };
        for (std::string w; in.Next(w);) {
            const Fields x = w.size() > 1 ? Split(w.substr(1)) : Fields{}; const char c = w[0]; auto f = [&x](size_t i) { return i < x.size() ? uint64_t(x[i]) : 0; };
            if (x.size() < size_t(c == 'I' || c == 'T' || c == 'K' ? 2 : std::string("FXDPJNA").find(c) != std::string::npos)) return miss();
            if (c == 'I') { pushmpc::core::Pending p; p.seq = f(0); p.pts = int64_t(f(1)); p.compared = true; p.flags = f(2) ? PUSHCORE_SUBMIT_DISCONTINUITY : 0u; q.pendingIn.push_back(p); }
            else if (c == 'T') put(q.pendingIn.empty() ? "T!" : "T" + list(q.tested(f(0) != 0, uint32_t(f(1))), [&s](const auto& d) { return s(d.first) + "@" + (d.second ? s(*d.second) : "-"); }));
            else if (c == 'F') q.releaseHeld(uint32_t(f(0)));
            else if (c == 'G') { const auto p = q.take(); put("G" + (p ? s(p->seq) : "-")); }
            else if (c == 'X') q.waiting.erase(f(0));
            else if (c == 'O') { pushmpc::core::Pending rep; rep.pts = int64_t(f(0)); const auto* p = q.oldest(x.empty() ? nullptr : &rep); put("O" + (!p ? "-" : p == &rep ? "r" : s(p->seq))); }
            else if (c == 'J') b.queue(Job{ f(0) }, 3);
            else if (c == 'D') { Job j; j.seq = f(0); j.epoch = b.epoch - f(1); b.done(j, 7, 32); }
            else if (c == 'P') { int plan = 0; put("P" + B(b.take(f(0), plan))); }
            else if (c == 'N') key.ingested(f(0), 0, 17);
            else if (c == 'K') {
                for (uint64_t i = f(0); i <= f(1); ++i) { key.ingested(i, uint32_t(i), 17); key.rgb[key.rgbTurn()] = i; }
                key.pairA = key.lowPairA = f(0); key.pairB = key.lowPairB = f(1); key.guardPair = { f(0), f(1) }; key.spanDecision[{ f(0), f(1), f(0) }] = 1; key.repairedAhead.insert(f(1));
            } else if (c == 'S') q.startOver(b, key);
            else if (c == 'A') {
                const pushmpc::core::HeldQueue::Arming a{ true, uint32_t(f(1)), f(3) != 0 }; const bool busy = f(2) != 0; bool on = false;
                if (f(0) == 0) { for (int i = 1; i <= 600 && !on; ++i) on = q.fed(true, i % 2 == 0, a, busy, b, key); }
                else if (f(0) == 1) on = q.gateCarry(onTwos, a, busy, b, key);
                else if (f(0) == 2) { const auto blob = onTwos.Export(); on = q.gateAdopt(blob.data(), blob.size(), a, busy, b, key).value_or(false); }
                else { if (a.heldFrames == 1) q.routeGate.CarryFrom(onTwos); on = q.gateRearm(a, busy, b, key); }
                put("A" + B(on));
            } else if (c == '?') {
                const std::vector<uint64_t> pairs = { key.pairA, key.pairB, key.lowPairA, key.lowPairB, key.guardPair.first, key.guardPair.second }; std::vector<uint64_t> copies;
                for (const auto& [i, slot] : key.slotOf) if (key.rgbFind(i) >= 0) copies.push_back(i);
                put("i" + list(q.pendingIn, seqOf) + " w" + list(q.waiting, keyOf) + " g" + list(q.readyGraph, [&s](const auto& g) { return s(g.seq) + ":" + s(g.gap) + "@" + s(g.k); }) + " r" + s(q.retimer.Waiting()) +
                    " j" + list(b.jobs, [&s](const auto& j) { return s(j.seq) + (j.plan ? "p" : ""); }) + " d" + list(b.plans, keyOf) + (b.anyPlanDone ? "+" : "") + " m" + (b.anyQueued ? s(b.firstQueued) : "-") + (b.anyPlanQueued ? "p" : "") +
                    " e" + s(b.epoch) + " s" + list(key.slotOf, keyOf) + " c" + Join(copies) + " k" + s(size_t(std::count_if(pairs.begin(), pairs.end(), [&key](uint64_t v) { return v != key.kNone; })) + key.spanDecision.size() + key.repairedAhead.size()));
            } else return "no op '" + w + "'";
        }
        return out;
    }
    if (rule == "steps") {
        std::vector<uint64_t> ends; bool own = false;
        for (std::string op; in.Next(op);) if (op == "own") own = true; else ends.push_back(std::stoull(op));
        RepairSequence r; r.Start(ends, own); uint64_t e = 0;
        for (RepairSequence::Act a = r.Next(e); a != RepairSequence::Act::Done; a = r.Next(e)) put(a == RepairSequence::Act::RepairEnd ? "E" + s(e) : "O");
        put("D a" + s(int(r.Active())));
        return out;
    }
    if (rule == "quick" || kCases.count(rule)) {   // case lists of ':' fields; quick: the query, then per case its live quick graphs ('/'; '-' none)
        const auto f = Split; const int dev[2] = {}; std::string query; if (rule == "quick") in >> query;
        const auto q = f(query);
        for (std::string c; in.Next(c);) {
            if (rule != "quick") { const auto e = f(c); const auto& k = kCases.at(rule); if (e.size() < k.first) return miss(); put(k.second(e)); continue; }
            std::vector<QuickGateSeen> seen; std::istringstream l(c);
            for (std::string g; c != "-" && std::getline(l, g, '/');) { const auto v = f(g); if (v.size() < 5) return miss(); seen.push_back({ &dev[int(v[0]) & 1], uint32_t(v[1]), uint32_t(v[2]), uint32_t(v[3]), v[4] != 0 }); }
            if (q.size() < 4) return miss();
            put(s(int(QuickGateArmedFor(seen, &dev[int(q[0]) & 1], uint32_t(q[1]), uint32_t(q[2]), uint32_t(q[3])))));
        }
        return out;
    }
    if (rule == "still") {   // the shot (frames, change, moved share), its ops, ?s the verdict for s (?s<h: codes under h hundredths)
        std::string d, m; const uint32_t n = u(); in >> d >> m; if (!in.bad.empty()) return out;
        std::vector<FrameStat> v(n); std::vector<char> mk(n);
        for (uint32_t i = 0; i < n; ++i) { v[i].valid = i > 0; v[i].mean = 100.f; v[i].diff = std::stof(d); v[i].share = 0.1; v[i].moved = std::stod(m); }
        for (std::string op; in.Next(op);) {
            const size_t a = std::stoul(op.substr(1)), dash = op.find('-'), lt = op.find('<'), b = dash == std::string::npos ? a : std::stoul(op.substr(dash + 1)), col = op.find(':');
            const Fields x = col == std::string::npos ? Fields{} : Split(op.substr(col + 1));
            if (x.size() < size_t(op[0] == '~' ? 2 : std::string("=+DSK").find(op[0]) != std::string::npos)) return miss();
            if (op[0] == 't' && (a < 1 || a + 2 >= n)) return miss();
            if (op[0] == 't') { FrameStat w[4] = { v[a - 1], v[a], v[a + 1], v[a + 2] }; const TransientMarks m = DetectTransientLite(w); put(B(m.flash) + B(m.flash2) + B(m.insert)); continue; }
            if (op[0] == 'h') {   // the held pairs: marks of s once s + 2 is read, the pair (s-1, s) from the marks of s-2 .. s
                std::vector<TransientMarks> tm(n); std::string held;
                for (size_t q = 1; q + 2 < n; ++q) { FrameStat w[4] = { v[q - 1], v[q], v[q + 1], v[q + 2] }; tm[q] = DetectTransientLite(w); }
                for (size_t q = 2; q + 2 < n; ++q) { HoldPlan p; if (TransientHold(AnimMode::Full, uint32_t(a), false, tm[q - 2], tm[q - 1], tm[q], p) && p.whole && p.nearest) held += (held.empty() ? "" : " ") + s(q); }
                put(held.empty() ? "-" : held); continue;
            }
            if (op[0] != '?') { Shot(v, mk, op[0], a, b, x); continue; }
            std::vector<FrameStat> back; bool mb[kStillLookback + 1] = {};
            for (int q = int(a) - 1; q >= 0 && int(back.size()) <= kStillLookback; --q) { mb[back.size()] = mk[size_t(q)] != 0; back.push_back(v[size_t(q)]); }
            const StillVerdict sv = StillBefore(back.data(), mb, int(back.size()));
            const bool under = lt != std::string::npos && sv.codes * 100 < std::stod(op.substr(lt + 1));
            put(B(sv.still) + ":" + s(sv.pairs) + ":" + s(sv.age) + ":" + (under ? op.substr(lt) : Hundredths(sv.codes)));
        }
        return out;
    }
    if (rule == "clip") {   // a painted clip (grammar in the table head) through CompareRegions, MarkRepeat and PlanRepairs
        std::string size, mark; in >> size >> mark; if (!in.bad.empty()) return out;
        const Fields sz = Split(size); const int n = int(sz[0]), W = sz.size() > 2 ? int(sz[1]) : 160, H = sz.size() > 2 ? int(sz[2]) : 90;
        std::vector<Layer> layers; std::vector<std::pair<char, Fields>> asks; Layer clock{ 'A' }; if (mark != "-") clock.words['n'] = Split(mark);
        for (std::string w; in.Next(w);) {
            const char c = w[0]; const auto need = kClipWords.find(c); const Fields x = w.size() > 1 ? Split(w.substr(1)) : Fields{};
            auto in1 = [c](const char* set) { return std::string(set).find(c) != std::string::npos; };
            if (need == kClipWords.end() || (layers.empty() && !in1("ABO"))) return "no word '" + w + "'";
            if (x.size() < need->second) return miss();
            if (in1("ABO")) layers.push_back({ c, x, {}, {} }); else if (in1("?NMKCHTPS")) asks.push_back({ c, x });
            else if (in1("=sck+vqrdt")) layers.back().value.push_back({ c, x }); else layers.back().words[c] = x;
        }
        std::vector<CellGrid> grids(static_cast<size_t>(n)); std::vector<RegionFrame> frames(grids.size());
        for (int f = 0; f < n; ++f) {
            CellGrid& g = grids[size_t(f)]; g.w = W; g.h = H; g.cell = 4; g.v.resize(size_t(W) * H);
            for (const Layer& l : layers) if (const double x0 = l.Origin('x', f), y0 = l.Origin('y', f); l.Shown(f))
                for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) if (l.Covers(x - x0, y - y0)) { float& v = g.v[size_t(y) * W + x]; v = l.words.count('p') ? l.Paint(x, y, f, v) : l.Paint(x - x0, y - y0, f, v); }
            if (f) { frames[size_t(f)] = CompareRegions(grids[size_t(f) - 1], g); if (mark != "-" && clock.Step(f) == clock.Step(f - 1)) MarkRepeat(frames[size_t(f)]); }
        }
        std::vector<std::vector<ObjectClass>> objs(grids.size()); std::vector<TransientMarks> marks(grids.size() + 2);   // marks[f + 2]: frame f's
        if (std::any_of(asks.begin(), asks.end(), [](const auto& q) { return q.first == 'H' || q.first == 'T'; })) {   // as the planner (engine planner.cpp)
            std::vector<int16_t> px, py, nx, ny;
            for (size_t f = 1; f < grids.size(); ++f) {
                objs[f] = ClassifyObjects(frames[f], MatchBlocks(grids[f - 1], grids[f], frames[f], kCellChangeCodes), px, py, &nx, &ny); px.swap(nx); py.swap(ny);
                if (f + 2 >= grids.size()) continue;
                const float m[4] = { GridMean(grids[f - 1]), GridMean(grids[f]), GridMean(grids[f + 1]), GridMean(grids[f + 2]) };
                marks[f + 2] = DetectTransient(m, frames[f], frames[f + 1], frames[f + 2], &grids[f - 1], &grids[f], &grids[f + 1]);
            }
        }
        auto frameAt = [&](uint64_t q) -> const RegionFrame* { return q && q < frames.size() ? &frames[size_t(q)] : nullptr; };
        auto gridAt = [&](uint64_t q) -> const CellGrid* { return q < grids.size() ? &grids[size_t(q)] : nullptr; };
        // the picture cells a reporter asks about at f: the points given, or the layer's whole place at f - 1 and at f
        auto cellsOf = [&](const Layer& l, int f, const Fields& x, size_t from) {
            std::set<size_t> cells; auto add = [&](double u, double v) { if (u >= 0 && v >= 0 && u < W && v < H) cells.insert(size_t(v) * W + size_t(u)); };
            for (size_t i = from; i + 1 < x.size(); i += 2) add(x[i] + l.Origin('x', f), x[i + 1] + l.Origin('y', f));
            for (int q = f - 1; q <= f && x.size() <= from; ++q)
                for (int v = 0; v < H; ++v) for (int u = 0; u < W; ++u) if (l.Covers(u - l.Origin('x', q), v - l.Origin('y', q))) add(u, v);
            return cells;
        };
        for (const auto& [c, x] : asks) {
            const int a = int(x[0]), b = c == '?' || c == 'T' ? a : int(x[1]), by = c == 'N' || c == 'M' ? int(x[2]) : 1, li = c == 'M' ? int(x[3]) : c == 'C' ? int(x[2]) : c == 'H' && x.size() > 4 ? int(x[4]) : -1;
            if (a < 1 || b >= n || by < 1 || li >= int(layers.size())) return miss();
            Cover cover;
            if (c == 'T') { const TransientMarks& m = marks[size_t(a) + 2]; put(B(m.flash) + B(m.flash2) + B(m.insert)); continue; }
            if (c == 'P') {   // MatchBlocks' rows on 1, 3 and 4 threads against its own choice
                int differ = 0; uint64_t searched = 0;
                for (size_t f = size_t(a); f <= size_t(b); ++f) for (const unsigned t : { 1u, 3u, 4u }) {
                    const BlockMotion p = MatchBlocks(grids[f - 1], grids[f], frames[f], kCellChangeCodes), q = MatchBlocks(grids[f - 1], grids[f], frames[f], kCellChangeCodes, 8, 40, t);
                    differ += q.sx != p.sx || q.sy != p.sy || q.res != p.res || q.zero != p.zero || q.nch != p.nch || q.state != p.state || q.camOk != p.camOk ||
                        q.searched != p.searched || q.coarse != p.coarse || q.rigid != p.rigid || q.camFixX != p.camFixX || q.camFixY != p.camFixY; searched += q.searched;
                }
                put("b" + s(differ) + ":" + B(searched > 0)); continue;
            }
            if (c == 'H') {   // the hold plans of the pairs a .. b and what the compose writes of them (PickCompose)
                uint64_t cells = 0; int whole = 0, nearest = 0, kinds[3] = {}, shut = 0, open[3] = {}, line[3] = {}; const uint32_t flags = uint32_t(x[3]);
                for (size_t f = size_t(a); f <= size_t(b); ++f) {
                    const HoldPlan p = PlanHolds(M(x[2]), flags, frames[f], objs[f], marks[f], marks[f + 1], marks[f + 2], uint32_t(W), uint32_t(H));
                    cells += p.cells; whole += p.whole; nearest += p.nearest; kinds[0] += p.unexplained; kinds[1] += p.redrawn; kinds[2] += p.slid; shut += PickCompose(p, flags, false, false, 0).hold;
                    for (int g = 0; g < 3; ++g) { const ComposePick k = PickCompose(p, flags, true, false, g == 0 ? 1 : g == 1 ? -1 : 0); open[g] += k.hold; line[g] += k.line; }
                    if (li >= 0) cover.Add(layers[size_t(li)].Kept(int(f)), cellsOf(layers[size_t(li)], int(f), {}, 0), [&](size_t i) { return !p.mask.empty() && p.mask[i]; });
                }
                put(s(cells) + "w" + s(whole) + "n" + s(nearest) + ":u" + s(kinds[0]) + "r" + s(kinds[1]) + "s" + s(kinds[2]) + ":" + s(shut) + ":" + s(open[0]) + s(open[1]) + s(open[2]) + ":" + s(line[0]) + s(line[1]) + s(line[2]));
                if (li >= 0) put(cover.Text());
                continue;
            }
            PlanStats st; size_t parts = 0, whole = 0, on = 0, span = x.size() > 6 && c == 'M' ? size_t(x[6]) : 0; std::set<uint64_t> laid, ends; std::string gs;
            for (int f = a; f <= b; f += by) {
                bool hit = false; const RegionFrame& fr = frames[size_t(f)]; const bool host = LayInAllowed(IsHeld(GridDiff(grids[size_t(f) - 1], grids[size_t(f)])), fr.repeat);
                std::vector<uint64_t> over(size_t(W) * H);   // per cell the span of the laid part over it, 0 none
                for (const RepairGroup& g : PlanRepairs(uint64_t(f), frameAt, gridAt, kLookahead, PhaseShape::Linear, kCellChangeCodes, nullptr, &st)) {
                    ++parts; whole += g.whole;
                    const bool all = g.cells == g.mask.size() && g.shiftX == 0.f && g.shiftY == 0.f && g.carved == 0;
                    gs += (gs.empty() ? "" : ",") + s(g.d0) + "-" + s(g.d1) + "@" + s(std::lround(g.t * 1000)) + (!g.whole ? "p" : all ? "w" : "W") + (g.redrawn ? "r" : "");
                    if (g.redrawn) continue;   // held as drawn: not laid in
                    ends.insert(g.d0); ends.insert(g.d1); if (host && LayInPartFor(AnimMode::Full, g)) laid.insert(uint64_t(f));
                    if (c == 'M') hit = hit || (g.d1 - g.d0 >= span && g.mask[size_t(x[5] + (li < 0 ? 0 : layers[size_t(li)].Origin('y', f))) * W + size_t(x[4] + (li < 0 ? 0 : layers[size_t(li)].Origin('x', f)))] != 0);
                    if (c == 'C') for (size_t i : cellsOf(layers[size_t(li)], f, x, 3)) if (g.mask[i]) { over[i] = g.d1 - g.d0; cover.spans.insert(over[i]); }
                }
                on += hit;
                if (c == 'C') cover.Add(layers[size_t(li)].Kept(f), cellsOf(layers[size_t(li)], f, x, 3), [&](size_t i) { return over[i] != 0; });
            }
            put(c == '?' ? (gs.empty() ? "-" : gs) : c == 'C' ? cover.Text() : c == 'N' ? "n" + s(parts) + " w" + s(whole) + " r" + s(st.redrawn) : c == 'M' ? "m" + s(on)
                : "k" + s(laid.size()) + ":" + s(std::count_if(laid.begin(), laid.end(), [&](uint64_t q) { return ends.count(q) != 0; })));
        }
        return out;
    }
    if (rule == "film") {   // FilmTimeDetector fed the trace (grammar in the table head)
        std::string t, ms; size_t at = 0; in >> t >> ms; if (!in.bad.empty()) return out; t = Expand(t, at); const Fields iv = Split(ms);
        FilmTimeDetector d; std::vector<int> on(t.size() + 1); std::vector<float> st(t.size() + 1); int first = -1;
        for (size_t i = 0; i < t.size(); ++i) { const uint64_t n = i + 1; d.Push(n, t[i] != 'H', t[i] == 'X', iv[i % iv.size()]); on[n] = d.Engaged(); st[n] = d.SwitchT(n); if (on[n] && first < 0) first = int(n); }
        for (std::string w; in.Next(w);) {
            const size_t q = w.size() > 1 ? std::stoul(w.substr(1)) : 0; if (q >= on.size()) return miss();
            put(w[0] == 'e' ? s(first) : w[0] == 'E' ? B(first > 0) : w[0] == '?' ? B(on[q] != 0) : w[0] == 't' ? s(st[q]) : "no reporter '" + w + "'");
        }
        return out;
    }
    if (rule == "route" || rule == "lock" || rule == "cgate" || rule == "show") {
        std::string t; size_t at = 0; in >> t; if (!in.bad.empty()) return out; t = Expand(t, at);
        if (rule == "cgate") {   // W wholly held, P exact partial, N none, R a phase-locked repeat (wholly held)
            CadenceEvidence ev{ 240 }, part{ 240 }; int64_t open = -1, shut = -1;
            for (size_t i = 0; i < t.size(); ++i) {
                const DrawnPush d = DrawnEvidencePush(t[i] == 'R', t[i] == 'W' || t[i] == 'R', t[i] == 'P'); ev.Push(d.evidence); part.Push(d.partial);
                const bool g = ContentGate(2, ev.Animation(), part.Size(), part.Ratio());
                if (g && open < 0) open = int64_t(i) + 1; else if (!g && open >= 0 && shut < 0) shut = int64_t(i) + 1;
            }
            return "o" + s(open) + " c" + s(shut);
        }
            if (rule == "show") { ShowClassifier k; for (char c : t) k.Push(float(c - '0')); return std::string(1, "?FT"[int(k.Provisional())]); }   // ? not known, F feature, T TV limited
        if (rule == "lock") { CadenceLock lock; int locks = 0; for (char c : t) locks += lock.Push(c != 'G', c == 'R'); return "l" + s(locks); }
        struct Gate { RouteGate g; int64_t first[2] = { -1, -1 }; int quick = 0; };   // its last feed's first arming / disarming frame
        std::map<char, Gate> G; std::vector<std::pair<int, int>> edits; Gate& A = G['A'];   // gates by letter, A fed the trace
        auto feed = [](Gate& x, const std::string& tr) {
            x.first[0] = x.first[1] = -1;
            for (size_t i = 0; i < tr.size(); ++i) {
                if (x.g.Push(tr[i] != 'G', tr[i] == 'R') && x.first[x.g.Armed() ? 0 : 1] < 0) x.first[x.g.Armed() ? 0 : 1] = int64_t(i);
                x.quick += RouteArmed(true, 1, x.g.Armed(), true);
            }
        };
        feed(A, t); const RouteGate& g = A.g;
        put("a" + s(g.Arms()) + " d" + s(g.Disarms()) + " e" + s(int(g.Armed())) + " m" + (g.MaxRatio() == 0.0 ? "0" : g.MaxRatio() < CadenceEvidence::kOpen ? "<" : ">") +
            " r" + s(std::lround(g.Ratio() * 100)));
        for (std::string w; in.Next(w);) {   // @lo-hi / !lo-hi: A's first arming / disarming frame within [lo, hi]; the gate ops (table head)
            const char c = w[0]; size_t k = 0;
            if (c == '@' || c == '!') { const int64_t v = A.first[c == '!'], lo = std::stoll(w.substr(1)), hi = std::stoll(w.substr(w.find('-', 1) + 1)); put(w.substr(0, 1) + (v >= lo && v <= hi ? "in" : s(v))); continue; }
            if (c == 'x') { edits.push_back(w == "x-" ? std::make_pair(-1, 0) : std::make_pair(std::stoi(w.substr(1)), std::stoi(w.substr(w.find(':') + 1)))); continue; }
            if (w.size() < (c == '=' ? 3u : 2u) || std::string(">0+~=?").find(c) == std::string::npos) return "no op '" + w + "'";
            Gate& b = G[w[1]];
            if (c == '>') b.g.CarryFrom(A.g);
            else if (c == '0') b.g.Reset();
            else if (c == '+') feed(b, Expand(w.substr(2), k));
            else if (c == '~') {
                std::vector<uint8_t> blob = A.g.Export();
                for (const auto& [i, v] : edits) if (i < 0) blob.pop_back(); else blob[size_t(i)] = uint8_t(v);
                edits.clear(); put(B(b.g.Adopt(blob.data(), blob.size())));
            } else if (c == '=') {
                Gate& o = G[w[2]]; const std::string tr = Expand(w.substr(3), k); int64_t diff = -1;
                auto same = [&] { return b.g.Armed() == o.g.Armed() && b.g.Size() == o.g.Size() && b.g.Ratio() == o.g.Ratio() && b.g.Arms() == o.g.Arms(); };
                if (!same()) diff = 0;
                for (size_t i = 0; i < tr.size() && diff < 0; ++i) { b.g.Push(tr[i] != 'G', tr[i] == 'R'); o.g.Push(tr[i] != 'G', tr[i] == 'R'); if (!same()) diff = int64_t(i) + 1; }
                put(diff < 0 ? "=same" : "=" + s(diff));
            } else for (char r : w.substr(2)) {
                const RouteGate& x = b.g;
                put(std::string(1, r) + (r == 'a' ? s(x.Arms()) : r == 'd' ? s(x.Disarms()) : r == 'e' ? B(x.Armed()) : r == 's' ? s(x.Size()) : r == 'f' ? s(x.Frames())
                    : r == 'p' ? Hundredths(100 * x.Ratio()) : r == 'i' ? s(b.first[0]) : r == 'q' ? s(b.quick) : r == 'b' ? s(x.Export().size()) : "?"));
            }
        }
        return out;
    }
    if (rule != "push" && rule != "next") return "no rule '" + rule + "'";
    Retimer r; std::string trace; std::vector<Action> acts; uint64_t f = 0;
    { const uint32_t k = u(), cap = u(); size_t at = 0; r.Configure(k, cap); in >> trace; trace = Expand(trace, at); }
    for (size_t i = 0; i < trace.size(); ++i) {
        const char t = trace[i]; const bool repeat = t == 'R', gap = f == 0 || t == 'G';
        if (t == 'K') { size_t n = 0; r.SetK(uint32_t(std::stoul(trace.substr(i + 1), &n))); i += n; put("k" + s(r.K()) + "/" + s(r.Cap()) + "w" + s(r.Waiting())); }
        else if (rule == "next") {
            const auto st = r.Next(f++, repeat, gap); const bool moves = st.kind == Retimer::Step::New || st.kind == Retimer::Step::StillEnd;
            put("NRES"[st.kind] + (moves ? s(st.span) : "") + "." + s(st.shown));
        } else {
            if (t == 'F') r.Flush(acts); else r.Push(f++, repeat, gap, acts);
            for (const auto& a : acts) put(s(a.frame) + (a.kind == Action::Drop ? "x" : ":" + s(a.gap) + "@" + s(a.multiplier)));
            acts.clear();
        }
    }
    if (rule == "push") put("w" + s(r.Waiting()));
    return out;
}

LOGIC_MODULE(held) {
    const std::string table = rows::Table("held.txt");
    CHECK(rows::ForEach(table, "", [&](rows::Row& r) {
        const std::string got = r.in.Out(HeldRow(r.rule, r.in));
        logic_test::Eq(lt_counts_, r.want.empty() ? "empty expect" : got, r.want, r.id.c_str(), table.c_str(), r.line);   // an empty expected text never passes
    }) > 0);
    // code CHECKs (C05-3): the film-time switch over 100 film origins of 24p threes (within 0.125 frame), and two hand-built plans
    double maxErr = 0; int origins = 0;
    for (int oi = 0; oi < 100; ++oi) {
        const double o = oi / 100.0; FilmTimeDetector e; bool any = false;
        for (int m = 1; m < 200; ++m) {
            const int kc = int(std::floor(0.8 * m - o)), kp = int(std::floor(0.8 * (m - 1) - o)); const bool ch = kc / 3 != kp / 3;
            e.Push(uint64_t(m), ch, false, 1000.0 * 1001.0 / 30000.0);
            if (ch && e.Engaged()) { any = true; maxErr = std::max(maxErr, std::fabs(double(e.SwitchT(uint64_t(m))) - std::clamp(((kc / 3) * 3 + o) * 1.25 - (m - 1), 0.0, 1.0))); }
        }
        origins += any;
    }
    CHECK(origins == 100 && maxErr <= 0.126);
    RegionFrame r; r.valid = true; r.changed.assign(size_t(32) * 18, 0); RegionFrame rc = r; rc.cut = true;
    ObjectClass pan; pan.kind = ObjectClass::Slid; pan.cells = 200; ObjectClass ch; ch.kind = ObjectClass::Redrawn; ch.cells = 40;
    for (uint32_t i = 0; i < 40; ++i) ch.idx.push_back(5 * 32 + 5 + i % 8 + (i / 8) * 32);
    ch.x0 = 5; ch.x1 = 12; ch.y0 = 5; ch.y1 = 9;
    const TransientMarks z{}; TransientMarks fl{}; fl.flash = true; const AnimMode cam = AnimMode::CameraOnly;
    const HoldPlan hp = PlanHolds(cam, kHoldFilmTime, r, { pan, ch }, z, z, z, 32, 18, 0.f, 0.f, 0.6f), hn = PlanHolds(cam, 0u, r, { pan, ch }, z, z, z, 32, 18, 0.f, 0.f, 0.6f);
    CHECK(hp.nearest && std::fabs(hp.tSwitch - 0.6f) < 1e-6f && hp.redrawn == 1 && hp.slid == 1 && hp.cells > 0 && !hn.nearest);   // film time holds the drawn part (at 0.6), not the pan; off without the flag
    const HoldPlan hc = PlanHolds(cam, kHoldTransients, rc, { pan, ch }, z, z, z, 32, 18), hf = PlanHolds(cam, kHoldTransients, rc, { pan, ch }, z, z, fl, 32, 18), hk = PlanHolds(cam, kHoldTransients, r, { pan, ch }, z, z, z, 32, 18);
    CHECK(hc.cut && !hc.any() && hf.whole && !hf.cut && !hk.cut && hk.cells > 0);   // a cut: marked, nothing held; a flash keeps its whole hold
}
