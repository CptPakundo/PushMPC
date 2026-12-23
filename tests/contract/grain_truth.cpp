// Module "grain_truth": the processor's grain removal (engines/grain/reference.h) on the drawn truth set (tests/support/grain_scene.h), no card: it holds every rule of
// the set; without the alignment the same scene is red where the picture moves fast, so it can fail. One scene: 10 bit with grain. 8 bit and clean film are the engines' runs.
#include "logic_test.h"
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
    auto unaligned = [](gr::Plan p) {   // the neighbours as they are: the plan's own steps for a centre nobody waits for, then the merge
        std::vector<gr::Step> s = p.watch; s.insert(s.end(), p.steps.begin() + ptrdiff_t(p.quiet) - 1, p.steps.end()); p.steps = std::move(s); return p; };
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
