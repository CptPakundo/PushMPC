// Module "grain_back": what putting grain back has to know: how much of it removal took (GmShare's count, logic/picture/grain.h Amounts) and how coarse it is (grain_meter.h Likes), on drawn
// noise; and the grain that is laid (logic/picture/grain_back.h, grain_lay.h). How near the first two come to the truth on the drawn truth set: --tool grain_back.
#include "logic_test.h"
#include "../support/grain_scene.h"
#include "../../logic/picture/grain_back.h"
#include "../../logic/picture/grain_meter.h"
#include <thread>

namespace {
namespace gs = grain_scene; namespace gr = pm::grain; namespace gm = pushmpc::grainmeter; namespace fe = pushmpc::grainmeter::ref::fe;
using gm::ref::Likes;
constexpr double Likes::* kLikes[] = {&Likes::across1, &Likes::across2, &Likes::down1, &Likes::down2};

fe::Img Less(const fe::Img& a, const fe::Img& b) { fe::Img o = a; for (size_t i = 0; i < o.v.size(); ++i) o.v[i] = a.v[i] - b.v[i]; return o; }
fe::Img Noise(int w, int h, uint64_t seed, const gs::Taps& taps, double sigma)
{
    gs::Random of{seed}; const std::vector<double> n = gs::DrawnNoise(w, h, of, taps); fe::Img o{h, w, std::vector<float>(n.size())}; for (size_t i = 0; i < n.size(); ++i) o.v[i] = float(sigma * n[i]); return o;
}
// the likeness of the samples of `n` (no blocks, no second picture): what there is to find
Likes Found(const std::vector<double>& n, int w, int h)
{
    auto apart = [&](int dy, int dx) { double s = 0; for (int y = 0; y < h - dy; ++y) for (int x = 0; x < w - dx; ++x) s += n[size_t(y) * w + x] * n[size_t(y + dy) * w + x + dx]; return s / (double(h - dy) * (w - dx)); };
    const double v = apart(0, 0); return {1, apart(0, 1) / v, apart(0, 2) / v, apart(1, 0) / v, apart(2, 0) / v};
}
}  // namespace

