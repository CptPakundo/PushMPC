// Module "grain": contract checks of grain removal's pure parts: logic/picture/grain.h (the strength rule) and the grain meter's
// (logic/picture/grain_meter.h, grain_tiles.h): the pieces of the SD path, moved from auto_test (GRAIN-S2); the tile path's layout; the back end. Synthetic data only; no
// GPU; what is made of it for a whole film: grain_film.cpp. The arms on reference frames run only when PUSHMPC_TEST_GRAIN_TILES names them (else counted as skipped, logic_test::Skip).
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
#include "../../engines/grain/worker.h"

static std::string narrow(const std::wstring& w) { std::string s; for (wchar_t c : w) s += c < 128 ? char(c) : '?'; return s; }

LOGIC_MODULE(grain) {
    {   // the plan (logic/picture/grain_plan.h): what runs for a picture size, in which order, over how many pixels; read step by step as an engine runs it
        namespace gr = pm::grain; using gr::Do; using gr::How; using gr::Shader;
        struct Size { uint32_t w, h; bool aligned; int passes, shared; };   // shared: the searches dealt out to 16 threads a tile (the sizes where a level has few tiles)
        // aligned: 22 for the seeds (3 tiles, 2 times 8; none for a small picture), 12 a pyramid (3), and per neighbour 4 levels (4 + 3 x 14), 9 to refine, 1 flow, 1 warp; 1 counts the cut, 4 merge
        for (const Size& z : {Size{3840, 2160, true, 22 + 3 * 12 + 2 * (46 + 9 + 2) + 1 + 4, 6}, Size{1920, 1080, true, 177, 12}, Size{2048, 858, true, 177, 12}, Size{720, 480, true, 177 - 22, 18}, Size{720, 576, true, 177 - 22, 18}, Size{720, 358, true, 177 - 22, 18}, Size{960, 400, false, 2 + 1 + 4, 0}}) {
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
            replay(p.steps, p.quiet); replay(p.steps, p.steps.size());
            CHECK_MSG(wrong.empty(), "%u x %u: %s", z.w, z.h, wrong.c_str());
            for (const gr::Step& s : p.steps) { passes += s.what == Do::Run; shared += s.what == Do::Run && s.shader == Shader::GaPickP_PK_L16; }
            CHECK_MSG(p.aligned == z.aligned && passes == z.passes && shared == z.shared, "%u x %u: aligned %d, %d passes, %d shared searches", z.w, z.h, int(p.aligned), passes, shared);
            // the shown picture: with every level 0 the centre's copy is all that is written to it
            auto shown = [&](const std::vector<gr::Step>& steps, size_t n, Do what) { int c = 0; for (size_t k = 0; k < n; ++k) for (const gr::Use& u : steps[k].uses) c += u.id == gr::kShown && steps[k].what == what; return c; };
            CHECK(shown(p.steps, p.quiet, Do::Copy) == 1 && shown(p.steps, p.quiet, Do::Run) == 0 && shown(p.steps, p.steps.size(), Do::Run) == 1);
            CHECK_MSG(p.quiet == 1, "%u x %u: a picture nothing is taken out of takes %zu steps, not its copy alone", z.w, z.h, p.quiet);
            uint64_t bytes = 0; for (size_t i = gr::kOwn; i < p.res.size(); ++i) { const gr::Resource& r = p.res[i]; bytes += uint64_t(r.w) * r.h * (r.form == gr::Form::Data ? 1 : r.form == gr::Form::R32F ? 4 : r.form == gr::Form::RG32F ? 8 : 16); }
            std::printf("  grain plan %u x %u: %d passes, %zu own pictures and buffers, %.0f MB, %zu sets of constants\n", z.w, z.h, passes, p.res.size() - gr::kOwn, double(bytes) / (1 << 20), p.consts.size());
        }
        const gr::Plan p = gr::MakePlan(2048, 858, gr::kNv12); gr::AlignConsts tile{}; std::memcpy(&tile, p.consts[p.steps[p.quiet].consts].data(), sizeof tile);   // the seed's tile is moved inside a smaller picture
        CHECK(tile.W == 512 && tile.H == 512 && tile.OX == 1184 && tile.OY == 346 && tile.store.toCode == 4.0f);
    }
    // the auto_test row form (check(ok, what, detail)) on this harness, so the moved rows stay as they were
    auto check = [&](bool ok, const std::wstring& what, const std::wstring& detail = L"") {
        logic_test::Report(lt_counts_, ok, narrow(what).c_str(), __FILE__, __LINE__, narrow(detail)); };
        // P810g (grain SD path R1): SD size test, active rect, pow2 crop, 2x2 label, SD seed (s784.py seed_fix)
        {
            namespace gm = pushmpc::grainmeter;
            wprintf(L"\n[P810g: grain meter SD path pieces]\n");
            check(gm::IsSd(720, 480) && gm::IsSd(720, 576) && !gm::IsSd(1920, 1080) && !gm::IsSd(3840, 2160) && !gm::IsSd(1280, 720) && !gm::IsSd(768, 576)
                  && !gm::IsSd(960, 540) && !gm::IsSd(1024, 576),
                  L"grain meter SD: 720x480 and 720x576 SD; 1080p, 4K and 768x576 .. 1280x720 stay on the tile path");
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
        // P826g (grain SD path R2): a small picture is measured whole, its flat blocks labelled by their 2x2 cell. Synthetic 448x320: every rule is the same as at 720x480 at 2 fifths of the
        // work (waves everywhere, so that the motion is exact, + iid noise sigma 3, integer codes)
        {
            namespace gm = pushmpc::grainmeter; namespace fe = pushmpc::grainmeter::ref::fe;
            auto bitsD = [](double a, double b) { return std::bit_cast<uint64_t>(a) == std::bit_cast<uint64_t>(b); };
            auto sameList = [&](const std::vector<gm::ref::Block>& a, const std::vector<gm::ref::Block>& b) {
                if (a.size() != b.size()) return false;
                for (size_t i = 0; i < a.size(); ++i) { const gm::ref::Block& x = a[i]; const gm::ref::Block& y = b[i];
                    if (!(bitsD(x.pb, y.pb) && std::bit_cast<uint32_t>(x.fm) == std::bit_cast<uint32_t>(y.fm) && bitsD(x.ge, y.ge) && bitsD(x.lvl, y.lvl) && x.t == y.t && x.j == y.j)) return false; }
                return true; };
            constexpr int W = 448, H = 320, kBar = 40, NF = 3;
            std::vector<fe::Img> fr(NF);
            for (int f = 0; f < NF; ++f) { std::mt19937_64 r(826000 + uint64_t(f)); std::normal_distribution<double> nd(0.0, 3.0); fr[f] = fe::Img{H, W, std::vector<float>(size_t(W) * H)};
                for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x)
                    fr[f].v[size_t(y) * W + x] = float(std::clamp(std::rint(400.0 + 2.0 * y / 3.0 + 30.0 * (std::sin(x / 8.0) + std::sin(y / 8.0)) + nd(r)), 0.0, 1023.0)); }
            {   // identity: the SD unit against itself: seeds 0, pb and fm exactly 0; a picture under 208 px: no blocks (no crash)
                std::vector<int64_t> jj, js; const fe::Unit u = fe::frontUnitSd(fr[1], fr[1], fr[1], jj);
                bool id = !u.fb.empty() && jj.size() == u.fb.size() && u.seed[0][0] == 0 && u.seed[0][1] == 0 && u.seed[1][0] == 0 && u.seed[1][1] == 0;
                for (size_t i = 0; id && i < u.fb.size(); ++i) id = u.pb[i] == 0.0 && u.fm[i] == 0.0f && jj[i] >= 0 && jj[i] < 4;
                const fe::Img sm{160, 160, std::vector<float>(size_t(160) * 160, 500.0f)}; const fe::Unit us = fe::frontUnitSd(sm, sm, sm, js);
                check(id && us.fb.empty() && js.empty(), L"grain meter SD unit identity: a picture against itself: seeds 0, pb and fm exactly 0, labels 0..3; 160x160: no blocks",
                      std::format(L"{} flat blocks", u.fb.size()));
            }
            // a look out of the engine's buffer: P010 with a padded pitch and 40 black rows above and below = the hand-cropped rows between them, block for block; 8 bit is four codes a step
            {
                const size_t pitch = size_t(W) * 2 + 64; std::vector<uint8_t> stg(pitch * 3 * H, 0xee), eight(size_t(W) * 3 * H); std::array<fe::Img, 3> crop;
                for (int s = 0; s < 3; ++s) { crop[size_t(s)] = fe::Img{H - 2 * kBar, W, std::vector<float>(size_t(W) * (H - 2 * kBar))};
                    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) { const bool bar = y < kBar || y >= H - kBar; const uint16_t c = bar ? uint16_t(64) : uint16_t(fr[size_t(s)].v[size_t(y) * W + x]), u = uint16_t(c << 6);
                        std::memcpy(&stg[(size_t(gm::SdSlotRow(s, H)) + size_t(y)) * pitch + size_t(x) * 2], &u, 2); eight[(size_t(s) * H + size_t(y)) * W + size_t(x)] = uint8_t(c >> 2); if (!bar) crop[size_t(s)].v[size_t(y - kBar) * W + x] = float(c); } }
                const gm::Look look = gm::LookOf(7, gm::LayoutOf(W, H, gm::Sample::P010), stg.data(), pitch), nv = gm::LookOf(7, gm::LayoutOf(W, H, gm::Sample::NV12), eight.data(), size_t(W));
                std::vector<int64_t> cell; std::vector<gm::ref::Block> hand; const fe::Unit u = fe::frontUnitSd(crop[1], crop[0], crop[2], cell); fe::blocksOf(u, 7, [&](size_t i) { return cell[i]; }, hand);
                check(look.part.y0 == kBar && look.part.y1 == H - kBar && look.part.x1 == W && look.Any() && !hand.empty() && sameList(gm::Measured(look, 0), hand) && *nv.At(0, 1) == (*look.At(0, 1) >> 2 << 2),
                      L"grain meter: a small picture's look (P010, padded pitch, bars) is measured as the rows between the bars, bit for bit", std::format(L"rows {}..{}, {} blocks", look.part.y0, look.part.y1, hand.size()));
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
        // P384 (grain_tiles.h): the tile layout of the offline reference (P359 tiles.json)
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
        }
        {
            namespace gm = pushmpc::grainmeter;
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
        // P386: the back end's own self-test; the reference tiles (P359 dump: PUSHMPC_TEST_GRAIN_TILES = its tiles-u16.raw) give the reference tool's per-band table
        // (grain_meter_ref.cpp --front + back end, rule G3: P365 out-G3.txt)
        {
            namespace gm = pushmpc::grainmeter;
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
            if (!tp) logic_test::Skip(lt_counts_, "the grain meter's maths on the reference tiles: PUSHMPC_TEST_GRAIN_TILES unset (the P359 tiles-u16.raw dump of a real clip; the one test pass)", 4);
            else if (raw.empty()) check(false, L"grain meter: reference tiles (PUSHMPC_TEST_GRAIN_TILES) not readable");
            else {
                {
                    // identity arm: a tile against itself: seeds 0, every flat block's pb and fm exactly 0
                    gm::ref::fe::Img G{512, 512, std::vector<float>(size_t(512) * 512)};
                    for (size_t i = 0; i < G.v.size(); ++i) G.v[i] = float(uint16_t(raw[2 * i] | (raw[2 * i + 1] << 8)));
                    const gm::ref::fe::Unit u = gm::ref::fe::frontUnit(G, G, G, false);
                    bool id = !u.fb.empty() && u.seed[0][0] == 0 && u.seed[0][1] == 0 && u.seed[1][0] == 0 && u.seed[1][1] == 0;
                    for (size_t i = 0; i < u.fb.size(); ++i) id = id && u.pb[i] == 0.0 && u.fm[i] == 0.0f;
                    check(id, L"grain meter front end identity: a reference tile against itself: seeds 0, pb and fm exactly 0", std::format(L"{} flat blocks", u.fb.size()));
                }
                struct Want { int n, nt, n5, dec; double sigma; const char* st; const char* so; double lv; };
                const Want want[6] = { { 60, 4, 5, 1, 9.1601672389, "grain", "grain", 9.1601672389 }, { 785, 4, 9, 1, 9.2526340394, "grain", "grain", 9.2526340394 },
                                       { 178, 4, 9, 1, 9.3143495813, "grain", "grain", 9.3143495813 }, { 17, 4, 2, 0, 8.7772254192, "", "grain(from 320-448)", 9.3143495813 },
                                       { 0, 0, 0, 0, NAN, "", "grain(from 320-448)", 9.3143495813 }, { 0, 0, 0, 0, NAN, "", "grain(from 320-448)", 9.3143495813 } };
                // P432 block bars, fast vs verbatim per unit (pb, ge rel 1e-4; fm abs 1e-4; flat lists and lvl exact). A unit's misses are accepted
                // only when its first diverging search differs at float-level cost ties alone (verbatim best vs second-best rel gap <= 1e-6)
                {
                    auto tileOf = [&](int sl, int j) { gm::ref::fe::Img im{512, 512, std::vector<float>(size_t(512) * 512)};
                        const uint8_t* p = raw.data() + (size_t(sl) * 16 + j) * 512 * 512 * 2; for (size_t i = 0; i < im.v.size(); ++i) im.v[i] = float(uint16_t(p[2 * i] | (p[2 * i + 1] << 8))); return im; };
                    std::vector<gm::ref::Block> all; int miss = 0, missTie = 0, badUnits = 0, flipUnits = 0, blocks = 0; double mpb = 0, mge = 0, mfm = 0;
                    for (int u = 0; u < 64; ++u) {
                        const int t = u / 16, j = u % 16; const auto G = tileOf(3 * t + 1, j), A = tileOf(3 * t, j), B = tileOf(3 * t + 2, j);
                        std::vector<gm::ref::fe::Rec> rv, rf;
                        const auto V = gm::ref::fe::frontUnit(G, A, B, false, 1, &rv), F = gm::ref::fe::frontUnit(G, A, B, false, 2, &rf);
                        gm::ref::fe::blocksOf(F, t, [j](size_t) { return int64_t(j); }, all);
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
                    // the table of these blocks; ruling 12-05 17:40 for the fast front end: counts, states, clip exact, levels <= 0.01
                    const gm::ref::Result r = gm::ref::meter(all, gm::kKhp, true); double dl = 0, ds = 0; bool st = r.clip == "grain" && r.gated == 1364 && r.ruleDrops == 324 && r.clippedLo == 0 && r.clippedHi == 0;
                    for (int m = 0; m < 6; ++m) { const gm::ref::Band& e = r.b[m]; const Want& q = want[m];
                        st = st && e.n == q.n && e.nTrip == q.nt && e.nTiles5 == q.n5 && int(e.decidable) == q.dec && e.state == q.st && e.stateOut == q.so && (std::isnan(q.sigma) == std::isnan(e.sigma));
                        dl = std::max(dl, std::fabs(e.levelOut - q.lv)); if (!std::isnan(q.sigma)) ds = std::max(ds, std::fabs(e.sigma - q.sigma)); }
                    check(st && dl <= 0.01 && ds <= 0.01, L"grain meter: reference tiles -> the tool's per-band table (n, states, clip, limits exact; sigma, level within 0.01)", std::format(L"level diff {:.3g}, sigma diff {:.3g}", dl, ds));
                    std::printf("  %s\n", gm::FormatResult(r).c_str());
                    // the film's memory on the same looks: a round of the first three says grain, its level inside the table's interval, from fewer tiles
                    std::deque<gm::Look> round; const gm::Layout l = gm::LayoutOf(2048, 2048, gm::Sample::U16Codes); std::vector<uint8_t> buffer(size_t(l.BufferW()) * size_t(l.BufferH()) * 2); int tiles = 0; gm::Film film;
                    for (int t = 0; t < gm::kLooks; ++t) { for (int s = 0; s < 3; ++s) for (int j = 0; j < 16; ++j) for (int y = 0; y < 512; ++y)
                            std::memcpy(buffer.data() + (size_t(s) * 2048 + size_t(j / 4) * 512 + size_t(y)) * 4096 + size_t(j % 4) * 1024, raw.data() + ((size_t(3 * t + s) * 16 + size_t(j)) * 512 + size_t(y)) * 1024, 1024);
                        round.push_back(gm::LookOf(t, l, buffer.data(), 4096)); }
                    bool more = true, same = true; for (const int j : gm::PlacesOf(round)) { if (!more) break; gm::Film::Blocks b; for (const gm::Look& k : round) if (k.worth[size_t(j)].Any()) { const auto one = gm::Measured(k, j); b.insert(b.end(), one.begin(), one.end()); ++tiles;
                            std::vector<const gm::ref::Block*> of; for (const auto& x : all) if (x.t == k.picture && x.j == j) of.push_back(&x); same = same && of.size() == one.size(); for (size_t i = 0; same && i < one.size(); ++i) same = of[i]->pb == one[i].pb && of[i]->fm == one[i].fm && of[i]->lvl == one[i].lvl; }
                        more = film.Place(b); }
                    film.End(); const double lv = film.Now().level[1]; check(same && film.Now().word == gm::Film::Word::Grain && tiles <= 24 && std::fabs(lv - want[1].lv) < 0.5, L"grain meter: a round of the reference looks measures the same blocks and says the same grain from fewer tiles", std::format(L"{} tiles, level {:.3f}", tiles, lv));
                }
            }
        }
}
