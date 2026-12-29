// Module "grain_truth": the processor's grain removal (engines/grain/reference.h) on the drawn truth set (tests/support/grain_scene.h), no card: it holds every rule of
// the set; without the alignment the same scene is red where the picture moves fast, so it can fail. One scene: 10 bit with grain. 8 bit and clean film are the engines' runs.
// Module "grain_kernels": its long rows (engines/grain/kernels.h), bit for bit against the same steps written out one pixel after the other, and its threads (base/rows.h RowCrew).
#include "logic_test.h"
#include <atomic>
#include <chrono>
#include <memory>
#include <thread>
#include "../support/grain_scene.h"

LOGIC_MODULE(grain_truth) {
    namespace gs = grain_scene; namespace gr = pm::grain;
    constexpr int kW = 768, kH = 512, kThreads = 4;   // the smallest height with a seed's tile
    constexpr int kFast = int(gs::kPans.size()) - 1;
    const gs::Scene scene(kW, kH, gr::kP010, 5);
    // these shots of the scene through a plan; the judge takes what it shows
    auto run = [&](gr::Plan plan, std::initializer_list<int> shots) {
        gr::Reference engine(std::move(plan), scene.store(), kThreads); gs::Judge judge(scene, 0); std::vector<uint8_t> out(scene.pitch() * kH);
        for (int shot : shots) for (int i = shot * gs::kShot; i < (shot + 1) * gs::kShot; ++i) {
            const bool ends = i == 0 || i == gs::Scene::pictures() - 1; if (!ends) engine.run({scene.raw(i - 1), scene.raw(i), scene.raw(i + 1)}, {out.data(), scene.pitch()}, scene.merge(), scene.work());
            judge.take(i, ends ? scene.drawn(i) : out.data(), scene.pitch()); }
        std::printf("%s", judge.text().c_str()); return judge;
    };
    auto unaligned = [](gr::Plan p) {   // the neighbours as they are, where the warp would have laid them, then what comes behind the alignment
        auto last = std::find_if(p.steps.rbegin(), p.steps.rend(), [](const gr::Step& s) { return s.shader == gr::Shader::GmWarp && s.what == gr::Do::Run; }).base(); std::vector<gr::Step> s(p.steps.begin(), p.steps.begin() + ptrdiff_t(p.quiet));
        const auto codes = std::find_if(p.steps.begin(), p.steps.end(), [&](const gr::Step& x) { return x.shader == gr::Shader::GaCodesIn && x.uses[0].id == gr::kCentre && x.groups[0] == (p.w + 7) / 8; });   // a whole picture's codes, moved by nothing
        for (const gr::Step& w : p.steps) if (w.what == gr::Do::Run && w.shader == gr::Shader::GmWarp) { gr::Step c = *codes; for (const gr::Use& u : w.uses) if (u.how == gr::How::Write) c.uses.back().id = u.id; else if (u.id < gr::kShown) c.uses[0].id = u.id; s.push_back(c); }
        s.insert(s.end(), last, p.steps.end()); p.steps = std::move(s); return p; };
    const gr::Plan whole = gr::MakePlan(kW, kH, scene.store()); const auto right = run(whole, {0, 1, 2, kFast}); CHECK_MSG(right.ok(), "%s", right.text().c_str());
    const auto control = run(unaligned(whole), {0, kFast}); CHECK_MSG(control.shot(0).all.closer() && !control.shot(kFast).all.closer(), "without the alignment the fast pan has to fail, and only where it moves: %s", control.text().c_str());
    for (int lines : {480, 576, 358}) {   // small pictures, the last one cropped: no seed. Light grain: closer to the truth than unaligned in every band where it moves, on a still picture at most 0.1 dB behind
        const gs::Scene small(720, lines, gr::kNv12, 2); const gr::Plan plan = gr::MakePlan(720, uint32_t(lines), small.store()); std::vector<gs::Judge> both;
        for (const gr::Plan& p : {plan, unaligned(plan)}) { gr::Reference engine(p, small.store(), kThreads); gs::Judge& judge = both.emplace_back(small, 0); std::vector<uint8_t> out(small.pitch() * size_t(lines));
            for (int i = 2; i < gs::Scene::pictures(); i += gs::kShot) { engine.run({small.raw(i - 1), small.raw(i), small.raw(i + 1)}, {out.data(), small.pitch()}, small.merge(), small.work()); judge.take(i, out.data(), small.pitch()); } }   // one picture a pan
        for (int pan = 0; pan <= kFast; ++pan) for (int b = 0; b < gr::kBands; ++b) { const double is = both[0].shot(size_t(pan)).band[size_t(b)].out, was = both[1].shot(size_t(pan)).band[size_t(b)].out;
            CHECK_MSG(pan ? is < was : is <= was * std::pow(10.0, 0.01), "720 x %d, pan %g, band %d: %+.2f dB against unaligned", lines, gs::kPans[size_t(pan)], b, 10 * std::log10(was / is)); } }
    {   // the judge itself: the first two pictures as they went in, the rest missing
        gs::Judge judge(scene, kThreads); for (int i : {0, 1}) judge.take(i, scene.drawn(i), scene.pitch());
        CHECK(!judge.ok() && !judge.all() && !judge.nearReference() && !judge.shot(0).all.closer() && judge.kept());
    }
}

