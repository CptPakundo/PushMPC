// Module "osd_graph": contract check of the on-screen status box's graph data model, layout and the CPU mirrors of the shader's
// graph drawing (routes/dshow/src/PushMpcOsdGraph.h, the graph parts of PushMpcOsdText.h). Pure code: no filter, no GPU.
// Split out of tests/contract/osd.cpp at the module boundary (OSD-M3); each row keeps its label.
#include "logic_test.h"
#include "../../routes/dshow/src/PushMpcOsdText.h"
#include "../../routes/dshow/src/PushMpcOsdGraph.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <format>
#include <string>
#include <vector>

using namespace pm;

namespace {
std::string Utf8(const std::wstring& w) { std::string o; for (wchar_t c : w) o += c < 128 ? char(c) : '?'; return o; }
}

LOGIC_MODULE(osd_graph)
{
    auto check = [&](bool ok, const auto& what, const std::wstring& got) { logic_test::Report(lt_counts_, ok, Utf8(std::wstring(what)).c_str(), __FILE__, __LINE__, ok ? std::string() : Utf8(got)); };
    float adv[kOsdAtlasGlyphs][2] = {};
    for (auto& a : adv) { a[0] = 0.0f; a[1] = 20.0f; }
    {   // P875 rows: the graph data model part 1 (PushMpcOsdGraph.h). QPC 1e7 / s; window [now - 4 s, now]; times in s.
    const double F = 1e7; const int64_t B = 1000000000;
    auto Q = [&](double t) { return B + int64_t(std::llround(t * F)); };
    auto Fr = [&](double t, uint32_t tgtUs, uint8_t fl = 0) { OsdFrameSample s; s.qpc = Q(t); s.targetUs = tgtUs; s.flags = fl; return s; };
    // (1) 240 fps on 240 columns (4 frames per column): 12.5 ms spikes in the first column, mid-column, ON a column
    // boundary (t = 2.0 -> column 120) and the last frame (t = 4.0 -> last column) each survive as the column max
    std::vector<OsdFrameSample> d;
    const std::vector<int> drop = { 0, -1, 299, 300, 478, 479, 958, 959 };   // the two frames before each spike
    for (int k = -24; k <= 960; ++k) if (std::find(drop.begin(), drop.end(), k) == drop.end()) d.push_back(Fr(k / 240.0, 4167));
    auto cd = OsdGraphColumns(OsdGraphPoints(d, Q(4.0), F, 4.0), 4.0, 240);
    std::vector<unsigned> tall; bool bandOk = true;
    for (unsigned i = 0; i < cd.size(); ++i) if (cd[i].maxMs > 10.0f) { tall.push_back(i); bandOk = bandOk && std::fabs(cd[i].maxMs - 12.5f) < 1e-3f && cd[i].minMs < 4.2f && cd[i].count >= 2; }
    const OsdGraphScale sd1 = OsdGraphScaleFor(cd, 4.167);
    check(tall == std::vector<unsigned>{ 0, 75, 120, 239 } && bandOk && sd1.mult == 3 && !sd1.clipped,
          L"P875 spike survives 4:1 decimation: 12.5 ms in the first column, mid, on a column boundary and in the last column = column max, band min kept",
          std::format(L"tall {} cols, scale {}x", tall.size(), sd1.mult));
    // (2) 24 fps on 640 columns (sparse): each frame a step at its exact sub-column position; empty columns hold the value
    std::vector<OsdFrameSample> s24;
    for (int k = -1; k <= 96; ++k) s24.push_back(Fr(k / 24.0 + (k == 50 ? 0.010 : 0.0), 41667));
    auto c24 = OsdGraphColumns(OsdGraphPoints(s24, Q(4.0), F, 4.0), 4.0, 640);
    bool stepOk = true; unsigned ones = 0;
    for (int k = 0; k <= 95; ++k) {
        const double x = (Q(k / 24.0 + (k == 50 ? 0.010 : 0.0)) - B) / F * 160.0;
        const OsdGraphColumn& kc = c24[unsigned(x)];
        stepOk = stepOk && kc.count == 1 && std::fabs(kc.stepFrac - float(x - std::floor(x))) < 1e-4f;
    }
    for (auto& kc : c24) ones += kc.count == 1;
    const unsigned c50 = unsigned((Q(50 / 24.0 + 0.010) - B) / F * 160.0);
    check(stepOk && ones == 97 && c24[0].count == 1 && c24[0].stepFrac == 0.0f && c24[1].count == 0 && std::fabs(c24[1].heldMs - 41.667f) < 1e-2f
          && std::fabs(c24[6].stepFrac - 0.6667f) < 1e-3f && std::fabs(c24[c50 + 1].heldMs - 51.667f) < 1e-2f && c24[c50 + 1].count == 0
          && std::fabs(c24[c50].heldMs - 41.667f) < 1e-2f && !(c24[1].colFlags & kOsdColNoData),
          L"P875 sparse steps: 24 fps on 640 columns, every frame a step at its exact sub-column position, empty columns hold the previous value",
          std::format(L"{} one-sample columns, col 6 frac {:.4f}", ones, c24[6].stepFrac));
    // (3) scale: 72 fps (target 13.889 ms) with one 69.4 ms frame at t = 5.0: 2x before, 6x the moment it arrives,
    // still 6x at now = 8.999 (it is in the window), 2x at now = 9.001 (it has left)
    std::vector<OsdFrameSample> s72;
    for (int k = -72; k <= 72 * 11; ++k) if (k < 356 || k > 359) s72.push_back(Fr(k / 72.0, 13889));
    auto ScaleAt = [&](double now) { auto cc = OsdGraphColumns(OsdGraphPoints(s72, Q(now), F, 4.0), 4.0, 640); return OsdGraphScaleFor(cc, 13.889); };
    const OsdGraphScale a1 = ScaleAt(4.99), a2 = ScaleAt(5.0), a3 = ScaleAt(8.999), a4 = ScaleAt(9.001);
    check(a1.mult == 2.5f && a2.mult == 6 && a3.mult == 6 && a4.mult == 2.5f && std::fabs(a2.topMs - 83.334f) < 1e-2f && !a2.clipped,
          L"P875 y scale (P876: default 2.5x): 2.5x target, grows to 6x the moment a 69 ms frame arrives, holds while it is in the 4 s window, back to 2.5x once it left",
          std::format(L"{}x {}x {}x {}x", a1.mult, a2.mult, a3.mult, a4.mult));
    // (4) clip: a 208 ms stall at 72 fps is above 8x (111 ms): scale 8x; clipped = its column plus the columns its step
    // holds through until the next frame (2.2 columns later), value kept for the label, nothing else clipped
    std::vector<OsdFrameSample> st;
    for (int k = -72; k <= 288; ++k) if (k < 131 || k > 144) st.push_back(Fr(k / 72.0, 13889));
    auto cs = OsdGraphColumns(OsdGraphPoints(st, Q(4.0), F, 4.0), 4.0, 640);
    const OsdGraphScale sc = OsdGraphScaleFor(cs, 13.889);
    unsigned clipN = 0; for (auto& kc : cs) clipN += (kc.colFlags & kOsdColClip) != 0;
    check(sc.mult == 8 && sc.clipped && std::fabs(sc.clipMaxMs - 208.33f) < 1e-2f && sc.clipColumn == 322 && clipN == 3
          && (cs[322].colFlags & kOsdColClip) && (cs[324].colFlags & kOsdColClip) && !(cs[325].colFlags & kOsdColClip),
          L"P875 clip: a 208 ms stall above 8x target -> scale 8x, its step's columns clipped (322-324), its value kept for the top-edge label",
          std::format(L"{}x clip {:.2f} ms col {} ({} cols)", sc.mult, sc.clipMaxMs, sc.clipColumn, clipN));
    // (5) ring wrap: 20000 writes into 8192 slots -> the newest 8191 in order with every field; base index cut; small ring edges
    static OsdFrameRing<8192> rg;
    for (uint32_t i = 0; i < 20000; ++i) { OsdFrameSample s; s.qpc = i; s.due = -int64_t(i); s.targetUs = i % 1000; s.kind = uint8_t(i % 3); s.flags = uint8_t(i % 16); s.fgLevel = uint8_t(i % 5);
        s.presentQpc = int64_t(i) + 7; s.shownQpc = int64_t(i) * 3; s.timeSrc = uint8_t(i % 8); rg.Push(s); }
    const auto sn = rg.Snapshot();
    bool ringOk = sn.size() == 8191;
    for (size_t i = 0; ringOk && i < sn.size(); ++i) { const uint32_t v = uint32_t(20000 - 8191 + i);
        ringOk = sn[i].qpc == v && sn[i].due == -int64_t(v) && sn[i].targetUs == v % 1000 && sn[i].kind == v % 3 && sn[i].flags == v % 16 && sn[i].fgLevel == v % 5
            && sn[i].presentQpc == int64_t(v) + 7 && sn[i].shownQpc == int64_t(v) * 3 && sn[i].timeSrc == v % 8; }
    OsdFrameRing<16> r16; for (int i = 0; i < 15; ++i) r16.Push(Fr(i, 1));
    const size_t n15 = r16.Snapshot().size(); const int64_t f15 = r16.Snapshot()[0].qpc;
    r16.Push(Fr(15, 1));
    check(ringOk && rg.Snapshot(19990).size() == 10 && rg.Snapshot(19990)[0].qpc == 19990 && rg.Snapshot(25000).empty()
          && n15 == 15 && f15 == Q(0) && r16.Snapshot().size() == 15 && r16.Snapshot()[0].qpc == Q(1),
          L"P875 ring wrap: 20000 writes in 8192 slots -> newest 8191 in order, all fields; base cut; 16-slot ring keeps 15 at the boundary",
          std::format(L"{} entries", sn.size()));
    // (6) empty / one frame / drops: no points, all columns no data, scale 2x, no target runs; a drop is a mark that never
    // breaks the delivered chain (interval 13.9 ms across it, not 5 ms)
    auto ce = OsdGraphColumns(OsdGraphPoints({}, Q(4.0), F, 4.0), 4.0, 640);
    const OsdGraphScale se = OsdGraphScaleFor(ce, 13.889);
    bool allNo = true; for (auto& kc : ce) allNo = allNo && (kc.colFlags & kOsdColNoData);
    const auto p1 = OsdGraphPoints({ Fr(3.0, 13889) }, Q(4.0), F, 4.0);
    const auto pd = OsdGraphPoints({ Fr(3.0, 13889), Fr(3.005, 13889, kOsdFlDropped), Fr(3.0 + 0.013889, 13889) }, Q(4.0), F, 4.0);
    check(allNo && se.mult == 2.5f && std::fabs(se.topMs - 34.7225f) < 1e-3f && !se.clipped && OsdGraphTargetRuns(ce).empty() && p1.empty()
          && pd.size() == 2 && std::isnan(pd[0].ms) && (pd[0].flags & kOsdFlDropped) && std::fabs(pd[1].ms - 13.889) < 1e-3
          && OsdGraphPoints({}, Q(4.0), 0.0, 4.0).empty() && OsdGraphColumns({}, 4.0, 0).empty(),
          L"P875 empty / one frame / drops: no data columns, 2.5x scale, no target line; a drop is a mark and never breaks the interval chain",
          std::format(L"{} points with a drop", pd.size()));
    {   // P879 carry-over: 24 fps at k / 24 + 20 ms on 640 columns (first in-window frame at 0.02 s = column 3.2). Without
        // `enter` columns 0..2 are NoData (old behaviour); with it they hold the pre-window 41.667 ms (count 0) and column 3
        // holds it in; the points (stats) are identical; one frame before the window = no interval = no enter (NoData kept)
        std::vector<OsdFrameSample> sc;
        for (int k = -3; k <= 95; ++k) sc.push_back(Fr(k / 24.0 + 0.02, 41667));
        OsdGraphPoint en;
        const auto pa = OsdGraphPoints(sc, Q(4.0), F, 4.0), pb = OsdGraphPoints(sc, Q(4.0), F, 4.0, OsdGraphTime::Handed, &en);
        const auto ca = OsdGraphColumns(pa, 4.0, 640); auto cb = OsdGraphColumns(pb, 4.0, 640, &en);
        bool okB = true;
        for (int i = 0; i <= 2; ++i) okB = okB && !(cb[size_t(i)].colFlags & kOsdColNoData) && cb[size_t(i)].count == 0 && std::fabs(cb[size_t(i)].heldMs - 41.667f) < 1e-3f
                                           && std::fabs(cb[size_t(i)].maxMs - 41.667f) < 1e-3f && std::fabs(cb[size_t(i)].targetMs - 41.667f) < 1e-3f;
        std::vector<OsdFrameSample> s1 = { Fr(-0.02, 41667) };
        for (int k = 0; k <= 95; ++k) s1.push_back(Fr(k / 24.0 + 0.02, 41667));
        OsdGraphPoint e1;
        const auto p1c = OsdGraphPoints(s1, Q(4.0), F, 4.0, OsdGraphTime::Handed, &e1);
        const auto c1c = OsdGraphColumns(p1c, 4.0, 640, &e1);
        check((ca[0].colFlags & kOsdColNoData) && (ca[2].colFlags & kOsdColNoData) && okB && cb[3].count == 1 && std::fabs(cb[3].heldMs - 41.667f) < 1e-3f
              && std::fabs(en.ms - 41.667) < 1e-3 && pa.size() == pb.size() && pa.size() == 96 && std::isnan(e1.ms) && (c1c[0].colFlags & kOsdColNoData)
              && OsdGraphScaleFor(cb, 41.667).mult == 2.5f,
              L"P879 carry-over: the pre-window interval is held into the columns before the first in-window sample (not NoData); points unchanged; no pre-window interval = NoData as before",
              std::format(L"enter {:.3f} ms, points {} / {}, col 3 count {}", en.ms, pa.size(), pb.size(), cb[3].count));
    }
    {   // P879 graph line (the CPU mirror of kHlsl OsdGraphLine), known answers: A 10 x 100 px at (100, 50), top 10 ms, 1080p (line
        // 1.5 px, inset 1.25 px) -> y(5 ms) = 100 exactly. Flat 5 ms: coverage 1 on the line, 0.25 at 1 px off, 0 at 2 px off.
        // Column 5: one sample 10 ms (top) at stepFrac 0.5 -> a riser at x 105.5 from y 51.25 to 100 (cov 1 at y 75 on it,
        // 0 at x 102.5); amber (excess 5 ms at 240 Hz); column 9 NoData -> nothing; packing bits; graph off when top = 0.
        std::vector<OsdGraphColumn> gc(10);
        for (auto& k : gc) { k.heldMs = k.minMs = k.maxMs = k.lastMs = k.meanMs = 5.0f; k.targetMs = 5.0f; }
        gc[5].count = 1; gc[5].minMs = gc[5].maxMs = gc[5].lastMs = gc[5].meanMs = 10.0f; gc[5].stepFrac = 0.5f; gc[5].excessMs = 5.0f;
        gc[6].heldMs = 10.0f; gc[7].count = 3; gc[9].colFlags = kOsdColNoData;
        const auto g3 = OsdGraphGpuCols(gc, OsdGraphStyles(gc, 240.0));
        const float rA[4] = { 100, 50, 110, 150 };
        const OsdGraphGeom gg = OsdGraphGeomFor(rA, 10.0f, 5.0f, 10, 1080), off = OsdGraphGeomFor(rA, 0.0f, 5.0f, 10, 1080);
        bool a0 = false, a1 = false, a2 = false;
        const float on = OsdGraphLine(gg, g3, 102.5f, 100.0f, a0), one = OsdGraphLine(gg, g3, 102.5f, 101.0f, a0), two = OsdGraphLine(gg, g3, 102.5f, 102.0f, a0);
        const float rise = OsdGraphLine(gg, g3, 105.5f, 75.0f, a1), beside = OsdGraphLine(gg, g3, 102.5f, 75.0f, a2), nod = OsdGraphLine(gg, g3, 109.5f, 100.0f, a2);
        const unsigned b5 = unsigned(g3[5].c1[3]), b7 = unsigned(g3[7].c1[3]), b9 = unsigned(g3[9].c1[3]), b0 = unsigned(g3[0].c1[3]);
        check(std::fabs(OsdGraphY(gg, 5.0f) - 100.0f) < 1e-4f && std::fabs(OsdGraphY(gg, 10.0f) - 51.25f) < 1e-4f && std::fabs(OsdGraphY(gg, 0.0f) - 148.75f) < 1e-4f
              && std::fabs(on - 1.0f) < 1e-5f && std::fabs(one - 0.25f) < 1e-5f && two == 0.0f && std::fabs(rise - 1.0f) < 1e-5f && a1 && !a0 && beside == 0.0f && std::fabs(nod - 0.75f) < 1e-5f
              && b0 == kOsdGpuData && b5 == (kOsdGpuData | kOsdGpuOne | kOsdGpuAmber) && b7 == (kOsdGpuData | kOsdGpuOne | kOsdGpuTwo) && b9 == 0u
              && g3[5].c1[0] == 0.5f && g3[0].c1[0] == 0.0f && gg.scale[3] == 1.0f && off.scale[3] == 0.0f && std::fabs(gg.style[0] - 1.5f) < 1e-6f
              && std::fabs(OsdGraphGeomFor(rA, 10.0f, 5.0f, 10, 2160).style[0] - 3.0f) < 1e-6f,
              L"P879 graph line (CPU mirror of the shader): y mapping with the inset, analytic AA coverage 1 / 0.25 / 0, the riser keeps a one-sample spike, amber per column, NoData draws nothing (x 109.5 gets only column 8's 0.5 px AA end = 0.75), t3 packing bits, line 1.5 px at 1080p / 3 px at 4K",
              std::format(L"cov on {:.4f} 1px {:.4f} 2px {:.4f} riser {:.4f} beside {:.4f} nodata {:.4f}, bits {} {} {} {}", on, one, two, rise, beside, nod, b0, b5, b7, b9));
    }
    {   // P890 connected line (column-owned segment), geometry of the P879 row (top 10, 1080p, hw 0.75, y(5) = 100).
        // (a) column 3 count 1 held 5 -> last 5.2 (y 98.05): segment (103, 100) -> (104, 98.05); at (103.5, 100.025) the
        // capsule distance gives 1.25 - 0.4563 = 0.7937 (column 2's end cap 0.7494, column 4 starts at 98.05 -> 0); the
        // step line gave 1 there. (b) column 3 dense count 3 (min 4 / max 6 / mean 5 / last 6), column 4 count 0 holding 6:
        // column 4 starts at column 3's MEAN (y 100) and ends at 6 (y 90.25): (104.5, 95.125) covered 1 (step line: 0).
        const float rA[4] = { 100, 50, 110, 150 };
        const OsdGraphGeom gg = OsdGraphGeomFor(rA, 10.0f, 5.0f, 10, 1080);
        std::vector<OsdGraphColumn> ga(10), gb(10);
        for (auto& k : ga) { k.heldMs = k.minMs = k.maxMs = k.lastMs = k.meanMs = 5.0f; k.targetMs = 5.0f; }
        for (auto& k : gb) { k.heldMs = k.minMs = k.maxMs = k.lastMs = k.meanMs = 5.0f; k.targetMs = 5.0f; }
        ga[3].count = 1; ga[3].minMs = ga[3].maxMs = ga[3].lastMs = ga[3].meanMs = 5.2f; ga[3].stepFrac = 0.5f;
        for (int i = 4; i < 10; ++i) ga[size_t(i)].heldMs = ga[size_t(i)].minMs = ga[size_t(i)].maxMs = ga[size_t(i)].lastMs = ga[size_t(i)].meanMs = 5.2f;
        gb[3].count = 3; gb[3].minMs = 4.0f; gb[3].maxMs = 6.0f; gb[3].meanMs = 5.0f; gb[3].lastMs = 6.0f; gb[3].stepFrac = 0.2f;
        for (int i = 4; i < 10; ++i) gb[size_t(i)].heldMs = gb[size_t(i)].minMs = gb[size_t(i)].maxMs = gb[size_t(i)].lastMs = gb[size_t(i)].meanMs = 6.0f;
        const auto ta = OsdGraphGpuCols(ga, OsdGraphStyles(ga, 240.0)), tb = OsdGraphGpuCols(gb, OsdGraphStyles(gb, 240.0));
        const float ya = OsdGraphY(gg, 5.2f), ax = 1.0f, ay = ya - 100.0f, px = 0.5f, py = 0.025f;
        const float tt = OsdSat((px * ax + py * ay) / (ax * ax + ay * ay)), dd = std::sqrt((px - ax * tt) * (px - ax * tt) + (py - ay * tt) * (py - ay * tt));
        const float expA = OsdSat(0.75f + 0.5f - dd);
        bool am = false;
        const float cA = OsdGraphLine(gg, ta, 103.5f, 100.025f, am);
        const float yb = (OsdGraphY(gg, 5.0f) + OsdGraphY(gg, 6.0f)) * 0.5f, cB = OsdGraphLine(gg, tb, 104.5f, yb, am);
        check(std::fabs(ya - 98.05f) < 1e-4f && std::fabs(cA - expA) < 1e-5f && std::fabs(expA - 0.7937f) < 1e-3f && std::fabs(cB - 1.0f) < 1e-5f && std::fabs(yb - 95.125f) < 1e-4f,
              L"P890 connected line (CPU mirror of the shader): a column-owned AA segment from held (or the dense previous column's mean) to last / mean; no mean-to-last gap after a dense column",
              std::format(L"cov a {:.4f} (expected {:.4f}), b {:.4f} at y {:.3f}", cA, expA, cB, yb));
    }
    {   // P894 route 2 (line through the column-edge values), 10 columns over 10 s (x = t). (a) samples (0.75, 10) (1.75, 20)
        // (3.0, 30), targets = values: edge 1 sits 25 % from 10 to 20 -> 12.5; edge 2 at 0.25 / 1.25 from 20 to 30 -> 22; edge 3
        // exactly on the sample -> 30; after the last sample: held 30. t3: column 1 start 12.5, end 22. Line: column 0 runs
        // 10 -> 12.5, so (100.5, y(11.25)) is covered 1 (HEAD's flat 10 -> 10 run is 3 px away there: 0).
        // (b) amber spike (1.75, 40, target 10) at 240 Hz between 10 ms samples: column 0 holds 10 (next sample amber), column 1
        // ends at the apex 40, column 2 (held amber) ends at its last 10 and starts at 40: the P890 spike geometry.
        auto Pq = [](double t, double ms, double tgt) { OsdGraphPoint p; p.t = t; p.ms = ms; p.targetMs = tgt; return p; };
        const auto ka = OsdGraphColumns({ Pq(0.75, 10, 10), Pq(1.75, 20, 20), Pq(3.0, 30, 30) }, 10.0, 10);
        const auto ta = OsdGraphGpuCols(ka, OsdGraphStyles(ka, 240.0));
        const auto kb = OsdGraphColumns({ Pq(0.75, 10, 10), Pq(1.75, 40, 10), Pq(2.5, 10, 10), Pq(4.2, 10, 10) }, 10.0, 10);
        const auto tb = OsdGraphGpuCols(kb, OsdGraphStyles(kb, 240.0));
        const float rA[4] = { 100, 50, 110, 150 };
        const OsdGraphGeom gg = OsdGraphGeomFor(rA, 40.0f, 10.0f, 10, 1080);
        bool am = false;
        const float cNew = OsdGraphLine(gg, ta, 100.5f, OsdGraphY(gg, 11.25f), am);
        auto nr = [](float a, float b) { return std::fabs(a - b) < 1e-5f; };
        const bool okA = nr(ka[0].endMs, 12.5f) && nr(ka[1].endMs, 22.0f) && nr(ka[2].endMs, 30.0f) && nr(ka[3].endMs, 30.0f) && nr(ka[9].endMs, 30.0f)
                         && nr(ta[0].c0[3], 12.5f) && nr(ta[1].c0[0], 12.5f) && nr(ta[1].c0[3], 22.0f) && nr(ta[2].c0[0], 22.0f) && nr(cNew, 1.0f);
        const bool okB = nr(tb[0].c0[3], 10.0f) && nr(tb[1].c0[0], 10.0f) && nr(tb[1].c0[3], 40.0f) && nr(tb[2].c0[0], 40.0f) && nr(tb[2].c0[3], 10.0f)
                         && nr(kb[1].endMs, 30.0f);
        check(okA && okB,
              L"P894 route 2 known answers: column end = value at the column edge, linear between the samples around it (12.5 at 25 % from 10 to 20, 22, a sample on the edge, held after the last); t3 start = previous end; the line passes the interpolated value; amber zone keeps the step (hold before, apex, held-amber fall)",
              std::format(L"ends {} {} {} {} | t3 {} {} {} {} cov {:.4f} | amber {} {} {} {} {} (raw end {})", ka[0].endMs, ka[1].endMs, ka[2].endMs, ka[3].endMs,
                          ta[0].c0[3], ta[1].c0[0], ta[1].c0[3], ta[2].c0[0], cNew, tb[0].c0[3], tb[1].c0[0], tb[1].c0[3], tb[2].c0[0], tb[2].c0[3], kb[1].endMs));
    }
    {   // P894 route 2 property row on real OsdGraphColumns output: 400 columns over 10 s, jittered ~33 fps (some columns dense,
        // some empty), a 0.5 s gap (count-0 run), an amber 40 ms spike, a dense amber column. For every pair of adjacent data
        // columns the segment start == the previous end (exact, through OsdGraphSegY); every t3 float finite; outside the amber
        // zone each end lies between the two samples around the column edge; inside it each end == lastMs.
        std::vector<OsdGraphPoint> pp; double t = 0.01; int n = 0;
        while (t < 9.99) {
            OsdGraphPoint p; p.t = t; p.ms = 10.0 + 0.8 * std::sin(0.7 * n); p.targetMs = 10.0;   // +-0.8 ms: under the 240 Hz amber margin (1.04 ms)
            if (n == 150) p.ms = 40.0;
            if (!(t > 3.0 && t < 3.5)) pp.push_back(p);
            if (n == 200) { OsdGraphPoint q = p; q.t = t + 0.002; q.ms = 30.0; pp.push_back(q); }
            t += 0.03 + 0.01 * std::sin(1.3 * n); ++n;
        }
        const unsigned NC = 400;
        const auto kc = OsdGraphColumns(pp, 10.0, NC);
        const auto st = OsdGraphStyles(kc, 240.0);
        const auto tc = OsdGraphGpuCols(kc, st);
        const float rB[4] = { 0, 0, 400, 100 };
        const OsdGraphGeom gb = OsdGraphGeomFor(rB, 50.0f, 10.0f, NC, 1080);
        bool finite = true, joined = true, inBr = true, inZone = true; int nZone = 0, nInterp = 0, nDense = 0, nDenseAmber = 0, nEmpty = 0;
        for (const auto& gcol : tc) for (int q = 0; q < 4; ++q) finite = finite && std::isfinite(gcol.c0[q]) && std::isfinite(gcol.c1[q]);
        std::vector<int> nextAm(NC, 0); bool nxt = false;
        for (int i = int(NC) - 1; i >= 0; --i) { nextAm[size_t(i)] = nxt ? 1 : 0; if (kc[size_t(i)].count) nxt = st[size_t(i)].amber; }
        for (unsigned i = 0; i < NC; ++i) {
            const unsigned bb = unsigned(tc[i].c1[3]);
            if ((bb & kOsdGpuData) == 0u) continue;
            nDense += kc[i].count >= 2; nDenseAmber += kc[i].count >= 2 && st[i].amber; nEmpty += kc[i].count == 0;
            if (i > 0 && (unsigned(tc[i - 1].c1[3]) & kOsdGpuData) != 0u) {
                float s0 = 0, e0 = 0, s1 = 0, e1 = 0;
                OsdGraphSegY(gb, tc, int(i) - 1, s0, e0); OsdGraphSegY(gb, tc, int(i), s1, e1);
                joined = joined && s1 == e0;
            }
            const float e = tc[i].c0[3];
            if (st[i].amber || st[i].heldAmber || nextAm[i]) { ++nZone; inZone = inZone && e == kc[i].lastMs; continue; }
            const double edge = (i + 1.0) * 10.0 / NC; double va = NAN, vb = NAN;
            for (const auto& p : pp) { if (p.t <= edge) va = p.ms; else { vb = p.ms; break; } }
            if (std::isnan(vb)) vb = va;
            ++nInterp; inBr = inBr && e >= float(std::min(va, vb)) - 1e-4f && e <= float(std::max(va, vb)) + 1e-4f;
        }
        check(finite && joined && inBr && inZone && nZone >= 3 && nInterp > 300 && nDense > 10 && nDenseAmber >= 1 && nEmpty > 10,
              L"P894 route 2 properties on real column output: connected (start == previous end, exact), all t3 values finite, interpolated ends bracketed by their samples, amber-zone ends == last (spike shape kept)",
              std::format(L"finite {} joined {} bracket {} zone {} | zone cols {} interp {} dense {} dense amber {} empty {}", finite, joined, inBr, inZone, nZone, nInterp, nDense, nDenseAmber, nEmpty));
    }
    {   // P884 graph draw (CPU mirror of kHlsl OsdGraphDraw), known answers on a flat 0.2 background: A 10 x 100 px at (100, 50),
        // 1080p (inset 1.25). Top 10 / target 5, flat 5 ms (line y 100): column 4 = a 10 ms amber spike (step 0.5), column 5 holds
        // it (held excess 5 -> bit 256) and steps back at 0.5: its down-riser (105.5, 75) is AMBER (P879 drew it white), the run
        // after it (106.5, 100) white. Fill 18 % linear below the line (102.5, 130.5), nothing above (102.5, 70.5); column 7 dense
        // min 2 / max 8 / mean 5: band 30 % linear at (107.5, 80.5) and no line there (the mean leads). Top 20 / target 5 / flat
        // 2 ms: dashed target row 124.5 (on at x 100.5, off at 104.5), 2x row 100.5 + 3x row 75.5 at 30 %; top 15: no 3x (3x = top).
        // OsdGraphColumns sets heldExcessMs from the held sample (10 ms at 4.5 s -> columns 5..7 hold excess 5, column 8 not).
        std::vector<OsdGraphColumn> gc(10);
        for (auto& k : gc) { k.heldMs = k.minMs = k.maxMs = k.lastMs = k.meanMs = 5.0f; k.targetMs = 5.0f; }
        gc[4].count = 1; gc[4].minMs = gc[4].maxMs = gc[4].lastMs = gc[4].meanMs = 10.0f; gc[4].stepFrac = 0.5f; gc[4].excessMs = 5.0f;
        gc[5].count = 1; gc[5].heldMs = 10.0f; gc[5].heldExcessMs = 5.0f; gc[5].stepFrac = 0.5f;
        gc[7].count = 3; gc[7].minMs = 2.0f; gc[7].maxMs = 8.0f;
        const auto g3 = OsdGraphGpuCols(gc, OsdGraphStyles(gc, 240.0));
        const float rA[4] = { 100, 50, 110, 150 };
        const OsdGraphGeom gg = OsdGraphGeomFor(rA, 10.0f, 5.0f, 10, 1080);
        auto at = [](const OsdGraphGeom& g, const std::vector<OsdGraphGpuCol>& t, float x, float y) { float c[3] = { 0.2f, 0.2f, 0.2f }; OsdGraphDraw(g, t, kOsdPalette, x, y, c); return c[0]; };
        auto mixL = [](float bg, float ink, float a) { return std::pow(std::pow(bg, 2.2f) + (std::pow(ink, 2.2f) - std::pow(bg, 2.2f)) * a, 1.0f / 2.2f); };
        bool aDown = false, aRun = true, aBand = true;
        const float cDown = OsdGraphLine(gg, g3, 105.5f, 75.0f, aDown), cRun = OsdGraphLine(gg, g3, 106.5f, 100.0f, aRun), cBand = OsdGraphLine(gg, g3, 107.5f, 80.5f, aBand);
        // P886: fill = 3 % x r^2, r = (150 - 130.5) / (150 - 100) = 0.39 at (102.5, 130.5)
        const float fillB = at(gg, g3, 102.5f, 130.5f), fillE = mixL(0.2f, kOsdPalette[0][0], 0.03f * 0.39f * 0.39f), above = at(gg, g3, 102.5f, 70.5f);
        // P888: the amber spike column 4 right of its step (104.5, 130.5): the same fill as its neighbour (one reference = the
        // target's y 100, text colour); P886 gave r = 19.5 / 98.75 there (own line 51.25) = the darker stripe
        const float fillS = at(gg, g3, 104.5f, 130.5f);
        const float band = at(gg, g3, 107.5f, 80.5f), bandE = mixL(0.2f, kOsdPalette[0][0], 0.3f);
        std::vector<OsdGraphColumn> gt(10);
        for (auto& k : gt) { k.heldMs = k.minMs = k.maxMs = k.lastMs = k.meanMs = 2.0f; k.targetMs = 5.0f; }
        const auto t3t = OsdGraphGpuCols(gt, OsdGraphStyles(gt, 240.0));
        const OsdGraphGeom g20 = OsdGraphGeomFor(rA, 20.0f, 5.0f, 10, 1080), g15 = OsdGraphGeomFor(rA, 15.0f, 5.0f, 10, 1080);
        const float dim = kOsdPalette[1][0];
        const float tOn = at(g20, t3t, 100.5f, 124.5f), tOff = at(g20, t3t, 104.5f, 124.5f), x2 = at(g20, t3t, 100.5f, 100.5f), x3 = at(g20, t3t, 100.5f, 75.5f), n3 = at(g15, t3t, 100.5f, 51.5f);
        // P886: target on the line's own y 124.375 (unsnapped: coverage 0.875 at row 124.5); a flat line ON the target hides it
        // (row 123.5: line coverage 0.375, target 0.125 - 2 x 0.375 -> 0, so the pixel is the line alone); top 10.1: 2x (row 52.5)
        // lies 1.25 px under the top value's y 51.25 -> skipped (< 2 px).
        std::vector<OsdGraphColumn> gl(10);
        for (auto& k : gl) { k.heldMs = k.minMs = k.maxMs = k.lastMs = k.meanMs = 5.0f; k.targetMs = 5.0f; }
        const auto t3l = OsdGraphGpuCols(gl, OsdGraphStyles(gl, 240.0));
        const OsdGraphGeom g101 = OsdGraphGeomFor(rA, 10.1f, 5.0f, 10, 1080);
        const float onT = at(g20, t3l, 100.5f, 123.5f), onTE = 0.2f + (kOsdPalette[0][0] - 0.2f) * 0.375f, n2 = at(g101, t3t, 100.5f, 52.5f);
        std::vector<OsdGraphPoint> hp(3);
        hp[0].t = 0.5; hp[0].ms = 5.0; hp[0].targetMs = 5.0; hp[1].t = 4.5; hp[1].ms = 10.0; hp[1].targetMs = 5.0; hp[2].t = 7.5; hp[2].ms = 5.0; hp[2].targetMs = 5.0;
        const auto hc = OsdGraphColumns(hp, 10.0, 10);
        const unsigned b5 = unsigned(g3[5].c1[3]), b6 = unsigned(g3[6].c1[3]), b7 = unsigned(g3[7].c1[3]);
        check(std::fabs(cDown - 1.0f) < 1e-5f && aDown && std::fabs(cRun - 1.0f) < 1e-5f && !aRun && cBand == 0.0f
              && std::fabs(fillB - fillE) < 1e-5f && std::fabs(fillS - fillE) < 1e-5f && above == 0.2f && std::fabs(band - bandE) < 1e-5f
              && std::fabs(tOn - (0.2f + (dim - 0.2f) * 0.85f * 0.875f)) < 1e-5f && tOff == 0.2f && std::fabs(x2 - (0.2f + (dim - 0.2f) * 0.3f)) < 1e-5f
              && std::fabs(x3 - (0.2f + (dim - 0.2f) * 0.3f)) < 1e-5f && n3 == 0.2f && std::fabs(onT - onTE) < 1e-5f && n2 == 0.2f
              && (b5 & kOsdGpuHeldAmber) != 0u && (b6 & kOsdGpuHeldAmber) == 0u && b7 == (kOsdGpuData | kOsdGpuOne | kOsdGpuTwo)
              && hc[5].heldExcessMs == 5.0f && hc[7].heldExcessMs == 5.0f && hc[8].heldExcessMs == 0.0f && std::fabs(gg.style[2] - 1.0f) < 1e-6f,
              L"P884 graph draw (CPU mirror of the shader): the down-riser after an amber spike is amber (no white edge), the run after it white; fill (P886: 3 % x r^2 gradient; P888: one depth reference, a spike column's fill = its neighbours') and band 30 % in linear light; a dense column draws the mean, not its min..max riser; dashed target on / off on the line's own y, hidden where the line lies on it, faint 2x / 3x at 30 %, none within 2 px of the top; held excess carried by OsdGraphColumns + bit 256",
              std::format(L"down {:.4f} {} run {:.4f} {} bandLine {:.4f}, fill {:.5f} vs {:.5f}, above {:.5f}, band {:.5f} vs {:.5f}, target on {:.5f} off {:.5f}, 2x {:.5f} 3x {:.5f} none {:.5f}, line on target {:.5f} vs {:.5f}, 2x near top {:.5f}, bits {} {} {}, held ex {} {} {}",
                          cDown, aDown, cRun, aRun, cBand, fillB, fillE, above, band, bandE, tOn, tOff, x2, x3, n3, onT, onTE, n2, b5, b6, b7, hc[5].heldExcessMs, hc[7].heldExcessMs, hc[8].heldExcessMs));
    }
    {   // P896 fixed grid + enter pin. (a) shift = ceil(u) - u: 0 at now 1.04e9 QPC (1e7 Hz, 4 s) for 1432 / 716 columns,
        // ~0.7 at +0.3 column. (b) known answer, 10 columns over 10 s: enter at t = -0.5 (10 ms), first sample t = 1.5 (30 ms):
        // column 0 start = 15 (at x = 0), end = 25 (at x = 1), packed START 15 / END 25 (no pin at x = 0 -> would be 10).
        // (c) CPU translation: the same 72 fps frames at now + 0.3 / 0.6 / 1.3 columns (640 cols): interior columns equal
        // after shifting by the change of ceil(u) (count exact, values 1e-4).
        const double s0a = OsdGraphGridShift(1040000000, 1e7, 4.0, 1432), s0b = OsdGraphGridShift(1040000000, 1e7, 4.0, 716);
        const double s03 = OsdGraphGridShift(1040000000 + std::llround(0.3 * 4e7 / 1432.0), 1e7, 4.0, 1432);
        OsdGraphPoint ep; ep.t = -0.5; ep.ms = 10.0; ep.targetMs = 10.0;
        OsdGraphPoint fp; fp.t = 1.5; fp.ms = 30.0; fp.targetMs = 30.0;
        const auto pc = OsdGraphColumns({ fp }, 10.0, 10, &ep);
        const auto pg = OsdGraphGpuCols(pc, OsdGraphStyles(pc, 240.0));
        const bool pinOk = std::fabs(pc[0].startMs - 15.0f) < 1e-4f && std::fabs(pc[0].endMs - 25.0f) < 1e-4f && std::fabs(pg[0].c0[0] - 15.0f) < 1e-4f
                           && std::fabs(pg[0].c0[3] - 25.0f) < 1e-4f && std::fabs(pc[1].startMs - 25.0f) < 1e-4f && std::fabs(pc[1].endMs - 30.0f) < 1e-4f;
        std::vector<OsdFrameSample> sv;
        for (int k = -8; k <= 300; ++k) sv.push_back(Fr(k / 72.0 + 0.0001 * std::sin(k * 2.39996), 13889));
        const unsigned NC = 640; const double dtc = 4.0 / NC;
        auto At = [&](double off, double& ku) {
            const int64_t nq = Q(4.0 + off * dtc);
            ku = std::ceil(double(nq) * NC / (4.0 * F));
            OsdGraphPoint en; const auto pp = OsdGraphPoints(sv, nq, F, 4.0, OsdGraphTime::Handed, &en);
            OsdGraphGrid gr; gr.nowQpc = nq; gr.qpcFreq = F;
            return OsdGraphColumns(pp, 4.0, NC, &en, &gr); };
        double ka = 0, kb = 0, kc = 0;
        const auto ca3 = At(0.3, ka), cb6 = At(0.6, kb), cc13 = At(1.3, kc);
        auto Same = [&](const std::vector<OsdGraphColumn>& x, double kx, int& bad) {
            const int d = int(kx - ka); float mx = 0.0f;
            for (int i = 13; i < int(NC) - 9; ++i) {
                const OsdGraphColumn &p = ca3[size_t(i)], &q = x[size_t(i - d)];
                if (p.count != q.count) { ++bad; continue; }
                mx = std::max({ mx, std::fabs(p.endMs - q.endMs), std::fabs(p.startMs - q.startMs), std::fabs(p.lastMs - q.lastMs), std::fabs(p.heldMs - q.heldMs) });
            }
            return mx; };
        int badB = 0, badC = 0;
        const float mB = Same(cb6, kb, badB), mC = Same(cc13, kc, badC);
        check(s0a == 0.0 && s0b == 0.0 && std::fabs(s03 - 0.7) < 0.01 && pinOk && badB == 0 && badC == 0 && mB < 1e-4f && mC < 1e-4f && kc - ka == 1.0,
              L"P896 fixed grid: shift 0 at the default now (1432 / 716 cols), ~0.7 at +0.3 column; enter at its true x (column 0 starts at the interpolated 15, not the pinned 10); the same frames at now +0.3 / +0.6 / +1.3 columns give identical interior columns, shifted by whole columns",
              std::format(L"shift {:.6f} {:.6f} {:.4f}, col0 start {:.3f} end {:.3f} packed {:.3f} / {:.3f}, ceil(u) steps {} {}, bad {} {}, max diff {:.6f} {:.6f}",
                          s0a, s0b, s03, pc[0].startMs, pc[0].endMs, pg[0].c0[0], pg[0].c0[3], kb - ka, kc - ka, badB, badC, mB, mC));
    }
    {   // P897 absolute integer column index, known answer at a realistic uptime (QPC 1e13 at 1e7 Hz = 11.6 days), 1432 cols
        // over 4 s: absolute column edge n x 4e7 / 1432 is an integer QPC for n = 179 m, so q = 1e13 lies EXACTLY on edge
        // n = 358,000,000. Samples at q - 1 / q / q + 1 over 4000 nows (q + 1 s .. + ~1.4 s, odd step): the grid column
        // (index + origin) must be n - 1 / n / n in every frame; P896's formula (window-relative x minus the shift) is counted too.
        const double F7 = 1e7; const unsigned NC = 1432; const int64_t qe = 10000000000000LL, nE = 358000000LL;
        int hopNew = 0, hopOld = 0, seen = 0;
        for (int s = 0; s < 4000; ++s) {
            const int64_t nq = qe + 10000000 + int64_t(s) * 997;
            const int64_t org = int64_t(std::ceil(OsdGraphAbsCol(nq, F7, 4.0, NC))) - int64_t(NC);
            const double start = double(nq) - 4.0 * F7, sh = OsdGraphGridShift(nq, F7, 4.0, NC);
            OsdGraphGrid gr; gr.nowQpc = nq; gr.qpcFreq = F7;
            for (int d = -1; d <= 1; ++d) {
                OsdGraphPoint p; p.q = qe + d; p.t = (double(p.q) - start) / F7; p.ms = 10.0; p.targetMs = 10.0;
                const int64_t want = d < 0 ? nE - 1 : nE;
                const auto cc = OsdGraphColumns({ p }, 4.0, NC, nullptr, &gr);
                int64_t got = -1;
                for (unsigned i = 0; i < NC; ++i) if (cc[i].count == 1) got = int64_t(i) + org;
                if (got != want) ++hopNew;
                const double xo = p.t * NC / 4.0 - sh;   // P896 formula
                if (xo >= 0.0 && int64_t(std::floor(xo)) + org != want) ++hopOld;
                ++seen;
            }
        }
        check(hopNew == 0 && seen == 12000,
              L"P897 absolute column index: a sample exactly on an absolute column edge (and one QPC tick either side) lands in the same grid column in all 4000 frames at QPC 1e13",
              std::format(L"samples {}, column hops new {} (P896 window-relative formula: {})", seen, hopNew, hopOld));
    }
    {   // P898 solid spike fill (CPU mirror of kHlsl OsdGraphLineWA), 4K line (3 px, hw 1.5), A 0..200 x 0..400, top 100, target 13.9.
        // Per amber column k at its pixel centre: every px centre from the line y + 1 down to base + hw - 0.5 has amber
        // coverage >= 0.999 (solid, foot closed), and none from base + hw + 1 down (no overshoot). base = the pre-spike line.
        // (1) real path (OsdGraphColumns -> Styles -> GpuCols): flat 5 ms (line BELOW the target), one 60 ms value, one sample per column: base = Y(5).
        // (2) hand t3: 5 ms up to column 9, then an amber 30 ms run to the end: column 40 (30 back) base = Y(5); column 100
        //     (90 back, past the 64-column walk) falls back to the target: base = Y(13.9).
        const float rS[4] = { 0, 0, 200, 400 };
        const OsdGraphGeom gs = OsdGraphGeomFor(rS, 100.0f, 13.9f, 200, 2160);
        const float hwS = gs.style[0] * 0.5f;
        auto solidCol = [&](const std::vector<OsdGraphGpuCol>& t3, int k, float yb, int& bad, int& nIn, int& nOut) {
            float yS = 0.0f, yE = 0.0f; OsdGraphSegY(gs, t3, k, yS, yE);
            const float px = float(k) + 0.5f, yf = yS + (yE - yS) * 0.5f;
            for (int r = 0; r < 400; ++r) {
                const float py = float(r) + 0.5f; float cA = 0.0f; OsdGraphLineWA(gs, t3, px, py, cA);
                if (py >= yf + 1.0f && py <= yb + hwS - 0.5f) { ++nIn; bad += cA < 0.999f; }
                if (py >= yb + hwS + 1.0f) { ++nOut; bad += cA != 0.0f; }
            }
        };
        std::vector<OsdGraphPoint> ps;
        for (int n = 0; n < 200; ++n) { OsdGraphPoint p; p.t = 0.01 + n * 0.02; p.ms = n == 100 ? 60.0 : 5.0; p.targetMs = 13.9; p.floorMs = 5.0f; p.flags = n == 100 ? kOsdFlRun : 0; ps.push_back(p); }   // one sample per column (two = dense: the riser draws the spike); P901: stamped floors
        const auto ks = OsdGraphColumns(ps, 4.0, 200);
        const auto ts = OsdGraphGpuCols(ks, OsdGraphStyles(ks, 240.0));
        int bad1 = 0, in1 = 0, out1 = 0, nAm = 0;
        for (int k = 0; k < 200; ++k)
            if ((unsigned(ts[size_t(k)].c1[3]) & (kOsdGpuAmber | kOsdGpuHeldAmber)) != 0u) { ++nAm; solidCol(ts, k, OsdGraphY(gs, 5.0f), bad1, in1, out1); }
        std::vector<OsdGraphGpuCol> th(200);
        for (int k = 0; k < 200; ++k) {
            const bool am = k >= 10; const float v = am ? 30.0f : 5.0f;
            th[size_t(k)] = { { k == 10 ? 5.0f : v, v, v, v }, { 0.0f, 13.9f, v, float(kOsdGpuData | kOsdGpuOne | (am ? kOsdGpuAmber | kOsdGpuHeldAmber : 0u)) }, { 5.0f, 0, 0, 0 } };
        }
        int bad2 = 0, in2 = 0, out2 = 0, bad3 = 0, in3 = 0, out3 = 0;
        solidCol(th, 40, OsdGraphY(gs, 5.0f), bad2, in2, out2);
        solidCol(th, 100, OsdGraphY(gs, 5.0f), bad3, in3, out3);   // P901: the floor is data (c2.x), 90 back included
        check(bad1 == 0 && bad2 == 0 && bad3 == 0 && nAm >= 1 && in1 > 10 * nAm && out1 > 0 && in2 > 50 && out2 > 0 && in3 > 50 && out3 > 0,
              L"P898 solid spike fill: an amber column is amber from its line down to the pre-spike line + half the line width (no foot notch, no overshoot), on a line below the target (real column path) and in a long amber run (30 and 90 columns in: P901 floor = the run's start level carried in t3)",
              std::format(L"real: amber cols {}, solid px {}, below px {}, bad {} | run col 40: {} / {} bad {} | col 100: {} / {} bad {}", nAm, in1, out1, bad1, in2, out2, bad2, in3, out3, bad3));
    }
    {   // P899 live builder OsdGraphBuildA (the filter's call for graph A; osd_picture draws through it), 4K A rect 1432 cols,
        // QPC 1e13 (11.6 days). A 72 fps ring with frames -2 / -1 missing, so frame 0 (q = 1e13, EXACTLY on absolute column edge
        // n = 358,000,000) carries a 41.67 ms amber interval. Over 50 nows (1 s after it + odd steps): (a) known answer: that
        // value is in buffer column n - org (org = ceil(a(now)) - 1432), amber, one sample, and not in the column before;
        // (b) the builder equals the grid pipeline by hand byte-for-byte; (c) sensitivity: the grid-less pipeline differs in >= 1 now.
        const double F7 = 1e7; const unsigned NC = 1432; const int64_t qe = 10000000000000LL, nE = 358000000LL;
        const float rA[4] = { 327, 521, 1759, 711 };
        std::vector<OsdFrameSample> ring;
        for (int k = -360; k <= 216; ++k) {
            if (k == -2 || k == -1) continue;
            OsdFrameSample s; s.qpc = qe + std::llround(k * F7 / 72.0); s.targetUs = 13889; s.kind = kOsdFrReal; ring.push_back(s);
        }
        int known = 0, same = 0, differ = 0;
        for (int st = 0; st < 50; ++st) {
            const int64_t nq = qe + 10000000 + int64_t(st) * 997;
            const OsdGraphBuiltA ba = OsdGraphBuildA(ring, nq, F7, 4.0, rA, NC, 2160, 240.0);
            const int64_t org = int64_t(std::ceil(OsdGraphAbsCol(nq, F7, 4.0, NC))) - int64_t(NC);
            const int64_t i = nE - org;
            if (i >= 1 && i < int64_t(ba.t3.size())) {
                const auto& c = ba.t3[size_t(i)]; const auto& b = ba.t3[size_t(i - 1)]; const unsigned bits = unsigned(c.c1[3]);
                if ((bits & kOsdGpuOne) && (bits & kOsdGpuAmber) && std::fabs(c.c0[2] - 41.6667f) < 0.01f && b.c0[2] < 20.0f) ++known;
            }
            OsdGraphPoint en; const auto pts = OsdGraphPoints(ring, nq, F7, 4.0, OsdGraphTime::Handed, &en);
            OsdGraphGrid gr; gr.nowQpc = nq; gr.qpcFreq = F7;
            auto cg = OsdGraphColumns(pts, 4.0, NC, &en, &gr);
            const OsdGraphScale sg2 = OsdGraphScaleFor(cg, 13.889);
            const auto tg = OsdGraphGpuCols(cg, OsdGraphStyles(cg, 240.0));
            const OsdGraphGeom gg = OsdGraphGeomFor(rA, sg2.topMs, sg2.targetMs, unsigned(tg.size()), 2160);
            if (tg.size() == ba.t3.size() && std::memcmp(tg.data(), ba.t3.data(), tg.size() * sizeof(tg[0])) == 0
                && std::memcmp(&gg, &ba.geom, sizeof gg) == 0 && ba.points == pts.size()) ++same;
            auto cn = OsdGraphColumns(pts, 4.0, NC, &en, nullptr);
            OsdGraphScaleFor(cn, 13.889);
            const auto tn = OsdGraphGpuCols(cn, OsdGraphStyles(cn, 240.0));
            if (tn.size() != ba.t3.size() || std::memcmp(tn.data(), ba.t3.data(), tn.size() * sizeof(tn[0])) != 0) ++differ;
        }
        check(known == 50 && same == 50 && differ >= 1,
              L"P899 live builder OsdGraphBuildA: a frame exactly on an absolute column edge at QPC 1e13 lands in the hand-computed grid column (amber, one sample) in all 50 frames; the builder equals the grid pipeline byte-for-byte; the grid-less pipeline gives different columns",
              std::format(L"known answer {} / 50, equal to the grid pipeline {} / 50, grid-less differs {} / 50", known, same, differ));
    }
    {   // P901 fill floor = the run's START level, carried as data (latched at feed time, t3 c2.x). 72 fps at QPC 1e13, 4K rect
        // 1432 cols, 240 Hz. Ring A: line 13.9 ms, target 27.778, frames 0..71 keep every third (41.7 ms) = a 1 s run
        // starting BELOW the target; ring B: target 13.889, odd frames 0..71 missing (27.8 ms) = run from an on-target line.
        // Expected floor = the pre-run interval (frame 0 - frame -1, as float). Arms: (a) A, now 2 s after the run start; (b) B;
        // (c) A, now 4.5 s after (start off the left edge, 0.5 s of the run on screen); (c2) A stamped, THEN the samples up to
        // frame 6 erased (start gone from the snapshot): floor unchanged; (d) A erased first, then stamped (opened mid-run):
        // floor = the target; (r) A through OsdFrameRing<1024> Push / Snapshot keeps floor + run flag.
        const double F7 = 1e7; const unsigned NC = 1432; const int64_t qe = 10000000000000LL;
        const float rA[4] = { 327, 521, 1759, 711 };
        auto mk = [&](bool b) {
            std::vector<OsdFrameSample> v;
            for (int k = -360; k <= 400; ++k) {
                if (k > 0 && k < 72 && (b ? (k & 1) != 0 : k % 3 != 0)) continue;
                OsdFrameSample s; s.qpc = qe + std::llround(k * F7 / 72.0); s.targetUs = b ? 13889u : 27778u; s.kind = kOsdFrReal; v.push_back(s);
            }
            return v;
        };
        const float expF = float(double(std::llround(0 * F7 / 72.0) - std::llround(-1 * F7 / 72.0)) * 1000.0 / F7);
        // per arm: amber columns, columns whose floor equals `want` within 1e-3 ms
        auto arm = [&](const std::vector<OsdFrameSample>& v, int64_t nq, float want, int& nAm, int& nOk) {
            const OsdGraphBuiltA ba = OsdGraphBuildA(v, nq, F7, 4.0, rA, NC, 2160, 240.0);
            nAm = 0; nOk = 0;
            for (const auto& c : ba.t3) {
                const unsigned bits = unsigned(c.c1[3]);
                if ((bits & kOsdGpuData) == 0u || (bits & (kOsdGpuAmber | kOsdGpuHeldAmber)) == 0u) continue;
                ++nAm; nOk += std::fabs(c.c2[0] - want) < 1e-3f;
            }
        };
        auto A = mk(false), B = mk(true);
        OsdGraphStampFloors(A, F7, 240.0); OsdGraphStampFloors(B, F7, 240.0);
        auto cut = [&](std::vector<OsdFrameSample> v) { const int64_t q6 = qe + std::llround(6 * F7 / 72.0); v.erase(std::remove_if(v.begin(), v.end(), [&](const OsdFrameSample& s) { return s.qpc <= q6; }), v.end()); return v; };
        auto C2 = cut(A); auto D = cut(mk(false)); OsdGraphStampFloors(D, F7, 240.0);
        int aA, oA, aB, oB, aC, oC, aC2, oC2, aD, oD;
        arm(A, qe + 20000000, expF, aA, oA);
        arm(B, qe + 20000000, expF, aB, oB);
        arm(A, qe + 45000000, expF, aC, oC);
        arm(C2, qe + 20000000, expF, aC2, oC2);
        arm(D, qe + 20000000, 27.778f, aD, oD);
        auto* rr = new OsdFrameRing<1024>();
        for (const auto& s : A) rr->Push(s);
        const auto snap = rr->Snapshot(); delete rr;
        int rt = 0;
        for (size_t k = 0; k < snap.size() && k < A.size(); ++k)
            rt += ((snap[k].flags == A[k].flags) && ((std::isnan(snap[k].floorMs) && std::isnan(A[k].floorMs)) || snap[k].floorMs == A[k].floorMs)) ? 1 : 0;
        const bool sens = std::fabs(expF - 27.778f) > 10.0f;
        check(aA >= 30 && oA == aA && aB >= 30 && oB == aB && aC >= 30 && oC == aC && aC2 >= 30 && oC2 == aC2 && aD >= 30 && oD == aD
              && sens && snap.size() == A.size() && rt == int(A.size()),
              L"P901 fill floor as data: a run starting below the target, one starting on the target, one whose start scrolled off the left edge and one whose start left the snapshot keep the pre-run line level in every amber column; a graph opened mid-run uses the target; the ring keeps floor + run flag",
              std::format(L"floor {:.4f}: (a) {}/{} (b) {}/{} (c) off-edge {}/{} (c2) start gone {}/{} (d) mid-run = target {}/{}; ring round trip {}/{}",
                          expF, oA, aA, oB, aB, oC, aC, oC2, aC2, oD, aD, rt, A.size()));
    }
    {   // P902 (R4b) the filter's live path: OsdGraphLive fed frame by frame (floor latch at Push) + OsdCbFillLive (the filter's
        // FillOsd body). 72 fps at QPC 1e13, target 27.778, line 13.9 ms, frames 0..71 every third = a 1 s run below the target,
        // 240 Hz. (a) on, 1080p + 4K: cbuffer + t3 byte-identical to stamp (OsdGraphStampFloors) + OsdGraphBuildA + OsdCbFill
        // (base 0, fewer than N - 1 samples: the re-stamped snapshot is an independent reference); (b) off: false, sentinel t3
        // untouched, cbuffer == the no-graph OsdCbFill, graph on = 0; on with live = nullptr: false too; (c) Reset mid-run: the
        // run's floor = its target, the snapshot holds only post-reset samples; (d) want = false: ring count unchanged, the
        // off -> on edge restarts the latch (floor = target).
        const double F7 = 1e7; const int64_t qe = 10000000000000LL;
        std::vector<OsdFrameSample> A;
        for (int k = -360; k <= 400; ++k) {
            if (k > 0 && k < 72 && k % 3 != 0) continue;
            OsdFrameSample s; s.qpc = qe + std::llround(k * F7 / 72.0); s.targetUs = 27778u; s.kind = kOsdFrReal; A.push_back(s);
        }
        float gl[kOsdAtlasGlyphs][2] = {};
        for (int i = 0; i < kOsdAtlasGlyphs; ++i) { gl[i][0] = float(i * 30); gl[i][1] = 24.0f; }
        const std::vector<std::wstring> ln = { L"PushMPC  graph test", L"Output\t72.000 fps", L"Frames\t13.9 ms" };
        auto live = std::make_unique<OsdGraphLive<>>();
        for (const auto& s : A) live->Feed(s, F7, 240.0, true);
        std::vector<OsdFrameSample> St = A; OsdGraphStampFloors(St, F7, 240.0);
        const int64_t nowQ = qe + std::llround(2.0 * F7);
        int eqOn = 0, upOn = 0; size_t colsOn = 0;
        for (unsigned oh : { 1080u, 2160u }) {
            const unsigned ow = oh * 16 / 9;
            auto cL = std::make_unique<OsdCb>(); auto cR = std::make_unique<OsdCb>();
            std::vector<OsdGraphGpuCol> tL;
            upOn += OsdCbFillLive(*cL, ln, gl, 4000.0f, 48.0f, ow, oh, false, true, live.get(), nowQ, F7, tL) ? 1 : 0;
            const OsdLayout lo = OsdLayoutFor(ln, gl, 48.0f, ow, oh, false, OsdGraphBlockH(oh));
            const OsdGraphBuiltA ba = OsdGraphBuildA(St, nowQ, F7, 4.0, lo.graphA, unsigned(lo.graphCols), oh, 240.0);
            OsdCbFill(*cR, lo, gl, 4000.0f, 48.0f, &ba.geom);
            colsOn += tL.size();
            eqOn += (std::memcmp(cL.get(), cR.get(), sizeof(OsdCb)) == 0 && tL.size() == ba.t3.size() && !tL.empty()
                     && std::memcmp(tL.data(), ba.t3.data(), tL.size() * sizeof(OsdGraphGpuCol)) == 0 && ba.amber >= 30 && cL->graphScale[3] > 0.5f) ? 1 : 0;
        }
        // (b) off path
        std::vector<OsdGraphGpuCol> sent(3); for (auto& g : sent) { g.c0[0] = 123.0f; g.c2[3] = -7.0f; }
        const std::vector<OsdGraphGpuCol> sent0 = sent;
        auto cO = std::make_unique<OsdCb>(); auto cP = std::make_unique<OsdCb>(); auto cN = std::make_unique<OsdCb>();
        const bool upOff = OsdCbFillLive(*cO, ln, gl, 4000.0f, 48.0f, 1920u, 1080u, false, false, live.get(), nowQ, F7, sent);
        const bool upNull = OsdCbFillLive<8192>(*cN, ln, gl, 4000.0f, 48.0f, 1920u, 1080u, false, true, nullptr, nowQ, F7, sent);
        OsdCbFill(*cP, OsdLayoutFor(ln, gl, 48.0f, 1920u, 1080u, false), gl, 4000.0f, 48.0f);
        const bool offOk = !upOff && !upNull && std::memcmp(sent.data(), sent0.data(), sent.size() * sizeof(OsdGraphGpuCol)) == 0
                           && std::memcmp(cO.get(), cP.get(), sizeof(OsdCb)) == 0 && std::memcmp(cN.get(), cP.get(), sizeof(OsdCb)) == 0 && cO->graphScale[3] == 0.0f;
        // (c) Reset mid-run (after frame 9 = inside the run): post-reset run samples floor = target 27.778
        auto lr = std::make_unique<OsdGraphLive<>>(); size_t baseIdx = 0; int runTgt = 0, runN = 0;
        for (const auto& s : A) { lr->Feed(s, F7, 240.0, true); if (s.qpc == qe + std::llround(9 * F7 / 72.0)) { lr->Reset(); baseIdx = size_t(lr->ring.count.load()); } }
        const auto sr = lr->ring.Snapshot(lr->base.load());
        for (const auto& s : sr) if (s.flags & kOsdFlRun) { ++runN; runTgt += s.floorMs == 27.778f ? 1 : 0; }
        const bool resetOk = runN >= 15 && runTgt == runN && sr.size() == A.size() - baseIdx;
        // (d) gate: want = false leaves the ring alone; off -> on inside the run restarts the latch
        auto lg = std::make_unique<OsdGraphLive<>>(); uint64_t cntOff = 0; int gRun = 0, gTgt = 0;
        for (const auto& s : A) {
            const bool want = s.qpc >= qe + std::llround(9 * F7 / 72.0);
            lg->Feed(s, F7, 240.0, want);
            if (!want) cntOff = lg->ring.count.load();
        }
        for (const auto& s : lg->ring.Snapshot(lg->base.load())) if (s.flags & kOsdFlRun) { ++gRun; gTgt += s.floorMs == 27.778f ? 1 : 0; }
        const bool gateOk = cntOff == 0 && gRun >= 15 && gTgt == gRun;
        // sensitivity: the un-reset live ring's run floor is the pre-run line (13.9), not the target
        int sensN = 0; for (const auto& s : live->ring.Snapshot()) if ((s.flags & kOsdFlRun) && std::fabs(s.floorMs - 13.889f) < 0.5f) ++sensN;
        check(eqOn == 2 && upOn == 2 && offOk && resetOk && gateOk && sensN >= 15,
              L"P902 live graph path: the ring fed frame by frame with the floor latch at Push + OsdCbFillLive (the filter's FillOsd body) give the same cbuffer and t3 bytes as stamping + OsdGraphBuildA + OsdCbFill at 1080p and 4K; the off path uploads nothing and keeps the old box; a reset or an off -> on edge mid-run fills down to the target",
              std::format(L"on: identical {}/2, upload {}/2, {} cols; off ok {}; reset run floors = target {}/{}; gate: count while off {}, run floors = target {}/{}; un-reset run floor = pre-run line {}",
                          eqOn, upOn, colsOn, offOk ? 1 : 0, runTgt, runN, cntOff, gTgt, gRun, sensN));
        {   // P908: the box width latch through the shared fill (OsdCbFillLive + a REAL OsdGraphLive, as FillOsd runs it).
            // Reset() (the filter calls it on a new file, a seek and a resume: code reading) and the Feed want off -> on edge
            // (Basic -> Stats / OSD on) bump resets and clear the latch; an output size change clears it; a shorter text never
            // narrows the box. Each fill after a reset feeds a few samples first, so t3 is never built from an empty snapshot.
            auto lw = std::make_unique<OsdGraphLive<>>(); OsdWidthLatch wl8; size_t fi = 0;
            auto feed = [&](int n, bool want) { for (int k = 0; k < n && fi < A.size(); ++k, ++fi) lw->Feed(A[fi], F7, 240.0, want); };
            const std::wstring aS = L"Auto now\tsteady", aL = L"Auto now\t" + std::wstring(150, L'a');
            int t3n = 0, fills = 0;
            auto fill = [&](const std::wstring& an, unsigned oh) {
                auto c = std::make_unique<OsdCb>(); std::vector<OsdGraphGpuCol> t;
                const std::vector<std::wstring> l8 = { L"PushMPC  graph test", an, L"Frames\t13.9 ms" };
                const int64_t nq = fi ? A[fi - 1].qpc : qe;
                const bool up = OsdCbFillLive(*c, l8, gl, 4000.0f, 48.0f, oh * 16 / 9, oh, false, true, lw.get(), nq, F7, t, &wl8);
                ++fills; t3n += (up && !t.empty()) ? 1 : 0;
                return c->box[2] - c->box[0]; };
            feed(400, true);
            const float s1 = fill(aS, 1080), l1 = fill(aL, 1080), s2 = fill(aS, 1080);            // grow, then a shorter text keeps it
            const uint32_t r0 = lw->resets.load();
            lw->Reset(); feed(20, true); const float s3 = fill(aS, 1080);                          // Reset: cleared
            const uint32_t r1 = lw->resets.load();
            const float l2 = fill(aL, 1080), s4 = fill(aS, 1080);                                  // grows again, kept
            feed(5, false); feed(20, true); const float s5 = fill(aS, 1080);                       // off -> on edge: cleared
            const uint32_t r2 = lw->resets.load();
            const float l3 = fill(aL, 1080), k4 = fill(aS, 2160);                                  // size change: cleared at 4K
            const float n4 = OsdLayoutFor({ L"PushMPC  graph test", aS, L"Frames\t13.9 ms" }, gl, 48.0f, 3840, 2160, false, OsdGraphBlockH(2160)).box[2]
                           - OsdLayoutFor({ L"PushMPC  graph test", aS, L"Frames\t13.9 ms" }, gl, 48.0f, 3840, 2160, false, OsdGraphBlockH(2160)).box[0];
            const float s6 = fill(aS, 1080);                                                       // back to 1080: cleared again
            const bool ok8 = l1 > s1 && s2 == l1 && s3 == s1 && r1 == r0 + 1 && l2 == l1 && s4 == l1 && s5 == s1 && r2 == r1 + 1
                             && l3 == l1 && k4 == n4 && s6 == s1 && t3n == fills;
            check(ok8, L"P908 box width latch through OsdCbFillLive + a real OsdGraphLive: a shorter Auto now text never narrows the box; Reset() (new file / seek / resume) and the want off -> on edge (Basic -> Stats) bump resets and clear it; an output size change clears it; t3 built at every fill",
                  std::format(L"short {:.2f} long {:.2f} short {:.2f}; Reset {:.2f} (resets {} -> {}); long {:.2f} short {:.2f}; off->on {:.2f} (resets -> {}); long {:.2f} 4K {:.2f} vs natural {:.2f}; 1080 again {:.2f}; t3 {}/{}",
                              s1, l1, s2, s3, r0, r1, l2, s4, s5, r2, l3, k4, n4, s6, t3n, fills));
        }
    }
    {   // G1 (graph redesign data model): per-second buckets for the 90 s line + per-frame pacing stats (5 s), known answers.
        const double F7 = 1e7; const int64_t qe = 10000000000000LL;
        const double T = 1001.0 / 24000.0;   // 23.976 source frame, s
        wchar_t gb[512];
        auto feedAll = [&](OsdGraphLive<>& L, const std::vector<OsdFrameSample>& v) { for (const auto& s : v) L.Feed(s, F7, 240.0, true); };
        // 23.976 x3 FG for `secs` s; source frames in `miss` are not delivered (the first one fed once as a drop marker)
        auto fg3 = [&](double secs, std::vector<int> miss) { std::vector<OsdFrameSample> v; bool dropFed = false;
            for (int j = 0; j * T / 3.0 <= secs; ++j) {
                const int r = j / 3; OsdFrameSample s; s.qpc = qe + std::llround(j * T / 3.0 * F7); s.targetUs = 13903u;
                s.kind = j % 3 == 0 ? kOsdFrReal : kOsdFrGen; s.fgLevel = 3;
                if (std::find(miss.begin(), miss.end(), r) != miss.end()) {
                    if (!dropFed) { s.flags = kOsdFlDropped; v.push_back(s); dropFed = true; }
                    continue;
                }
                v.push_back(s);
            }
            return v; };
        // exact-tick sequence from (count, interval ticks) runs, all real frames
        auto runs = [&](std::vector<std::pair<int, int64_t>> rs) { std::vector<OsdFrameSample> v; int64_t t = qe;
            OsdFrameSample s0; s0.qpc = t; s0.targetUs = 14000u; v.push_back(s0);
            for (auto [n, d] : rs) for (int k = 0; k < n; ++k) { t += d; OsdFrameSample s; s.qpc = t; s.targetUs = 14000u; v.push_back(s); }
            return v; };
        // (a) steady 23.976 x3, 10 s
        auto la = std::make_unique<OsdGraphLive<>>(); const auto va = fg3(10.1, {}); feedAll(*la, va);
        const auto ba = la->Seconds(); bool okA = ba.size() == 10; int redA = 0;
        for (const auto& k : ba) { okA = okA && std::fabs(k.outFps - 71.928) < 0.01 && std::fabs(k.realFps - 23.976) < 0.01; redA += k.red; }
        const OsdPaceStats pa = la->Pace(va.back().qpc, F7);
        okA = okA && redA == 0 && OsdSecRangeTop(ba) == 72.0 && std::fabs(pa.fps - 71.928) < 0.05 && pa.jitter < 0.001 && pa.jitterLevel == 0
              && pa.hitches == 0 && std::fabs(pa.low1Fps - 71.928) < 0.05 && std::fabs(pa.low01Fps - 71.928) < 0.05;
        swprintf(gb, 512, L"buckets %zu red %d out0 %.3f real0 %.3f top %.0f fps %.3f jit %.5f hitch %u low1 %.3f low01 %.3f",
                 ba.size(), redA, ba.empty() ? 0.0 : ba[0].outFps, ba.empty() ? 0.0 : ba[0].realFps, OsdSecRangeTop(ba), pa.fps, pa.jitter, pa.hitches, pa.low1Fps, pa.low01Fps);
        check(okA, L"G1 (a) steady 23.976 x3 10 s: 10 buckets at 71.928 / real 23.976, none red, top 72 (not 73), FPS 71.93, jitter green, 0 hitches", gb);
        // (b) one missed source frame (fed once as a drop marker): realMin 11.988, not red, 1 hitch
        auto lb = std::make_unique<OsdGraphLive<>>(); const auto vb = fg3(10.1, { 125 }); feedAll(*lb, vb);
        const auto bb = lb->Seconds(); int redB = 0; double minB = 1e9; size_t atB = 0;
        for (size_t i = 0; i < bb.size(); ++i) { redB += bb[i].red; if (bb[i].realMinFps < minB) { minB = bb[i].realMinFps; atB = i; } }
        const OsdPaceStats pb = lb->Pace(vb.back().qpc, F7);
        swprintf(gb, 512, L"red %d realMin %.3f at s%zu (real avg %.3f) hitches %u pending %u", redB, minB, atB, bb.empty() ? 0.0 : bb[atB].realFps, pb.hitches, pb.pending);
        check(redB == 0 && std::fabs(minB - 11.988) < 0.01 && atB == 5 && pb.hitches == 1, L"G1 (b) one missed source frame (+ its drop marker): real min 11.99 in second 5, not red, 1 hitch", gb);
        // (c) two in a row: red (min 7.99 < avg / 2), exactly one red second, 1 hitch
        auto lc = std::make_unique<OsdGraphLive<>>(); const auto vc = fg3(10.1, { 125, 126 }); feedAll(*lc, vc);
        const auto bc = lc->Seconds(); int redC = 0; double minC = 1e9; size_t atC = 0;
        for (size_t i = 0; i < bc.size(); ++i) { redC += bc[i].red; if (bc[i].realMinFps < minC) { minC = bc[i].realMinFps; atC = i; } }
        const OsdPaceStats pc = lc->Pace(vc.back().qpc, F7);
        swprintf(gb, 512, L"red %d realMin %.3f at s%zu red there %d hitches %u", redC, minC, atC, bc.empty() ? 0 : int(bc[atC].red), pc.hitches);
        check(redC == 1 && std::fabs(minC - 7.992) < 0.01 && atC == 5 && bc[atC].red && pc.hitches == 1, L"G1 (c) two missed source frames in a row: real min 7.99, that second red (only it), 1 hitch", gb);
        // (d) exact ticks: 100 x 14 ms prelude, 50 x 14, one 56, 50 x 14, a 2 s FG drop (48 x 42 ms), 109 x 14
        auto ld = std::make_unique<OsdGraphLive<>>(); const auto vd = runs({ { 100, 140000 }, { 50, 140000 }, { 1, 560000 }, { 50, 140000 }, { 48, 420000 }, { 109, 140000 } });
        feedAll(*ld, vd); const OsdPaceStats pd = ld->Pace(vd.back().qpc, F7);
        swprintf(gb, 512, L"n %u n1s %u fps %.4f ft %.4f jit %.6f (%d) low1 %.4f low01 %.4f hitches %u pending %u",
                 pd.n, pd.n1s, pd.fps, pd.frameMs, pd.jitter, pd.jitterLevel, pd.low1Fps, pd.low01Fps, pd.hitches, pd.pending);
        check(pd.n == 259 && pd.n1s == 72 && std::fabs(pd.fps - 71.4286) < 0.001 && std::fabs(pd.frameMs - 19.35135) < 0.0001
              && std::fabs(pd.jitter - 0.0280413) < 0.00001 && pd.jitterLevel == 0 && std::fabs(pd.low1Fps - 23.8095) < 0.001
              && std::fabs(pd.low01Fps - 17.8571) < 0.001 && pd.hitches == 1 && pd.pending == 0,
              L"G1 (d) 1 real hitch + a 2 s FG drop in 5 s: 1 hitch; n 259, FPS 71.43, 19.35 ms, jitter 2.80 %, 1 % low 23.81, 0.1 % 17.86", gb);
        // (h) 3x -> 2x for 2 s with +-0.3 ms jitter: 0 hitches; (i) a 126 ms hitch inside a 1x run: 1 hitch
        std::vector<std::pair<int, int64_t>> rh = { { 215, 140000 } };
        for (int k = 0; k < 95; ++k) rh.push_back({ 1, 210000 + ((k * 7 + 3) % 5 < 2 ? 3000 : -3000) });
        rh.push_back({ 110, 140000 });
        auto lh = std::make_unique<OsdGraphLive<>>(); const auto vh = runs(rh); feedAll(*lh, vh); const OsdPaceStats ph = lh->Pace(vh.back().qpc, F7);
        auto li = std::make_unique<OsdGraphLive<>>(); const auto vi = runs({ { 100, 140000 }, { 36, 420000 }, { 1, 1260000 }, { 36, 420000 }, { 20, 140000 } });
        feedAll(*li, vi); const OsdPaceStats pi = li->Pace(vi.back().qpc, F7);
        swprintf(gb, 512, L"3x->2x jittered: hitches %u pending %u; hitch in 1x run: hitches %u", ph.hitches, ph.pending, pi.hitches);
        check(ph.hitches == 0 && ph.pending == 0 && pi.hitches == 1, L"G1 (h/i) 3x -> 2x with +-0.3 ms jitter for 2 s: 0 hitches; a 126 ms stall inside a 1x run: 1 hitch", gb);
        // (j) a 1.2 s freeze (longer than the 1 s lookback): 1 hitch (the lookback starts at the interval's start)
        auto lj = std::make_unique<OsdGraphLive<>>(); const auto vj = runs({ { 150, 140000 }, { 1, 12000000 }, { 150, 140000 } });
        feedAll(*lj, vj); const OsdPaceStats pj = lj->Pace(vj.back().qpc, F7);
        swprintf(gb, 512, L"hitches %u pending %u n %u", pj.hitches, pj.pending, pj.n);
        check(pj.hitches == 1 && pj.pending == 0, L"G1 (j) a 1.2 s freeze between 14 ms runs: 1 hitch (not eaten by its own 1 s lookback)", gb);
        // (e) a frame exactly on a second boundary goes to the later second (4 fps exact: frame 4 at 1.000 s)
        auto le = std::make_unique<OsdGraphLive<>>(); std::vector<OsdFrameSample> ve;
        for (int k = 0; k <= 8; ++k) { OsdFrameSample s; s.qpc = qe + k * 2500000LL; s.targetUs = 250000u; ve.push_back(s); }
        feedAll(*le, ve); const auto be = le->Seconds();
        swprintf(gb, 512, L"buckets %zu outN %u / %u fps %.3f / %.3f red %d / %d", be.size(), be.size() > 0 ? be[0].outN : 0u, be.size() > 1 ? be[1].outN : 0u,
                 be.size() > 0 ? be[0].outFps : 0.0, be.size() > 1 ? be[1].outFps : 0.0, be.size() > 0 ? int(be[0].red) : -1, be.size() > 1 ? int(be[1].red) : -1);
        check(be.size() == 2 && be[0].outN == 3 && be[1].outN == 4 && be[0].outFps == 4.0f && be[1].outFps == 4.0f && !be[0].red && !be[1].red,
              L"G1 (e) frame exactly on the 1 s boundary counts in the later second (3 then 4 intervals, 4.000 fps both)", gb);
        // (f) Reset (new file / seek / resume) and the want off -> on edge (Basic -> Stats) clear buckets and stats
        la->Reset(); const size_t afterReset = la->Seconds().size();
        for (int k = 0; k < 10; ++k) { OsdFrameSample s; s.qpc = va.back().qpc + (k + 1) * 139028LL; s.targetUs = 13903u; la->Feed(s, F7, 240.0, true); }
        const OsdPaceStats pf = la->Pace(va.back().qpc + 10 * 139028LL, F7);
        OsdFrameSample off; off.qpc = va.back().qpc + 11 * 139028LL; lb->Feed(off, F7, 240.0, false);
        off.qpc += 139028LL; lb->Feed(off, F7, 240.0, true); const size_t afterEdge = lb->Seconds().size();
        swprintf(gb, 512, L"after Reset %zu, stats n %u; after off -> on %zu (before %zu)", afterReset, pf.n, afterEdge, bb.size());
        check(afterReset == 0 && pf.n == 9 && afterEdge == 0 && bb.size() == 10, L"G1 (f) Reset and the want off -> on edge clear the 90 s buckets; stats see only post-reset frames", gb);
        // (g) range top: own nominal per bucket
        auto bk = [](float o, float n) { OsdSecBucket k; k.outFps = o; k.nominalFps = n; return k; };
        const double g1 = OsdSecRangeTop({ bk(66.0f, 72.0f) }), g2 = OsdSecRangeTop({ bk(71.0f, 71.928f) }),
                     g3 = OsdSecRangeTop({ bk(72.3f, 71.928f), bk(24.0f, 23.976f) }), g4 = OsdSecRangeTop({});
        swprintf(gb, 512, L"%.0f %.0f %.0f %.0f", g1, g2, g3, g4);
        check(g1 == 66 && g2 == 72 && g3 == 72 && g4 == 0, L"G1 (g) range top: 66 at nominal 72 -> 66; 71.0 / 71.928 -> 72; a 3x 72.3 second while FG is now 1x -> 72; empty 0", gb);
        // G2 (k / k2): a slow source at 3x (every 3rd frame real, targetUs = the OUTPUT interval): 0.5 fps and 1 fps sources
        // (output nominal 1.5 / 3) for 12 s: no red second (source nominal < 1.5)
        auto slow = [&](double srcFps, int& redN, size_t& n) {
            auto L = std::make_unique<OsdGraphLive<>>(); std::vector<OsdFrameSample> v;
            const double oi = 1.0 / (3.0 * srcFps);
            for (int k = 0; k * oi <= 12.0; ++k) { OsdFrameSample s; s.qpc = qe + std::llround(k * oi * F7); s.targetUs = uint32_t(std::llround(oi * 1e6)); s.kind = (k % 3 == 0) ? kOsdFrReal : kOsdFrGen; v.push_back(s); }
            feedAll(*L, v); const auto b = L->Seconds(); n = b.size(); redN = 0; for (const auto& x : b) redN += x.red ? 1 : 0;
        };
        int rk = -1, rk2 = -1; size_t nk = 0, nk2 = 0; slow(0.5, rk, nk); slow(1.0, rk2, nk2);
        swprintf(gb, 512, L"0.5 fps src: %zu buckets, %d red; 1 fps src: %zu buckets, %d red", nk, rk, nk2, rk2);
        check(nk >= 10 && rk == 0 && nk2 >= 10 && rk2 == 0, L"G2 (k / k2) a 0.5 fps or 1 fps source at 3x: no red second (still / slow source stays green)", gb);
        // G2 (l): 24 fps 1x, frames k = 0..71, then a stall to 4.5 s, 24 fps for 3.5 s: red exactly at seconds 3 (empty) and 4 (the stall's end)
        auto ll = std::make_unique<OsdGraphLive<>>(); std::vector<OsdFrameSample> vl;
        for (int k = 0; k < 72; ++k) { OsdFrameSample s; s.qpc = qe + std::llround(k * F7 / 24.0); s.targetUs = 41667u; vl.push_back(s); }
        for (int k = 0; k < 84; ++k) { OsdFrameSample s; s.qpc = qe + std::llround((4.5 + k / 24.0) * F7); s.targetUs = 41667u; vl.push_back(s); }
        feedAll(*ll, vl); const auto bl = ll->Seconds();
        std::wstring redIdx; for (size_t i = 0; i < bl.size(); ++i) if (bl[i].red) redIdx += std::to_wstring(i) + L" ";
        swprintf(gb, 512, L"%zu buckets, red at: %ls", bl.size(), redIdx.c_str());
        check(bl.size() == 7 && redIdx == L"3 4 ", L"G2 (l) 24 fps with a 1.5 s stall: red exactly at the empty second 3 and the stall's end second 4", gb);
        // G3 (p): a 0.5 fps source at 4x (targetUs 500000 = output nominal 2 >= 1.5, every 4th frame real) for 12 s: 0 red, and
        // seconds with no real interval exist (so the real / out ratio, not the output nominal, kept them green)
        {
            auto L = std::make_unique<OsdGraphLive<>>(); std::vector<OsdFrameSample> v;
            for (int k = 0; k * 0.5 <= 12.0; ++k) { OsdFrameSample s; s.qpc = qe + std::llround(k * 0.5 * F7); s.targetUs = 500000u; s.kind = (k % 4 == 0) ? kOsdFrReal : kOsdFrGen; v.push_back(s); }
            feedAll(*L, v); const auto b = L->Seconds(); int redN = 0, noReal = 0;
            for (const auto& x : b) { redN += x.red ? 1 : 0; noReal += x.realN == 0 ? 1 : 0; }
            swprintf(gb, 512, L"%zu buckets, %d red, %d without a real interval", b.size(), redN, noReal);
            check(b.size() >= 10 && redN == 0 && noReal > 0, L"G3 (p) a 0.5 fps source at 4x (output nominal 2): no red second; the real / out ratio decides", gb);
        }
        // G3 (n): OsdGraphBuildSec: a 3x 72.3 second (nominal 71.928) clamps to the top 72; a red 24 second; scale { 72, 0, 2, on },
        // mode style.w 1; only stall seconds (top 0) -> top 1, still on
        {
            auto sk = [](float o, float n, bool red) { OsdSecBucket k; k.outFps = o; k.nominalFps = n; k.red = red; return k; };
            const float ra[4] = { 0.0f, 0.0f, 900.0f, 102.5f };
            const OsdGraphBuiltSec s1 = OsdGraphBuildSec({ sk(72.3f, 71.928f, false), sk(24.0f, 23.976f, true) }, ra, 1080);
            const OsdGraphBuiltSec s0 = OsdGraphBuildSec({ sk(0.0f, 0.0f, true) }, ra, 1080);
            const bool ok = s1.topFps == 72.0 && s1.t3.size() == 2 && s1.t3[0].c0[0] == 72.0f && s1.t3[0].c0[1] == 0.0f && s1.t3[1].c0[0] == 24.0f
                            && s1.t3[1].c0[1] == 1.0f && s1.red == 1 && s1.geom.scale[0] == 72.0f && s1.geom.scale[1] == 0.0f && s1.geom.scale[2] == 2.0f
                            && s1.geom.scale[3] == 1.0f && s1.geom.style[3] == 1.0f && s1.t3[0].c1[3] == 0.0f && s1.t3[1].c2[0] == 0.0f
                            && s0.geom.scale[0] == 1.0f && s0.geom.scale[3] == 1.0f && s0.red == 1;
            swprintf(gb, 512, L"top %.0f, c0 %.3f / %.3f, red %u, scale %.0f %.0f %.0f %.0f, style.w %.0f; stall-only top %.0f", s1.topFps, s1.t3[0].c0[0], s1.t3[1].c0[0],
                     s1.red, s1.geom.scale[0], s1.geom.scale[1], s1.geom.scale[2], s1.geom.scale[3], s1.geom.style[3], s0.geom.scale[0]);
            check(ok, L"G3 (n) OsdGraphBuildSec: 72.3 clamps to the top 72, red flag per second, scale { top, 0, n, on }, mode 1", gb);
            // G3 (o): the mirror (kHlsl OsdGraphDrawSec): 90 seconds at 36 of top 72, red at second 45; A 900 x 102.5 -> 10 px per
            // second, y(36) = 51.25 (1080: line 1.5 px). Green between seconds 10 / 11 (x 110) = Line ink; red tick at x 455 (y 20) =
            // Mark ink; a far pixel unchanged; 3 seconds -> the newest at x 895 (fills from the right); mode 0 on the same t3 draws nothing
            std::vector<OsdGraphGpuCol> tq(90, OsdGraphGpuCol{}); for (auto& e : tq) e.c0[0] = 36.0f; tq[45].c0[1] = 1.0f;
            OsdGraphGeom gq = OsdGraphGeomFor(ra, 72.0f, 0.0f, 90, 1080); gq.style[3] = 1.0f;
            auto px = [&](const OsdGraphGeom& g, const std::vector<OsdGraphGpuCol>& t, float x, float y, int ch) { float c[3] = { 0.2f, 0.2f, 0.2f }; OsdGraphDraw(g, t, kOsdPalette, x, y, c); return c[ch]; };
            const float gG = px(gq, tq, 110.0f, 51.25f, 1), gR = px(gq, tq, 455.0f, 20.0f, 0), gF = px(gq, tq, 300.0f, 20.0f, 0);
            OsdGraphGeom g3s = gq; g3s.scale[2] = 3.0f; OsdGraphGeom g0 = gq; g0.style[3] = 0.0f;
            const float x3 = OsdGraphSecX(g3s, 2), m0 = px(g0, tq, 110.0f, 51.25f, 1);
            const bool okM = std::fabs(gG - kOsdPalette[int(OsdCol::Line)][1]) < 1e-6f && std::fabs(gR - kOsdPalette[int(OsdCol::Mark)][0]) < 1e-6f
                             && gF == 0.2f && x3 == 895.0f && m0 == 0.2f;
            swprintf(gb, 512, L"green G %.4f (ink %.4f), red R %.4f (ink %.4f), far %.4f, newest of 3 at x %.2f, mode 0 %.4f", gG, kOsdPalette[int(OsdCol::Line)][1],
                     gR, kOsdPalette[int(OsdCol::Mark)][0], gF, x3, m0);
            check(okM, L"G3 (o) 90 s line mirror: green between seconds, red full-height tick, far pixel unchanged, fills from the right, mode 0 untouched", gb);
            // G10 (a): the 0 baseline (scale[1] = 1, OsdGraphBuildSec baseline = true): BuildSec sets only scale[1] (t3 + every other geom
            // field equal); mirror on gq: the baseline row yb = floor(y(0)) + 0.5 at x 300 (no line, no tick) = 85 % Dim when on, 0.2 when
            // off; rows yb -/+ tw untouched either way; the green line pixel (110, 51.25) and the red tick on the baseline row (455, yb)
            // equal with the flag on and off (masked by the line / tick, drawn under them)
            {
                const OsdGraphBuiltSec sB = OsdGraphBuildSec({ sk(72.3f, 71.928f, false), sk(24.0f, 23.976f, true) }, ra, 1080, true);
                OsdGraphGeom sBg = sB.geom; sBg.scale[1] = 0.0f;
                const bool okB = sB.geom.scale[1] == 1.0f && std::memcmp(&sBg, &s1.geom, sizeof(sBg)) == 0 && sB.t3.size() == s1.t3.size()
                                 && std::memcmp(sB.t3.data(), s1.t3.data(), sB.t3.size() * sizeof(OsdGraphGpuCol)) == 0;
                OsdGraphGeom gb1 = gq; gb1.scale[1] = 1.0f;
                const float tw = std::max(1.0f, std::round(gq.style[2])), yb = std::floor(OsdGraphY(gq, 0.0f)) + 0.5f;
                const float wantB = 0.2f + (kOsdPalette[int(OsdCol::Dim)][0] - 0.2f) * 0.85f;
                const float bOn = px(gb1, tq, 300.0f, yb, 0), bOff = px(gq, tq, 300.0f, yb, 0), uOn = px(gb1, tq, 300.0f, yb - tw, 0), dOn = px(gb1, tq, 300.0f, yb + tw, 0);
                const float lOn = px(gb1, tq, 110.0f, 51.25f, 1), lOff = px(gq, tq, 110.0f, 51.25f, 1), rOn = px(gb1, tq, 455.0f, yb, 0), rOff = px(gq, tq, 455.0f, yb, 0);
                const bool okP = std::fabs(bOn - wantB) < 1e-6f && bOff == 0.2f && uOn == 0.2f && dOn == 0.2f && lOn == lOff && rOn == rOff
                                 && std::fabs(rOn - kOsdPalette[int(OsdCol::Mark)][0]) < 1e-6f && wantB != 0.2f;
                swprintf(gb, 512, L"build scale[1] %.0f, rest equal %d; tw %.0f, yb %.2f: on %.4f (want %.4f), off %.4f, above %.4f, below %.4f, line %.4f / %.4f, tick %.4f / %.4f",
                         sB.geom.scale[1], int(okB), tw, yb, bOn, wantB, bOff, uOn, dOn, lOn, lOff, rOn, rOff);
                check(okB && okP, L"G10 (a) 0 baseline: BuildSec flag sets only scale[1]; mirror draws Dim 85 % on the y(0) row under the line / tick, nothing when off", gb);
            }
            // G4 (q): OsdGraphBuildFrm: frames every 138890 ticks (F 1e7, 13.889 ms, target 13889 us) k = 0 .. 330, k 200 / 201 missing
            // (one 41.667 ms interval); now = frame 330: 286 intervals end in the 4 s window + the entering one at x = A.l -> n 287,
            // amber 1, max 41.667, top 5 x 13.889, mode 2, newest x = A.r, inset = 0.75 + 0.5 + 5 % of A's height (5.125)
            {
                std::vector<OsdFrameSample> v; const int64_t q0 = 1000000000;
                for (int k = 0; k <= 330; ++k) { if (k == 200 || k == 201) continue; OsdFrameSample s; s.qpc = q0 + int64_t(k) * 138890; s.targetUs = 13889u; s.kind = kOsdFrReal; v.push_back(s); }
                const OsdGraphBuiltFrm bf = OsdGraphBuildFrm(v, q0 + 330LL * 138890, 1e7, ra, 1080);
                const bool okF = bf.t3.size() == 287 && bf.amber == 1 && std::fabs(bf.maxMs - 41.667) < 1e-6 && std::fabs(bf.topMs - 69.445) < 1e-6
                                 && bf.clamped == 0 && bf.cut == 0 && bf.geom.style[3] == 2.0f && bf.geom.scale[2] == 287.0f && bf.geom.scale[3] == 1.0f
                                 && bf.t3.front().c0[1] == 0.0f && bf.t3.back().c0[1] == 900.0f && std::fabs(bf.geom.style[1] - 6.375f) < 1e-5f;
                swprintf(gb, 512, L"n %zu, amber %u, max %.4f ms, top %.4f ms, clamped %u, cut %u, mode %.0f, first x %.3f, last x %.3f, inset %.4f", bf.t3.size(), bf.amber,
                         bf.maxMs, bf.topMs, bf.clamped, bf.cut, bf.geom.style[3], bf.t3.empty() ? -1.0f : bf.t3.front().c0[1], bf.t3.empty() ? -1.0f : bf.t3.back().c0[1], bf.geom.style[1]);
                check(okF, L"G4 (q) OsdGraphBuildFrm: one point per interval in 4 s + the entering one, amber spike, top 5x target, mode 2, headroom inset", gb);
            }
            // G4 (r): the mirror (kHlsl OsdGraphDrawFrm): 91 points x 0, 10 .. 900 at 10 ms (target 10, top 50), point 45 at 40 ms; A 900 x
            // 102.5, inset 1.25 -> y(10) 81.25, y(40) 21.25, 2x guide y 61.5. Steady line pixel = Line ink, apex (450, 21.25) = Warn ink, far
            // (300, 50) unchanged, 2x guide dash on (x 2) = 85 % Dim, dash off (x 6) unchanged
            {
                std::vector<OsdGraphGpuCol> tf(91, OsdGraphGpuCol{}); for (int k = 0; k < 91; ++k) { tf[size_t(k)].c0[0] = 10.0f; tf[size_t(k)].c0[1] = 10.0f * float(k); } tf[45].c0[0] = 40.0f;
                OsdGraphGeom gf = OsdGraphGeomFor(ra, 50.0f, 10.0f, 91, 1080); gf.style[3] = 2.0f;
                auto pf = [&](float x, float y, int ch) { float c[3] = { 0.2f, 0.2f, 0.2f }; OsdGraphDraw(gf, tf, kOsdPalette, x, y, c); return c[ch]; };
                const float fL = pf(105.0f, 81.25f, 1), fA = pf(450.0f, 21.25f, 0), fF = pf(300.0f, 50.0f, 0), fD = pf(2.0f, 61.5f, 0), fO = pf(6.0f, 61.5f, 0);
                const float wantD = 0.2f + (kOsdPalette[int(OsdCol::Dim)][0] - 0.2f) * 0.85f;
                const bool okR = std::fabs(fL - kOsdPalette[int(OsdCol::Line)][1]) < 1e-6f && std::fabs(fA - kOsdPalette[int(OsdCol::Warn)][0]) < 1e-6f
                                 && fF == 0.2f && std::fabs(fD - wantD) < 1e-6f && fO == 0.2f;
                swprintf(gb, 512, L"line G %.4f (ink %.4f), apex R %.4f (Warn %.4f), far %.4f, guide on %.4f (want %.4f), off %.4f", fL, kOsdPalette[int(OsdCol::Line)][1],
                         fA, kOsdPalette[int(OsdCol::Warn)][0], fF, fD, wantD, fO);
                check(okR, L"G4 (r) per-frame line mirror: green line, amber spike apex, far pixel unchanged, dashed 2x guide on / off", gb);
            }
            // G6 (s): OsdStackLabels: the value labels follow the target / range (not hard-coded): target 13.903 -> "27.8 ms" /
            // "13.9 ms", 4.167 -> "8.3 ms" / "4.2 ms"; top 72 -> "72 fps" / "0 fps"; 7 runs inside the box; time rows; stats line text
            {
                float adv[kOsdAtlasGlyphs][2] = {};
                for (auto& a : adv) { a[0] = 0.0f; a[1] = 12.0f; }   // 12 atlas px x 0.495 = 5.94 output px per glyph
                OsdPaceStats ps; ps.fps = 71.4286; ps.low1Fps = 23.8095; ps.low01Fps = 17.8571; ps.frameMs = 19.3514; ps.jitter = 0.028041; ps.jitterLevel = 0; ps.hitches = 1;
                std::wstring got; bool okS = true;
                for (float tgt : { 13.903f, 4.167f }) {
                    OsdLayout ls = OsdLayoutFor({ L"head", L"row" }, adv, 48.0f, 1920, 1080, false, OsdGraphStackH(1080), OsdStatsMinW(ps, adv, 48.0f, 1920, 1080), true);
                    const OsdGraphGeom gt = OsdGraphGeomFor(ls.graphA, 5.0f * tgt, tgt, 10, 1080), gs = OsdGraphGeomFor(ls.stackBot, 72.0f, 0.0f, 10, 1080);
                    const size_t g0 = ls.glyphs.size();
                    const std::vector<std::wstring> t = OsdStackLabels(ls, adv, 48.0f, 1080, ps, gt, gs);
                    bool in = ls.runs.size() == 7;
                    for (const auto& r : ls.runs) in = in && r.x >= ls.box[0] && r.right <= ls.box[2] && r.y >= ls.box[1] && r.y + 48.0f * ls.text[2] <= ls.box[3];
                    const bool want = t.size() == 7 && (tgt > 10.0f ? t[1] == L"27.8 ms" && t[2] == L"13.9 ms" : t[1] == L"8.3 ms" && t[2] == L"4.2 ms")
                                      && t[3] == L"-4 s-2 snow" && t[4] == L"72 fps" && t[5] == L"0 fps" && t[6] == L"-90 s-60 s-30 snow"
                                      && t[0] == L"1 % low 24   0.1 % low 18   jitter 2.8 %   hitches ! 1 in 5 s"
                                      && ls.runs[2].y - ls.runs[1].y >= 48.0f * ls.text[2] - 1e-3f   // OSD-M4: one label cell apart at least
                                      && ls.contentW == std::ceil(OsdStatsMinW(ps, adv, 48.0f, 1920, 1080))   // OSD-M5: box = the current stats line
                                      && ls.runs[0].first == int(g0) && ls.glyphs.size() == g0 + size_t(ls.runs.back().first + ls.runs.back().count - int(g0));
                    okS = okS && in && want;
                    for (const auto& s : t) got += s + L" | ";
                }
                check(okS, L"G6 (s) stacked labels: units on both axes of both graphs, values from the target / range, 7 runs inside the box, the two ms labels a cell apart, stats line ('!' on hitches), box as wide as the current stats line", got);
                // G7 (b): a narrow output (600 x 1080): the stats line is wider than its row -> that run alone is left out (its
                // glyphs rolled back); the 6 axis runs stay, the first one starts at the first label glyph, glyph count consistent.
                // OSD-M6: with the stats minimum, as the live fill passes it: OsdStatsMinW stops at the width cap, the box stays inside.
                // OSD-F1: the stats line lost FPS / frame time (said elsewhere), so 15-digit lows make it too wide here
                {
                    OsdPaceStats pw = ps; pw.low1Fps = pw.low01Fps = 123456789012345.0;
                    const float mN = OsdStatsMinW(pw, adv, 48.0f, 600, 1080);
                    OsdLayout ln = OsdLayoutFor({ L"head", L"row" }, adv, 48.0f, 600, 1080, false, OsdGraphStackH(1080), mN, true);
                    const OsdGraphGeom gt = OsdGraphGeomFor(ln.graphA, 5.0f * 13.903f, 13.903f, 10, 1080), gs = OsdGraphGeomFor(ln.stackBot, 72.0f, 0.0f, 10, 1080);
                    const size_t g0 = ln.glyphs.size();
                    const std::vector<std::wstring> t = OsdStackLabels(ln, adv, 48.0f, 1080, pw, gt, gs);
                    const bool okN = t.size() == 6 && ln.runs.size() == 6 && t[0] == L"27.8 ms" && t[1] == L"13.9 ms" && t[2] == L"-4 s-2 snow" && t[3] == L"72 fps"
                                     && t[4] == L"0 fps" && t[5] == L"-90 s-60 s-30 snow" && ln.runs[0].first == int(g0)
                                     && ln.glyphs.size() == g0 + size_t(ln.runs.back().first + ln.runs.back().count - int(g0))
                                     && mN == std::floor(float(OsdMaxAdvance(600, 1080, 48.0f))) && ln.box[0] >= 0.0f && ln.box[2] <= 600.0f;
                    wchar_t nb[200]; swprintf(nb, 200, L"A %.0f px wide, stats row %.0f px, runs %zu, label glyphs %zu, stats minimum %.1f (cap), box right %.1f", ln.graphA[2] - ln.graphA[0],
                                              ln.stackStats[2] - ln.graphA[0], ln.runs.size(), ln.glyphs.size() - g0, mN, ln.box[2]);
                    check(okN, L"G7 (b) narrow output: the stats minimum stops at the width cap, the box stays inside, a too-wide stats line fails alone, the 6 axis-unit runs stay", nb);
                }
            }
            // G7 (a): OsdStackSnapFor: ONE ring snapshot shared by the stats line and graph 1, graph 2 from Seconds(), throttled at
            // 100 ms: a second call 50 ms later = the same bytes (no rebuild), 150 ms later rebuilds with other t3 bytes, a Reset
            // rebuilds at once; t3 = graph 1 then graph 2, graph 1 scale[2] == its t3 count; == direct OsdPaceStatsFor / BuildFrm / BuildSec
            {
                const double F7 = 1e7; const int64_t qe = 10000000000000LL;
                auto lv = std::make_unique<OsdGraphLive<>>();
                for (int k = 0; k <= 6 * 72; ++k) {
                    OsdFrameSample s; s.qpc = qe + std::llround(k * F7 / 72.0); s.targetUs = 13889u; s.kind = kOsdFrReal; lv->Feed(s, F7, 144.0, true);
                }
                float adv[kOsdAtlasGlyphs][2] = {};
                for (auto& a : adv) { a[0] = 0.0f; a[1] = 12.0f; }
                const int64_t n0 = qe + std::llround(5.5 * F7);
                const auto snap = lv->ring.Snapshot(lv->base.load());
                const OsdPaceStats pd = OsdPaceStatsFor(snap, n0, F7);   // OSD-M5: the box as wide as this stats line
                const OsdLayout ls = OsdLayoutFor({ L"head", L"row" }, adv, 48.0f, 1920, 1080, false, OsdGraphStackH(1080), OsdStatsMinW(pd, adv, 48.0f, 1920, 1080), true);
                OsdStackSnap c;
                auto bytes = [](const std::vector<OsdGraphGpuCol>& v) { return std::string(reinterpret_cast<const char*>(v.data()), v.size() * sizeof(OsdGraphGpuCol)); };
                OsdStackSnapFor(c, *lv, n0, F7, ls.graphA, ls.stackBot, 1080);
                const std::string b1 = bytes(c.t3); const unsigned k1 = c.builds;
                const OsdPaceStats p1 = c.pace;
                const OsdGraphBuiltFrm fd = OsdGraphBuildFrm(snap, n0, F7, ls.graphA, 1080);
                const OsdGraphBuiltSec sd = OsdGraphBuildSec(lv->Seconds(), ls.stackBot, 1080, true);   // G10: the stack's baseline
                std::vector<OsdGraphGpuCol> td = fd.t3; td.insert(td.end(), sd.t3.begin(), sd.t3.end());
                const bool direct = bytes(td) == b1 && std::memcmp(&fd.geom, &c.g1.geom, sizeof(fd.geom)) == 0 && std::memcmp(&sd.geom, &c.g2.geom, sizeof(sd.geom)) == 0
                                    && pd.n == p1.n && pd.fps == p1.fps && pd.hitches == p1.hitches;
                const bool shape = size_t(c.g1.geom.scale[2]) == c.g1.t3.size() && c.t3.size() == c.g1.t3.size() + c.g2.t3.size() && !c.g1.t3.empty() && !c.g2.t3.empty();
                OsdStackSnapFor(c, *lv, n0 + std::llround(0.05 * F7), F7, ls.graphA, ls.stackBot, 1080);
                const bool reuse = c.builds == k1 && bytes(c.t3) == b1;
                OsdLayout la = ls, lb = ls;
                OsdStackLabels(la, adv, 48.0f, 1080, c.pace, c.g1.geom, c.g2.geom); OsdStackLabels(lb, adv, 48.0f, 1080, c.pace, c.g1.geom, c.g2.geom);
                const bool labSame = la.glyphs.size() == lb.glyphs.size() && std::memcmp(la.glyphs.data(), lb.glyphs.data(), la.glyphs.size() * sizeof(OsdGlyphPos)) == 0 && la.runs.size() == 7;
                OsdStackSnapFor(c, *lv, n0 + std::llround(0.15 * F7), F7, ls.graphA, ls.stackBot, 1080);
                const bool rebuilt = c.builds == k1 + 1 && bytes(c.t3) != b1;
                lv->Reset();
                OsdStackSnapFor(c, *lv, n0 + std::llround(0.16 * F7), F7, ls.graphA, ls.stackBot, 1080);
                const bool afterReset = c.builds == k1 + 2 && c.g1.t3.empty();
                wchar_t sb[200]; swprintf(sb, 200, L"g1 %zu + g2 %zu = t3 %zu, builds %u, direct %d shape %d reuse %d labels %d rebuilt %d reset %d",
                                          c.g1.t3.size(), c.g2.t3.size(), c.t3.size(), c.builds, int(direct), int(shape), int(reuse), int(labSame), int(rebuilt), int(afterReset));
                check(direct && shape && reuse && labSame && rebuilt && afterReset,
                      L"G7 (a) shared snapshot: one ring snapshot for the stats line + graph 1, graph 2 from Seconds(), 100 ms throttle reuses the same bytes, rebuilds after it and at once after a Reset", sb);
            }
            // G8: OsdCbFillLive's stacked path (the filter's FillOsd, stack != nullptr) == OsdLayoutFor(stacked) + OsdStackSnapFor +
            // OsdStackLabels + OsdCbFill by hand on the same live ring; the nullptr path stays graph A (Build + OsdCbFill, no graph 2, no runs)
            {
                const double F7 = 1e7; const int64_t qe = 10000000000000LL;
                auto lv = std::make_unique<OsdGraphLive<>>();
                for (int k = 0; k <= 6 * 72; ++k) {
                    OsdFrameSample s; s.qpc = qe + std::llround(k * F7 / 72.0); s.targetUs = 13889u; s.kind = k % 3 == 0 ? kOsdFrReal : kOsdFrGen; lv->Feed(s, F7, 144.0, true);
                }
                float adv[kOsdAtlasGlyphs][2] = {};
                for (auto& a : adv) { a[0] = 0.0f; a[1] = 12.0f; }
                const std::vector<std::wstring> ln = { L"head", L"row" };
                const int64_t n0 = qe + std::llround(5.5 * F7);
                auto cL = std::make_unique<OsdCb>(), cH = std::make_unique<OsdCb>(), cA = std::make_unique<OsdCb>(), cR = std::make_unique<OsdCb>();
                OsdStackSnap sL, sH; std::vector<OsdGraphGpuCol> tL, tA;
                const bool up = OsdCbFillLive(*cL, ln, adv, 4000.0f, 48.0f, 1920u, 1080u, false, true, lv.get(), n0, F7, tL, nullptr, &sL);
                OsdLayout lh = OsdLayoutFor(ln, adv, 48.0f, 1920, 1080, false, OsdGraphStackH(1080), 0.0f, true);   // OSD-M5: no cached pace yet:
                OsdStackSnapFor(sH, *lv, n0, F7, lh.graphA, lh.stackBot, 1080);                                      // laid out again for the fresh one
                lh = OsdLayoutFor(ln, adv, 48.0f, 1920, 1080, false, OsdGraphStackH(1080), OsdStatsMinW(sH.pace, adv, 48.0f, 1920, 1080), true);
                const OsdStackSnap& hs = OsdStackSnapFor(sH, *lv, n0, F7, lh.graphA, lh.stackBot, 1080);
                OsdStackLabels(lh, adv, 48.0f, 1080, hs.pace, hs.g1.geom, hs.g2.geom);
                OsdCbFill(*cH, lh, adv, 4000.0f, 48.0f, &hs.g1.geom, &hs.g2.geom);
                const bool same = up && std::memcmp(cL.get(), cH.get(), sizeof(OsdCb)) == 0 && tL.size() == hs.t3.size() && !tL.empty()
                                  && std::memcmp(tL.data(), hs.t3.data(), tL.size() * sizeof(OsdGraphGpuCol)) == 0 && lh.runs.size() == 7 && cL->graphScale2[3] > 0.5f;
                const bool upA = OsdCbFillLive(*cA, ln, adv, 4000.0f, 48.0f, 1920u, 1080u, false, true, lv.get(), n0, F7, tA);
                const OsdLayout la = OsdLayoutFor(ln, adv, 48.0f, 1920, 1080, false, OsdGraphBlockH(1080));
                const OsdGraphBuiltA ba = lv->Build(n0, F7, la.graphA, unsigned(la.graphCols), 1080);
                OsdCbFill(*cR, la, adv, 4000.0f, 48.0f, &ba.geom);
                const bool modeA = upA && std::memcmp(cA.get(), cR.get(), sizeof(OsdCb)) == 0 && tA.size() == ba.t3.size() && !tA.empty()
                                   && std::memcmp(tA.data(), ba.t3.data(), tA.size() * sizeof(OsdGraphGpuCol)) == 0 && cA->graphScale2[3] == 0.0f && cA->runs[0][3] == 0.0f;
                wchar_t sb[200]; swprintf(sb, 200, L"stacked t3 %zu (g1 %zu + g2 %zu), runs %zu, builds %u; graph A t3 %zu; stacked == by hand %d, nullptr == graph A %d",
                                          tL.size(), sL.g1.t3.size(), sL.g2.t3.size(), lh.runs.size(), sL.builds, tA.size(), int(same), int(modeA));
                check(same && modeA, L"G8 live stacked path: OsdCbFillLive with the stack cache gives the same cbuffer (label runs included) and t3 bytes as the stacked layout + OsdStackSnapFor + OsdStackLabels + OsdCbFill by hand; without it the graph A box stays", sb);
            }
            // G9 (a): after a Reset (seek / resume / new file) the stacked box keeps its stats line + axis labels: the stack cache
            // built before the Reset rebuilds on the new key; 0 frames -> 4 runs (stats, -4 s row, 0 fps, -90 s row); 0.5 s of frames
            // (no 1 s bucket closed) -> 6 (+ the two ms labels); the first bucket closed -> 7. G9 (b): the width latch AND the stack
            // cache together (as the filter's FillOsd): a long line then a short one keep the long box width; after the Reset the
            // natural short width again, runs present. On runs = the first ones in the cbuffer (right > x), the rest zero.
            {
                const double F7 = 1e7; const int64_t qe = 10000000000000LL;
                auto lv = std::make_unique<OsdGraphLive<>>();
                auto feed = [&](int k0, int k1) {
                    for (int k = k0; k <= k1; ++k) { OsdFrameSample s; s.qpc = qe + std::llround(k * F7 / 72.0); s.targetUs = 13889u; s.kind = k % 3 == 0 ? kOsdFrReal : kOsdFrGen; lv->Feed(s, F7, 144.0, true); }
                };
                feed(0, 6 * 72);
                float adv[kOsdAtlasGlyphs][2] = {};
                for (auto& a : adv) { a[0] = 0.0f; a[1] = 12.0f; }
                const std::vector<std::wstring> sh = { L"head", L"row" }, lg = { L"head", std::wstring(250, L'x') };   // 1485 px: wider than the stacked box's own minimum (907.63 px)
                OsdStackSnap st; OsdWidthLatch wl; std::vector<OsdGraphGpuCol> t3;
                auto cb = std::make_unique<OsdCb>();
                auto draw = [&](const std::vector<std::wstring>& ln, double tS, OsdWidthLatch* la, unsigned ow = 1920u) {   // returns the on-run count (-1 = not the first ones)
                    std::memset(cb.get(), 0, sizeof(OsdCb));
                    OsdCbFillLive(*cb, ln, adv, 4000.0f, 48.0f, ow, 1080u, false, true, lv.get(), qe + std::llround(tS * F7), F7, t3, la, &st);
                    int n = 0; while (n < kOsdLabelRuns && cb->runs[n][3] > cb->runs[n][0]) ++n;
                    for (int r = n; r < kOsdLabelRuns; ++r) if (cb->runs[r][0] != 0.0f || cb->runs[r][3] != 0.0f) return -1;
                    return n;
                };
                auto bw = [&]() { return cb->box[2] - cb->box[0]; };
                const int r0 = draw(lg, 6.2, &wl); const float wL = bw();
                const int r1 = draw(sh, 6.4, &wl); const float wK = bw();
                const int rN = draw(sh, 6.4, nullptr); const float wN = bw();
                lv->Reset();
                const int a0 = draw(sh, 6.5, &wl); const float wR = bw(); const float statsY = cb->runs[0][1];
                const OsdLayout nR = OsdLayoutFor(sh, adv, 48.0f, 1920, 1080, false, OsdGraphStackH(1080), OsdStatsMinW(st.pace, adv, 48.0f, 1920, 1080), true);
                feed(476, 511);
                const int a1 = draw(sh, 7.12, &wl);
                feed(512, 560);
                const int a2 = draw(sh, 7.80, &wl); const float w2 = bw();
                const bool okA = a0 == 4 && a1 == 6 && a2 == 7 && statsY > cb->box[1];
                // OSD-M6: wider stats NUMBERS then narrower ones under the latch: a 10-frame gap (one hitch: "! 1") widens the box;
                // 6 s later the hitch has left the 5 s window: the box keeps the wide width, the unlatched box is narrower again.
                // Then a 600 px output: the box stays inside (the too-wide stats run left out alone is G7 (b)'s, OSD-F1)
                feed(561, 600); feed(611, 720);
                const int h0 = draw(sh, 10.0, &wl); const float wH = bw();
                feed(721, 1160);
                const int h1 = draw(sh, 16.1, &wl);   // rebuilds the cached pace (the box is still wide from the old cache here)
                const int h2 = draw(sh, 16.1, nullptr); const float wHn = bw();
                const int h3 = draw(sh, 16.1, &wl); const float wHk = bw();   // narrow cached pace: only the latch holds the width
                const int n6 = draw(sh, 16.1, &wl, 600u);
                const bool okB = r0 == 7 && r1 == 7 && rN == 7 && wL > wN && wK == wL && wR == nR.box[2] - nR.box[0] && wR < wK && a0 == 4
                                 && h0 == 7 && h1 == 7 && h2 == 7 && h3 == 7 && wH > w2 && wHk == wH && wHn < wH && n6 == 7 && cb->box[0] >= 0.0f && cb->box[2] <= 600.0f;
                wchar_t gb[300]; swprintf(gb, 300, L"runs before %d %d %d; after Reset 0 frames %d, 0.5 s %d, first bucket %d; widths long %.2f kept %.2f natural %.2f after Reset %.2f; "
                                          L"numbers: before %.2f hitch %.2f later kept %.2f natural %.2f; 600 px runs %d box right %.1f; builds %u",
                                          r0, r1, rN, a0, a1, a2, wL, wK, wN, wR, w2, wH, wHk, wHn, n6, cb->box[2], st.builds);
                check(okA, L"G9 (a) after a Reset the stacked box keeps its stats line and axis labels: 4 runs with no frames, 6 before the first 1 s bucket closes, 7 after", gb);
                check(okB, L"G9 (b) width latch + stack cache together: a shorter line or narrower stats numbers keep the wide box, the Reset clears it, at 600 px the box stays inside", gb);
            }
        }
    }
    {   // P903 pause -> resume restarts graph A: 72 fps for 1 s, a 2 s pause, 1 s after (all inside the 4 s window). The deliverer's
        // OsdGraphResetKeys (file, seek gen, Run serial): (a) first call true, same keys false, a Run bump true; (b) reset at the
        // resume: snapshot(base) max interval < 20 ms and the plotted (t3 c0.z / c0.w of data columns) max < 30 ms; (c) sensitivity:
        // no reset -> the 2 s interval is in the snapshot (>= 1900 ms) and plotted (> 100 ms)
        const double F7 = 1e7; const int64_t qe = 10000000000000LL;
        OsdGraphResetKeys keys;
        const bool k1 = keys.Changed(3, 5, 0), k2 = keys.Changed(3, 5, 0), k3 = keys.Changed(3, 5, 1), k4 = keys.Changed(3, 5, 1);
        const bool keysOk = k1 && !k2 && k3 && !k4;
        auto lr = std::make_unique<OsdGraphLive<>>(); auto ln = std::make_unique<OsdGraphLive<>>();
        OsdGraphResetKeys kr; uint32_t runSerial = 0;
        for (int k = 0; k <= 144; ++k) {
            const double t = k < 72 ? k / 72.0 : 2.0 + k / 72.0;   // frames 72.. after the 2 s pause
            if (k == 72) ++runSerial;                              // Run() at the resume
            OsdFrameSample s; s.qpc = qe + std::llround(t * F7); s.targetUs = 13889u; s.kind = kOsdFrReal;
            if (kr.Changed(1, 1, runSerial)) lr->Reset();
            lr->Feed(s, F7, 240.0, true); ln->Feed(s, F7, 240.0, true);
        }
        const int64_t nowQ = qe + std::llround(4.0 * F7);
        auto maxGap = [&](const OsdGraphLive<>& L) { double m = 0; const auto sn = L.ring.Snapshot(L.base.load());
            for (size_t i = 1; i < sn.size(); ++i) m = std::max(m, double(sn[i].qpc - sn[i - 1].qpc) * 1000.0 / F7); return m; };
        const float rect[4] = { 100.0f, 100.0f, 816.0f, 200.0f };
        auto maxPlot = [&](const OsdGraphLive<>& L) { float m = 0; const OsdGraphBuiltA b = L.Build(nowQ, F7, rect, 716u, 1080u);
            for (const auto& g : b.t3) if (unsigned(g.c1[3]) & 1u) m = std::max({ m, g.c0[2], g.c0[3] }); return m; };
        const double gR = maxGap(*lr), gN = maxGap(*ln); const float pR = maxPlot(*lr), pN = maxPlot(*ln);
        // (d) a frame held in Deliver across the pause (pre-pause q0 = 1.0 s) fed right after the reset: the guard skips it
        // (lg); reset alone (lh) plots the pause
        auto lg = std::make_unique<OsdGraphLive<>>(); auto lh = std::make_unique<OsdGraphLive<>>();
        const int64_t resumeQ = qe + std::llround(3.0 * F7) - 1000; int skipped = 0;
        for (int k = 0; k <= 145; ++k) {
            const double t = k < 72 ? k / 72.0 : k == 72 ? 1.0 : 2.0 + (k - 1) / 72.0;   // k = 72: the held frame
            OsdFrameSample s; s.qpc = qe + std::llround(t * F7); s.targetUs = 13889u; s.kind = kOsdFrReal;
            if (k == 72) { lg->Reset(); lh->Reset(); }
            const int64_t rq = k >= 72 ? resumeQ : 0;
            if (!OsdGraphResetKeys::BeforeResume(s.qpc, rq)) lg->Feed(s, F7, 240.0, true); else ++skipped;
            lh->Feed(s, F7, 240.0, true);
        }
        const double gG = maxGap(*lg), gH = maxGap(*lh); const float pG = maxPlot(*lg), pH = maxPlot(*lh);
        const bool heldOk = skipped == 1 && gG < 20.0 && pG < 30.0f && pG > 0.0f && gH >= 1900.0 && pH > 100.0f;
        check(keysOk && gR < 20.0 && pR < 30.0f && pR > 0.0f && gN >= 1900.0 && pN > 100.0f && heldOk,
              L"P903 pause reset: the deliverer's reset keys (file, seek, Run serial) restart graph A at a resume, so the pause is never plotted as one huge interval; without the reset it would be",
              std::format(L"keys {}{}{}{}; reset: snapshot max {:.1f} ms, plotted max {:.1f} ms; no reset: snapshot max {:.1f} ms, plotted max {:.1f} ms; held frame: skipped {}, guard {:.1f} / {:.1f} ms, reset only {:.1f} / {:.1f} ms",
                          k1 ? 1 : 0, k2 ? 1 : 0, k3 ? 1 : 0, k4 ? 1 : 0, gR, pR, gN, pN, skipped, gG, pG, gH, pH));
    }
    // (7) FG step-down 4x -> 3x at 2.5 s (target 10.417 -> 13.889 ms): two target runs, stepping at the first new frame's column
    std::vector<OsdFrameSample> sg;
    for (int k = -48; k < 240; ++k) sg.push_back(Fr(k / 96.0, 10417));
    const double tNew = 239 / 96.0 + 0.013889;
    for (int k = 0; tNew + k * 0.013889 <= 4.0; ++k) sg.push_back(Fr(tNew + k * 0.013889, 13889));
    auto cg = OsdGraphColumns(OsdGraphPoints(sg, Q(4.0), F, 4.0), 4.0, 640);
    const auto runs = OsdGraphTargetRuns(cg);
    const unsigned cNew = unsigned((Q(tNew) - B) / F * 160.0);
    const OsdGraphScale sgs = OsdGraphScaleFor(cg, 13.889);
    check(runs.size() == 2 && runs[0].from == 0 && runs[0].to == cNew && runs[1].from == cNew && runs[1].to == 640
          && std::fabs(runs[0].targetMs - 10.417f) < 1e-3f && std::fabs(runs[1].targetMs - 13.889f) < 1e-3f && sgs.mult == 2.5f && cNew == 400,
          L"P875 target line: FG 4x -> 3x at 2.5 s gives two runs (10.417 / 13.889 ms) stepping at the first new frame's column; scale from the newest target",
          std::format(L"{} runs, step at column {}", runs.size(), cNew));
    // (8) time source: handed (q0) every 13.889 ms, presented (q1) after a varying present time (2 / 5 / 2 ms ...):
    // presented intervals follow q1; an entry without a presented time is skipped without breaking the chain
    std::vector<OsdFrameSample> sp;
    for (int k = 0; k < 6; ++k) { OsdFrameSample s = Fr(3.0 + k * 0.013889, 13889); s.presentQpc = s.qpc + (k % 2 ? 50000 : 20000);
        s.timeSrc = uint8_t(kOsdTsHanded | (k == 3 ? 0 : kOsdTsPresented)); sp.push_back(s); }
    const auto ph = OsdGraphPoints(sp, Q(4.0), F, 4.0), pp = OsdGraphPoints(sp, Q(4.0), F, 4.0, OsdGraphTime::Presented);
    const auto ps = OsdGraphPoints(sp, Q(4.0), F, 4.0, OsdGraphTime::Shown);
    check(ph.size() == 5 && std::fabs(ph[2].ms - 13.889) < 1e-3 && pp.size() == 4 && std::fabs(pp[0].ms - 16.889) < 1e-3
          && std::fabs(pp[1].ms - 10.889) < 1e-3 && std::fabs(pp[2].ms - 2 * 13.889) < 1e-3 && ps.empty(),
          L"P875 time source: handed (q0) vs presented (q1) intervals; a frame without a presented time is skipped, chain kept; no shown time yet = no points",
          std::format(L"handed {} presented {} pts", ph.size(), pp.size()));
    // ---- P876 rows (R1b-1): expected values are hand-computed literals ----
    // (9) equal fits: hand-made columns, target 10 ms: a value exactly at a step fits it, a hair above takes the next step
    auto Col = [](float v) { OsdGraphColumn k; k.minMs = k.maxMs = k.meanMs = k.lastMs = k.heldMs = v; k.count = 1; k.targetMs = 10.0f; return k; };
    auto ScaleOf = [&](float v) { std::vector<OsdGraphColumn> cc = { Col(5.0f), Col(v) }; return OsdGraphScaleFor(cc, 10.0); };
    const bool eqOk = ScaleOf(20.0f).mult == 2.5f && ScaleOf(25.0f).mult == 2.5f && !ScaleOf(25.0f).clipped && ScaleOf(25.01f).mult == 3.0f
        && ScaleOf(30.0f).mult == 3.0f && ScaleOf(30.01f).mult == 4.0f && ScaleOf(40.0f).mult == 4.0f && ScaleOf(60.0f).mult == 6.0f
        && ScaleOf(80.0f).mult == 8.0f && !ScaleOf(80.0f).clipped && ScaleOf(80.01f).mult == 8.0f && ScaleOf(80.01f).clipped
        && ScaleOf(25.0f).topMs == 25.0f && ScaleOf(5.0f).mult == 2.5f;
    check(eqOk, L"P876 y scale steps 2.5 / 3 / 4 / 6 / 8x: a missed frame (2x) sits inside 2.5x; a value exactly at a step fits it, a hair above takes the next; 8x exactly is not clipped",
          std::format(L"25 -> {}x, 25.01 -> {}x, 80.01 clipped {}", ScaleOf(25.0f).mult, ScaleOf(25.01f).mult, ScaleOf(80.01f).clipped));
    // (10) step positions with independent literals: 640 columns over 4 s = 160 per s; frames at 0.5 (x 80.0),
    // 1.003125 (160.5), 2.0015625 (320.25), 3.9984375 (639.75); the gap after 0.5 holds 600 ms (from -0.1)
    std::vector<OsdFrameSample> sx = { Fr(-0.1, 13889), Fr(0.5, 13889), Fr(1.003125, 13889), Fr(2.0015625, 13889), Fr(3.9984375, 13889) };
    auto cx = OsdGraphColumns(OsdGraphPoints(sx, Q(4.0), F, 4.0), 4.0, 640);
    check(cx[80].count == 1 && cx[80].stepFrac == 0.0f && cx[160].count == 1 && std::fabs(cx[160].stepFrac - 0.5f) < 1e-5f
          && cx[320].count == 1 && std::fabs(cx[320].stepFrac - 0.25f) < 1e-5f && cx[639].count == 1 && std::fabs(cx[639].stepFrac - 0.75f) < 1e-5f
          && cx[81].count == 0 && std::fabs(cx[81].heldMs - 600.0f) < 1e-3f && (cx[79].colFlags & kOsdColNoData) && !(cx[80].colFlags & kOsdColNoData),
          L"P876 step positions: frames at 0.5 / 1.003125 / 2.0015625 / 3.9984375 s land at columns 80 / 160 / 320 / 639 with fractions 0 / 0.5 / 0.25 / 0.75",
          std::format(L"fracs {:.4f} {:.4f} {:.4f}", cx[160].stepFrac, cx[320].stepFrac, cx[639].stepFrac));
    // (11) percentiles, nearest rank, on shuffled known sets (k x 41 mod N is a permutation: 41 is prime to 99, 100, 999, 1000);
    // drop marks are not samples
    auto Set = [](int n, int drops) { std::vector<OsdGraphPoint> v; for (int k = 0; k < n; ++k) { OsdGraphPoint p; p.ms = (k * 41) % n + 1; v.push_back(p); }
        for (int k = 0; k < drops; ++k) { OsdGraphPoint p; p.flags = kOsdFlDropped; v.insert(v.begin() + k * 7, p); } return v; };
    const OsdGraphStats s100 = OsdGraphStatsFor(Set(100, 5), Set(100, 5)), s99 = OsdGraphStatsFor(Set(99, 0), Set(99, 0));
    const OsdGraphStats s1k = OsdGraphStatsFor(Set(1000, 3), Set(1000, 3)), s999 = OsdGraphStatsFor(Set(999, 0), Set(999, 0)), s0 = OsdGraphStatsFor({}, {});
    // P878: avg / max over 4 s, both lows over 30 s; DIFFERENT 4 s and 30 s sets so a swap of the two inputs fails:
    // 4 s = 1..100, 30 s = 1001..2000 -> avg 50.5, max 100, 1 % low 1990, 0.1 % low 1999; the 24 fps case: 4 s = 95
    // points (1..95), 30 s = 720 points (1..720) -> 1 % low 713 (rank ceil(712.8)), 0.1 % low '-'
    auto AddMs = [](std::vector<OsdGraphPoint> v, double d) { for (auto& p : v) p.ms += d; return v; };
    const OsdGraphStats sDj = OsdGraphStatsFor(Set(100, 2), AddMs(Set(1000, 4), 1000.0)), st24 = OsdGraphStatsFor(Set(95, 0), Set(720, 0));
    check(s100.n4 == 100 && s100.avgMs == 50.5 && s100.low1Ms == 99.0 && s100.maxMs == 100.0 && std::isnan(s100.low01Ms)
          && s99.avgMs == 50.0 && s99.maxMs == 99.0 && std::isnan(s99.low1Ms) && s1k.n30 == 1000 && s1k.low1Ms == 990.0 && s1k.low01Ms == 999.0
          && std::isnan(s999.low01Ms) && s999.low1Ms == 990.0 && std::isnan(s0.avgMs) && std::isnan(s0.maxMs)
          && sDj.n4 == 100 && sDj.n30 == 1000 && sDj.avgMs == 50.5 && sDj.maxMs == 100.0 && sDj.low1Ms == 1990.0 && sDj.low01Ms == 1999.0
          && st24.avgMs == 48.0 && st24.maxMs == 95.0 && st24.low1Ms == 713.0 && std::isnan(st24.low01Ms)
          && OsdGraphStatsText(s100) == L"avg 50.50  max 100.00 ms  30 s: 1 % low 99.00  0.1 % low -" && OsdGraphStatsText(s0) == L"avg -  max - ms  30 s: 1 % low -  0.1 % low -"
          && OsdGraphStatsText(sDj) == L"avg 50.50  max 100.00 ms  30 s: 1 % low 1990.00  0.1 % low 1999.00",
          L"P876 / P878 percentiles: avg / max over 4 s, 1 % low and 0.1 % low over 30 s (different sets: a swap fails); 99 samples -> '-'; 24 fps (95 in 4 s, 720 in 30 s) -> 1 % low 713, 0.1 % low '-'; drops ignored",
          OsdGraphStatsText(sDj) + L" | " + OsdGraphStatsText(st24));
    // (12) histogram: 64 px graph -> 32 bins of 1 ms on a 32 ms top; 13.0 on an edge goes up (bin 13), 12.999 -> 12,
    // 32.0 (= top) -> last bin not clipped, 40 -> last bin clipped; 95 x 20.5 -> bin 20; a drop is not counted; sum = N
    std::vector<OsdGraphPoint> ph2;
    for (double v : { 13.0, 12.999, 32.0, 40.0, 0.5 }) { OsdGraphPoint p; p.ms = v; ph2.push_back(p); }
    for (int k = 0; k < 95; ++k) { OsdGraphPoint p; p.ms = 20.5; ph2.push_back(p); }
    { OsdGraphPoint p; p.flags = kOsdFlDropped; ph2.push_back(p); }
    const OsdGraphHist hg = OsdGraphHistogram(ph2, 32.0f, OsdGraphHistBins(64.0f));
    uint32_t hsum = 0; for (uint32_t c : hg.counts) hsum += c;
    check(hg.counts.size() == 32 && hg.n == 100 && hsum == 100 && hg.counts[13] == 1 && hg.counts[12] == 1 && hg.counts[31] == 2 && hg.clipped == 1
          && hg.counts[0] == 1 && hg.counts[20] == 95 && std::fabs(hg.len[20] - 0.974679f) < 1e-5f && std::fabs(hg.len[13] - 0.1f) < 1e-6f
          && std::fabs(hg.len[31] - 0.141421f) < 1e-5f && hg.len[5] == 0.0f && OsdGraphHistBins(95.0f) == 47 && OsdGraphHistBins(500.0f) == 96
          && OsdGraphHistBins(1.0f) == 1 && OsdGraphHistogram(ph2, 0.0f, 32).counts.empty(),
          L"P876 histogram: one bin per 2 px (1..96) on A's scale, edge values go up, top and above in the last bin (above = clipped), bars sqrt(share), sum = N",
          std::format(L"{} bins, n {}, clipped {}", hg.counts.size(), hg.n, hg.clipped));
    // (13) colours: amber over target + max(1 ms, 25 % of a refresh): 240 Hz -> 1.0417, 60 Hz -> 4.1667, 500 Hz / unknown -> 1.
    // Six 1 s columns: (0) 13.889 on its own target after a step (not amber; vs the old 10.417 it would be), step marker;
    // (1) 15.0 late (amber at 240 Hz, not at 60 Hz; purple); (2) a drop while busy (purple, busy, holds 15.0 amber);
    // (3) empty (busy carried); (4) 13.889 normal (busy ends); (5) empty
    auto Pt = [](double t, double ms, double tgt, uint8_t fl) { OsdGraphPoint p; p.t = t; p.ms = ms; p.targetMs = tgt; p.flags = fl; return p; };
    const auto cc6 = OsdGraphColumns({ Pt(0.5, 13.889, 13.889, kOsdFlStep), Pt(1.5, 15.0, 13.889, kOsdFlLate), Pt(2.5, NAN, 13.889, kOsdFlDropped | kOsdFlBusy),
                                       Pt(4.5, 13.889, 13.889, 0) }, 6.0, 6);
    const auto y240 = OsdGraphStyles(cc6, 240.0), y60 = OsdGraphStyles(cc6, 60.0);
    // P878: purple = dropped only (the late frame in column 1 is amber, not purple). Mixed targets inside ONE column (a FG
    // step within it): col 0 = 13.0 on 10.417 then 13.889 on 13.889 -> excess 2.583 (amber at 240 Hz); col 1 = 13.889 on
    // 13.889 then 10.5 on 10.417 -> excess 0.083, not amber (column max - column target would wrongly say 3.472)
    const auto ccM = OsdGraphColumns({ Pt(0.2, 13.0, 10.417, 0), Pt(0.6, 13.889, 13.889, kOsdFlStep), Pt(1.2, 13.889, 13.889, 0),
                                       Pt(1.6, 10.5, 10.417, kOsdFlStep) }, 2.0, 2);
    const auto yM = OsdGraphStyles(ccM, 240.0);
    const bool mixOk = ccM.size() == 2 && ccM[0].count == 2 && ccM[1].count == 2 && std::fabs(ccM[0].excessMs - 2.583f) < 1e-3f
        && std::fabs(ccM[1].excessMs - 0.083f) < 1e-3f && yM[0].amber && !yM[1].amber && yM[0].step && yM[1].step && !yM[0].purple && !yM[1].purple;
    const bool colOk = mixOk && !y240[0].amber && y240[0].step && !y240[0].purple && !y240[0].busy && y240[1].amber && !y240[1].purple && !y240[1].step
        && y240[2].purple && y240[2].busy && y240[2].amber && y240[3].busy && !y240[3].purple && !y240[4].busy && !y240[4].amber && !y240[5].busy
        && !y60[1].amber && !y60[1].purple && y60[2].purple && OsdGraphSampleAmber(13.889, 10.417, 240.0) && !OsdGraphSampleAmber(13.889, 13.889, 240.0)
        && std::fabs(OsdGraphAmberOverMs(240.0) - 1.041667) < 1e-5 && std::fabs(OsdGraphAmberOverMs(60.0) - 4.166667) < 1e-5
        && OsdGraphAmberOverMs(500.0) == 1.0 && OsdGraphAmberOverMs(0.0) == 1.0 && !OsdGraphSampleAmber(11.0, 10.0, 0.0) && OsdGraphSampleAmber(11.01, 10.0, 0.0)
        && !OsdGraphSampleAmber(NAN, 13.889, 240.0);
    check(colOk, L"P876 / P878 colours: amber only over the sample's own target + max(1 ms, 25 % refresh) (strict), also with two targets in one column; purple for dropped only (late = amber); step marker, busy band carried over empty columns",
          std::format(L"amber {} {} {} {} {} {}, mixed excess {:.4f} / {:.4f}", int(y240[0].amber), int(y240[1].amber), int(y240[2].amber), int(y240[3].amber), int(y240[4].amber), int(y240[5].amber),
                      ccM.empty() ? 0.0f : ccM[0].excessMs, ccM.size() < 2 ? 0.0f : ccM[1].excessMs));
    // (14) labels: axis "34.7" / "13.9" / "0" at the 2.5x default; clipped stall: "111" / "13.9" / "0" / "208"; one decimal
    // below 100 ms, whole ms from 100; ASCII only, within the 64 glyph slots; the time-source word per renderer
    const auto lb = OsdGraphAxisLabels(se), lc = OsdGraphAxisLabels(sc);
    size_t lcN = 0; bool ascii = true; for (const auto& s : lc) { lcN += s.size(); for (wchar_t ch : s) ascii = ascii && ch < 128; }
    for (wchar_t ch : OsdGraphStatsText(s100)) ascii = ascii && ch < 128;
    check(lb == std::vector<std::wstring>{ L"34.7", L"13.9", L"0" } && lc == std::vector<std::wstring>{ L"111", L"13.9", L"0", L"208" } && lcN <= 64 && ascii
          && OsdGraphAxisLabel(99.94) == L"99.9" && OsdGraphAxisLabel(99.96) == L"100" && OsdGraphAxisLabel(0.0) == L"0"
          && std::wstring(OsdGraphTimeWord(OsdGraphTimeFor(true))) == L"presented" && std::wstring(OsdGraphTimeWord(OsdGraphTimeFor(false))) == L"handed to the renderer"
          && OsdGraphTimeFor(true) == OsdGraphTime::Presented && OsdGraphTimeFor(false) == OsdGraphTime::Handed,
          L"P876 labels: axis top / target / 0 (+ clipped value), one decimal below 100 ms, ASCII within 64 slots; 'presented' with MPC Video Renderer, else 'handed to the renderer'",
          lc[0] + L" " + lc[3]);
    }
}
