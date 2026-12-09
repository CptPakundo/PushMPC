// Module "grain": contract checks of grain removal's pure parts: logic/picture/grain.h (the strength rule) and the grain meter's
// SD path (pushmpc grain_meter.h: SD size test, schedule, active rect, crop, label, seed; the worker's SD shots), moved whole from
// auto_test (GRAIN-S2). Synthetic data only; no GPU.
#include "logic_test.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstring>
#include <format>
#include <mutex>
#include <random>
#include <string>
#include <vector>
#include "../../logic/picture/grain.h"
#include "../../pushmpc/include/pushmpc/pushcore_abi.h"
#include "../../pushmpc/include/pushmpc/grain_meter.h"
#include "../../pushmpc/include/pushmpc/PushCoreGrain.h"

static std::string narrow(const std::wstring& w) { std::string s; for (wchar_t c : w) s += c < 128 ? char(c) : '?'; return s; }

LOGIC_MODULE(grain) {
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
        // early reads after every triplet from the 3rd with the first decided table published, the SD queue limit, a shot change. Synthetic 720x480
        // (smooth texture + iid noise sigma 3, integer codes); expected values from frontUnitSd / meter run here by hand (wiring; the offline match is R3's gate).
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
            const int W = 720, H = 480, NF = 3 * gm::kSdTriplets;
            std::vector<fe::Img> fr(NF);
            for (int f = 0; f < NF; ++f) { std::mt19937_64 r(826000 + uint64_t(f)); std::normal_distribution<double> nd(0.0, 3.0); fr[f] = fe::Img{H, W, std::vector<float>(size_t(W) * H)};
                for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x)
                    fr[f].v[size_t(y) * W + x] = float(std::clamp(std::rint(400.0 + 2.0 * y / 3.0 + 60.0 * std::sin(x / 41.0) * std::cos(y / 37.0) + nd(r)), 0.0, 1023.0)); }
            auto pics = [&](int t) { return std::array<fe::Img, 3>{ fr[3 * t], fr[3 * t + 1], fr[3 * t + 2] }; };
            {   // identity: the SD unit against itself: seeds 0, pb and fm exactly 0; a picture under 208 px: no blocks (no crash)
                std::vector<int64_t> jj, js; const fe::Unit u = fe::frontUnitSd(fr[1], fr[1], fr[1], jj);
                bool id = !u.fb.empty() && jj.size() == u.fb.size() && u.seed[0][0] == 0 && u.seed[0][1] == 0 && u.seed[1][0] == 0 && u.seed[1][1] == 0;
                for (size_t i = 0; id && i < u.fb.size(); ++i) id = u.pb[i] == 0.0 && u.fm[i] == 0.0f && jj[i] >= 0 && jj[i] < 4;
                const fe::Img sm{160, 160, std::vector<float>(size_t(160) * 160, 500.0f)}; const fe::Unit us = fe::frontUnitSd(sm, sm, sm, js);
                check(id && us.fb.empty() && js.empty(), L"grain meter SD unit identity: a 720x480 picture against itself: seeds 0, pb and fm exactly 0, labels 0..3; 160x160: no blocks",
                      std::format(L"{} flat blocks", u.fb.size()));
            }
            // the expected block list by hand: frontUnitSd per triplet (14 at once), t = SdCentre(t), j = its 2x2 label
            std::vector<std::vector<gm::ref::Block>> hb(gm::kSdTriplets);
            { std::vector<std::thread> th;
              for (int t = 0; t < gm::kSdTriplets; ++t) th.emplace_back([&, t] { std::vector<int64_t> jj; const fe::Unit u = fe::frontUnitSd(fr[3 * t + 1], fr[3 * t], fr[3 * t + 2], jj);
                  for (size_t i = 0; i < u.fb.size(); ++i) hb[t].push_back({u.pb[i], u.fm[i], u.ge[i], u.lvl[i], int64_t(gm::SdCentre(t)), jj[i]}); });
              for (auto& x : th) x.join(); }
            auto prefix = [&](int k) { std::vector<gm::ref::Block> p; for (int t = 0; t < k; ++t) p.insert(p.end(), hb[t].begin(), hb[t].end()); return p; };
            int kd = -1; for (int k = 3; k < gm::kSdTriplets && kd < 0; ++k) if (gm::ref::meter(prefix(k), gm::kKhp, true).clip != "abstain") kd = k;
            double sdD[6] = {}; const bool pubD = kd > 0 && gm::Worker::Publishable(gm::ref::meter(prefix(kd), gm::kKhp, true), sdD);
            const gm::ref::Result fin = gm::ref::meter(prefix(gm::kSdTriplets), gm::kKhp, true); double sdF[6]; const bool pubF = gm::Worker::Publishable(fin, sdF);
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
            for (size_t i = 0; eOk && i < earlyA.size(); ++i) eOk = earlyA[i].shot == 1 && earlyA[i].trips == int(i) + 3 && sameRes(earlyA[i].res, gm::ref::meter(prefix(int(i) + 3), gm::kKhp, true));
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
                                 && resC.size() == 2 && sameRes(resC[0].second, gm::ref::meter(prefix(1), gm::kKhp, true)) && sameRes(resC[1].second, gm::ref::meter(prefix(3), gm::kKhp, true));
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
            // (e) P833g (SD R3a): the capture's SD staging read. Two triplets as P010 staging buffers (W x 3H, slot s at row s * H, padded pitch) of the frames above
            // with 60-row black bars (code 64) top and bottom: SubmitSdRaw == SubmitSd of the hand-cropped rows 60..420 (block list + table bit for bit);
            // the per-slot FNV-1a over the full slot rows and the active rect are in the log line; released is set (triplet 0), null = copied (triplet 1)
            {
                const size_t pitch = size_t(W) * 2 + 64; std::vector<std::vector<uint8_t>> stg(2, std::vector<uint8_t>(pitch * 3 * H, 0xee));
                std::array<std::array<fe::Img, 3>, 2> crop; std::vector<std::string> fnvs;
                for (int t = 0; t < 2; ++t) { std::string sums;
                    for (int s = 0; s < 3; ++s) { const fe::Img& f = fr[3 * t + s]; crop[t][s] = fe::Img{360, W, std::vector<float>(size_t(W) * 360)}; uint32_t h = 2166136261u;
                        for (int y = 0; y < H; ++y) { uint8_t* row = stg[t].data() + (size_t(gm::SdSlotRow(s, H)) + y) * pitch;
                            for (int x = 0; x < W; ++x) { const uint16_t c = (y < 60 || y >= 420) ? uint16_t(64) : uint16_t(f.v[size_t(y) * W + x]);
                                const uint16_t u = uint16_t(c << 6); row[2 * x] = uint8_t(u & 0xff); row[2 * x + 1] = uint8_t(u >> 8);
                                if (y >= 60 && y < 420) crop[t][s].v[size_t(y - 60) * W + x] = float(c); }
                            h = gm::Fnv1a(row, size_t(W) * 2, h); }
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
                                               && l.find("720x480, active rows 60:420 cols 0:720 (bars)") != std::string::npos && l.find(fnvs[size_t(t)]) != std::string::npos) { f = true; ++lines; }
                    lineOk = lineOk && f; }
                const bool eOk2 = accE == 2 && accH == 2 && rel.load() == 1 && bR.size() == 1 && bH.size() == 1 && !bH[0].second.empty() && sameList(bR[0].second, bH[0].second)
                                  && rR.size() == 1 && rH.size() == 1 && sameRes(rR[0].second, rH[0].second) && lineOk;
                check(eOk2, L"P833g grain meter SD staging read: SubmitSdRaw (P010, W x 3H, padded pitch, 60-row bars) == SubmitSd of the hand crops (rows 60..420) bit for bit; per-slot FNV + active rect logged; released set",
                      std::format(L"{} + {} accepted, released {}, {} blocks (hand {}), {} of 2 log lines match", accE, accH, rel.load(), bR.empty() ? 0 : bR[0].second.size(), bH.empty() ? 0 : bH[0].second.size(), lines));
                for (const auto& l : le) if (l.find("SD triplet") != std::string::npos) printf("  %.300s\n", l.c_str());
            }
        }
        // the strength rule (logic/picture/grain.h), known answer: sD = GrainStrength x level on the WHOLE sD. At the default 0.5 the
        // constants are bit for bit the old fixed 0.5 x level path (power-of-two scale: sD, 3 sD exactly half; sD^2, sD^2/2 exactly a quarter);
        // 1.0 = the measured level itself; a TEST-pinned sD (asIs) unchanged at any setting; out of range or unset (0) = the default.
        {
            namespace gq = pushmpc::grainmerge; namespace gr = pm::grain;
            const double lvF[6] = {1, 2.5, 3.25, 9.3143495813, 0.75, 6}; double sh[6], sf[6], sp[6], s0[6];
            gr::MergeStrength(lvF, gr::kStrengthDefault, false, sh); gr::MergeStrength(lvF, 1.0, false, sf); gr::MergeStrength(lvF, 1.7, true, sp);
            gr::MergeStrength(lvF, 0.0, false, s0);
            const gq::Consts cl = gq::MakeConsts(lvF, 64, 64), ch = gq::MakeConsts(sh, 64, 64), cf = gq::MakeConsts(sf, 64, 64), cp = gq::MakeConsts(sp, 64, 64);
            bool g6 = gr::kStrengthDefault == 0.5 && std::memcmp(cp.s2, cl.s2, sizeof cl.s2) == 0 && std::memcmp(cf.s2, cl.s2, sizeof cl.s2) == 0
                      && std::memcmp(s0, sh, sizeof sh) == 0;
            for (int b = 0; b < 6; ++b) g6 = g6 && ch.s2[b][3] == 0.5f * cl.s2[b][3] && ch.s2[b][2] == 0.5f * cl.s2[b][2] && ch.s2[b][0] == 0.25f * cl.s2[b][0] && ch.s2[b][1] == 0.25f * cl.s2[b][1] && ch.s2[b][3] > 0.0f;
            check(g6, L"grain strength: default 0.5 x level on all four constants (sD, 3 sD half; sD^2, sD^2/2 a quarter); 1.0 = the level; a TEST sD as is; unset = default",
                  std::format(L"band 3 level {:.9g} -> sD {:.9g}, 3 sD {:.9g}", cl.s2[3][3], ch.s2[3][3], ch.s2[3][2]));
            check(gr::StrengthOf(0.05) == 0.05 && gr::StrengthOf(2.0) == 2.0 && gr::StrengthOf(0.049) == 0.5 && gr::StrengthOf(2.01) == 0.5 && gr::StrengthOf(std::nan("")) == 0.5
                  && PUSHCORE_GRAIN_STRENGTH_DEFAULT == float(gr::kStrengthDefault),
                  L"grain strength range 0.05..2.0 (else the default); the ABI default PUSHCORE_GRAIN_STRENGTH_DEFAULT = the rule's default");
        }
}