LOGIC_MODULE(grain_kernels) {
    namespace k = pm::grain::kernels; namespace gr = pm::grain; grain_scene::Random of{11};
    constexpr int W = 75, H = 40, B = int(gr::kBlock), NX = W / B - 1, NY = H / B - 1;   // a width that no vector fills
    auto drawn = [&](size_t n, double by, double from) { std::vector<float> v(n); for (float& x : v) x = float(from + by * of.unit()); return v; };
    const std::vector<float> a = drawn(size_t(W) * H, 900, 64), b = drawn(a.size(), 900, 64); std::vector<k::F2> field(size_t(NX) * NY); for (k::F2& f : field) f = {float(9 * of.unit() - 4.5), float(9 * of.unit() - 4.5)};   // far enough to leave the picture
    auto same = [](const std::vector<float>& x, const std::vector<float>& y) { return x.size() == y.size() && !std::memcmp(x.data(), y.data(), x.size() * sizeof(float)); };
    const k::Field moves(field.data(), NX, NY, W); const gr::kernels::Costs cost{gr::kReachFine, W / B, 0.257f, 0.98f}; std::vector<float> row(W), want(W), down(W), right(W);
    for (int y = 0; y < H; ++y) {
        moves.row(y, down.data(), right.data()); bool right_ = true;
        for (int x = 0; x < W; ++x) { const k::F2 f = k::Between(field.data(), NX, NY, (float(y) - gr::math::TILEC) / k::kCell, (float(x) - gr::math::TILEC) / k::kCell); right_ = right_ && f.x == down[size_t(x)] && f.y == right[size_t(x)]; }
        CHECK_MSG(right_, "the motions of row %d", y);
        auto at = [&](int x, float& sy, float& sx) { sy = std::clamp(float(y) + down[size_t(x)], 0.0f, float(H - 1)); sx = std::clamp(float(x) + right[size_t(x)], 0.0f, float(W - 1)); };
        for (int x = 0; x < W; ++x) { float sy, sx; at(x, sy, sx); want[size_t(x)] = k::BicubicAt(b.data(), W, H, sy, sx); }
        k::BicubicRow(b.data(), W, H, y, down.data(), right.data(), row.data()); CHECK_MSG(same(row, want), "bicubic, row %d", y);
        for (int x = 0; x < W; ++x) { float sy, sx; at(x, sy, sx); const int y0 = std::min(int(sy), H - 2), x0 = std::min(int(sx), W - 2); const float ay = sy - float(y0), ax = sx - float(x0), *p = &b[size_t(y0) * W + size_t(x0)], *q = p + W;
            volatile float one = p[0] * (1.0f - ay) * (1.0f - ax), two = q[0] * ay * (1.0f - ax), three = p[1] * (1.0f - ay) * ax, four = q[1] * ay * ax; volatile float sum = one + two; sum = sum + three; want[size_t(x)] = sum + four; }
        k::BilinearRow(b.data(), W, H, y, down.data(), right.data(), row.data()); CHECK_MSG(same(row, want), "bilinear, row %d", y);
    }
    for (const int R : {1, gr::kReachFine, gr::kReachCoarse}) {   // every block at every offset, the picture's edge repeated; then the least of each tile
        const int n = 2 * R + 1, BX = W / B, BY = H / B; std::vector<float> sums(size_t(n) * n * BX * BY), each(sums.size()), own; const k::Sums s(a.data(), b.data(), W, H, R); for (int by = 0; by < s.rows(); ++by) s.row(by, own, sums.data());
        for (int q = 0; q < n * n; ++q) for (int by = 0; by < BY; ++by) for (int bx = 0; bx < BX; ++bx) { volatile float sum = 0;
            for (int y = by * B; y < (by + 1) * B; ++y) for (int x = bx * B; x < (bx + 1) * B; ++x) { const float d = a[size_t(y) * W + size_t(x)] - b[size_t(std::clamp(y + q / n - R, 0, H - 1)) * W + size_t(std::clamp(x + q % n - R, 0, W - 1))]; volatile float dd = d * d; sum = sum + dd; }
            each[size_t(q * BY + by) * BX + size_t(bx)] = sum; }
        CHECK_MSG(same(sums, each), "the sums at reach %d", R);
        k::Costs c = cost; c.R = R; for (int ty = 0; ty < NY; ++ty) { std::vector<float> least(NX), at(NX); auto from = [&](int q) { return &each[size_t(q * BY + ty) * BX]; }; k::PickRow(c, NX, from, least.data(), at.data());
            for (int x = 0; x < NX; ++x) { int best = 0; for (int q = 1; q < n * n; ++q) if (c(from(q) + x, q) < c(from(best) + x, best)) best = q;
                CHECK_MSG(int(at[size_t(x)]) == best && least[size_t(x)] == c(from(best) + x, best), "reach %d, tile %d,%d: offset %d for %d", R, x, ty, int(at[size_t(x)]), best); } }
    }
    {   // equal costs everywhere: the first offset, as the shader takes it
        const std::vector<float> flat(size_t(W) * H, 300.0f); constexpr int R = gr::kReachFine, n = 2 * R + 1; std::vector<float> sums(size_t(n) * n * (W / B) * (H / B)), own, least(NX), at(NX, -1.0f); const k::Sums s(flat.data(), flat.data(), W, H, R); for (int by = 0; by < s.rows(); ++by) s.row(by, own, sums.data());
        k::PickRow(k::Costs{R, W / B, 0.0f, 1.0f}, NX, [&](int q) { return &sums[size_t(q * (H / B)) * (W / B)]; }, least.data(), at.data()); CHECK(std::all_of(at.begin(), at.end(), [](float q) { return q == 0.0f; }));
    }
    // the crew: every row once in every pass, whatever the shares, also after it slept; more threads than rows
    for (const int threads : {1, 2, 5, 16}) { pm::RowCrew crew(threads); bool once = crew.threads() == threads;
        for (int pass = 0; pass < 3000; ++pass) { std::vector<int> seen(size_t(1 + pass % 97)); if (pass % 1000 == 999) std::this_thread::sleep_for(std::chrono::milliseconds(20));
            crew(int(seen.size()), 1 + pass % 5, [&](int from, int to) { for (int y = from; y < to; ++y) ++seen[size_t(y)]; }); once = once && std::all_of(seen.begin(), seen.end(), [](int n) { return n == 1; }); }
        CHECK_MSG(once, "a crew of %d", threads);
        // a share that throws, the caller's or another's: it comes out at the caller, nobody works on that pass any more, and the next one is whole
        bool whole = true; int came = 0; for (int pass = 0; pass < 300; ++pass) { std::vector<int> seen(97); { const std::vector<int> gone(97, 1); try { crew(97, 1, [&](int from, int to) { for (int y = from; y < to; ++y) if (gone[size_t(y)] && y == pass % 97) throw y; std::this_thread::yield(); }); } catch (int y) { came += y == pass % 97; } }
            crew(97, 1, [&](int from, int to) { for (int y = from; y < to; ++y) ++seen[size_t(y)]; }); whole = whole && std::all_of(seen.begin(), seen.end(), [](int n) { return n == 1; }); }
        CHECK_MSG(whole && came == 300, "a crew of %d: %d of 300 throws came out, the passes behind them whole: %d", threads, came, int(whole)); }
    {   // two callers of one crew, all its threads inside the first one's pass, where they get no turn: the other's pass waits for none of them; and a pass inside another
        pm::RowCrew crew(3); std::atomic<int> stand{ 0 }; std::atomic<bool> go{ false }, late{ false }; const auto till = std::chrono::steady_clock::now() + std::chrono::seconds(5); const auto wait = [&](auto there) { while (!there()) { if (std::chrono::steady_clock::now() > till) { late = true; return; } std::this_thread::yield(); } };
        std::thread one([&] { crew(3, 1, [&](int from, int to) { for (; from < to; ++from) { ++stand; wait([&] { return go.load(); }); } }); }); wait([&] { return stand == 3; });
        std::vector<int> rows(64); crew(64, 1, [&](int from, int to) { for (int y = from; y < to; ++y) ++rows[size_t(y)]; }); go = true; one.join();
        CHECK_MSG(!late && std::all_of(rows.begin(), rows.end(), [](int n) { return n == 1; }), "%d threads stand still in one caller's pass: the other's waited for them: %d", stand.load(), int(late));
        std::vector<std::atomic<int>> cells(64 * 64); crew(64, 1, [&](int from, int to) { for (int y = from; y < to; ++y) crew(64, 1, [&](int a, int b) { for (int x = a; x < b; ++x) ++cells[size_t(y * 64 + x)]; }); }); CHECK(std::all_of(cells.begin(), cells.end(), [](const std::atomic<int>& n) { return n == 1; }));
    }
    for (const int threads : {1, 4}) {   // work nobody waits for: told to end, no share is begun any more, and the next passes are none; until then every row once. Its own threads begin as they are told
        static std::atomic<int> began; began = 0; std::atomic<bool> ends{ false }; std::atomic<int> once{ 0 }, late{ 0 }, passes{ 0 }; const int kRows = 1080;
        { pm::RowCrew crew(threads, { &ends, [] { ++began; } }); crew(kRows, [&](int from, int to) { once += to - from; });
          crew(kRows, [&](int from, int to) { if (ends) ++late; else if (from <= kRows / 2 && to > kRows / 2) ends = true; std::this_thread::yield(); }); crew(kRows, [&](int, int) { ++passes; }); }
        CHECK_MSG(once == kRows && late < threads && !passes && began == threads - 1, "a crew of %d told to end: %d of %d rows before, %d shares begun after the word, %d in the next pass, %d threads began as told", threads, once.load(), kRows, late.load(), passes.load(), began.load()); }
    {   // two films at once: one crew for both; it goes with the last of them
        std::atomic<int> most{ 0 }, now{ 0 }; std::atomic<bool> once{ true }; auto a = pm::RowCrew::Of(4); std::weak_ptr<pm::RowCrew> seen = a; CHECK(a == pm::RowCrew::Of(4) && a != pm::RowCrew::Of(3) && a->threads() == 4);
        const auto film = [&] { const auto crew = pm::RowCrew::Of(4); for (int pass = 0; pass < 500; ++pass) { std::vector<int> rows(64); (*crew)(64, 1, [&](int from, int to) { const int n = ++now; for (int m = most; n > m && !most.compare_exchange_weak(m, n);) {} for (int y = from; y < to; ++y) ++rows[size_t(y)]; std::this_thread::yield(); --now; });
            if (!std::all_of(rows.begin(), rows.end(), [](int n) { return n == 1; })) once = false; } };
        std::thread one(film), two(film); one.join(); two.join(); CHECK_MSG(once && most <= 5, "two films on one crew of 4: every row once %d, %d at work at most, the second film's own thread with them", int(once), most.load()); a.reset(); CHECK(seen.expired());
    }
}
