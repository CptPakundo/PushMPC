// gpu_hud_harness: HUD Lock's fidelity harness on the portable GPU engine (engines/gpu, gpu::Engine), the counterpart of
// engine/tools/pushcore_gpu_harness.cpp's synthetic HUD scenes for pushcore. The scenes are pushmpc/hud_scene.h's
// (448 x 256 by default), the colour path RgbToI420 -> the engine -> Yuv420ToRgba, the dumps mask.raw / dump.raw in the
// format tests/hud-lock-score.py scores (the run plan: tests/hud-lock-run-engine.sh).
//
// usage: gpu_hud_harness --scene S --hudlock 0|1|2 --multiplier M --fine K --frames N --dump D --out DIR [--engine gpu]
//                        [--size WxH] [--quality 0|1|2] [--device NAME]
//   --fine K        the scene at K times the rate (frame i shows time i / K): the ground truth run, with --multiplier 1
//   --multiplier M  M - 1 generated frames between real frames (1: none)
//   --dump D        every output of source frame >= D into dump.raw (generated frames between i - 1 and i carry source i
//                   and subframe 1..M-1, real frame i subframe 0)
// Prints HUDSCENE (the scene), ENGINE ran: (the engine and its Vulkan device; a run on anything else is not a test),
// HUD LOCK (asked, state, what the count found), DUMP. Exit 0 when every frame was made, 1 on an error, 3 (not tested) when the
// engine asked for is not this one (--engine other than gpu) or no Vulkan device answers.
// Frame generation as the GPU routes do it: motion both ways per pair, the cut guard (a cut pair shows its nearer real
// frame), Subtitle Hold off, no Dedup (the scenes' still opening would be dropped as duplicates).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "gpu_backend.h"
#if defined(__clang__)
#pragma float_control(push)
#pragma clang fp contract(off)
#endif
#include "../../../engines/portable/hud_planes.h"    // hudlock::FromTri (first path to the rule, which runs in the engine)
#include "../../../engine/include/pushmpc/hud_scene.h"
#if defined(__clang__)
#pragma float_control(pop)
#endif
#include "../../../logic/settings/core_wire.h"   // wire::Parse: the HudLock row's words, as every host reads them

using namespace pmvs;
using namespace pmvs::gpu;
namespace hs = pushmpc::hud::scene;

