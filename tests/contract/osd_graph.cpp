// Module "osd_graph": contract check of the on-screen status box's graph data model, layout and the drawing of its
// graph drawing (logic/status/osd_graph.h, the graph parts of osd_text.h). Pure code: no filter, no GPU.
// Split out of tests/contract/osd.cpp at the module boundary (OSD-M3); each row keeps its label.
#include "logic_test.h"
#include "../../logic/status/osd_text.h"
#include "../../logic/status/osd_paint.h"   // the graph drawing; + osd_graph.h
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
    {   // P875 rows: the graph data model part 1 (osd_graph.h). QPC 1e7 / s; window [now - 4 s, now]; times in s.
    const double F = 1e7; const int64_t B = 1000000000;
    auto Q = [&](double t) { return B + int64_t(std::llround(t * F)); };
    auto Fr = [&](double t, uint32_t tgtUs, uint8_t fl = 0) { OsdFrameSample s; s.qpc = Q(t); s.targetUs = tgtUs; s.flags = fl; return s; };
    // (5) ring wrap: 20000 writes into 8192 slots -> the newest 8191 in order with every field; base index cut; small ring edges
    static OsdFrameRing<8192> rg;
    for (uint32_t i = 0; i < 20000; ++i) { OsdFrameSample s; s.qpc = i; s.targetUs = i % 1000; s.kind = uint8_t(i % 3); s.flags = uint8_t(i % 16);
        s.presentQpc = int64_t(i) + 7; rg.Push(s); }
    const auto sn = rg.Snapshot();
    bool ringOk = sn.size() == 8191;
    for (size_t i = 0; ringOk && i < sn.size(); ++i) { const uint32_t v = uint32_t(20000 - 8191 + i);
        ringOk = sn[i].qpc == v && sn[i].targetUs == v % 1000 && sn[i].kind == v % 3 && sn[i].flags == v % 16
            && sn[i].presentQpc == int64_t(v) + 7; }
    OsdFrameRing<16> r16; for (int i = 0; i < 15; ++i) r16.Push(Fr(i, 1));
    const size_t n15 = r16.Snapshot().size(); const int64_t f15 = r16.Snapshot()[0].qpc;
    r16.Push(Fr(15, 1));
    check(ringOk && rg.Snapshot(19990).size() == 10 && rg.Snapshot(19990)[0].qpc == 19990 && rg.Snapshot(25000).empty()
          && n15 == 15 && f15 == Q(0) && r16.Snapshot().size() == 15 && r16.Snapshot()[0].qpc == Q(1),
          L"P875 ring wrap: 20000 writes in 8192 slots -> newest 8191 in order, all fields; base cut; 16-slot ring keeps 15 at the boundary",
          std::format(L"{} entries", sn.size()));
    // (6) empty / one frame / drops: no points; a drop is a mark that never breaks the delivered chain (interval 13.9 ms across it, not 5 ms)
    const auto p1 = OsdGraphPoints({ Fr(3.0, 13889) }, Q(4.0), F, 4.0);
    const auto pd = OsdGraphPoints({ Fr(3.0, 13889), Fr(3.005, 13889, kOsdFlDropped), Fr(3.0 + 0.013889, 13889) }, Q(4.0), F, 4.0);
    check(p1.empty() && pd.size() == 2 && std::isnan(pd[0].ms) && (pd[0].flags & kOsdFlDropped) && std::fabs(pd[1].ms - 13.889) < 1e-3
          && OsdGraphPoints({}, Q(4.0), F, 4.0).empty() && OsdGraphPoints({}, Q(4.0), 0.0, 4.0).empty(),
          L"P875 empty / one frame / drops: no points; a drop is a mark and never breaks the interval chain", std::format(L"{} points with a drop", pd.size()));
    {   // G1 (graph redesign data model): per-second buckets for the 90 s line + per-frame pacing stats (5 s), known answers.
        const double F7 = 1e7; const int64_t qe = 10000000000000LL;
        const double T = 1001.0 / 24000.0;   // 23.976 source frame, s
        wchar_t gb[512];
        auto feedAll = [&](OsdGraphLive<>& L, const std::vector<OsdFrameSample>& v) { for (const auto& s : v) L.Feed(s, F7, true); };
        // 23.976 x3 FG for `secs` s; source frames in `miss` are not delivered (the first one fed once as a drop marker)
        auto fg3 = [&](double secs, std::vector<int> miss) { std::vector<OsdFrameSample> v; bool dropFed = false;
            for (int j = 0; j * T / 3.0 <= secs; ++j) {
                const int r = j / 3; OsdFrameSample s; s.qpc = qe + std::llround(j * T / 3.0 * F7); s.targetUs = 13903u;
                s.kind = j % 3 == 0 ? kOsdFrReal : kOsdFrGen;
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
        for (int k = 0; k < 10; ++k) { OsdFrameSample s; s.qpc = va.back().qpc + (k + 1) * 139028LL; s.targetUs = 13903u; la->Feed(s, F7, true); }
        const OsdPaceStats pf = la->Pace(va.back().qpc + 10 * 139028LL, F7);
        OsdFrameSample off; off.qpc = va.back().qpc + 11 * 139028LL; lb->Feed(off, F7, false);
        off.qpc += 139028LL; lb->Feed(off, F7, true); const size_t afterEdge = lb->Seconds().size();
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
            const bool ok = s1.topFps == 72.0 && s1.t3.size() == 2 && s1.t3[0].v == 72.0f && s1.t3[0].x == 0.0f && s1.t3[1].v == 24.0f
                            && s1.t3[1].x == 1.0f && s1.red == 1 && s1.geom.scale[0] == 72.0f && s1.geom.scale[1] == 0.0f && s1.geom.scale[2] == 2.0f
                            && s1.geom.scale[3] == 1.0f && s1.geom.style[3] == 1.0f
                            && s0.geom.scale[0] == 1.0f && s0.geom.scale[3] == 1.0f && s0.red == 1;
            swprintf(gb, 512, L"top %.0f, c0 %.3f / %.3f, red %u, scale %.0f %.0f %.0f %.0f, style.w %.0f; stall-only top %.0f", s1.topFps, s1.t3[0].v, s1.t3[1].v,
                     s1.red, s1.geom.scale[0], s1.geom.scale[1], s1.geom.scale[2], s1.geom.scale[3], s1.geom.style[3], s0.geom.scale[0]);
            check(ok, L"G3 (n) OsdGraphBuildSec: 72.3 clamps to the top 72, red flag per second, scale { top, 0, n, on }, mode 1", gb);
            // G3 (o): the drawing (OsdGraphDrawSec): 90 seconds at 36 of top 72, red at second 45; A 900 x 102.5 -> 10 px per
            // second, y(36) = 51.25 (1080: line 1.5 px). Green between seconds 10 / 11 (x 110) = Line ink; red tick at x 455 (y 20) =
            // Mark ink; a far pixel unchanged; 3 seconds -> the newest at x 895 (fills from the right)
            std::vector<OsdGraphDot> tq(90, OsdGraphDot{}); for (auto& e : tq) e.v = 36.0f; tq[45].x = 1.0f;
            OsdGraphGeom gq = OsdGraphGeomFor(ra, 72.0f, 0.0f, 90, 1080); gq.style[3] = 1.0f;
            auto px = [&](const OsdGraphGeom& g, const std::vector<OsdGraphDot>& t, float x, float y, int ch) { float c[3] = { 0.2f, 0.2f, 0.2f }; OsdGraphDraw(g, t, kOsdPalette, x, y, c); return c[ch]; };
            const float gG = px(gq, tq, 110.0f, 51.25f, 1), gR = px(gq, tq, 455.0f, 20.0f, 0), gF = px(gq, tq, 300.0f, 20.0f, 0);
            OsdGraphGeom g3s = gq; g3s.scale[2] = 3.0f;
            const float x3 = OsdGraphSecX(g3s, 2);
            const bool okM = std::fabs(gG - kOsdPalette[int(OsdCol::Line)][1]) < 1e-6f && std::fabs(gR - kOsdPalette[int(OsdCol::Mark)][0]) < 1e-6f
                             && gF == 0.2f && x3 == 895.0f;
            swprintf(gb, 512, L"green G %.4f (ink %.4f), red R %.4f (ink %.4f), far %.4f, newest of 3 at x %.2f", gG, kOsdPalette[int(OsdCol::Line)][1],
                     gR, kOsdPalette[int(OsdCol::Mark)][0], gF, x3);
            check(okM, L"G3 (o) 90 s line drawn: green between seconds, red full-height tick, far pixel unchanged, fills from the right", gb);
            // G10 (a): the 0 baseline (scale[1] = 1, OsdGraphBuildSec baseline = true): BuildSec sets only scale[1] (t3 + every other geom
            // field equal); drawn on gq: the baseline row yb = floor(y(0)) + 0.5 at x 300 (no line, no tick) = 85 % Dim when on, 0.2 when
            // off; rows yb -/+ tw untouched either way; the green line pixel (110, 51.25) and the red tick on the baseline row (455, yb)
            // equal with the flag on and off (masked by the line / tick, drawn under them)
            {
                const OsdGraphBuiltSec sB = OsdGraphBuildSec({ sk(72.3f, 71.928f, false), sk(24.0f, 23.976f, true) }, ra, 1080, true);
                OsdGraphGeom sBg = sB.geom; sBg.scale[1] = 0.0f;
                const bool okB = sB.geom.scale[1] == 1.0f && std::memcmp(&sBg, &s1.geom, sizeof(sBg)) == 0 && sB.t3.size() == s1.t3.size()
                                 && std::memcmp(sB.t3.data(), s1.t3.data(), sB.t3.size() * sizeof(OsdGraphDot)) == 0;
                OsdGraphGeom gb1 = gq; gb1.scale[1] = 1.0f;
                const float tw = std::max(1.0f, std::round(gq.style[2])), yb = std::floor(OsdGraphY(gq, 0.0f)) + 0.5f;
                const float wantB = 0.2f + (kOsdPalette[int(OsdCol::Dim)][0] - 0.2f) * 0.85f;
                const float bOn = px(gb1, tq, 300.0f, yb, 0), bOff = px(gq, tq, 300.0f, yb, 0), uOn = px(gb1, tq, 300.0f, yb - tw, 0), dOn = px(gb1, tq, 300.0f, yb + tw, 0);
                const float lOn = px(gb1, tq, 110.0f, 51.25f, 1), lOff = px(gq, tq, 110.0f, 51.25f, 1), rOn = px(gb1, tq, 455.0f, yb, 0), rOff = px(gq, tq, 455.0f, yb, 0);
                const bool okP = std::fabs(bOn - wantB) < 1e-6f && bOff == 0.2f && uOn == 0.2f && dOn == 0.2f && lOn == lOff && rOn == rOff
                                 && std::fabs(rOn - kOsdPalette[int(OsdCol::Mark)][0]) < 1e-6f && wantB != 0.2f;
                swprintf(gb, 512, L"build scale[1] %.0f, rest equal %d; tw %.0f, yb %.2f: on %.4f (want %.4f), off %.4f, above %.4f, below %.4f, line %.4f / %.4f, tick %.4f / %.4f",
                         sB.geom.scale[1], int(okB), tw, yb, bOn, wantB, bOff, uOn, dOn, lOn, lOff, rOn, rOff);
                check(okB && okP, L"G10 (a) 0 baseline: BuildSec flag sets only scale[1]; drawn it is Dim 85 % on the y(0) row under the line / tick, nothing when off", gb);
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
                                 && bf.t3.front().x == 0.0f && bf.t3.back().x == 900.0f && std::fabs(bf.geom.style[1] - 6.375f) < 1e-5f;
                swprintf(gb, 512, L"n %zu, amber %u, max %.4f ms, top %.4f ms, clamped %u, cut %u, mode %.0f, first x %.3f, last x %.3f, inset %.4f", bf.t3.size(), bf.amber,
                         bf.maxMs, bf.topMs, bf.clamped, bf.cut, bf.geom.style[3], bf.t3.empty() ? -1.0f : bf.t3.front().x, bf.t3.empty() ? -1.0f : bf.t3.back().x, bf.geom.style[1]);
                check(okF, L"G4 (q) OsdGraphBuildFrm: one point per interval in 4 s + the entering one, amber spike, top 5x target, mode 2, headroom inset", gb);
            }
            // G4 (r): the drawing (OsdGraphDrawFrm): 91 points x 0, 10 .. 900 at 10 ms (target 10, top 50), point 45 at 40 ms; A 900 x
            // 102.5, inset 1.25 -> y(10) 81.25, y(40) 21.25, 2x guide y 61.5. Steady line pixel = Line ink, apex (450, 21.25) = Warn ink, far
            // (300, 50) unchanged, 2x guide dash on (x 2) = 85 % Dim, dash off (x 6) unchanged
            {
                std::vector<OsdGraphDot> tf(91, OsdGraphDot{}); for (int k = 0; k < 91; ++k) { tf[size_t(k)].v = 10.0f; tf[size_t(k)].x = 10.0f * float(k); } tf[45].v = 40.0f;
                OsdGraphGeom gf = OsdGraphGeomFor(ra, 50.0f, 10.0f, 91, 1080); gf.style[3] = 2.0f;
                auto pf = [&](float x, float y, int ch) { float c[3] = { 0.2f, 0.2f, 0.2f }; OsdGraphDraw(gf, tf, kOsdPalette, x, y, c); return c[ch]; };
                const float fL = pf(105.0f, 81.25f, 1), fA = pf(450.0f, 21.25f, 0), fF = pf(300.0f, 50.0f, 0), fD = pf(2.0f, 61.5f, 0), fO = pf(6.0f, 61.5f, 0);
                const float wantD = 0.2f + (kOsdPalette[int(OsdCol::Dim)][0] - 0.2f) * 0.85f;
                const bool okR = std::fabs(fL - kOsdPalette[int(OsdCol::Line)][1]) < 1e-6f && std::fabs(fA - kOsdPalette[int(OsdCol::Warn)][0]) < 1e-6f
                                 && fF == 0.2f && std::fabs(fD - wantD) < 1e-6f && fO == 0.2f;
                swprintf(gb, 512, L"line G %.4f (ink %.4f), apex R %.4f (Warn %.4f), far %.4f, guide on %.4f (want %.4f), off %.4f", fL, kOsdPalette[int(OsdCol::Line)][1],
                         fA, kOsdPalette[int(OsdCol::Warn)][0], fF, fD, wantD, fO);
                check(okR, L"G4 (r) per-frame line drawn: green line, amber spike apex, far pixel unchanged, dashed 2x guide on / off", gb);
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
                    OsdFrameSample s; s.qpc = qe + std::llround(k * F7 / 72.0); s.targetUs = 13889u; s.kind = kOsdFrReal; lv->Feed(s, F7, true);
                }
                float adv[kOsdAtlasGlyphs][2] = {};
                for (auto& a : adv) { a[0] = 0.0f; a[1] = 12.0f; }
                const int64_t n0 = qe + std::llround(5.5 * F7);
                const auto snap = lv->ring.Snapshot(lv->base.load());
                const OsdPaceStats pd = OsdPaceStatsFor(snap, n0, F7);   // OSD-M5: the box as wide as this stats line
                const OsdLayout ls = OsdLayoutFor({ L"head", L"row" }, adv, 48.0f, 1920, 1080, false, OsdGraphStackH(1080), OsdStatsMinW(pd, adv, 48.0f, 1920, 1080), true);
                OsdStackSnap c;
                auto bytes = [](const std::vector<OsdGraphDot>& v) { return std::string(reinterpret_cast<const char*>(v.data()), v.size() * sizeof(OsdGraphDot)); };
                OsdStackSnapFor(c, *lv, n0, F7, ls.graphA, ls.stackBot, 1080);
                const std::string b1 = bytes(c.t3); const unsigned k1 = c.builds;
                const OsdPaceStats p1 = c.pace;
                const OsdGraphBuiltFrm fd = OsdGraphBuildFrm(snap, n0, F7, ls.graphA, 1080);
                const OsdGraphBuiltSec sd = OsdGraphBuildSec(lv->Seconds(), ls.stackBot, 1080, true);   // G10: the stack's baseline
                std::vector<OsdGraphDot> td = fd.t3; td.insert(td.end(), sd.t3.begin(), sd.t3.end());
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
            // G9 (a): after a Reset (seek / resume / new file) the stacked box keeps its stats line + axis labels: the stack cache
            // built before the Reset rebuilds on the new key; 0 frames -> 4 runs (stats, -4 s row, 0 fps, -90 s row); 0.5 s of frames
            // (no 1 s bucket closed) -> 6 (+ the two ms labels); the first bucket closed -> 7. G9 (b): the width latch AND the stack
            // cache together (as the painter's): a long line then a short one keep the long box width; after the Reset the
            // natural short width again, runs present. Every run's right > x.
            {
                const double F7 = 1e7; const int64_t qe = 10000000000000LL;
                auto lv = std::make_unique<OsdGraphLive<>>();
                auto feed = [&](int k0, int k1) {
                    for (int k = k0; k <= k1; ++k) { OsdFrameSample s; s.qpc = qe + std::llround(k * F7 / 72.0); s.targetUs = 13889u; s.kind = k % 3 == 0 ? kOsdFrReal : kOsdFrGen; lv->Feed(s, F7, true); }
                };
                feed(0, 6 * 72);
                float adv[kOsdAtlasGlyphs][2] = {};
                for (auto& a : adv) { a[0] = 0.0f; a[1] = 12.0f; }
                const std::vector<std::wstring> sh = { L"head", L"row" }, lg = { L"head", std::wstring(250, L'x') };   // 1485 px: wider than the stacked box's own minimum (907.63 px)
                OsdStackSnap st; OsdWidthLatch wl; OsdLayout cb; const OsdStackSnap* on = nullptr;
                auto draw = [&](const std::vector<std::wstring>& ln, double tS, OsdWidthLatch* la, unsigned ow = 1920u) {   // returns the run count (-1 = an empty one)
                    cb = OsdStackedLayout(ln, adv, 48.0f, ow, 1080u, false, *lv, qe + std::llround(tS * F7), F7, la, st, on);
                    for (const auto& r : cb.runs) if (!(r.right > r.x)) return -1;
                    return int(cb.runs.size());
                };
                auto bw = [&]() { return cb.box[2] - cb.box[0]; };
                const int r0 = draw(lg, 6.2, &wl); const float wL = bw();
                const int r1 = draw(sh, 6.4, &wl); const float wK = bw();
                const int rN = draw(sh, 6.4, nullptr); const float wN = bw();
                lv->Reset();
                const int a0 = draw(sh, 6.5, &wl); const float wR = bw(); const float statsY = cb.runs[0].y;
                const OsdLayout nR = OsdLayoutFor(sh, adv, 48.0f, 1920, 1080, false, OsdGraphStackH(1080), OsdStatsMinW(st.pace, adv, 48.0f, 1920, 1080), true);
                feed(476, 511);
                const int a1 = draw(sh, 7.12, &wl);
                feed(512, 560);
                const int a2 = draw(sh, 7.80, &wl); const float w2 = bw();
                const bool okA = a0 == 4 && a1 == 6 && a2 == 7 && statsY > cb.box[1];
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
                                 && h0 == 7 && h1 == 7 && h2 == 7 && h3 == 7 && wH > w2 && wHk == wH && wHn < wH && n6 == 7 && cb.box[0] >= 0.0f && cb.box[2] <= 600.0f;
                wchar_t gb[300]; swprintf(gb, 300, L"runs before %d %d %d; after Reset 0 frames %d, 0.5 s %d, first bucket %d; widths long %.2f kept %.2f natural %.2f after Reset %.2f; "
                                          L"numbers: before %.2f hitch %.2f later kept %.2f natural %.2f; 600 px runs %d box right %.1f; builds %u",
                                          r0, r1, rN, a0, a1, a2, wL, wK, wN, wR, w2, wH, wHk, wHn, n6, cb.box[2], st.builds);
                check(okA, L"G9 (a) after a Reset the stacked box keeps its stats line and axis labels: 4 runs with no frames, 6 before the first 1 s bucket closes, 7 after", gb);
                check(okB, L"G9 (b) width latch + stack cache together: a shorter line or narrower stats numbers keep the wide box, the Reset clears it, at 600 px the box stays inside", gb);
            }
        }
    }
    {   // P903 pause -> resume restarts graph A: 72 fps for 1 s, a 2 s pause, 1 s after (all inside the 4 s window). The deliverer's
        // OsdGraphResetKeys (file, seek gen, Run serial): (a) first call true, same keys false, a Run bump true; (b) reset at the
        // resume: snapshot(base) max interval < 20 ms and the plotted one < 30 ms; (c) sensitivity:
        // no reset -> the 2 s interval is in the snapshot (>= 1900 ms) and plotted at the top (5 x the target)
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
            lr->Feed(s, F7, true); ln->Feed(s, F7, true);
        }
        const int64_t nowQ = qe + std::llround(4.0 * F7);
        auto maxGap = [&](const OsdGraphLive<>& L) { double m = 0; const auto sn = L.ring.Snapshot(L.base.load());
            for (size_t i = 1; i < sn.size(); ++i) m = std::max(m, double(sn[i].qpc - sn[i - 1].qpc) * 1000.0 / F7); return m; };
        const float rect[4] = { 100.0f, 100.0f, 816.0f, 200.0f };
        auto maxPlot = [&](const OsdGraphLive<>& L) { float m = 0; for (const auto& d : OsdGraphBuildFrm(L.ring.Snapshot(L.base.load()), nowQ, F7, rect, 1080u).t3) m = std::max(m, d.v); return m; };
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
            if (!OsdGraphResetKeys::BeforeResume(s.qpc, rq)) lg->Feed(s, F7, true); else ++skipped;
            lh->Feed(s, F7, true);
        }
        const double gG = maxGap(*lg), gH = maxGap(*lh); const float pG = maxPlot(*lg), pH = maxPlot(*lh);
        const bool heldOk = skipped == 1 && gG < 20.0 && pG < 30.0f && pG > 0.0f && gH >= 1900.0 && pH > 60.0f;
        check(keysOk && gR < 20.0 && pR < 30.0f && pR > 0.0f && gN >= 1900.0 && pN > 60.0f && heldOk,
              L"P903 pause reset: the deliverer's reset keys (file, seek, Run serial) restart graph A at a resume, so the pause is never plotted as one huge interval; without the reset it would be",
              std::format(L"keys {}{}{}{}; reset: snapshot max {:.1f} ms, plotted max {:.1f} ms; no reset: snapshot max {:.1f} ms, plotted max {:.1f} ms; held frame: skipped {}, guard {:.1f} / {:.1f} ms, reset only {:.1f} / {:.1f} ms",
                          k1 ? 1 : 0, k2 ? 1 : 0, k3 ? 1 : 0, k4 ? 1 : 0, gR, pR, gN, pN, skipped, gG, pG, gH, pH));
    }
    // (8) time source: handed (q0) every 13.889 ms, presented (q1) after a varying present time (2 / 5 / 2 ms ...):
    // presented intervals follow q1; an entry without a presented time is skipped without breaking the chain
    std::vector<OsdFrameSample> sp;
    for (int k = 0; k < 6; ++k) { OsdFrameSample s = Fr(3.0 + k * 0.013889, 13889); s.presentQpc = k == 3 ? 0 : s.qpc + (k % 2 ? 50000 : 20000); sp.push_back(s); }
    const auto ph = OsdGraphPoints(sp, Q(4.0), F, 4.0), pp = OsdGraphPoints(sp, Q(4.0), F, 4.0, OsdGraphTime::Presented);
    check(ph.size() == 5 && std::fabs(ph[2].ms - 13.889) < 1e-3 && pp.size() == 4 && std::fabs(pp[0].ms - 16.889) < 1e-3
          && std::fabs(pp[1].ms - 10.889) < 1e-3 && std::fabs(pp[2].ms - 2 * 13.889) < 1e-3,
          L"P875 time source: handed (q0) vs presented (q1) intervals; a frame without a presented time is skipped, chain kept",
          std::format(L"handed {} presented {} pts", ph.size(), pp.size()));
    // (14) the value axis: one decimal below 100 ms, whole ms from 100
    check(OsdGraphAxisLabel(34.7225) == L"34.7" && OsdGraphAxisLabel(99.94) == L"99.9" && OsdGraphAxisLabel(99.96) == L"100" && OsdGraphAxisLabel(208.3) == L"208" && OsdGraphAxisLabel(0.0) == L"0",
          L"P876 axis label: one decimal below 100 ms, whole ms from 100", L"");
    }
}