LOGIC_MODULE(grain_back) {
    constexpr int kSide = 512; constexpr size_t kPitch = kSide * sizeof(uint16_t); constexpr double kLevel = 5;
    static_assert(8192.0 * 8192 / (gr::math::SHARE_STEP * gr::math::SHARE_STEP) * (gr::math::SHARE_ONE * 2 / 3 + 1) < 4294967296.0, "the share of one band fits in its word");
    const gr::Plan plain = gr::MakePlan(kSide, kSide, gr::kP010), asked = gr::MakePlan(kSide, kSide, gr::kP010, true);
    CHECK(!plain.share && asked.share && plain.quiet == asked.quiet && plain.consts == asked.consts && plain.watch == asked.watch
          && std::equal(plain.res.begin(), plain.res.end(), asked.res.begin()) && asked.res.size() == plain.res.size() + 1   // the plan without the share is the one with it, less its end
          && std::equal(plain.steps.begin(), plain.steps.end(), asked.steps.begin()) && asked.steps.size() == plain.steps.size() + 2);

    // three pictures of one brightness with grain, as P010
    auto picture = [&](uint64_t seed, double mean) { const fe::Img n = Noise(kSide, kSide, seed, {}, kLevel); std::vector<uint16_t> p(n.v.size()); for (size_t i = 0; i < p.size(); ++i) p[i] = uint16_t(uint32_t(std::lround(mean + n.v[i])) << 6); return p; };
    struct Out { std::vector<uint16_t> shown; gr::ShareWords words; };
    auto run = [&](const gr::Plan& plan, const std::vector<uint16_t>& a, const std::vector<uint16_t>& g, const std::vector<uint16_t>& b) {
        gr::Reference engine(plan, gr::kP010, 4); Out o{std::vector<uint16_t>(g.size()), {}}; double level[gr::kBands], sd[gr::kBands]; std::fill_n(level, gr::kBands, kLevel); gr::MergeStrength(level, gr::kStrengthDefault, false, sd);
        engine.run({{{a.data(), kPitch}, {g.data(), kPitch}, {b.data(), kPitch}}}, {o.shown.data(), kPitch}, gr::MakeMergeConsts(sd, kSide, kSide, gr::kP010), gr::Work::Merge);
        if (plan.share) o.words = *engine.at<gr::ShareWords>(plan.share);
        return o; };
    const double levels[gr::kBands] = {kLevel, kLevel, kLevel, kLevel, kLevel, kLevel}; double took[gr::kBands];
    const auto g = picture(1, 400), a = picture(2, 400), b = picture(3, 400), other = picture(4, 800); constexpr int kBand = 2; constexpr uint32_t kSeen = kSide / 8 * (kSide / 8);
    {   // neighbours that are the centre are taken whole, weights 1 and 1: two thirds of the energy is gone, a deviation of 0.816
        const Out o = run(asked, g, g, g); gr::Amounts(levels, o.words, 0, took);
        CHECK_MSG(o.words.band[kBand].seen == kSeen && std::abs(took[kBand] / kLevel - std::sqrt(2.0 / 3)) < 1e-3, "share, weights 1 and 1: %.4f of the level, %u pixels seen", took[kBand] / kLevel, o.words.band[kBand].seen);
        for (int k = 0; k < gr::kBands; ++k) CHECK_MSG(took[k] == took[kBand], "share: band %d was not in the picture, so it has its neighbour's: %.3f", k, took[k]);
        gr::Amounts(levels, {}, 0, took); CHECK_MSG(std::all_of(took, took + gr::kBands, [](double v) { return v == 0; }), "share: nothing counted, %.3f", took[kBand]);
        CHECK(gr::math::Taken(0, 0) == 0);
    }
    {   // the share changes nothing that is shown; at a cut nothing is taken
        const Out with = run(asked, a, g, b), without = run(plain, a, g, b), cut = run(asked, other, g, b); gr::Amounts(levels, cut.words, 0, took);
        CHECK_MSG(with.shown == without.shown && with.shown != g && with.words.band[kBand].seen == kSeen, "share: the shown picture is another with it");
        CHECK_MSG(cut.shown == g && std::all_of(took, took + gr::kBands, [](double v) { return v == 0; }), "share at a cut: %.3f", took[kBand]);
    }
    {   // stored in whole steps twice, half of the energy taken and laid again: as strong as it was, in 8 bit under the weakest grain too
        constexpr double kStep = 4, kWeak = 2; gr::ShareWords half{}; for (auto& b : half.band) b = {uint32_t(gr::math::SHARE_ONE / 2), 1}; const double weak[gr::kBands] = {kWeak, kWeak, kWeak, kWeak, kWeak, kWeak}; gr::Amounts(weak, half, kStep, took);
        gs::Random of{5}; const double lay = gr::ToLay(took[0], kStep); double all = 0; constexpr int kMany = 200000;
        for (int i = 0; i < kMany; ++i) { const double light = 400 + 100 * of.unit(), left = kStep * std::round((light + kWeak * std::sqrt(0.5) * of.normal()) / kStep), is = kStep * std::round((left + lay * of.normal()) / kStep); all += (is - light) * (is - light); }
        CHECK_MSG(std::abs(std::sqrt(all / kMany) / kWeak - 1) < 0.03, "grain of %g codes in steps of %g, half taken and put back: %.3f", kWeak, kStep, std::sqrt(all / kMany));
    }
    // the grain that is laid, at the film's size and over: as strong as asked, no lighter or darker, as fine as it was measured (at twice the size neighbours twice as far apart are as alike)
    for (const double s : {1.0, 1.5, 2.0, 3.0}) for (const gs::Taps& t : {gs::Taps{}, gs::Taps{0.5, 0.0604}, gs::Taps{0.25, 0.5}}) {
        const Likes want = t.likes(); constexpr uint32_t kFilm = 320; constexpr double kAsked = 5; const uint32_t w = uint32_t(kFilm * s); const int to = int(std::lround(s));
        gr::Back back{{kAsked, kAsked, kAsked, kAsked, kAsked, kAsked}, want.across1, want.down1, kFilm, kFilm}; const gr::Grid grid = gr::GridOf(back, w, w); const std::vector<float> tile = gr::GrainTile(grid);
        const gr::LayConsts c = gr::MakeLayConsts(back, grid, 417083, gr::Light::Sdr, 0, w, w); std::vector<double> v(size_t(w) * w); gs::BackJudge::Grain every, seams;
        for (uint32_t y = 0; y < w; ++y) for (uint32_t x = 0; x < w; ++x) { const double g = v[size_t(y) * w + x] = gr::GrainAt(c, tile.data(), int(x), int(y), 500); every.add(g); if (x % c.cell < c.over || y % c.cell < c.over) seams.add(g); }
        CHECK_MSG(std::abs(every.spread() / kAsked - 1) < 0.05 && std::abs(every.mean() / kAsked) < 0.1 && std::abs(seams.spread() / every.spread() - 1) < 0.05, "laid at %g times: spread %.3f of %g, mean %.3f, at the cells' seams %.3f", s, every.spread(), kAsked, every.mean(), seams.spread());
        auto apart = [&](int dy, int dx) { double sum = 0; size_t n = 0; for (int y = 0; y + dy < int(w); ++y) for (int x = 0; x + dx < int(w); ++x, ++n) sum += v[size_t(y) * w + x] * v[size_t(y + dy) * w + x + dx]; return sum / double(n) / (every.square / double(every.n)); };
        if (s == to) CHECK_MSG(std::abs(apart(0, to) - want.across1) <= std::max(0.05, 0.15 * want.across1) && std::abs(apart(to, 0) - want.down1) <= std::max(0.05, 0.15 * want.down1), "laid at %g times: alike %.3f across %.3f down, measured %.3f %.3f", s, apart(0, to), apart(to, 0), want.across1, want.down1);
        CHECK(gr::GrainAt(c, tile.data(), 3, 5, 64) == 0 && gr::GrainAt(c, tile.data(), 3, 5, 940) == 0);   // black bars and white stay
    }
    {   // a picture's pattern is its film time's alone; a made picture has the nearer film picture's
        const std::vector<float> tile = gr::GrainTile({}); const gr::Back back{{1, 1, 1, 1, 1, 1}, 0, 0, 64, 64}; double own = 0, other_ = 0;
        const auto at = [&](int64_t film, int i) { return double(gr::GrainAt(gr::MakeLayConsts(back, {}, film, gr::Light::Sdr, 0, 64, 64), tile.data(), i % 64, i / 64, 500)); };
        for (int i = 0; i < 64 * 64; ++i) { const double v = at(417083, i); own += v * v; other_ += v * at(834166, i); } CHECK_MSG(std::abs(other_) < 0.1 * own, "two film pictures have one pattern: %.3f", other_ / own);
        CHECK(gr::FilmOf(0, 100, 40) == 0 && gr::FilmOf(0, 100, 60) == 100 && gr::FilmOf(0, 100, 100) == 100 && gr::FilmOf(INT64_MIN, 100, 60) == 100 && gr::FilmOf(500, 100, 60) == 100);
    }
    // how coarse: the centre's noise drawn with taps across and down, the neighbours' moved by half a pixel, which makes theirs coarser; all blocks through the meter's back end
    struct Kind { const char* name; gs::Taps taps; };
    for (const Kind& k : {Kind{"even", {}}, Kind{"filtered", {0.5, 0.0604}}, Kind{"filtered the other way", {0.0604, 0.5}}}) {
        auto half = [&](uint64_t seed) { fe::Img n = Noise(kSide, kSide, seed, k.taps, kLevel), o = n; for (int y = 0; y < kSide; ++y) for (int x = 0; x < kSide; ++x) o.v[size_t(y) * kSide + x] = (n.at(y, x) + n.at(y, (x + 1) % kSide)) / 2; return o; };
        const fe::Img centre = Noise(kSide, kSide, 11, k.taps, kLevel), d0 = Less(half(12), centre), d1 = Less(half(13), centre); std::vector<gm::ref::Block> two, one; fe::Img light = d0; for (float& v : light.v) v += 3;
        for (int y = 0; y < kSide; y += fe::kBlock) for (int x = 0; x < kSide; x += fe::kBlock) { const int64_t t = y / 128, j = x / 128; two.push_back({25, 0, 0, 400, t, j, fe::likesOf(light, d1, y, x)}); one.push_back({25, 0, 0, 400, t, j, fe::likesOf(d0, d0, y, x)}); }
        const Likes is = gm::ref::meter(two, gm::kKhp, true).likes, naive = gm::ref::meter(one, gm::kKhp, true).likes, want = k.taps.likes();
        bool near_ = is.same == 1; for (auto of : kLikes) near_ = near_ && std::abs(is.*of - want.*of) <= std::max(0.05, 0.15 * want.*of);
        CHECK_MSG(near_, "coarseness, %s noise: across %.3f %.3f down %.3f %.3f, drawn %.3f %.3f %.3f %.3f", k.name, is.across1, is.across2, is.down1, is.down2, want.across1, want.across2, want.down1, want.down2);
        if (k.taps.across == 0) CHECK_MSG(naive.across1 > 0.1, "coarseness of one neighbour's difference has to be wrong, or this proves nothing: %.3f", naive.across1);
        std::printf("  coarseness, %s noise: %.3f %.3f %.3f %.3f, drawn %.3f %.3f %.3f %.3f\n", k.name, is.across1, is.across2, is.down1, is.down2, want.across1, want.across2, want.down1, want.down2);
    }
}

