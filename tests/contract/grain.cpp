// Module "grain": contract checks of grain removal's pure parts: logic/picture/grain.h (the strength rule) and the grain meter's
// (logic/picture/grain_meter.h, grain_tiles.h; engines/grain/worker.h, feed.h): the SD path, moved whole from auto_test (GRAIN-S2); the tile path's
// layout, schedule, shot clock and cut dedupe (R-c05g1); the feed's clock against an engine of the test's own. Synthetic data only; no GPU. The worker arms on
// reference frames run only when PUSHMPC_TEST_GRAIN_TILES / PUSHMPC_TEST_GRAIN_BASE name them (else counted as skipped, logic_test::Skip).
#include "../../logic/picture/grain_meter.h"
#if defined(_FORMAT_) || defined(_GLIBCXX_FORMAT) || defined(_LIBCPP_FORMAT) || defined(_THREAD_) || defined(_GLIBCXX_THREAD) || defined(_LIBCPP_THREAD)
#error "the meter's maths brought <format> or a thread with it: older Linux and Mac libraries lack the one, and the maths is for any thread"
#endif
#include "logic_test.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstring>
#include <thread>
#include <memory>
#include <fstream>
#include <map>
#include <cstdlib>
#include <cmath>
#include <chrono>
#include <format>
#include <mutex>
#include <random>
#include <string>
#include <vector>
#include "../../logic/picture/grain_plan.h"
#include "../../engine/include/pushmpc/pushcore_abi.h"
#include "../../engines/grain/feed.h"

static std::string narrow(const std::wstring& w) { std::string s; for (wchar_t c : w) s += c < 128 ? char(c) : '?'; return s; }