int main(int argc, char** argv)
{
    std::string sceneName = "logo", outDir, engine = "gpu", device;
    int hudLock = 2, mult = 2, fine = 1, frames = 84, quality = 1;
    long dumpFrom = -1;
    uint32_t W = 448, H = 256;
    for (int i = 1; i < argc; ++i) {
        const std::string k = argv[i];
        const char* v = i + 1 < argc ? argv[i + 1] : nullptr;
        auto take = [&]() { ++i; return std::string(v ? v : ""); };
        if (!v && k.rfind("--", 0) == 0) { std::printf("missing value for %s\n", k.c_str()); return 1; }
        if (k == "--scene") sceneName = take();
        else if (k == "--hudlock" || k == "--hud-lock") { int tri = pm::wire::kUnset; pm::wire::Parse(pm::settings::kTable[pm::settings::kRow_hudLock], std::string_view(take()), tri); hudLock = hudlock::FromTri(tri); }
        else if (k == "--multiplier") mult = std::max(1, std::atoi(take().c_str()));
        else if (k == "--fine") fine = std::max(1, std::min(16, std::atoi(take().c_str())));
        else if (k == "--frames") frames = std::max(2, std::atoi(take().c_str()));
        else if (k == "--dump") dumpFrom = std::atol(take().c_str());
        else if (k == "--out") outDir = take();
        else if (k == "--engine") engine = take();
        else if (k == "--quality") quality = std::atoi(take().c_str());
        else if (k == "--device") device = take();
        else if (k == "--size") { const std::string s = take(); unsigned w = 0, h = 0; if (std::sscanf(s.c_str(), "%ux%u", &w, &h) == 2) { W = w; H = h; } }
        else { std::printf("ignored option %s %s\n", k.c_str(), v ? v : ""); ++i; }
    }
    if (outDir.empty()) { std::printf("usage: gpu_hud_harness --scene S --hudlock 0|1|2 --multiplier M --fine K --frames N --dump D --out DIR [--engine gpu]\n"); return 1; }
    if (engine != "gpu") { std::printf("ENGINE ran: none (this harness drives the portable GPU engine; asked for %s)\n", engine.c_str()); return 3; }
    hs::HudScene sc;
    if (!sc.set(sceneName)) { std::printf("unknown scene %s\n", sceneName.c_str()); return 1; }
    sc.W = W; sc.H = H;
    {
        const auto m = sc.mask();
        size_t n = 0;
        for (uint8_t b : m) n += b;
        if (!hs::WriteMask(outDir + "/mask.raw", sc)) { std::printf("cannot write %s/mask.raw\n", outDir.c_str()); return 1; }
        std::printf("HUDSCENE %s %ux%u at %d fps (time step 1/%d frame), pan %.2f,%.2f px a frame from frame %.0f, overlay pixels %zu\n", sc.name.c_str(), W, H,
                    30 * fine, fine, sc.vx, sc.vy, sc.t0, n);
    }
    Config c;
    c.width = int(W); c.height = int(H); c.bits = 8;
    c.quality = quality;
    c.blockMatcherOnly = false; c.nvofHybrid = true;   // the routes' Auto (the block matcher where there is no NVIDIA optical flow)
    c.hudLock = hudLock;
    DeviceRequest req;
    req.device = device;
    if (const char* a = std::getenv("PUSHMPC_VK_ALLOW_CPU")) req.allowCpu = a[0] == '1';
    Engine e;
    std::string err;
    if (!e.Configure(c, req, err)) { std::printf("ENGINE ran: none (the portable GPU engine did not start: %s)\n", err.c_str()); return 3; }
    std::printf("ENGINE ran: gpu::Engine (PushMPC portable GPU engine, Vulkan compute) on %s; motion from %s\n", e.Device().Describe().c_str(), MotionSourceName(e.Motion()));
    std::printf("%s\n", e.HudLine().c_str());
    hs::DumpWriter dump;
    if (dumpFrom >= 0 && !dump.Open(outDir + "/dump.raw", W, H)) { std::printf("cannot write %s/dump.raw\n", outDir.c_str()); return 1; }
    const uint32_t cw = W / 2, ch = H / 2;
    std::vector<uint8_t> rgb, y, u, v, rgba;
    std::vector<uint8_t> oy(size_t(W) * H), ou(size_t(cw) * ch), ov(size_t(cw) * ch);
    int prevSlot = -1, prevPair = -1;
    uint64_t dumped = 0, generated = 0, cuts = 0;
    unsigned maxLocked = 0;
    for (int i = 0; i < frames; ++i) {
        sc.rgb(double(i) / double(fine), rgb);
        hs::RgbToI420(rgb, W, H, y, u, v);
        YuvView src;
        src.width = int(W); src.height = int(H); src.bits = 8;
        src.data[0] = y.data(); src.data[1] = u.data(); src.data[2] = v.data();
        src.stride[0] = ptrdiff_t(W); src.stride[1] = src.stride[2] = ptrdiff_t(cw);
        const int slot = e.Upload(src, err);
        if (slot < 0) { std::printf("SUBMIT FAILED at frame %d: %s\n", i, err.c_str()); return 1; }
        if (mult > 1 && prevSlot >= 0) {
            PairStats st;
            const int pair = e.Estimate(prevSlot, slot, prevPair, st, err);
            if (pair < 0) { std::printf("SUBMIT FAILED at pair %d: %s\n", i, err.c_str()); return 1; }
            if (prevPair >= 0) e.ReleasePair(prevPair);
            prevPair = pair;
            const int cut = DecideCut(st);
            cuts += cut ? 1 : 0;
            for (int j = 1; j < mult; ++j) {
                const float t = float(j) / float(mult);
                const int mode = cut ? (t < 0.5f ? 1 : 2) : 0;
                int out = -1;
                uint64_t ticket = 0;
                if (!e.Generate(pair, t, mode, out, ticket, err) || !e.Wait(ticket, err)) { std::printf("SUBMIT FAILED at pair %d phase %d: %s\n", i, j, err.c_str()); return 1; }
                YuvOut o;
                o.data[0] = oy.data(); o.data[1] = ou.data(); o.data[2] = ov.data();
                o.stride[0] = ptrdiff_t(W); o.stride[1] = o.stride[2] = ptrdiff_t(cw);
                e.Read(out, o);
                ++generated;
                if (dumpFrom >= 0 && i >= dumpFrom) {
                    hs::Yuv420ToRgba(oy.data(), W, ou.data(), ov.data(), cw, W, H, 8, rgba);
                    dump.Put(uint32_t(i), uint32_t(j), true, rgba);
                    ++dumped;
                }
            }
            maxLocked = std::max(maxLocked, e.Hud().locked);
        }
        if (dumpFrom >= 0 && i >= dumpFrom) {   // the real frame as every route outputs it (the source, unchanged)
            hs::Yuv420ToRgba(y.data(), W, u.data(), v.data(), cw, W, H, 8, rgba);
            dump.Put(uint32_t(i), 0, false, rgba);
            ++dumped;
        }
        if (prevSlot >= 0) e.ReleaseSlot(prevSlot);
        prevSlot = slot;
    }
    if (prevPair >= 0) e.ReleasePair(prevPair);
    if (prevSlot >= 0) e.ReleaseSlot(prevSlot);
    const HudStats h = e.Hud();
    std::printf("HUD LOCK asked %d state %u (0 off, 1 composing, 2 unavailable, 4 Auto: counting, not composing); locked pixels last %u max %u, moving %u; "
                "real frames learned %llu, generated frames composed %llu, stale %llu\n",
                hudLock, h.state, h.locked, std::max(maxLocked, h.maxLocked), h.moving, (unsigned long long)h.updates, (unsigned long long)h.composed, (unsigned long long)h.stale);
    if (dumpFrom >= 0) std::printf("DUMP %llu outputs of source >= %ld in dump.raw\n", (unsigned long long)dumped, dumpFrom);
    std::printf("RESULT %d source frames, %llu generated (x%d), %llu cut pairs\n", frames, (unsigned long long)generated, mult, (unsigned long long)cuts);
    return 0;
}