// The truth set against what the engine and the meter say, per pan and band. Grain left = what is shown less the clean pictures put through the same motion and weights.
LOGIC_TOOL(grain_back)
{
    if (argc < 4) { std::printf("logic_test --tool grain_back <width> <height> <8 or 10> <grain> [tap across] [tap down] [threads]\n"); return 2; }
    const int w = std::atoi(argv[0]), h = std::atoi(argv[1]), bits = std::atoi(argv[2]), threads = argc > 6 ? std::atoi(argv[6]) : 4; const size_t n = size_t(w) * h;
    const gs::Taps taps{argc > 4 ? std::atof(argv[4]) : 0, argc > 5 ? std::atof(argv[5]) : 0}; const gs::Scene scene(w, h, bits == 8 ? gr::kNv12 : gr::kP010, std::atof(argv[3]), taps); const gr::Storage& st = scene.store();
    const Likes kernel = taps.likes(); std::printf("BACK %dx%d %d bit grain %g taps %g %g, likeness drawn %.3f %.3f %.3f %.3f\n", w, h, bits, scene.grain(), taps.across, taps.down, kernel.across1, kernel.across2, kernel.down1, kernel.down2);
    gr::Reference engine(gr::MakePlan(uint32_t(w), uint32_t(h), st, true), st, threads); const gr::Plan& plan = engine.plan();
    auto codes = [&](int i) { fe::Img o{h, w, std::vector<float>(n)}; for (size_t k = 0; k < n; ++k) o.v[k] = float(scene.sample(scene.drawn(i), k)) * st.toCode; return o; };
    auto clean = [&](int i) { return fe::Img{h, w, scene.truth(i)}; };
    for (size_t shot = 0; shot < gs::kPans.size(); ++shot) {
        struct Band { double in = 0, left = 0, error = 0; size_t n = 0; } band[gr::kBands]; gr::ShareWords sum{}; std::vector<gm::ref::Block> blocks; Likes found; int pictures = 0;
        for (int i = int(shot) * gs::kShot + 1; i < int(shot + 1) * gs::kShot - 1; ++i, ++pictures) {
            std::vector<uint8_t> out(scene.pitch() * h); std::vector<fe::Img> flow[2]; int beside = 0;
            engine.begin({scene.raw(i - 1), scene.raw(i), scene.raw(i + 1)}, {out.data(), scene.pitch()}, scene.merge());
            for (const gr::Step& s : gr::StepsOf(plan, gr::Work::Merge)) { engine.go(s);
                if (s.what == gr::Do::Run && s.shader == gr::Shader::GmWarp) { const float* f = engine.at<float>(s.uses[1].id); auto& to = flow[beside++]; to.assign(2, fe::Img{h, w, std::vector<float>(n)}); for (size_t k = 0; k < n; ++k) { to[0].v[k] = f[2 * k]; to[1].v[k] = f[2 * k + 1]; } } }
            if (beside != 2) { std::printf("unaligned: no motion to put the clean pictures through\n"); return 1; }
            const gr::ShareWords& words = *engine.at<gr::ShareWords>(plan.share); for (int b = 0; b < gr::kBands; ++b) { sum.band[b].taken += words.band[b].taken; sum.band[b].seen += words.band[b].seen; }
            const fe::Img in = codes(i), t = clean(i), t0 = fe::warp_bic(clean(i - 1), flow[0][0].v, flow[0][1].v), t1 = fe::warp_bic(clean(i + 1), flow[1][0].v, flow[1][1].v); std::vector<double> grain(n);
            for (size_t k = 0; k < n; ++k) grain[k] = double(in.v[k]) - t.v[k];
            engine.weights([&](int y, int x, int, float w0, float w1) { const size_t k = size_t(y) * w + x; const double is = double(scene.sample(out.data() + size_t(y) * scene.pitch(), size_t(x))) * st.toCode;
                const double through = (t.v[k] + double(w0) * t0.v[k] + double(w1) * t1.v[k]) / (1.0 + w0 + w1); Band& b = band[gr::math::BandOf(t.v[k])];
                b.in += grain[k] * grain[k]; b.left += (is - through) * (is - through); b.error += (is - t.v[k]) * (is - t.v[k]); ++b.n; });
            const Likes f = Found(grain, w, h); for (auto of : kLikes) found.*of += f.*of;
            // the meter on the same three pictures, tile by tile as the product takes them (a small picture whole)
            const gm::Layout layout = gm::LayoutOf(w, h, gm::Sample::P010); const fe::Img before = codes(i - 1), after = codes(i + 1); gm::Box box[gm::kTiles]; const int tiles = layout.Boxes(0, box); std::vector<std::vector<gm::ref::Block>> per(size_t(tiles), std::vector<gm::ref::Block>{}); std::atomic<int> next = 0; std::vector<std::thread> all;
            auto cut = [&](const fe::Img& p, const gm::Box& b) { fe::Img o{b.h, b.w, std::vector<float>(size_t(b.w) * b.h)}; for (int y = 0; y < b.h; ++y) std::copy_n(&p.v[size_t(b.y + y) * w + b.x], b.w, &o.v[size_t(y) * b.w]); return o; };
            for (int k = 0; k < threads; ++k) all.emplace_back([&] { for (int j; (j = next++) < tiles;) { const fe::Img c = cut(in, box[j]), p = cut(before, box[j]), q = cut(after, box[j]);
                if (layout.sd) { std::vector<int64_t> jj; const fe::Unit u = fe::frontUnitSd(c, p, q, jj); fe::blocksOf(u, i, [&](size_t m) { return jj[m]; }, per[j]); } else fe::blocksOf(fe::frontUnit(c, p, q, false), i, [&](size_t) { return int64_t(j); }, per[j]); } });
            for (auto& x : all) x.join();
            for (const auto& p : per) blocks.insert(blocks.end(), p.begin(), p.end());
        }
        const gm::ref::Result meter = gm::ref::meter(blocks, gm::kKhp, true); Likes every; for (const auto& b : blocks) every += b.likes;   // every: without the motion gate
        for (auto of : kLikes) { found.*of /= pictures; every.*of /= every.same; }
        std::printf(" pan %4.1f\n", gs::kPans[shot]);
        for (int b = 0; b < gr::kBands; ++b) { const Band& q = band[b]; if (!q.n) { std::printf("  band %d: no pixel\n", b); continue; }
            double level[gr::kBands], took[gr::kBands], chain[gr::kBands]; const double in = q.in / double(q.n), left = q.left / double(q.n), whole = std::max(0.0, in - q.error / double(q.n)), truth = std::sqrt(std::max(0.0, in - left)); std::fill_n(level, gr::kBands, std::sqrt(in)); gr::Amounts(level, sum, st.toCode, took);
            for (int k = 0; k < gr::kBands; ++k) level[k] = meter.b[k].levelOut;
            gr::Amounts(level, sum, st.toCode, chain); const double level_ = level[b];
            std::printf("  band %d: came %.3f left %.3f | took %.3f (whole error %.3f) | share says %.3f %+.1f%% | spread with it %+.1f%% | level %.3f %s n %d, chain %.3f %+.1f%%\n", b, std::sqrt(in), std::sqrt(left), truth, std::sqrt(whole), took[b], 100 * (took[b] / truth - 1),
                        100 * (std::sqrt((left + took[b] * took[b]) / in) - 1), level_, meter.b[b].decidable ? "own" : meter.b[b].stateOut.c_str(), meter.b[b].n, chain[b], 100 * (chain[b] / truth - 1)); }
        std::printf("  likeness true %.3f %.3f %.3f %.3f | meter %.3f %.3f %.3f %.3f (%d blocks)%s | all %zu flat blocks %.3f %.3f %.3f %.3f\n", found.across1, found.across2, found.down1, found.down2, meter.likes.across1, meter.likes.across2, meter.likes.down1, meter.likes.down2, meter.gated,
                    meter.likes.same > 0 ? "" : " NOT MEASURED", blocks.size(), every.across1, every.across2, every.down1, every.down2);
    }
    return 0;
}
