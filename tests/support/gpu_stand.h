// gpu_stand.h: what gpu_test's files share (tests/e2e/vs_gpu_*test.cpp): a drawn picture that moves, the one Vulkan device, an engine on it, and a module's run on that device
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "../../base/env.h"
#include "gpu_backend.h"
#include "../contract/logic_test.h"   // the one runner: modules, CHECK_MSG, the verdict line
#include "../../routes/vapoursynth/tests/yuv_pic.h"

using namespace pmvs;
using namespace pmvs::gpu;

// a smooth, textured picture: f(x, y) evaluated anywhere (sub-pixel motion is exact), shifted by (dx, dy)
inline double Tex(double x, double y)
{
    return 128 + 50 * std::sin(x * 0.11 + y * 0.03) * std::cos(y * 0.07 - x * 0.02) + 30 * std::sin(x * 0.031 + 1.7) * std::sin(y * 0.043 + 0.4)
         + 20 * std::sin((x + 2 * y) * 0.21);
}
inline Pic Make(int w, int h, int bits, double dx, double dy, int variant = 0)
{
    Pic f(w, h, bits);
    const double s = double(1 << (bits - 8));
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            // variant 1: another scene (blocky noise of 6 px cells, nothing a vector can match)
            auto cellNoise = [](int cx, int cy) { uint32_t hsh = uint32_t(cx) * 73856093u ^ uint32_t(cy) * 19349663u; hsh ^= hsh >> 13; hsh *= 0x5bd1e995u; hsh ^= hsh >> 15; return double(30 + (hsh % 200)); };
            const double v = variant ? cellNoise(int(std::floor((x - dx) / 6.0)), y / 6) : Tex(x - dx, y - dy);
            f.At(0, x, y) = uint16_t(std::clamp(std::lround(v * s), 0L, long((1 << bits) - 1)));
        }
    for (int i = 1; i < 3; ++i)
        for (int y = 0; y < f.PH(i); ++y)
            for (int x = 0; x < f.PW(i); ++x) {
                const double v = 128 + (i == 1 ? 20 : -15) * std::sin((2 * x - dx) * 0.05 + (2 * y - dy) * 0.04 + variant);
                f.At(i, x, y) = uint16_t(std::clamp(std::lround(v * s), 0L, long((1 << bits) - 1)));
            }
    return f;
}
inline std::string g_device, g_why;   // the device asked for (the timings tool's --device), why none was found

// the Vulkan device every module and the timings tool run on, picked once
inline const auto& Device()
{
    static const auto ctx = [] {
        const auto list = Context::List(g_why);
        for (size_t i = 0; i < list.size(); ++i) std::printf("  device %zu: %s\n", i, list[i].Describe().c_str());
        if (const char* v = pm_env("PUSHMPC_VK_DEVICE"); v && g_device.empty()) g_device = v;   // another card, by the word the players take
        DeviceRequest r; r.device = g_device; r.allowCpu = true;
        auto c = Context::Get(r, g_why);
        if (c) std::printf("gpu_test on %s%s\n", c->Info().Describe().c_str(), c->OpticalFlow() ? " (VK_NV_optical_flow)" : "");
        return c;
    }();
    return ctx;
}

inline bool MakeEngine(Engine& e, Config c, std::string& err)
{
    DeviceRequest r;
    r.device = g_device;
    r.allowCpu = true;
    return e.Configure(c, r, err);
}

// a module's checks on the one device (none: skipped); modules run in name order, so each checks the validation-layer
// errors it caused itself
template <class Run> void OnDevice(logic_test::Counts& lt_counts_, Run run)
{
    const auto& ctx = Device();
    if (!ctx) { logic_test::Skip(lt_counts_, "no Vulkan device (" + g_why + ")"); return; }
    const uint64_t before = ctx->ValidationErrors();
    run();
    const uint64_t ve = ctx->ValidationErrors() - before;
    CHECK_MSG(ve == 0, "validation errors: %llu", (unsigned long long)ve);
}

// the pictures of a film the store learns from: the account's cold seconds, then enough of them
struct FilmLength {
    static constexpr int kTimed = 24;   // by then a film has times: they are read when the place of a job in its ring comes round again, and the ring is shorter
    int n = 0, warm = 0; double t0 = 0;
    bool more() const { return warm < 2 * int(pm::measure::kLeastTimes) + 24; }   // twice the least: a picture another program held up is left out; some are still under way at the end
    void operator++() { if (++n == kTimed) t0 = pm::MonoMs(); warm += n > kTimed && pm::MonoMs() - t0 > pm::measure::kColdFor / 1e4; }
};
// a film of one picture at x1 through an engine set up like that, as long as the store needs to learn from it
inline bool PlayAtOne(Engine& e, const Config& c, const YuvView& v, const YuvOut& to, std::string& err)
{
    bool played = MakeEngine(e, c, err);
    for (FilmLength i; played && i.more(); ++i) { int n = -1; uint64_t tk = 0; const int s = e.Upload(v, err); played = s >= 0 && e.Real(s, n, tk, err) && e.Wait(tk, err); if (played) e.Read(n, to); e.ReleaseSlot(s); }
    return played;
}
