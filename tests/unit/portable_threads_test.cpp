// portable_threads_test.cpp: portable_test's row on the threads of the processor's engine (base/rows.h RowCrew): those that get no turn, as on a full PC, hold no picture up. Whoever is there makes
// it, to the byte as with all of them
#include <atomic>
#include <chrono>
#include <cstdio>
#include <optional>
#include <string>
#include <thread>
#include <vector>
#include "portable_engine.h"
#include "../support/held_threads.h"

using namespace pmvs::portable;
#define CHECK(cond, ...) do { if (cond) ++passed; else { ++failed; std::printf("FAIL %s:%d: %s | ", __FILE__, __LINE__, #cond); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

void TestThreads(int& passed, int& failed)
{
    {   // told to end: the motion search leaves no field, a trial no figure; not told: both as ever
        constexpr int W = 320, H = 192; std::atomic<bool> ends{ false }; veyra::portable::Gray g; g.width = W; g.height = H; g.px.resize(size_t(W) * H); for (size_t i = 0; i < g.px.size(); ++i) g.px[i] = uint8_t(i * 7);
        const auto p = veyra::portable::Pyramid::of(std::move(g), 4); veyra::portable::MotionSettings s; s.ends = &ends; const veyra::portable::MotionEstimator est(s);
        const bool field = !est.estimate(p, p).empty(), figure = Calibrate(W, H, 8, 2, 1, { &ends }).genMs > 0; ends = true;
        CHECK(field && figure && est.estimate(p, p).empty() && Calibrate(W, H, 8, 2, 1, { &ends }).genMs == 0, "a field %d, a figure %d before the word", int(field), int(figure));
    }
#ifdef PM_HELD_THREADS
    constexpr int W = 384, H = 224, kThreads = 4, kMostMs = 5000, kSettleMs = 300; bool late = false; size_t stood = 0;
    const auto film = [&](bool held) {
        std::vector<uint8_t> in[3], out[3]; for (int i = 0; i < 3; ++i) in[i].assign(size_t(W) * H / (i ? 4 : 1), 128), out[i] = in[i];
        std::vector<std::vector<uint8_t>> all; Engine e; Config c; c.width = W; c.height = H; c.threads = kThreads; std::string err; CHECK(e.Configure(c, err), "configure: %s", err.c_str());
        const auto next = [&](int n) {   // a texture that moves
            for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) { const int at = x + 4 * n; in[0][size_t(y) * W + x] = uint8_t(((at * 7 + y * 3) & 127) + ((at / 16 + y / 16) & 1 ? 40 : 60)); }
            YuvView v; v.width = W; v.height = H; YuvOut o; for (int i = 0; i < 3; ++i) { v.data[i] = in[i].data(); o.data[i] = out[i].data(); v.stride[i] = o.stride[i] = i ? W / 2 : W; }
            CHECK(e.Push(v, n > 0, err), "push: %s", err.c_str()); if (!e.HavePair()) return;
            e.Generate(0.5f, o); for (const auto& p : out) all.push_back(p);
        };
        next(0); next(1); std::this_thread::sleep_for(std::chrono::milliseconds(kSettleMs));   // its threads are there, and asleep
        std::optional<pm::test::HeldThreads> none; if (held) { none.emplace(kMostMs); stood = none->stood(); }
        next(2); next(3); if (held) late = none->late();
        return all;
    };
    const auto want = film(false), got = film(true);
    CHECK(!late && stood >= size_t(kThreads - 1), "threads that get no turn: %zu stood still, a picture waited for them: %d", stood, int(late));
    CHECK(want.size() == 9 && got == want, "threads that get no turn: %zu planes, others than with all of them", got.size());
#else
    (void)passed; (void)failed; std::printf("NOT EXERCISED: threads that get no turn: only on Windows, built with MSVC\n");
#endif
}
