// portable_grain_test.cpp: portable_test's rows on film grain removal by the processor (engines/portable/portable_grain.h)
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <tuple>
#include <vector>
#include "backend.h"
#include "portable_backend.h"
#include "cleaned.h"
#include "../support/grain_scene.h"
#include "../support/grain_slow.h"

using namespace pmvs;
using namespace pmvs::portable;
#define CHECK(cond, ...) do { if (cond) ++passed; else { ++failed; std::printf("FAIL %s:%d: %s | ", __FILE__, __LINE__, #cond); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

// Film grain removal in front of the engine, as VapourSynth has it (cleaned.h), on the drawn truth set (tests/support/grain_scene.h) at SD: every real picture is the reference's, so
// each shot is closer to the clean picture; a clean film comes back byte for byte, its colour always; the made pictures stay in their places; at x1 nothing else is done. And the
// verdict at the open: a film it cannot do in time is off before its first picture, with both numbers. Its rate decides that here, so the row holds on every machine
void TestGrain(int& passed, int& failed)
{
    namespace gs = grain_scene; namespace gr = pm::grain;
    for (const auto& [h, bits, grain, k] : { std::tuple{ 480, 8, 5.0, 2 }, std::tuple{ 576, 10, 5.0, 1 }, std::tuple{ 480, 8, 0.0, 2 }, std::tuple{ 480, 10, 0.0, 1 } }) {
        const gs::Scene scene(720, h, gr::StorageOf(uint32_t(bits)), grain); const int last = gs::Scene::pictures() - 1, w = scene.width(); const size_t luma = scene.pitch() * size_t(h), all = luma * 3 / 2;
        std::vector<std::vector<uint8_t>> film; for (int i = 0; i <= last; ++i) { film.emplace_back(all); std::memcpy(film.back().data(), scene.drawn(i), luma); for (size_t j = luma; j < all; ++j) film.back()[j] = uint8_t(bits > 8 && j % 2 ? 1 : (j * 3 + size_t(i) * 5) % 251); }
        const auto planes = [&](auto& v, auto* p) { v.data[0] = p; v.data[1] = p + luma; v.data[2] = p + luma * 5 / 4; v.stride[0] = ptrdiff_t(scene.pitch()); v.stride[1] = v.stride[2] = ptrdiff_t(scene.pitch() / 2); };
        std::deque<std::vector<uint8_t>> outs; std::vector<bool> made; PortableBackend<int> be; Cleaned<int, YuvView> clean; Pipeline<int> pipe; std::string err, wrong;
        Config c; c.width = w; c.height = h; c.bits = bits; CHECK(be.engine.Configure(c, err), "grain: %s", err.c_str()); clean.engine = &be; be.adds = k > 1; be.srcFrames = last + 1;
        clean.source = [&](int64_t s, YuvView& v) { if (s > last) return false; planes(v, std::as_const(film[size_t(s)]).data()); v.width = w; v.height = h; v.bits = bits; return true; };
        be.source = [&](int64_t s, YuvView& v) { return clean.Picture(s, v); };
        be.alloc = [&](YuvOut& o, int& f) { f = int(outs.size()); outs.emplace_back(all); made.push_back(false); planes(o, outs.back().data()); return true; };
        be.tag = [&](int64_t, bool generated, int f) { made[size_t(f)] = generated; };
        gr::Wish wish; wish.on = true; wish.levels.emplace(); gs::Scene::levels(grain, wish.levels->data()); wish.fps = 0.01;
        gpu::OpenGrainStage(clean.stage, uint32_t(w), uint32_t(h), scene.store(), wish, gpu::kProcessor); CHECK(clean.stage.later() == 1, "grain: %s", clean.stage.front.line().c_str());
        pipe.Init(k, last + 1, 417083); pipe.Reset(); be.grid = &pipe.GridOf(); pipe.SetLookahead(be.Lookahead() + clean.stage.later()); clean.End(last + 1, err);
        gs::Judge judge(scene, 4); int colour = 0, off = 0;
        for (int64_t n = 0; n <= int64_t(last) * k; ++n) {
            int64_t from, to; pipe.Requests(n, from, to); const auto r = pipe.Produce(n, from, clean, 10000); if (!r.ok || r.repeated) { wrong += r.err + " repeated or missing; "; continue; }
            off += made[size_t(r.frame)] != (n % k != 0); if (n % k) continue;
            const auto& o = outs[size_t(r.frame)]; judge.take(int(n / k), o.data(), scene.pitch()); colour += std::memcmp(o.data() + luma, film[size_t(n / k)].data() + luma, all - luma) != 0; }
        const std::string line = clean.stage.front.line(); std::printf("  grain on the processor, x%d: %s; %s", k, line.c_str(), judge.text().c_str());
        CHECK(judge.ok() && wrong.empty() && !colour && !off && line.rfind("grain removal: on, strength 0.50, on the processor, ", 0) == 0, "grain x%d: %d with another colour, %d of the wrong kind; %s", k, colour, off, wrong.c_str());
        CHECK(be.engine.Stat().pairs == (k > 1 ? uint64_t(last) : 0), "grain x%d: motion searched for %llu pairs", k, (unsigned long long)be.engine.Stat().pairs);
    }
    {   // what a film took is what the next plan counts with, a measured figure; three slow ones take it off
        constexpr int kW2 = 480, kH2 = 270; std::string why; gr::Wish wish; wish.on = true; const std::vector<uint8_t> flat(size_t(kW2) * kH2, 100); double ms = 0; int centres = 0;
        { auto own = pmvs::portable::OpenGrain(kW2, kH2, gr::kNv12, wish, why); CHECK(own && why.empty(), "grain: %s", why.c_str()); const double sd[gr::kBands] = {}; const gr::Remover::Centre c{ { 0, 1, 2 }, gr::MakeMergeConsts(sd, kW2, kH2, gr::kNv12), gr::Work::Merge };
          const double from = pm::MonoS(), cold = double(pm::measure::kColdFor) / double(pm::measure::kSecond); for (int warm = 0; warm < 2 * int(pm::measure::kLeastTimes); warm += pm::MonoS() - from > cold, ++centres) own->take(2, { flat.data(), kW2 }, &c);
          ms = own->ms(); }
        const pm::GrainMs next = pmvs::portable::GrainOn(kW2, kH2, wish, why); std::printf("  grain: %d centres, %.2f ms, the next plan counts %.2f ms\n", centres, ms, next.ms);
        CHECK(next.off == 1 && next.processor && next.ms > 0.3 * ms && next.ms < 3 * ms, "grain: a film's %.2f ms, the next plan counts %.2f (off %.2f)", ms, next.ms, next.off);
        wish.fps = 24; CHECK(pm::test::GrainFilms("", 100) > 0 && pmvs::portable::GrainOn(kW2, kH2, wish, why).ms == 0 && why.rfind("too slow here: 100.0 ms a picture, ", 0) == 0, "grain: three slow films: '%s'", why.c_str());
    }
    pm::grain::Wish wish; wish.on = true; std::string why; const auto takes = [&](int w, int h, double fps) { why.clear(); wish.fps = fps; return pmvs::portable::GrainOn(w, h, wish, why); };
    const pm::GrainMs sd = takes(720, 480, 0.01), large = takes(1920, 1080, 0.01);
    CHECK(sd.ms > 0 && sd.off > 1 && large.ms > 5 * sd.ms, "grain: an estimate of this machine's own, by the size: %.2f and %.2f ms, %.2f times off at most", sd.ms, large.ms, sd.off);
    const double fps = 0.85 * 1000 / std::sqrt(sd.ms * large.ms);   // a film with room for the small picture and none for the large one
    const pm::GrainMs fits = takes(720, 480, fps); CHECK(fits.ms > 0 && why.empty(), "grain: SD at %.1f fps: %s", fps, why.c_str());
    pm::grain::Stage<int> stage; wish.fps = fps; gpu::OpenGrainStage(stage, 1920, 1080, gr::kNv12, wish, gpu::kProcessor); const std::string line = stage.front.line(); std::printf("  1080p at %.1f fps: %s\n", fps, line.c_str());
    CHECK(!stage.later() && line.rfind("grain removal: off, too slow here: ", 0) == 0 && line.find(" ms a picture, ") != line.npos && line.find(" ms are left for it") != line.npos && takes(1920, 1080, fps).ms == 0, "grain: 1080p: %s", line.c_str());
}