LOGIC_MODULE(grain) {
    {   // what begins a scene: a cut counts once, a fast camera is one run. The numbers of the first two are a western's (1515 s, its pictures 485, 514, 548, 551, 554, 558), the others are drawn
        struct Centre { unsigned active, before, after; bool begins; };
        constexpr unsigned kAll = 24720, kOver = 7500, kUnder = 7400;   // the limit lies at 7416
        const std::vector<std::vector<Centre>> runs = {
            { { kAll, 20335, 3485, true }, { kAll, 16003, 213, true } }, { { 24733, 9688, 9257, false }, { kAll, 7427, 9102, false }, { kAll, 11225, 7679, false }, { 24725, 19776, 0, true } },
            { { kAll, kAll, kOver, false }, { kAll, kUnder, 0, true }, { kAll, 0, 0, false } },      // a cut into a run whose end no picture sees from its own side
            { { kAll, 0, kOver, false }, { kAll, kUnder, 0, false } }, { { kAll, kAll, kAll, false }, { 0, 0, 0, true }, { 0, 0, 0, false } } };
        for (const auto& run : runs) { bool open = false; for (const Centre& c : run)
            CHECK_MSG(pm::grain::CutBegins(c.active, c.before, c.after, open) == c.begins, "a scene begins at %u of %u / %u: want %d", c.before, c.active, c.after, int(c.begins)); }
    }
    {   // the plan (logic/picture/grain_plan.h): what runs for a picture size, in which order, over how many pixels; read step by step as an engine runs it
        namespace gr = pm::grain; using gr::Do; using gr::How; using gr::Shader;
        struct Size { uint32_t w, h; bool aligned; int passes, shared; };   // shared: the searches dealt out to 16 threads a tile (the sizes where a level has few tiles)
        // aligned: 22 for the seeds (3 tiles, 2 times 8; none for a small picture), 12 a pyramid (3), and per neighbour 4 levels (4 + 3 x 14), 9 to refine, 1 flow, 1 warp; 2 count the cut, 4 merge
        for (const Size& z : {Size{3840, 2160, true, 22 + 3 * 12 + 2 * (46 + 9 + 2) + 2 + 4, 6}, Size{1920, 1080, true, 178, 12}, Size{2048, 858, true, 178, 12}, Size{720, 480, true, 178 - 22, 18}, Size{720, 576, true, 178 - 22, 18}, Size{720, 358, true, 178 - 22, 18}, Size{960, 400, false, 2 + 2 + 4, 0}}) {
            const gr::Plan p = gr::MakePlan(z.w, z.h, gr::kP010); int passes = 0, shared = 0; std::string wrong;
            auto bad = [&](size_t k, const char* why) { if (wrong.empty()) wrong = "step " + std::to_string(k) + ": " + why; };
            auto replay = [&](const std::vector<gr::Step>& steps, size_t n) { std::vector<bool> has; for (size_t i = 0; i < p.res.size(); ++i) has.push_back(i < gr::kShown || (i >= gr::kOwn && p.res[i].life != gr::Life::Centre));
                for (size_t k = 0; k < n; ++k) { const gr::Step& s = steps[k]; bool slot[2][8] = {}; if (s.what == Do::Run && (s.consts >= p.consts.size() || !s.groups[0] || !s.groups[1])) bad(k, "no constants or no groups");
                    for (const gr::Use& u : s.uses) { const bool t = u.how == How::Texture; const gr::Resource& r = p.res.at(u.id);
                        if (s.what == Do::Run && (u.slot >= 8 || std::exchange(slot[t][u.slot], true))) bad(k, "a register twice, or none of ours");
                        if (u.how != How::Write && !has[u.id]) bad(k, "reads what nothing has written");
                        if (t) for (const gr::Use& o : s.uses) if (o.how != How::Texture && o.id == u.id) bad(k, "reads a picture it writes"); }
                    for (const gr::Use& u : s.uses) if (u.how == How::Write || u.how == How::Both) { const gr::Resource& r = p.res.at(u.id); has[u.id] = true;
                        if (u.id < gr::kShown || r.life == gr::Life::Fixed) bad(k, "writes a raw picture or a table");
                        if (s.what == Do::Run && r.form != gr::Form::Data && (s.groups[0] != (r.w + 7) / 8 || s.groups[1] != (r.h + 7) / 8)) bad(k, "its groups do not cover its picture"); } } };
            replay(p.watch, p.watch.size()); replay(p.steps, p.quiet); replay(p.steps, p.steps.size());
            CHECK_MSG(wrong.empty(), "%u x %u: %s", z.w, z.h, wrong.c_str());
            for (const gr::Step& s : p.steps) { passes += s.what == Do::Run; shared += s.what == Do::Run && s.shader == Shader::GaPickP_PK_L16; }
            CHECK_MSG(p.aligned == z.aligned && passes == z.passes && shared == z.shared, "%u x %u: aligned %d, %d passes, %d shared searches", z.w, z.h, int(p.aligned), passes, shared);
            // the shown picture: with every level 0 the centre's copy is all that is written to it; a centre that is not shown leaves it alone; the cut is counted in each case
            auto shown = [&](const std::vector<gr::Step>& steps, size_t n, Do what) { int c = 0; for (size_t k = 0; k < n; ++k) for (const gr::Use& u : steps[k].uses) c += u.id == gr::kShown && steps[k].what == what; return c; };
            auto counts = [&](const std::vector<gr::Step>& steps, size_t n) { int c = 0; for (size_t k = 0; k < n; ++k) c += steps[k].what == Do::Run && (steps[k].shader == Shader::GmCut || steps[k].shader == Shader::GmEpoch); return c == 2; };
            CHECK(shown(p.steps, p.quiet, Do::Copy) == 1 && shown(p.steps, p.quiet, Do::Run) == 0 && shown(p.steps, p.steps.size(), Do::Run) == 1 && counts(p.steps, p.quiet));
            CHECK(shown(p.watch, p.watch.size(), Do::Copy) == 0 && shown(p.watch, p.watch.size(), Do::Run) == 0 && counts(p.watch, p.watch.size()));
            uint64_t bytes = 0; for (size_t i = gr::kOwn; i < p.res.size(); ++i) { const gr::Resource& r = p.res[i]; bytes += uint64_t(r.w) * r.h * (r.form == gr::Form::Data ? 1 : r.form == gr::Form::R32F ? 4 : r.form == gr::Form::RG32F ? 8 : 16); }
            std::printf("  grain plan %u x %u: %d passes, %zu own pictures and buffers, %.0f MB, %zu sets of constants\n", z.w, z.h, passes, p.res.size() - gr::kOwn, double(bytes) / (1 << 20), p.consts.size());
        }
        const gr::Plan p = gr::MakePlan(2048, 858, gr::kNv12); gr::AlignConsts tile{}; std::memcpy(&tile, p.consts[p.steps[0].consts].data(), sizeof tile);   // the seed's tile is moved inside a smaller picture
        CHECK(tile.W == 512 && tile.H == 512 && tile.OX == 1184 && tile.OY == 346 && tile.store.toCode == 4.0f);
    }
    // the auto_test row form (check(ok, what, detail)) on this harness, so the moved rows stay as they were
    auto check = [&](bool ok, const std::wstring& what, const std::wstring& detail = L"") {
        logic_test::Report(lt_counts_, ok, narrow(what).c_str(), __FILE__, __LINE__, narrow(detail)); };
        // P810g (grain SD path R1, header-only; nothing calls these yet): SD size test, 14-triplet schedule, active rect, pow2 crop,
        // 2x2 label, SD seed (s784.py seed_fix). The tile path's checks above stay as they were.
        {
            namespace gm = pushmpc::grainmeter;
            wprintf(L"\n[P810g: grain meter SD path pieces, not called yet]\n");
            check(gm::IsSd(720, 480) && gm::IsSd(720, 576) && !gm::IsSd(1920, 1080) && !gm::IsSd(3840, 2160) && !gm::IsSd(1280, 720) && !gm::IsSd(768, 576)
                  && !gm::IsSd(960, 540) && !gm::IsSd(1024, 576),
                  L"grain meter SD: 720x480 and 720x576 SD; 1080p, 4K and 768x576 .. 1280x720 stay on the tile path");
            int caught = 0, trip[gm::kSdTriplets] = {}, t = -1; bool order = true, each = true;
            for (uint64_t k = 0; k < 200; ++k) { const int s = gm::SdSlotOf(k, t); if (s >= 0) { ++caught; ++trip[t]; order = order && int(k) == gm::SdCentre(t) - 1 + s; } }
            for (int q = 0; q < gm::kSdTriplets; ++q) each = each && trip[q] == 3;
            check(caught == 42 && each && order && gm::SdSlotOf(2, t) < 0 && t == -1 && gm::SdSlotOf(45, t) < 0 && gm::SdCentre(13) == 43 && gm::SdSlotRow(2, 480) == 960,
                  L"grain meter SD schedule: 14 triplets per shot, frames 3-5 ... 42-44, slots stacked every H rows", std::format(L"{} frames", caught));
            std::vector<uint16_t> pl[3]; std::mt19937 rg(810);
            for (int i = 0; i < 3; ++i) { pl[i].assign(size_t(720) * 480, 64);
                for (int y = 60; y < 420; ++y) for (int x = 0; x < 720; ++x) pl[i][size_t(y) * 720 + x] = uint16_t(200 + rg() % 600); }
            const uint16_t* pp[3] = { pl[0].data(), pl[1].data(), pl[2].data() };
            const gm::Rect r10 = gm::ActiveRect(pp, 3, 720, 480, 720, 10);
            std::vector<uint8_t> p8(size_t(720) * 480); for (size_t i = 0; i < p8.size(); ++i) p8[i] = uint8_t(pl[0][i] >> 2);
            const uint8_t* p8p[1] = { p8.data() }; const gm::Rect r8 = gm::ActiveRect(p8p, 1, 720, 480, 720, 8);
            std::vector<uint16_t> blk(size_t(720) * 480, 70); const uint16_t* bp[1] = { blk.data() }; const gm::Rect rd = gm::ActiveRect(bp, 1, 720, 480, 720, 10);
            check(r10.y0 == 60 && r10.y1 == 420 && r10.x0 == 0 && r10.x1 == 720 && r10.bars && !r10.dark && r8.y0 == 60 && r8.y1 == 420 && r8.x0 == 0 && r8.x1 == 720
                  && rd.dark && rd.y0 == 0 && rd.y1 == 480 && rd.x0 == 0 && rd.x1 == 720,
                  L"grain meter SD active rect: 720x480 with 60-row bars -> rows 60..420 (10 and 8 bit); all black -> full frame, dark",
                  std::format(L"y {}..{} x {}..{}", r10.y0, r10.y1, r10.x0, r10.x1));
            const gm::Crop c480 = gm::Pow2Crop(720, 480), c576 = gm::Pow2Crop(720, 576), c358 = gm::Pow2Crop(720, 358);
            check(c480.w == 512 && c480.h == 256 && c480.x == 104 && c480.y == 112 && c576.w == 512 && c576.h == 512 && c576.y == 32 && c358.w == 512 && c358.h == 256 && c358.y == 51,
                  L"grain meter SD seed crop: centred powers of two, 512x256 at 480 lines, 512x512 at 576, 512x256 at 358");
            check(gm::SdLabel(0, 0, 16, 720, 480) == 0 && gm::SdLabel(704, 0, 16, 720, 480) == 1 && gm::SdLabel(0, 464, 16, 720, 480) == 2 && gm::SdLabel(704, 464, 16, 720, 480) == 3,
                  L"grain meter SD label: the four corners of the active rect in cells 0, 1, 2, 3");
            namespace fe = pushmpc::grainmeter::ref::fe;
            fe::Img A{480, 720, std::vector<float>(size_t(720) * 480)}, Bs = A;
            for (auto& v : A.v) v = float(64 + rg() % 800);
            for (int y = 0; y < 480; ++y) for (int x = 0; x < 720; ++x) Bs.v[size_t(y) * 720 + x] = A.at(std::clamp(y - 8, 0, 479), std::clamp(x + 12, 0, 719));
            const fe::SdSeedOut sh = fe::SdSeed(A, Bs), id = fe::SdSeed(A, A);
            check(sh.s[0] == 8 && sh.s[1] == -12 && !sh.fallback && id.s[0] == 0 && id.s[1] == 0 && !id.fallback,
                  L"grain meter SD seed: a noise pair shifted by (8, -12) -> (8, -12) kept; an identical pair -> (0, 0)",
                  std::format(L"({}, {}) fb {} / ({}, {})", sh.s[0], sh.s[1], int(sh.fallback), id.s[0], id.s[1]));
        }
        // P826g (grain SD path R2): the worker's SD shots (SubmitSd: one unit per triplet = the whole picture, 14 triplets, t = SdCentre, 2x2 labels),
        // early reads after every triplet from the 3rd with the first decided table published, the SD queue limit, a shot change. Synthetic 448x320: every rule
        // is the same as at 720x480 at 2 fifths of the work
        // (waves everywhere, so that the motion is exact, + iid noise sigma 3, integer codes); expected values from frontUnitSd / meter run here by hand (wiring; the offline match is R3's gate).
        {
            namespace gm = pushmpc::grainmeter; namespace fe = pushmpc::grainmeter::ref::fe;
            wprintf(L"\n[P826g: grain meter SD shots on the worker (queue, schedule, publish)]\n");
            auto bitsD = [](double a, double b) { return std::bit_cast<uint64_t>(a) == std::bit_cast<uint64_t>(b); };
            auto sameRes = [&](const gm::ref::Result& a, const gm::ref::Result& b) {
                bool e = a.clip == b.clip && a.gated == b.gated && a.ruleDrops == b.ruleDrops && a.clippedLo == b.clippedLo && a.clippedHi == b.clippedHi;
                for (int m = 0; m < 6; ++m) { const gm::ref::Band& x = a.b[m]; const gm::ref::Band& y = b.b[m];
                    e = e && x.n == y.n && x.nTrip == y.nTrip && x.nTiles5 == y.nTiles5 && x.decidable == y.decidable && bitsD(x.sigma, y.sigma) && bitsD(x.ciLo, y.ciLo)
                          && bitsD(x.ciHi, y.ciHi) && bitsD(x.level, y.level) && bitsD(x.levelOut, y.levelOut) && bitsD(x.nanShare, y.nanShare) && x.state == y.state && x.stateOut == y.stateOut; }
                return e; };
            auto sameList = [&](const std::vector<gm::ref::Block>& a, const std::vector<gm::ref::Block>& b) {
                if (a.size() != b.size()) return false;
                for (size_t i = 0; i < a.size(); ++i) { const gm::ref::Block& x = a[i]; const gm::ref::Block& y = b[i];
                    if (!(bitsD(x.pb, y.pb) && std::bit_cast<uint32_t>(x.fm) == std::bit_cast<uint32_t>(y.fm) && bitsD(x.ge, y.ge) && bitsD(x.lvl, y.lvl) && x.t == y.t && x.j == y.j)) return false; }
                return true; };
            constexpr int W = 448, H = 320, kBar = 40; const int NF = 3 * gm::kSdTriplets;
            std::vector<fe::Img> fr(NF);
            for (int f = 0; f < NF; ++f) { std::mt19937_64 r(826000 + uint64_t(f)); std::normal_distribution<double> nd(0.0, 3.0); fr[f] = fe::Img{H, W, std::vector<float>(size_t(W) * H)};
                for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x)
                    fr[f].v[size_t(y) * W + x] = float(std::clamp(std::rint(400.0 + 2.0 * y / 3.0 + 30.0 * (std::sin(x / 8.0) + std::sin(y / 8.0)) + nd(r)), 0.0, 1023.0)); }
            auto pics = [&](int t) { return std::array<fe::Img, 3>{ fr[3 * t], fr[3 * t + 1], fr[3 * t + 2] }; };
            {   // identity: the SD unit against itself: seeds 0, pb and fm exactly 0; a picture under 208 px: no blocks (no crash)
                std::vector<int64_t> jj, js; const fe::Unit u = fe::frontUnitSd(fr[1], fr[1], fr[1], jj);
                bool id = !u.fb.empty() && jj.size() == u.fb.size() && u.seed[0][0] == 0 && u.seed[0][1] == 0 && u.seed[1][0] == 0 && u.seed[1][1] == 0;
                for (size_t i = 0; id && i < u.fb.size(); ++i) id = u.pb[i] == 0.0 && u.fm[i] == 0.0f && jj[i] >= 0 && jj[i] < 4;
                const fe::Img sm{160, 160, std::vector<float>(size_t(160) * 160, 500.0f)}; const fe::Unit us = fe::frontUnitSd(sm, sm, sm, js);
                check(id && us.fb.empty() && js.empty(), L"grain meter SD unit identity: a picture against itself: seeds 0, pb and fm exactly 0, labels 0..3; 160x160: no blocks",
                      std::format(L"{} flat blocks", u.fb.size()));
            }
            // the expected block lists by hand: frontUnitSd per triplet (all at once), t = SdCentre(t), j = its 2x2 label
            using Pics = std::vector<std::array<fe::Img, 3>>; using Lists = std::vector<std::vector<gm::ref::Block>>;
            auto byHand = [](const Pics& ps) { Lists out(ps.size()); std::vector<std::thread> th;
                for (size_t t = 0; t < ps.size(); ++t) th.emplace_back([&, t] { std::vector<int64_t> jj; const fe::Unit u = fe::frontUnitSd(ps[t][1], ps[t][0], ps[t][2], jj);
                    for (size_t i = 0; i < u.fb.size(); ++i) out[t].push_back({u.pb[i], u.fm[i], u.ge[i], u.lvl[i], int64_t(gm::SdCentre(int(t))), jj[i]}); });
                for (auto& x : th) x.join(); return out; };
            Pics all; for (int t = 0; t < gm::kSdTriplets; ++t) all.push_back(pics(t));
            const Lists hb = byHand(all);
            auto prefix = [&](int k) { std::vector<gm::ref::Block> p; for (int t = 0; t < k; ++t) p.insert(p.end(), hb[t].begin(), hb[t].end()); return p; };
            std::map<int, gm::ref::Result> hand; auto table = [&](int k) -> const gm::ref::Result& { auto it = hand.find(k); return it != hand.end() ? it->second : hand.emplace(k, gm::ref::meter(prefix(k), gm::kKhp, true)).first->second; };   // once per k
            int kd = -1; for (int k = 3; k < gm::kSdTriplets && kd < 0; ++k) if (table(k).clip != "abstain") kd = k;
            double sdD[6] = {}; const bool pubD = kd > 0 && gm::Worker::Publishable(table(kd), sdD);
            const gm::ref::Result& fin = table(gm::kSdTriplets); double sdF[6]; const bool pubF = gm::Worker::Publishable(fin, sdF);
            // (a) + (b): one SD shot, 14 triplets one at a time (1 thread), Levels after each
            std::vector<std::string> la; std::mutex ma; std::vector<std::pair<uint64_t, gm::ref::Result>> resA; std::vector<gm::Worker::EarlyTable> earlyA;
            std::vector<std::pair<uint64_t, std::vector<gm::ref::Block>>> blkA; int accA = 0; bool lvAt[gm::kSdTriplets] = {}; double sdAt[gm::kSdTriplets][6] = {}; bool lvEnd = false; double sdEnd[6] = {};
            {
                gm::Worker w([&](const std::string& l) { std::lock_guard g(ma); la.push_back(l); }, {}, 1); w.KeepBlocks();
                for (int t = 0; t < gm::kSdTriplets; ++t) { accA += w.SubmitSd(1, t, pics(t)); if (t < gm::kSdTriplets - 1) { w.WaitIdleFor(std::chrono::milliseconds(600000)); lvAt[t] = w.Levels(1, sdAt[t]); } }
                w.Drain(); resA = w.Results(); earlyA = w.Early(); blkA = w.ShotBlocks(); lvEnd = w.Levels(1, sdEnd);
            }
            bool tj = blkA.size() == 1; if (tj) for (const auto& b : blkA[0].second) tj = tj && b.j >= 0 && b.j < 4 && (b.t - 4) % 3 == 0 && b.t >= 4 && b.t <= 43;
            const bool aOk = accA == gm::kSdTriplets && resA.size() == 1 && resA[0].first == 1 && sameRes(resA[0].second, fin) && blkA.size() == 1 && sameList(blkA[0].second, prefix(gm::kSdTriplets)) && tj;
            check(aOk, L"P826g grain meter SD shot: 14 triplets accepted, one unit each (t = SdCentre, 2x2 labels); the shot's blocks and final table == frontUnitSd + meter by hand bit for bit",
                  std::format(L"{} of 14 accepted, {} table(s), {} blocks (hand {}), final clip {}", accA, resA.size(), blkA.empty() ? 0 : blkA[0].second.size(), prefix(gm::kSdTriplets).size(),
                              std::wstring(fin.clip.begin(), fin.clip.end())));
            bool eOk = earlyA.size() == size_t(gm::kSdTriplets - 3);
            for (size_t i = 0; eOk && i < earlyA.size(); ++i) eOk = earlyA[i].shot == 1 && earlyA[i].trips == int(i) + 3 && sameRes(earlyA[i].res, table(int(i) + 3));
            bool pOk = true; int fired = 0;
            for (int t = 0; t < gm::kSdTriplets - 1; ++t) { const int k = t + 1; const bool want = kd > 0 && k >= kd && pubD; pOk = pOk && lvAt[t] == want;
                for (int b = 0; b < 6; ++b) pOk = pOk && bitsD(sdAt[t][b], want ? sdD[b] : 0.0); fired += lvAt[t]; }
            bool fOk = lvEnd == pubF; for (int b = 0; b < 6; ++b) fOk = fOk && bitsD(sdEnd[b], sdF[b]);
            check(eOk && pOk && fOk, L"P826g grain meter SD early reads: a table after every triplet 3..13 == meter(prefix) bit for bit; only the first decided one publishes (kept until close); the 14th re-publishes the final",
                  std::format(L"{} early tables, first decided at {} triplet(s) ({}), published before close at {} of 13 reads{}, final published {}", earlyA.size(), kd, pubD ? L"publishable" : L"not publishable",
                              fired, fired ? L"" : L" (VACUOUS: the publish-before-close arm did not fire)", int(lvEnd)));
            for (auto& l : la) if (l.find("early levels (") != std::string::npos || l.find(" measured (") != std::string::npos) printf("  %.300s\n", l.c_str());
            // (c) shot change: SD shot 1 (triplet 0) then shot 2 (triplets 0-2), 4 threads (the SD unit runs alone): tables of 1 and 3 triplets == the prefixes
            {
                std::vector<std::pair<uint64_t, std::vector<gm::ref::Block>>> blkC; std::vector<std::pair<uint64_t, gm::ref::Result>> resC; int accC = 0;
                { gm::Worker w([](const std::string&) {}, {}, 4); w.KeepBlocks();
                  accC += w.SubmitSd(1, 0, pics(0)); for (int t = 0; t < 3; ++t) accC += w.SubmitSd(2, t, pics(t));
                  w.Drain(); blkC = w.ShotBlocks(); resC = w.Results(); }
                const bool cOk = accC == 4 && blkC.size() == 2 && blkC[0].first == 1 && blkC[1].first == 2 && sameList(blkC[0].second, prefix(1)) && sameList(blkC[1].second, prefix(3))
                                 && resC.size() == 2 && sameRes(resC[0].second, table(1)) && sameRes(resC[1].second, table(3));
                check(cOk, L"P826g grain meter SD shot change (4 threads): shot 1 (triplet 0) and shot 2 (triplets 0-2) blocks and tables == the prefixes bit for bit",
                      std::format(L"{} of 4 accepted, {} shot(s), {} table(s)", accC, blkC.size(), resC.size()));
            }
            // (d) the SD queue limit: the worker held on a latch, 15 SD submits (160x160, no blocks): 14 taken, the 15th refused; a tile Submit then refused too
            {
                std::atomic<bool> go{false}; int accD = 0, refD = 0, refAt = -1; bool tileRef = false;
                { gm::Worker w([](const std::string&) {}, [&] { go.wait(false); }, 1);
                  const fe::Img sm{160, 160, std::vector<float>(size_t(160) * 160, 500.0f)};
                  for (int i = 0; i < 15; ++i) { if (w.SubmitSd(1, i % gm::kSdTriplets, {sm, sm, sm})) ++accD; else { ++refD; refAt = i; } }
                  std::vector<uint8_t> st(size_t(2048) * 2 * 6144); tileRef = !w.Submit(2, 0, st.data(), 4096, gm::Sample::U16Codes, nullptr);
                  go.store(true); go.notify_all(); w.Drain(); }
                check(accD == 14 && refD == 1 && refAt == 14 && tileRef, L"P826g grain meter SD queue: 14 SD triplets wait, the 15th is refused (false); a tile Submit behind them is refused too",
                      std::format(L"{} taken, {} refused (at {}), tile refused {}", accD, refD, refAt + 1, int(tileRef)));
            }
            // (f) a cut while the shot before it still waits: the new shot takes the places. The worker is held on a latch; shot 1 fills every place (one raw buffer, then
            // pictures without blocks), Only(2), then shot 2's triplets 0-2. Without it they were refused, thrown away 2 s later, and the scene kept its grain.
            {
                std::atomic<bool> go{false}; std::atomic<int> rel{0}; int old = 0, taken = 0, relAt = 0; bool lv = false, idle = false, said = false, mute = false; double sd[6] = {}, want[6] = {};
                std::vector<std::pair<uint64_t, std::vector<gm::ref::Block>>> blk; std::vector<std::pair<uint64_t, gm::ref::Result>> res;
                const gm::ref::Result& ref = table(3); const bool pub = gm::Worker::Publishable(ref, want);
                { gm::Worker w([](const std::string&) {}, [&] { go.wait(false); }, 1); w.KeepBlocks();
                  const fe::Img sm{160, 160, std::vector<float>(size_t(160) * 160, 500.0f)}; const std::vector<uint8_t> raw1(size_t(160) * 2 * 3 * 160);
                  old += w.SubmitSdRaw(1, 0, raw1.data(), 320, gm::Sample::P010, 160, 160, &rel);
                  for (int t = 1; t < gm::kSdTriplets; ++t) old += w.SubmitSd(1, t, {sm, sm, sm});
                  w.Only(2); relAt = rel.load();
                  for (int t = 0; t < 3; ++t) taken += w.SubmitSd(2, t, pics(t));
                  go.store(true); go.notify_all(); idle = w.WaitIdleFor(std::chrono::milliseconds(600000)); lv = w.Levels(2, sd); w.Drain(); blk = w.ShotBlocks(); res = w.Results(); said = w.Answered(2) && !w.Answered(1);
                  w.Only(3); w.SubmitSd(3, 0, {sm, sm, sm}); w.Drain(); mute = !w.Answered(3); }   // a shot without a flat block: its table abstains
                bool lvOk = lv == pub; for (int b = 0; b < 6; ++b) lvOk = lvOk && bitsD(sd[b], want[b]);
                check(old == gm::kSdTriplets && taken == 3 && relAt == 1 && idle && pub && said && mute && lvOk && blk.size() == 1 && blk[0].first == 2 && sameList(blk[0].second, prefix(3)) && res.size() == 1 && sameRes(res[0].second, ref),
                      L"grain meter at a cut: a new shot takes the places of the one before it; its 3 triplets are measured, its levels == the table by hand bit for bit, the old shot's buffer is free at once and gets no table; a table that abstains is no answer",
                      std::format(L"{} of 14 old waiting, {} of 3 taken, released {}, levels {} (by hand {}), {} table(s), answered {} / {}", old, taken, relAt, int(lv), int(pub), res.size(), int(said), int(!mute)));
            }
            // (g) what is known of the film seeds a new scene when that scene's own first triplet confirms it, and only then. Pictures of their own: waves everywhere
            // keep the motion exact, so one triplet has enough blocks to speak; grainy = noise sigma 3, nearly clean = 0.7 (the rule's floor is 1.5)
            {
                auto draw = [&](int t, double sigma) { std::array<fe::Img, 3> o;
                    for (int q = 0; q < 3; ++q) { std::mt19937_64 r(827000 + uint64_t(3 * t + q)); std::normal_distribution<double> nd(0.0, sigma); o[size_t(q)] = fe::Img{H, W, std::vector<float>(size_t(W) * H)};
                        for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) o[size_t(q)].v[size_t(y) * W + x] = float(std::rint(500.0 + 30.0 * (std::sin(x / 8.0) + std::sin(y / 8.0)) + nd(r))); }
                    return o; };
                const Pics grainy{draw(0, 3), draw(1, 3), draw(2, 3)}, turns{draw(4, 3), draw(5, 0.7), draw(6, 0.7)}; const auto next = draw(3, 3), clean = draw(7, 0.7);
                const Lists hand = byHand({grainy[0], grainy[1], grainy[2], next}), handTurns = byHand(turns);   // the pictures of one film, then of one scene
                auto table = [](const Lists& l, size_t n, double sd[6]) { std::vector<gm::ref::Block> bl; for (size_t t = 0; t < n; ++t) bl.insert(bl.end(), l[t].begin(), l[t].end());
                    return gm::Worker::Publishable(gm::ref::meter(bl, gm::kKhp, true), sd); };
                double film[6], more[6], own[6]; const bool known = table(hand, 3, film) && table(hand, 4, more), keeps = table(handTurns, 3, own);
                struct Got { bool on = false; double sd[6] = {}; }; Got first, a, b, c, e, over, lost;
                auto say = [](const std::string& l) { if (l.find("the film's levels") != std::string::npos) printf("  %s\n", l.c_str()); };
                auto put = [](gm::Worker& w, uint64_t shot, int t, const std::array<fe::Img, 3>& ph) { w.SubmitSd(shot, t, ph); w.WaitIdleFor(std::chrono::milliseconds(600000)); Got g; g.on = w.Levels(shot, g.sd); return g; };
                {   // scene 1 gets its table; scene 2 is grainy, scene 3 clean, scene 4 starts grainy and is clean from then on
                    gm::Worker w(say); first = put(w, 1, 0, grainy[0]); put(w, 1, 1, grainy[1]); put(w, 1, 2, grainy[2]);
                    w.Only(2); a = put(w, 2, 0, next); w.Only(3); b = put(w, 3, 0, clean);
                    w.Only(4); e = put(w, 4, 0, turns[0]); put(w, 4, 1, turns[1]); over = put(w, 4, 2, turns[2]); }
                {   // scenes cut after one triplet each: none of them has a table, together they are the film's
                    gm::Worker w(say); for (int q = 0; q < 3; ++q) { w.Only(uint64_t(q) + 1); put(w, uint64_t(q) + 1, 0, grainy[size_t(q)]); }
                    w.Only(4); c = put(w, 4, 0, next);
                    w.Only(5); put(w, 5, 0, turns[0]); lost = put(w, 5, gm::kSdTriplets - 1, grainy[0]); }   // its schedule ends with 2 triplets: no table of its own
                auto is = [&](const Got& g, const double* want) { bool r = g.on == (want != nullptr); for (int m = 0; m < 6; ++m) r = r && bitsD(g.sd[m], want ? want[m] : 0.0); return r; };
                check(known && !keeps && is(first, nullptr) && is(a, film) && is(b, nullptr) && is(c, film) && e.on && is(over, nullptr) && is(lost, more),
                      L"grain meter, the film's levels: a grainy scene has them after its first triplet, also when every scene before it was cut short, and keeps them when its other triplets are lost; a film's first scene, a clean scene and a scene whose own table says otherwise have none",
                      std::format(L"known {}, own table of e publishes {}, first scene {}, a {}, b {}, c {}, e {} then {}, lost {}", int(known), int(keeps), int(first.on), int(a.on), int(b.on), int(c.on), int(e.on), int(over.on), int(lost.on)));
            }
            // (e) P833g (SD R3a): the capture's SD staging read. Two triplets as P010 staging buffers (W x 3H, slot s at row s * H, padded pitch) of the frames above
            // with 40-row black bars (code 64) top and bottom: SubmitSdRaw == SubmitSd of the hand-cropped rows between them (block list + table bit for bit);
            // the per-slot FNV-1a over the full slot rows and the active rect are in the log line; released is set (triplet 0), null = copied (triplet 1)
            {
                const size_t pitch = size_t(W) * 2 + 64; std::vector<std::vector<uint8_t>> stg(2, std::vector<uint8_t>(pitch * 3 * H, 0xee));
                std::array<std::array<fe::Img, 3>, 2> crop; std::vector<std::string> fnvs;
                for (int t = 0; t < 2; ++t) { std::string sums;
                    for (int s = 0; s < 3; ++s) { const fe::Img& f = fr[3 * t + s]; crop[t][s] = fe::Img{H - 2 * kBar, W, std::vector<float>(size_t(W) * (H - 2 * kBar))}; uint32_t h = pm::kFnvBasis;
                        for (int y = 0; y < H; ++y) { uint8_t* row = stg[t].data() + (size_t(gm::SdSlotRow(s, H)) + y) * pitch;
                            for (int x = 0; x < W; ++x) { const uint16_t c = (y < kBar || y >= H - kBar) ? uint16_t(64) : uint16_t(f.v[size_t(y) * W + x]);
                                const uint16_t u = uint16_t(c << 6); row[2 * x] = uint8_t(u & 0xff); row[2 * x + 1] = uint8_t(u >> 8);
                                if (y >= kBar && y < H - kBar) crop[t][s].v[size_t(y - kBar) * W + x] = float(c); }
                            h = pm::Fnv1a32(row, size_t(W) * 2, h); }
                        sums += std::format(" {:08x}", h); }
                    fnvs.push_back(sums); }
                std::vector<std::string> le; std::mutex me; std::atomic<int> rel{0}; int accE = 0, accH = 0;
                std::vector<std::pair<uint64_t, std::vector<gm::ref::Block>>> bR, bH; std::vector<std::pair<uint64_t, gm::ref::Result>> rR, rH;
                { gm::Worker w([&](const std::string& l) { std::lock_guard g(me); le.push_back(l); }, {}, 1); w.KeepBlocks();
                  accE += w.SubmitSdRaw(1, 0, stg[0].data(), pitch, gm::Sample::P010, W, H, &rel);
                  accE += w.SubmitSdRaw(1, 1, stg[1].data(), pitch, gm::Sample::P010, W, H, nullptr);
                  std::fill(stg[1].begin(), stg[1].end(), uint8_t(0));   // the null-released triplet was copied at submit: overwriting the caller's buffer changes nothing
                  w.Drain(); bR = w.ShotBlocks(); rR = w.Results(); }
                { gm::Worker w([](const std::string&) {}, {}, 1); w.KeepBlocks(); accH += w.SubmitSd(1, 0, crop[0]); accH += w.SubmitSd(1, 1, crop[1]); w.Drain(); bH = w.ShotBlocks(); rH = w.Results(); }
                bool lineOk = true; int lines = 0;
                for (int t = 0; t < 2; ++t) { bool f = false;
                    for (const auto& l : le) if (l.find(std::format("SD triplet {} (frames {}-{}", t, gm::SdCentre(t) - 1, gm::SdCentre(t) + 1)) != std::string::npos
                                               && l.find("448x320, active rows 40:280 cols 0:448 (bars)") != std::string::npos && l.find(fnvs[size_t(t)]) != std::string::npos) { f = true; ++lines; }
                    lineOk = lineOk && f; }
                const bool eOk2 = accE == 2 && accH == 2 && rel.load() == 1 && bR.size() == 1 && bH.size() == 1 && !bH[0].second.empty() && sameList(bR[0].second, bH[0].second)
                                  && rR.size() == 1 && rH.size() == 1 && sameRes(rR[0].second, rH[0].second) && lineOk;
                check(eOk2, L"P833g grain meter SD staging read: SubmitSdRaw (P010, W x 3H, padded pitch, 40-row bars) == SubmitSd of the hand crops (rows 40..280) bit for bit; per-slot FNV + active rect logged; released set",
                      std::format(L"{} + {} accepted, released {}, {} blocks (hand {}), {} of 2 log lines match", accE, accH, rel.load(), bR.empty() ? 0 : bR[0].second.size(), bH.empty() ? 0 : bH[0].second.size(), lines));
                for (const auto& l : le) if (l.find("SD triplet") != std::string::npos) printf("  %.300s\n", l.c_str());
            }
        }
        // the strength rule (logic/picture/grain.h), known answer: sD = GrainStrength x level on the WHOLE sD. At the default 0.5 the
        // constants are bit for bit the old fixed 0.5 x level path (power-of-two scale: sD, 3 sD exactly half; sD^2, sD^2/2 exactly a quarter);
        // 1.0 = the measured level itself; a TEST-pinned sD (asIs) unchanged at any setting; out of range or unset (0) = the default.
        {
            namespace gr = pm::grain;
            const double lvF[6] = {1, 2.5, 3.25, 9.3143495813, 0.75, 6}; double sh[6], sf[6], sp[6], s0[6];
            gr::MergeStrength(lvF, gr::kStrengthDefault, false, sh); gr::MergeStrength(lvF, 1.0, false, sf); gr::MergeStrength(lvF, 1.7, true, sp);
            gr::MergeStrength(lvF, 0.0, false, s0);
            const gr::MergeConsts cl = gr::MakeMergeConsts(lvF, 64, 64, gr::kP010), ch = gr::MakeMergeConsts(sh, 64, 64, gr::kP010), cf = gr::MakeMergeConsts(sf, 64, 64, gr::kP010), cp = gr::MakeMergeConsts(sp, 64, 64, gr::kP010);
            bool g6 = gr::kStrengthDefault == 0.5 && std::memcmp(cp.s2, cl.s2, sizeof cl.s2) == 0 && std::memcmp(cf.s2, cl.s2, sizeof cl.s2) == 0
                      && std::memcmp(s0, sh, sizeof sh) == 0;
            for (int b = 0; b < 6; ++b) g6 = g6 && ch.s2[b][3] == 0.5f * cl.s2[b][3] && ch.s2[b][2] == 0.5f * cl.s2[b][2] && ch.s2[b][0] == 0.25f * cl.s2[b][0] && ch.s2[b][1] == 0.25f * cl.s2[b][1] && ch.s2[b][3] > 0.0f;
            check(g6, L"grain strength: default 0.5 x level on all four constants (sD, 3 sD half; sD^2, sD^2/2 a quarter); 1.0 = the level; a TEST sD as is; unset = default",
                  std::format(L"band 3 level {:.9g} -> sD {:.9g}, 3 sD {:.9g}", cl.s2[3][3], ch.s2[3][3], ch.s2[3][2]));
            check(gr::StrengthOf(0.05) == 0.05 && gr::StrengthOf(2.0) == 2.0 && gr::StrengthOf(0.049) == 0.5 && gr::StrengthOf(2.01) == 0.5 && gr::StrengthOf(std::nan("")) == 0.5
                  && PUSHCORE_GRAIN_STRENGTH_DEFAULT == float(gr::kStrengthDefault),
                  L"grain strength range 0.05..2.0 (else the default); the ABI default PUSHCORE_GRAIN_STRENGTH_DEFAULT = the rule's default");
        }
        // P384 (grain_tiles.h): the tile layout of the offline reference (P359 tiles.json), the per-shot schedule, the checksum
        {
            namespace gm = pushmpc::grainmeter;
            wprintf(L"\n[P384: grain meter tile capture]\n");
            const int ys[4] = { 14, 554, 1094, 1634 }, xs[4] = { 224, 1184, 2144, 3104 };
            bool lay = true; int x = 0, y = 0;
            for (int j = 0; j < 16; ++j) lay = lay && gm::TileOrigin(3840, 2160, j, x, y) && x == xs[j % 4] && y == ys[j / 4];
            check(lay, L"grain meter tiles: 3840x2160, the 16 tile corners of the offline reference (P359 tiles.json)");
            bool fit = true;
            for (int j = 0; j < 16; ++j) fit = fit && gm::TileOrigin(1920, 1080, j, x, y) && x >= 0 && y >= 0 && x + 512 <= 1920 && y + 512 <= 1080 && x % 2 == 0 && y % 2 == 0;
            check(fit && !gm::TileOrigin(720, 480, 0, x, y) && !gm::TileOrigin(3840, 2160, 16, x, y),
                  L"grain meter tiles: 1920x1080 tiles inside the picture and even; under 512 tall or tile 16: none");
            int caught = 0, trip[4] = {}, t = -1; bool order = true;
            for (uint64_t k = 0; k < 200; ++k) { const int s = gm::SlotOf(k, t); if (s >= 0) { ++caught; ++trip[t]; order = order && int(k) == gm::kCentre[t] - 1 + s; } }
            check(caught == 12 && trip[0] == 3 && trip[1] == 3 && trip[2] == 3 && trip[3] == 3 && order && gm::SlotOf(0, t) < 0 && t == -1 && gm::SlotOf(24, t) < 0,
                  L"grain meter schedule: 4 triplets per shot, frames 3-5, 9-11, 15-17, 21-23 after the shot start, nothing else", std::format(L"{} frames", caught));
            const uint8_t a = 'a', ab[2] = { 'a', 'b' };
            check(pm::Fnv1a32(&a, 1) == 0xe40c292cu && pm::Fnv1a32(ab + 1, 1, pm::Fnv1a32(ab, 1)) == pm::Fnv1a32(ab, 2),
                  L"grain meter checksum: FNV-1a 32 known answer (\"a\"), row by row = in one go");
        }
        // the clock (engines/grain/feed.h) against an engine of our own: pictures of 160 x 160, each of one light (100 + its number), too small for a flat block
        {
            namespace gm = pushmpc::grainmeter; namespace fe = pushmpc::grainmeter::ref::fe;
            struct Engine : gm::Buffers {
                int picture = 0, late = 0, never = -1; bool fails = false;   // the picture at hand; how long a copy takes beyond the feed's own wait; a buffer that never comes back
                std::vector<uint16_t> mem[gm::Feed::kBuffers]; int w = 0, copied[gm::Feed::kBuffers] = {}, open = 0, copies = 0;
                std::vector<std::array<int, 3>> read;   // the pictures in each buffer the feed could read
                bool Make(const gm::Layout& l, int count) override { w = l.BufferW(); for (int i = 0; i < count; ++i) mem[i].assign(size_t(w) * l.BufferH(), 0); return true; }
                void Copy(int b, const gm::Box* x, int n) override {
                    for (int i = 0; i < n; ++i) for (int y = 0; y < x[i].h; ++y) std::fill_n(mem[b].begin() + ptrdiff_t(x[i].toY + y) * w + x[i].toX, x[i].w, uint16_t((100 + picture) << 6));
                    copied[b] = picture; ++copies; }
                Back Open(int b, const uint8_t*& data, size_t& pitch) override {
                    if (fails) return Back::Failed;
                    if (b == never || picture < copied[b] + late) return Back::NotYet;
                    data = reinterpret_cast<const uint8_t*>(mem[b].data()); pitch = size_t(w) * 2; ++open;
                    std::array<int, 3> p; for (int s = 0; s < 3; ++s) p[size_t(s)] = (mem[b][size_t(w) * (160 * s + 159) + 159] >> 6) - 100;
                    read.push_back(p); return Back::Open; }
                void Close(int) override { --open; }
            };
            using Reads = std::vector<std::array<int, 3>>;
            constexpr auto kLong = std::chrono::milliseconds(600000);
            auto next = [](Engine& e, gm::Feed& f, int from, int to, uint64_t cuts = 0) { for (e.picture = from; e.picture <= to; ++e.picture) f.Next({ 160, 160, gm::Sample::P010, false, cuts }); };
            {   // the worker is held with every place taken: triplets 0 to 2 wait in their buffers, closed; the fourth finds none. Then the places are free
                std::atomic<bool> go{false}; std::mutex m; int handed = 0, waits = 0; Engine e; bool taken = true, held = false;
                { gm::Feed f(e, [&](const std::string& l) { std::lock_guard g(m); handed += l.find("; to the worker") != std::string::npos; waits += l.find("triplets waiting") != std::string::npos; }, [&] { go.wait(false); });
                  next(e, f, 0, 5); const fe::Img sm{160, 160, std::vector<float>(size_t(160) * 160, 500.0f)};
                  for (int t = 0; t < gm::kSdTriplets; ++t) taken = f.Meter().SubmitSd(1, t, {sm, sm, sm}) && taken;
                  next(e, f, 6, 14); held = handed == 0 && waits == 3 && e.open == 0 && !e.read.empty(); e.read.clear();
                  go.store(true); go.notify_all(); f.Meter().WaitIdleFor(kLong); next(e, f, 15, 15); }
                check(taken && held && handed == 3 && e.read == Reads{{3, 4, 5}, {6, 7, 8}, {9, 10, 11}},
                      L"grain meter clock, a full queue: a triplet the worker has no place for stays in its buffer, closed, and is handed over when a place is free",
                      std::format(L"held {}, {} handed over, {} read, {} said to wait", int(held), handed, e.read.size(), waits));
            }
            {   // three scenes each cut inside its first triplet, one cut when that triplet was complete but not read, then a scene that runs
                Engine e; { gm::Feed f(e, [](const std::string&) {}, {});
                    next(e, f, 0, 4, 0); next(e, f, 5, 9, 1); next(e, f, 10, 13, 2); next(e, f, 14, 19, 3); next(e, f, 20, 27, 4); }
                check(e.read == Reads{{23, 24, 25}} && e.open == 0, L"grain meter clock, a cut inside a triplet: what was begun or not read yet is dropped, its buffer is free, and the new scene's own pictures 3 to 5 are read",
                      std::format(L"{} read, the first from picture {}", e.read.size(), e.read.empty() ? -1 : e.read[0][0]));
            }
            {   // copies 9 pictures late; a buffer that never comes back; an engine that can read none any more
                Engine e, dead, lost; bool early = false, waits = false, gaveUp = false, off = false;
                { gm::Feed f(e, [](const std::string&) {}, {}); e.late = 9; next(e, f, 0, 13); early = e.read.empty(); next(e, f, 14, 14); }
                { gm::Feed f(dead, [](const std::string&) {}, {}); dead.never = 0; next(dead, f, 0, 52); f.Meter().WaitIdleFor(kLong); next(dead, f, 53, 53); waits = !f.NoLevels(); next(dead, f, 54, 54); gaveUp = f.NoLevels(); }
                { gm::Feed f(lost, [](const std::string&) {}, {}); lost.fails = true; next(lost, f, 0, 7); const int n = lost.copies; next(lost, f, 8, 20); off = f.NoLevels() && lost.copies == n; }
                check(early && e.read == Reads{{3, 4, 5}} && waits && gaveUp && off && e.open == 0,
                      L"grain meter clock, a late read-back: the triplet is handed over when its copies are there; a buffer that never comes back is given up after 48 pictures and the scene then says it has no levels; a failed read switches the meter off",
                      std::format(L"early none {}, {} read, waits {}, gave up {}, off {}", int(early), e.read.size(), int(waits), int(gaveUp), int(off)));
            }
            gm::Box b[gm::kTiles]; const gm::Layout uhd = gm::LayoutOf(3840, 2160, gm::Sample::P010), small = gm::LayoutOf(720, 480, gm::Sample::NV12);
            const bool tiles = uhd.Boxes(2, b) == 16 && b[7].x == 3104 && b[7].y == 554 && b[7].toX == 1536 && b[7].toY == 2 * 2048 + 512 && b[7].w == 512 && uhd.BufferW() == 2048 && uhd.BufferH() == 6144;
            check(tiles && small.Boxes(1, b) == 1 && b[0].w == 720 && b[0].h == 480 && b[0].toY == 480 && small.BufferH() == 1440 && uhd.Measured() && !gm::LayoutOf(1280, 500, gm::Sample::P010).Measured() && !gm::LayoutOf(719, 480, gm::Sample::P010).Measured(),
                  L"grain meter layout: 16 tiles stacked per picture at 4K, the whole picture at SD; under 512 lines or an odd SD size: not measured");
        }
        {   // every way this processor has of adding up a block gives the plain way's bits; 17 offsets (the search) and 3 (its refinement)
            namespace fl = pushmpc::grainmeter::ref::fe; constexpr int kW = 64, kH = 48, kPad = kW + 16;
            std::mt19937 r(5); std::uniform_real_distribution<float> u(0.0f, 1023.0f); std::vector<float> L(size_t(kW) * kH), P(size_t(kPad) * kH); for (float& v : L) v = u(r); for (float& v : P) v = u(r);
            std::vector<fl::Lanes> ways; if (fl::BestLanes() != fl::Lanes::Plain) ways.push_back(fl::Lanes::Sse2); if (fl::BestLanes() == fl::Lanes::Avx2) ways.push_back(fl::Lanes::Avx2);
            int differ = 0, blocks = 0;
            for (int n : {17, 3}) for (int by = 0; by < kH / 8; ++by) for (int bx = 0; bx < kW / 8; ++bx) for (int dy : {-8, 0, 5}) { float want[17] = {}; ++blocks;
                fl::blockSums({P.data(), size_t(kPad), L.data(), kW, kH, 8, n, by, bx, dy, want, 1}, fl::Lanes::Plain);
                for (fl::Lanes way : ways) { float got[17] = {}; fl::blockSums({P.data(), size_t(kPad), L.data(), kW, kH, 8, n, by, bx, dy, got, 1}, way); differ += std::memcmp(got, want, sizeof want) != 0; } }
            check(differ == 0, L"grain meter search: the block sums of SSE2 and AVX2 are the plain ones bit for bit", std::format(L"{} way(s), {} blocks, {} differ", ways.size(), blocks, differ));
        }
        // P386: the shot clock restarts at 1 after a reset (open / close); the back end's own self-test;
        // the worker on the reference tiles (P359 dump: PUSHMPC_TEST_GRAIN_TILES = its tiles-u16.raw) reproduces the reference tool's
        // per-band table (grain_meter_ref.cpp --front + back end, rule G3: P365 out-G3.txt): states exact, sigma and levels within 1e-6
        {
            namespace gm = pushmpc::grainmeter;
            wprintf(L"\n[P386: grain meter maths on its worker thread, TEST ONLY knob]\n");
            gm::ShotClock c; bool n1 = false, n2 = false, n3 = false;
            const uint64_t k0 = c.Next(false, 0, &n1), k1 = c.Next(false, 0, &n2); const uint64_t s1 = c.shot; c.Next(false, 1, &n3); const uint64_t s2 = c.shot;
            c.Reset(); bool n4 = false; const uint64_t k4 = c.Next(false, 7, &n4);
            check(k0 == 0 && n1 && k1 == 1 && !n2 && s1 == 1 && n3 && s2 == 2 && n4 && k4 == 0 && c.shot == 1,
                  L"grain meter shot clock: first frame = shot 1, a new cut count = next shot, after a reset (open / close) shot 1 again");
            {   // P530 (TEST ONLY): the cut dedupe feeding the shot clock (guard count + merge flag count); shots over 60 submits; a cut seen by one source = one shot
                struct Ev { int at; int src; };   // src 0 = guard, 1 = merge flag
                auto shots = [](std::initializer_list<Ev> ev, uint64_t& ab) {
                    gm::CutDedupe d; gm::ShotClock c; uint64_t g = 0, m = 0; ab = 0;
                    for (int t = 0; t < 60; ++t) { for (const Ev& e : ev) if (e.at == t) (e.src ? m : g) += 1; c.Next(false, d.Next(g, m, false)); }
                    ab = d.absorbed; return c.shot; };
                uint64_t a[7] = {};
                const uint64_t sG = shots({{10, 0}}, a[0]), sM = shots({{10, 1}}, a[1]), sMG = shots({{10, 1}, {13, 0}}, a[2]), sGM = shots({{10, 0}, {15, 1}}, a[3]),
                               sSame = shots({{10, 0}, {10, 1}}, a[4]), sTwo = shots({{10, 0}, {13, 1}, {30, 1}, {33, 0}}, a[5]), sFar = shots({{10, 0}, {19, 1}}, a[6]);
                check(sG == 2 && a[0] == 0 && sM == 2 && a[1] == 0 && sMG == 2 && a[2] == 1 && sGM == 2 && a[3] == 1 && sSame == 2 && a[4] == 1 && sTwo == 3 && a[5] == 2 && sFar == 3 && a[6] == 0,
                      L"P530 cut dedupe: guard alone / merge alone = 1 cut; merge then guard +3, guard then merge +5, same submit = 1 cut (1 absorbed); two cuts 20 apart, each seen by both = 2 cuts; guard then merge +9 (outside 8) = 2 cuts",
                      std::format(L"shots {} {} {} {} {} {} {} absorbed {} {} {} {} {} {} {}", sG, sM, sMG, sGM, sSame, sTwo, sFar, a[0], a[1], a[2], a[3], a[4], a[5], a[6]));
            }
            {   // the reference's 5 synthetic cases of the back end
                using gm::ref::Block; using gm::ref::Result; using gm::ref::meter;
                const double khp = 0.5;
                auto chk = [&](bool ok, const wchar_t* what) { check(ok, std::wstring(L"grain meter back end: ") + what); };
                // A: constant pb in band 192-320 over 3 triplets x 2 tiles x 5 blocks -> exact level, zero-width CI, grain.
                std::vector<Block> a; for (int t = 0; t < 3; ++t) for (int j = 0; j < 2; ++j) for (int i = 0; i < 5; ++i) a.push_back({8.0, 0.0f, 0.0, 250.0, t, j});
                Result ra = meter(a, khp, true); double lv = std::sqrt(8.0 / khp);
                chk(ra.b[1].decidable && std::fabs(ra.b[1].sigma - lv) < 1e-12 && std::fabs(ra.b[1].ciHi - ra.b[1].ciLo) < 1e-12 && ra.b[1].state == "grain", L"constant pb: exact level, zero-width CI, grain");
                // B: same with 19 blocks -> sparse (n < 20), clip abstain.
                std::vector<Block> b(a.begin(), a.begin() + 19); for (int i = 0; i < 19; ++i) b[i].t = i % 3, b[i].j = i % 2;
                Result rb = meter(b, khp, true); chk(!rb.b[1].decidable && rb.b[1].n == 19 && rb.clip == "abstain", L"n 19 -> sparse, abstain");
                // C: decided bands 0 (pb 2) and 2 (pb 8), band 1 sparse -> tie, inherits the lower level (band 0).
                std::vector<Block> c; for (int t = 0; t < 3; ++t) for (int j = 0; j < 2; ++j) for (int i = 0; i < 5; ++i) { c.push_back({2.0, 0.0f, 0.0, 100.0, t, j}); c.push_back({8.0, 0.0f, 0.0, 400.0, t, j}); }
                c.push_back({50.0, 0.0f, 0.0, 250.0, 0, 0});
                Result rc = meter(c, khp, true); chk(!rc.b[1].decidable && std::fabs(rc.b[1].levelOut - std::sqrt(2.0 / khp)) < 1e-12 && rc.b[1].stateOut == "grain(from 64-192)", L"distance tie -> lower level");
                // D: gates: fm 0.25 dropped by motion; ge 30 with fm 0.15 dropped by G3 only; luma 1000 clipped into the top band.
                std::vector<Block> d = {{1, 0.25f, 0, 250, 0, 0}, {1, 0.15f, 30, 250, 0, 0}, {1, 0.05f, 30, 1000, 0, 0}};
                Result rd = meter(d, khp, true); Result rn = meter(d, khp, false);
                chk(rd.gated == 2 && rd.ruleDrops == 1 && rd.b[5].n == 1 && rd.clippedHi == 1 && rn.b[1].n == 1, L"motion gate, G3, top-band clip");
                // E: clean decision: tiny pb -> CI high < 1.5 -> clean, clip clean.
                for (Block& x : a) x.pb = 0.01; Result re = meter(a, khp, true); chk(re.b[1].state == "clean" && re.clip == "clean", L"tiny pb -> clean");
            }
            const char* tp = std::getenv("PUSHMPC_TEST_GRAIN_TILES");
            std::vector<uint8_t> raw;
            if (tp) { std::ifstream f(tp, std::ios::binary); raw.resize(size_t(12) * 16 * 512 * 512 * 2); if (!f.read(reinterpret_cast<char*>(raw.data()), std::streamsize(raw.size()))) raw.clear(); }
            if (!tp) logic_test::Skip(lt_counts_, "grain meter worker on the reference tiles: PUSHMPC_TEST_GRAIN_TILES unset (the P359 tiles-u16.raw dump of a real clip; the one test pass)", 13);
            else if (raw.empty()) check(false, L"grain meter worker: reference tiles (PUSHMPC_TEST_GRAIN_TILES) not readable");
            else {
                std::vector<std::string> lines; std::mutex lm;
                std::vector<std::pair<uint64_t, gm::ref::Result>> res; int accepted = 0;
                bool lv0 = true, lv1 = false, lv2 = true, lv00 = true; double sdPre[6], sdOne[6], sdTwo[6], sdZero[6];
                std::vector<gm::Worker::EarlyTable> early1; std::vector<std::pair<uint64_t, std::vector<gm::ref::Block>>> blk1; double wall1 = 0;   // P506
                {
                    // identity arm: a tile against itself: seeds 0, every flat block's pb and fm exactly 0
                    gm::ref::fe::Img G{512, 512, std::vector<float>(size_t(512) * 512)};
                    for (size_t i = 0; i < G.v.size(); ++i) G.v[i] = float(uint16_t(raw[2 * i] | (raw[2 * i + 1] << 8)));
                    const gm::ref::fe::Unit u = gm::ref::fe::frontUnit(G, G, G, false);
                    bool id = !u.fb.empty() && u.seed[0][0] == 0 && u.seed[0][1] == 0 && u.seed[1][0] == 0 && u.seed[1][1] == 0;
                    for (size_t i = 0; i < u.fb.size(); ++i) id = id && u.pb[i] == 0.0 && u.fm[i] == 0.0f;
                    check(id, L"grain meter front end identity: a reference tile against itself: seeds 0, pb and fm exactly 0", std::format(L"{} flat blocks", u.fb.size()));
                }
                {
                    gm::Worker w([&](const std::string& l) { std::lock_guard g(lm); lines.push_back(l); }, {}, 1);   // P506: 1 tile thread (today's path)
                    w.KeepBlocks(); const auto t0 = std::chrono::steady_clock::now();
                    lv0 = w.Levels(1, sdPre);   // P499 G2: before any table: false, all 0
                    std::vector<uint8_t> st(size_t(2048) * 2 * 6144);   // the capture's stacked layout: 3 slots of 4 x 4 tiles, u16
                    for (int t = 0; t < 4; ++t) {
                        for (int s = 0; s < 3; ++s) for (int j = 0; j < 16; ++j) for (int y = 0; y < 512; ++y)
                            memcpy(st.data() + (size_t(s) * 2048 + size_t(j / 4) * 512 + y) * 4096 + size_t(j % 4) * 1024,
                                   raw.data() + ((size_t(3 * t + s) * 16 + j) * 512 + y) * 1024, 1024);
                        accepted += w.Submit(1, t, st.data(), 4096, gm::Sample::U16Codes, nullptr);   // back to back: a shot's 4 triplets fit the queue
                    }
                    w.Drain(); res = w.Results(); early1 = w.Early(); blk1 = w.ShotBlocks();
                    wall1 = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                    lv1 = w.Levels(1, sdOne); lv2 = w.Levels(2, sdTwo); lv00 = w.Levels(0, sdZero);   // P499 G3 / G2
                }
                // P576 merge: rel/1.0's P444 row kept: one shot of the 4 reference triplets through a Worker on `threads` threads; returns the threads used
                auto runWorker = [&](int threads, std::vector<std::string>& out, std::vector<std::pair<uint64_t, gm::ref::Result>>& rs, int& acc) {
                    gm::Worker w([&](const std::string& l) { std::lock_guard g(lm); out.push_back(l); }, {}, threads);
                    std::vector<uint8_t> st(size_t(2048) * 2 * 6144);
                    for (int t = 0; t < 4; ++t) {
                        for (int s = 0; s < 3; ++s) for (int j = 0; j < 16; ++j) for (int y = 0; y < 512; ++y)
                            memcpy(st.data() + (size_t(s) * 2048 + size_t(j / 4) * 512 + y) * 4096 + size_t(j % 4) * 1024,
                                   raw.data() + ((size_t(3 * t + s) * 16 + j) * 512 + y) * 1024, 1024);
                        acc += w.Submit(1, t, st.data(), 4096, gm::Sample::U16Codes, nullptr);
                    }
                    w.Drain(); rs = w.Results();
                    return w.Threads();
                };
                // P444: the tiles of a triplet on 1 vs 4 threads: the shot's table (every band field, clip, limits) the same bytes
                {
                    auto bytes = [](const std::vector<std::pair<uint64_t, gm::ref::Result>>& rs) {
                        std::string b; auto put = [&](const void* p, size_t n) { b.append(static_cast<const char*>(p), n); };
                        for (auto& [shot, r] : rs) {
                            put(&shot, sizeof shot);
                            for (const gm::ref::Band& e : r.b) {
                                put(&e.n, sizeof e.n); put(&e.nTrip, sizeof e.nTrip); put(&e.nTiles5, sizeof e.nTiles5); put(&e.decidable, sizeof e.decidable);
                                for (double d : { e.sigma, e.ciLo, e.ciHi, e.level, e.levelOut, e.nanShare }) put(&d, sizeof d);
                                b += e.state + '\0' + e.stateOut + '\0';
                            }
                            b += r.clip + '\0'; for (int v : { r.gated, r.ruleDrops, r.clippedLo, r.clippedHi }) put(&v, sizeof v);
                        }
                        return b;
                    };
                    std::vector<std::string> l1, l4; std::vector<std::pair<uint64_t, gm::ref::Result>> r1, r4; int a1 = 0, a4 = 0;
                    const int n1 = runWorker(1, l1, r1, a1), n4 = runWorker(4, l4, r4, a4);
                    const std::string b1 = bytes(r1), b4 = bytes(r4);
                    check(n1 == 1 && n4 == 4 && a1 == 4 && a4 == 4 && r1.size() == 1 && r4.size() == 1 && b1 == b4 && gm::FormatResult(r1[0].second) == gm::FormatResult(r4[0].second),
                          L"grain meter worker threads: a triplet's tiles on 1 vs 4 threads give the same table bytes (every band field, clip, limits)",
                          std::format(L"threads {} vs {}, {} vs {} table(s), {} vs {} bytes, identical {}", n1, n4, r1.size(), r4.size(), b1.size(), b4.size(), b1 == b4 ? 1 : 0));
                }
                struct Want { int n, nt, n5, dec; double sigma; const char* st; const char* so; double lv; };
                const Want want[6] = { { 60, 4, 5, 1, 9.1601672389, "grain", "grain", 9.1601672389 }, { 785, 4, 9, 1, 9.2526340394, "grain", "grain", 9.2526340394 },
                                       { 178, 4, 9, 1, 9.3143495813, "grain", "grain", 9.3143495813 }, { 17, 4, 2, 0, 8.7772254192, "", "grain(from 320-448)", 9.3143495813 },
                                       { 0, 0, 0, 0, NAN, "", "grain(from 320-448)", 9.3143495813 }, { 0, 0, 0, 0, NAN, "", "grain(from 320-448)", 9.3143495813 } };
                bool st = res.size() == 1 && res[0].first == 1; double dl = 0, ds = 0;
                if (st) {
                    const gm::ref::Result& r = res[0].second;
                    st = r.clip == "grain" && r.gated == 1364 && r.ruleDrops == 324 && r.clippedLo == 0 && r.clippedHi == 0;
                    for (int m = 0; m < 6; ++m) {
                        const gm::ref::Band& e = r.b[m]; const Want& q = want[m];
                        st = st && e.n == q.n && e.nTrip == q.nt && e.nTiles5 == q.n5 && int(e.decidable) == q.dec && e.state == q.st && e.stateOut == q.so && (std::isnan(q.sigma) == std::isnan(e.sigma));
                        dl = std::max(dl, std::fabs(e.levelOut - q.lv)); if (!std::isnan(q.sigma)) ds = std::max(ds, std::fabs(e.sigma - q.sigma));
                    }
                }
                int tables = 0, sums = 0; for (auto& l : lines) { tables += l.find(" measured (") != std::string::npos; sums += l.find("taken by the worker") != std::string::npos; }
                // P432: the worker runs the fast front end (fp32 SIMD search + dedupe); ruling 12-05 17:40: counts, states, clip exact, levels <= 0.01
                check(accepted == 4 && st && dl <= 0.01 && ds <= 0.01 && tables == 1 && sums == 4,
                      std::format(L"grain meter worker ({}): reference tiles -> the tool's per-band table (n, states, clip, limits exact; sigma, level within 0.01)", [] { const std::string n = gm::ref::fe::FastPathName(); return std::wstring(n.begin(), n.end()); }()),
                      std::format(L"{} of 4 accepted, level diff {:.3g}, sigma diff {:.3g}, {} table line(s), {} checksum line(s)", accepted, dl, ds, tables, sums));
                for (auto& l : lines) if (l.find(" measured (") != std::string::npos) printf("  %s\n", l.c_str());
                // P432 block bars, fast vs verbatim per unit (pb, ge rel 1e-4; fm abs 1e-4; flat lists and lvl exact). A unit's misses are accepted
                // only when its first diverging search differs at float-level cost ties alone (verbatim best vs second-best rel gap <= 1e-6)
                {
                    auto tileOf = [&](int sl, int j) { gm::ref::fe::Img im{512, 512, std::vector<float>(size_t(512) * 512)};
                        const uint8_t* p = raw.data() + (size_t(sl) * 16 + j) * 512 * 512 * 2; for (size_t i = 0; i < im.v.size(); ++i) im.v[i] = float(uint16_t(p[2 * i] | (p[2 * i + 1] << 8))); return im; };
                    int miss = 0, missTie = 0, badUnits = 0, flipUnits = 0, blocks = 0; double mpb = 0, mge = 0, mfm = 0;
                    for (int u = 0; u < 64; ++u) {
                        const int t = u / 16, j = u % 16; const auto G = tileOf(3 * t + 1, j), A = tileOf(3 * t, j), B = tileOf(3 * t + 2, j);
                        std::vector<gm::ref::fe::Rec> rv, rf;
                        const auto V = gm::ref::fe::frontUnit(G, A, B, false, 1, &rv), F = gm::ref::fe::frontUnit(G, A, B, false, 2, &rf);
                        int um = V.fb != F.fb ? 1 : 0;
                        for (size_t i = 0; V.fb == F.fb && i < V.fb.size(); ++i) { ++blocks;
                            const double rp = std::fabs(F.pb[i] - V.pb[i]) / std::max(std::fabs(V.pb[i]), 1e-300), rg = std::fabs(F.ge[i] - V.ge[i]) / std::max(std::fabs(V.ge[i]), 1e-300),
                                         af = std::fabs(double(F.fm[i]) - double(V.fm[i]));
                            mpb = std::max(mpb, rp); mge = std::max(mge, rg); mfm = std::max(mfm, af);
                            um += rp > 1e-4 || rg > 1e-4 || af > 1e-4 || F.lvl[i] != V.lvl[i]; }
                        // tie attribution: the first search whose argmins differ; every differing tile there must be a tie in the verbatim costs
                        bool tie = true; int first = -1;
                        for (size_t q = 0; q < std::min(rv.size(), rf.size()) && first < 0; ++q)
                            for (size_t k = 0; k < rv[q].k.size(); ++k) if (rv[q].k[k] != rf[q].k[k]) { first = int(q);
                                const double gap = (double(rv[q].sc[k]) - double(rv[q].bc[k])) / std::max(std::fabs(double(rv[q].bc[k])), 1e-300); tie = tie && gap <= 1e-6;
                                printf("  grain meter tie flip: unit %d search %d tile %zu (ty %zu tx %zu): verbatim k %d best %.9g 2nd %.9g (rel gap %.3g) | fast k %d -> %s\n", u, int(q), k,
                                       k / rv[q].nx, k % rv[q].nx, rv[q].k[k], rv[q].bc[k], rv[q].sc[k], gap, rf[q].k[k], gap <= 1e-6 ? "TIE" : "NOT A TIE"); }
                        flipUnits += first >= 0;
                        if (um) { miss += um; if (first >= 0 && tie) missTie += um; else ++badUnits;
                            printf("  grain meter block-bar miss: unit %d, %d block(s)%s -> %s\n", u, um, V.fb != F.fb ? " (flat list differs)" : "", first >= 0 && tie ? "accepted (tie flip)" : "FAIL (no tie)"); }
                    }
                    check(badUnits == 0, L"grain meter fast front end vs verbatim, 64 reference units: block bars met, or missed only after float cost ties (ruling 12-05)",
                          std::format(L"{} blocks, max pb rel {:.3g} ge rel {:.3g} fm abs {:.3g}; {} miss(es), {} from tie flips; {} unit(s) with argmin flips; {} unit(s) failing",
                                      blocks, mpb, mge, mfm, miss, missTie, flipUnits, badUnits));
                }
                // P499 (2b-2): the merge strength hand-off
                bool z = !lv0 && !lv2 && !lv00;
                for (int b = 0; b < 6; ++b) z = z && sdPre[b] == 0.0 && sdTwo[b] == 0.0 && sdZero[b] == 0.0;
                check(z, L"P499 G2 merge levels: before the shot's table, for another shot (2) and shot 0: none, all 6 = 0 (merge off)");
                bool eq = lv1 && res.size() == 1; double dw = 0;
                for (int b = 0; eq && b < 6; ++b) { eq = sdOne[b] == res[0].second.b[b].levelOut; dw = std::max(dw, std::fabs(sdOne[b] - want[b].lv)); }
                check(eq && dw <= 0.01, L"P499 G3 merge levels: after the reference shot = its per-band levelOut bit for bit (one frame-wide vector)",
                      std::format(L"{:.6f} {:.6f} {:.6f} {:.6f} {:.6f} {:.6f}, max diff to the table {:.3g}", sdOne[0], sdOne[1], sdOne[2], sdOne[3], sdOne[4], sdOne[5], dw));
                gm::ref::Result ab = res.empty() ? gm::ref::Result{} : res[0].second; ab.clip = "abstain"; double sa[6], sb[6], sc[6]; const double lvx[6] = {1, 2, 3, 4, 5, 6};
                const bool pa = gm::Worker::Publishable(ab, sa), pb = res.empty() ? false : gm::Worker::Publishable(res[0].second, sb);
                const bool la = gm::Worker::LevelsOf(1, nullptr, 1, sc);
                bool g4 = !pa && pb && !la; for (int b = 0; b < 6; ++b) g4 = g4 && sa[b] == 0.0 && sc[b] == 0.0;
                check(g4 && gm::Worker::LevelsOf(3, lvx, 3, sc) && sc[5] == 6.0, L"P499 G4 merge levels: a clip that abstained publishes none (all 0); a grain clip publishes");
                const pm::grain::MergeConsts c0 = pm::grain::MakeMergeConsts(sdZero, 64, 64, pm::grain::kP010);
                bool g1 = true; for (int b = 0; b < 6; ++b) g1 = g1 && c0.s2[b][3] == 0.0f && c0.s2[b][0] == 0.0f;
                check(g1, L"P499 G1 merge levels 0: every band's constant sD (.w) is 0 -> the merge pass takes its exact passthrough branch (GmV2: s.w == 0 -> Out = Gt)");
                // P506: the worker on 4 tile threads (blocks appended in (t, j) order) + early publish once rule A decides (3 triplets)
                {
                    auto bitsD = [](double a, double b) { return std::bit_cast<uint64_t>(a) == std::bit_cast<uint64_t>(b); };
                    auto sameRes = [&](const gm::ref::Result& a, const gm::ref::Result& b) {
                        bool e = a.clip == b.clip && a.gated == b.gated && a.ruleDrops == b.ruleDrops && a.clippedLo == b.clippedLo && a.clippedHi == b.clippedHi;
                        for (int m = 0; m < 6; ++m) { const gm::ref::Band& x = a.b[m]; const gm::ref::Band& y = b.b[m];
                            e = e && x.n == y.n && x.nTrip == y.nTrip && x.nTiles5 == y.nTiles5 && x.decidable == y.decidable && bitsD(x.sigma, y.sigma) && bitsD(x.ciLo, y.ciLo)
                                  && bitsD(x.ciHi, y.ciHi) && bitsD(x.level, y.level) && bitsD(x.levelOut, y.levelOut) && bitsD(x.nanShare, y.nanShare) && x.state == y.state && x.stateOut == y.stateOut; }
                        return e; };
                    std::vector<std::string> l4; std::mutex m4; std::vector<std::pair<uint64_t, gm::ref::Result>> res4; std::vector<gm::Worker::EarlyTable> early4;
                    std::vector<std::pair<uint64_t, std::vector<gm::ref::Block>>> blk4; bool lvE = false, resEmptyAtEarly = false, idle = false; double sdE[6] = {}; int acc4 = 0, thr4 = 0;
                    const auto t0 = std::chrono::steady_clock::now(); double wall4 = 0;
                    {
                        gm::Worker w([&](const std::string& l) { std::lock_guard g(m4); l4.push_back(l); }, {}, 4); thr4 = w.Threads(); w.KeepBlocks();
                        std::vector<uint8_t> st(size_t(2048) * 2 * 6144);
                        for (int t = 0; t < 4; ++t) {
                            for (int s = 0; s < 3; ++s) for (int j = 0; j < 16; ++j) for (int y = 0; y < 512; ++y)
                                memcpy(st.data() + (size_t(s) * 2048 + size_t(j / 4) * 512 + y) * 4096 + size_t(j % 4) * 1024,
                                       raw.data() + ((size_t(3 * t + s) * 16 + j) * 512 + y) * 1024, 1024);
                            acc4 += w.Submit(1, t, st.data(), 4096, gm::Sample::U16Codes, nullptr);
                            if (t == 2) { idle = w.WaitIdleFor(std::chrono::milliseconds(600000)); lvE = w.Levels(1, sdE); resEmptyAtEarly = w.Results().empty(); }
                        }
                        w.Drain(); res4 = w.Results(); early4 = w.Early(); blk4 = w.ShotBlocks();
                        wall4 = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                    }
                    // (a) block lists bit for bit, field by field
                    bool bb = blk1.size() == 1 && blk4.size() == 1 && blk1[0].second.size() == blk4[0].second.size() && !blk1[0].second.empty(); size_t nb = bb ? blk1[0].second.size() : 0;
                    for (size_t i = 0; bb && i < nb; ++i) { const gm::ref::Block& x = blk1[0].second[i]; const gm::ref::Block& y = blk4[0].second[i];
                        bb = bitsD(x.pb, y.pb) && std::bit_cast<uint32_t>(x.fm) == std::bit_cast<uint32_t>(y.fm) && bitsD(x.ge, y.ge) && bitsD(x.lvl, y.lvl) && x.t == y.t && x.j == y.j; }
                    const bool fin = res.size() == 1 && res4.size() == 1 && sameRes(res[0].second, res4[0].second);
                    check(thr4 == 4 && acc4 == 4 && bb && fin, L"P506 grain meter worker 4 tile threads == 1 thread: every flat block and the final table bit for bit",
                          std::format(L"{} threads, {} of 4 accepted, {} blocks, wall 1 thread {:.1f} s, 4 threads {:.1f} s (shared PC, indicative)", thr4, acc4, nb, wall1, wall4));
                    // (b) early table (3 triplets) == meter(blocks of triplets 0-2), from the 1-thread run's blocks (a prefix in (t, j) order)
                    std::vector<gm::ref::Block> pre; bool prefix = true; if (!blk1.empty()) for (const auto& b : blk1[0].second) { if (b.t != 22) { prefix = prefix && pre.size() == size_t(&b - blk1[0].second.data()); pre.push_back(b); } }
                    const gm::ref::Result ref3 = gm::ref::meter(pre, gm::kKhp, true); double sdR[6]; const bool pubR = gm::Worker::Publishable(ref3, sdR);
                    bool lvEq = lvE == pubR; for (int b = 0; b < 6; ++b) lvEq = lvEq && bitsD(sdE[b], sdR[b]);
                    const bool e1 = early1.size() == 1 && early1[0].shot == 1 && early1[0].trips == 3 && sameRes(early1[0].res, ref3);
                    const bool e4 = early4.size() == 1 && early4[0].shot == 1 && early4[0].trips == 3 && sameRes(early4[0].res, ref3);
                    check(prefix && e1 && e4 && idle && resEmptyAtEarly && lvE && lvEq, L"P506 early publish after triplet 3: table == meter(blocks of triplets 0-2) bit for bit (1 and 4 threads); its levels are published before the shot closes",
                          std::format(L"clip {}, levels {:.6f} {:.6f} {:.6f} {:.6f} {:.6f} {:.6f}, {} blocks of 3 triplets", std::wstring(ref3.clip.begin(), ref3.clip.end()), sdE[0], sdE[1], sdE[2], sdE[3], sdE[4], sdE[5], pre.size()));
                    // (c) negative control: the comparator tells the 3-triplet table from the final one
                    check(!res.empty() && !sameRes(ref3, res[0].second), L"P506 negative control: the early (3-triplet) table differs from the final (4-triplet) one under the same comparator");
                    int tab4 = 0; for (auto& l : l4) tab4 += l.find(" measured (") != std::string::npos;
                    check(tab4 == 1, L"P506 4-thread run: one table line per shot (the early line is separate)");
                    for (auto* v : {&lines, &l4}) for (auto& l : *v) if (l.find("early levels (") != std::string::npos || l.find("worker time since") != std::string::npos) printf("  %.400s\n", l.c_str());
                    // P522: a shot change with triplets waiting and a refused Submit (worker level; the one-shot harness clip cannot reach them). The worker's
                    // onStart waits on a latch until all 5 Submits returned, so the queue is full (4 waiting) at the 5th by construction, not by timing.
                    {
                        auto stackT = [&](int t, std::vector<uint8_t>& st) { st.assign(size_t(2048) * 2 * 6144, 0);
                            for (int s = 0; s < 3; ++s) for (int j = 0; j < 16; ++j) for (int y = 0; y < 512; ++y)
                                memcpy(st.data() + (size_t(s) * 2048 + size_t(j / 4) * 512 + y) * 4096 + size_t(j % 4) * 1024, raw.data() + ((size_t(3 * t + s) * 16 + j) * 512 + y) * 1024, 1024); };
                        auto sameBlk = [&](const gm::ref::Block& x, const gm::ref::Block& y) { return bitsD(x.pb, y.pb) && std::bit_cast<uint32_t>(x.fm) == std::bit_cast<uint32_t>(y.fm)
                            && bitsD(x.ge, y.ge) && bitsD(x.lvl, y.lvl) && x.t == y.t && x.j == y.j; };
                        auto sameList = [&](const std::vector<gm::ref::Block>& a, const std::vector<gm::ref::Block>& b) {
                            if (a.size() != b.size()) return false; for (size_t i = 0; i < a.size(); ++i) if (!sameBlk(a[i], b[i])) return false; return true; };
                        std::vector<gm::ref::Block> pre0; bool pfx0 = !blk1.empty();
                        if (pfx0) for (const auto& b : blk1[0].second) if (b.t == 4) { pfx0 = pfx0 && pre0.size() == size_t(&b - blk1[0].second.data()); pre0.push_back(b); }
                        const gm::ref::Result ref1 = gm::ref::meter(pre0, gm::kKhp, true);
                        std::vector<std::string> l5; std::mutex m5; std::atomic<bool> go{false}; int acc5 = 0, ref5 = 0, refAt = -1;
                        std::vector<std::pair<uint64_t, std::vector<gm::ref::Block>>> blk5; std::vector<std::pair<uint64_t, gm::ref::Result>> res5;
                        {
                            gm::Worker w([&](const std::string& l) { std::lock_guard g(m5); l5.push_back(l); }, [&] { go.wait(false); }, 4); w.KeepBlocks();
                            std::vector<uint8_t> st; const auto ts = std::chrono::steady_clock::now();
                            const int sub[5][2] = { { 1, 0 }, { 2, 0 }, { 2, 1 }, { 2, 2 }, { 2, 3 } };
                            for (int i = 0; i < 5; ++i) {
                                stackT(sub[i][1], st);
                                if (w.Submit(uint64_t(sub[i][0]), sub[i][1], st.data(), 4096, gm::Sample::U16Codes, nullptr, ts)) ++acc5; else { ++ref5; refAt = i; }
                            }
                            go.store(true); go.notify_all();
                            w.Drain(); blk5 = w.ShotBlocks(); res5 = w.Results();
                        }
                        auto has = [&](const char* a) { int n = 0; for (auto& l : l5) n += l.find(a) != std::string::npos; return n; };
                        const int m1 = has("shot 1 measured (1 triplet(s)"), m2 = has("shot 2 measured (3 triplet(s)"), f1 = has("shot 1 final table (1 triplet(s))"), f2 = has("shot 2 final table (3 triplet(s))"), dropped = has("dropped at close");
                        const bool b1 = blk5.size() == 2 && blk5[0].first == 1 && !pre0.empty() && pfx0 && sameList(blk5[0].second, pre0);
                        const bool b2 = blk5.size() == 2 && blk5[1].first == 2 && !pre.empty() && sameList(blk5[1].second, pre);
                        const bool r12 = res5.size() == 2 && res5[0].first == 1 && res5[1].first == 2 && sameRes(res5[0].second, ref1) && sameRes(res5[1].second, ref3);
                        check(acc5 == 4 && ref5 == 1 && refAt == 4 && b1 && b2 && r12 && m1 == 1 && m2 == 1 && f1 == 1 && f2 == 1 && dropped == 0,
                              L"P522 grain meter worker, shot change with triplets waiting (4 threads): the 5th Submit is refused, shot 1 (triplet 0) and shot 2 (triplets 0-2) blocks and tables == the 1-thread run's prefixes bit for bit",
                              std::format(L"{} of 5 accepted, {} refused (at Submit {}), shot 1 {} blocks (ref {}), shot 2 {} blocks (ref {}), tables {} ({}), lines measured {} {} final {} {}, dropped {}", acc5, ref5, refAt + 1,
                                          blk5.size() > 0 ? blk5[0].second.size() : 0, pre0.size(), blk5.size() > 1 ? blk5[1].second.size() : 0, pre.size(), res5.size(), int(r12), m1, m2, f1, f2, dropped));
                    }
                }
            }
        }
        // P513: a clean clip publishes nothing (Publishable: not abstain AND any level > 0); the P510 early-grain-then-final-abstain case as a standing check
        {
            namespace gm = pushmpc::grainmeter;
            wprintf(L"\n[P513: a clean clip publishes nothing; early grain then final abstain]\n");
            gm::ref::Result rc; rc.clip = "clean"; gm::ref::Result rg; rg.clip = "grain"; gm::ref::Result r1 = rg; r1.b[3].levelOut = 2.5;
            double s0[6], s1[6], s2[6]; for (double* v : {s0, s1, s2}) for (int b = 0; b < 6; ++b) v[b] = 7.0;
            const bool pc = gm::Worker::Publishable(rc, s0), pg = gm::Worker::Publishable(rg, s1), p1 = gm::Worker::Publishable(r1, s2);
            bool g5 = !pc && !pg && p1 && s2[3] == 2.5; for (int b = 0; b < 6; ++b) g5 = g5 && s0[b] == 0.0 && s1[b] == 0.0 && (b == 3 || s2[b] == 0.0);
            check(g5, L"P513 G5 merge levels: clean clip (all levels 0) -> none (all 0); every level 0 -> none; one level > 0 -> published");
            // through the Worker (4 tile threads) on the P485 base frames (PUSHMPC_TEST_GRAIN_BASE = its data folder: S04_00 S08_00 S04_10 S08_10 / t.frames.f32)
            const char* bp = std::getenv("PUSHMPC_TEST_GRAIN_BASE");
            static const char* kNames[4] = {"S04_00", "S08_00", "S04_10", "S08_10"};
            std::vector<float> base[4]; bool okB = bp != nullptr;
            for (int d = 0; okB && d < 4; ++d) { base[d].resize(size_t(3) * 512 * 512); std::ifstream f(std::format("{}/{}/t.frames.f32", bp, kNames[d]), std::ios::binary);
                okB = bool(f.read(reinterpret_cast<char*>(base[d].data()), std::streamsize(base[d].size() * 4))); }
            if (!bp) logic_test::Skip(lt_counts_, "grain meter clean / abstain arms: PUSHMPC_TEST_GRAIN_BASE unset (the P485 base frames of a real clip; the one test pass)", 2);
            else if (!okB) check(false, L"P513 grain meter base frames (PUSHMPC_TEST_GRAIN_BASE) not readable");
            else {
                // cell (t, j) = dump (t + j) % 4 (P510 layout); CLEAN = rint(base) (== the P496 clean tiles bit for bit); FLAT = base + N(0, sigma) (P510 recipe, seed 5103)
                auto cell = [&](double sig, uint32_t seed, int t, int j, int s, std::vector<uint16_t>& out) {
                    const int d = (t + j) % 4; out.resize(size_t(512) * 512); const float* f = base[d].data() + size_t(s) * 512 * 512;
                    std::mt19937_64 r(seed * 1000003ull + uint64_t(t) * 4099 + uint64_t(j) * 131 + uint64_t(s)); std::normal_distribution<double> nd(0.0, 1.0);
                    for (size_t i = 0; i < out.size(); ++i) out[i] = uint16_t(std::clamp(std::rint(sig > 0 ? double(f[i]) + nd(r) * sig : double(f[i])), 0.0, 1023.0)); };
                struct ArmOut { bool lv3 = true, lv4 = true; double sd3[6] = {}, sd4[6] = {}; std::vector<gm::Worker::EarlyTable> early; std::vector<std::pair<uint64_t, gm::ref::Result>> res; std::vector<std::string> lines; int acc = 0; };
                auto arm = [&](double sig, ArmOut& o) {   // sig 0: clean t0-3; sig > 0: flat noise t0-2, clean t3
                    std::mutex m; gm::Worker w([&](const std::string& l) { std::lock_guard g(m); o.lines.push_back(l); }, {}, 4);
                    std::vector<uint8_t> st(size_t(2048) * 2 * 6144); std::vector<uint16_t> c;
                    for (int t = 0; t < 4; ++t) {
                        for (int s = 0; s < 3; ++s) for (int j = 0; j < 16; ++j) {
                            cell(t == 3 ? 0.0 : sig, 5103, t, j, s, c);
                            for (int y = 0; y < 512; ++y) memcpy(st.data() + (size_t(s) * 2048 + size_t(j / 4) * 512 + y) * 4096 + size_t(j % 4) * 1024, c.data() + size_t(y) * 512, 1024);
                        }
                        o.acc += w.Submit(1, t, st.data(), 4096, gm::Sample::U16Codes, nullptr);
                        if (t == 2) { w.WaitIdleFor(std::chrono::milliseconds(600000)); o.lv3 = w.Levels(1, o.sd3); }
                    }
                    w.Drain(); o.lv4 = w.Levels(1, o.sd4); o.res = w.Results(); o.early = w.Early(); };
                ArmOut oc, of; const auto t0 = std::chrono::steady_clock::now();
                { std::thread a([&] { arm(0.0, oc); }), b([&] { arm(1.6, of); }); a.join(); b.join(); }
                const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                auto zero = [](const double* v) { for (int b = 0; b < 6; ++b) if (v[b] != 0.0) return false; return true; };
                int notPub = 0; for (auto& l : oc.lines) notPub += l.find("early levels (") != std::string::npos && l.find("not published (clean") != std::string::npos;
                const bool cOk = oc.acc == 4 && oc.early.size() == 1 && oc.early[0].res.clip == "clean" && oc.res.size() == 1 && oc.res[0].second.clip == "clean"
                                 && !oc.lv3 && !oc.lv4 && zero(oc.sd3) && zero(oc.sd4) && notPub == 1;
                check(cOk, L"P513 clean clip through the worker (4 threads): early and final clip clean, Levels false and all 0 after triplet 3 and 4",
                      std::format(L"early {} final {}, after t3 {} after t4 {}, 'not published (clean' early lines {}", oc.early.empty() ? L"-" : std::wstring(oc.early[0].res.clip.begin(), oc.early[0].res.clip.end()),
                                  oc.res.empty() ? L"-" : std::wstring(oc.res[0].second.clip.begin(), oc.res[0].second.clip.end()), int(oc.lv3), int(oc.lv4), notPub));
                bool eqE = of.early.size() == 1; double sdE[6] = {};
                if (eqE) { gm::Worker::Publishable(of.early[0].res, sdE); for (int b = 0; b < 6; ++b) eqE = eqE && std::bit_cast<uint64_t>(sdE[b]) == std::bit_cast<uint64_t>(of.sd3[b]); }
                const double kP510[3] = {1.771, 1.705, 1.751}; bool kn = true; for (int b = 0; b < 3; ++b) kn = kn && std::fabs(of.sd3[b] - kP510[b]) < 5e-4;
                const bool fOk = of.acc == 4 && eqE && of.early[0].res.clip == "grain" && of.lv3 && kn && !of.lv4 && zero(of.sd4) && of.res.size() == 1 && of.res[0].second.clip == "abstain";
                check(fOk, L"P513 flat sigma 1.6 (triplets 1-3) then clean: early grain published (== its table, = P510), final abstain -> Levels false, all 0",
                      std::format(L"after t3 {} {:.6f} {:.6f} {:.6f}, after t4 {} all 0 {}, final clip {}, wall {:.1f} s (shared PC, indicative)", int(of.lv3), of.sd3[0], of.sd3[1], of.sd3[2], int(of.lv4), int(zero(of.sd4)),
                                  of.res.empty() ? L"-" : std::wstring(of.res[0].second.clip.begin(), of.res[0].second.clip.end()), wall));
                for (auto* v : {&oc.lines, &of.lines}) for (auto& l : *v) if (l.find("early levels (") != std::string::npos || l.find(" measured (") != std::string::npos) printf("  %.300s\n", l.c_str());
            }
        }
}
