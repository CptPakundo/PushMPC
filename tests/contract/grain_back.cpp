// Module "grain_back": what putting grain back has to know: how much of it removal took (GmShare's count, logic/picture/grain.h Amounts) and how coarse it is (grain_meter.h Likes), on drawn
// noise; and the grain that is laid (logic/picture/grain_back.h, grain_lay.h). How near the first two come to the truth on the drawn truth set: --tool grain_back.
#include "logic_test.h"
#include "../support/grain_scene.h"
#include "../../engines/grain/back.h"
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
    CHECK(8192.0 * 8192 / (gr::math::SHARE_STEP * gr::math::SHARE_STEP) * gr::math::SHARE_MOST < 2147483648.0);   // what one band misses fits in its word
    const gr::Plan plain = gr::MakePlan(kSide, kSide, gr::kP010), asked = gr::MakePlan(kSide, kSide, gr::kP010, true);
    CHECK(!plain.share && asked.share && plain.quiet == asked.quiet && plain.consts == asked.consts
          && std::equal(plain.res.begin(), plain.res.end(), asked.res.begin()) && asked.res.size() == plain.res.size() + 1   // the plan without the share is the one with it, less its end
          && std::equal(plain.steps.begin(), plain.steps.end(), asked.steps.begin()) && asked.steps.size() == plain.steps.size() + 2);

    for (int b = 0; b + 1 < gr::kBands; ++b) CHECK(gr::math::BandOf(gr::lay::EDGES[b]) == b + 1 && gr::math::BandOf(gr::lay::EDGES[b] - 0.01f) == b);   // the laying's bands are the removal's
    {   // each band has its own strength up to 16 codes from its edges, half of both at the edge
        constexpr float own[gr::kBands] = {1, 5, 2, 6, 3, 4}; bool right = true; for (int b = 0; b + 1 < gr::kBands; ++b) { const float at = gr::lay::EDGES[b]; const auto is = [&](float code, float want) { right = right && std::abs(gr::lay::Deviation(own, code) - want) < 1e-5f; }; is(at - 16, own[b]); is(at, (own[b] + own[b + 1]) / 2); is(at + 16, own[b + 1]); }
        CHECK_MSG(right, "the strength does not change at the bands' edges"); }
    // three pictures of still light with grain through the merge; what of the centre's grain is missing then, in the lit part, and what its count says
    struct Seen { double came = 0, left = 0, missing = 0; double back[gr::kBands] = {}; gr::ShareWords words; std::vector<uint8_t> shown, was; };
    using Light = double (*)(int x, int y); const Light even = [](int, int) { return 400.0; }, ramp = [](int x, int) { return 390 + 0.04 * x; }; const auto grain = [&](uint64_t seed, double sigma) { return Noise(kSide, kSide, seed, {}, sigma); };
    const auto run = [&](const gr::Storage& st, Light light, const std::array<fe::Img, 3>& grains, const double (&level)[gr::kBands], bool count = true) {
        const size_t bytes = gr::SampleBytes(st), pitch = kSide * bytes; std::vector<uint8_t> p[3]; const auto code = [&](const std::vector<uint8_t>& of, size_t i) { uint16_t v = 0; std::memcpy(&v, &of[i * bytes], bytes); return float(v >> st.shift) * st.toCode; };
        for (size_t k = 0; k < 3; ++k) { p[k].resize(pitch * kSide); for (size_t i = 0; i < grains[k].v.size(); ++i) { const double at = light(int(i % kSide), int(i / kSide)); const uint16_t v = uint16_t(uint32_t(std::lround((at > gr::lay::BLACK ? at + grains[k].v[i] : at) * st.fromCode)) << st.shift); std::memcpy(&p[k][i * bytes], &v, bytes); } }
        double sd[gr::kBands]; gr::MergeStrength(level, gr::kStrengthDefault, false, sd); gr::Reference engine(gr::MakePlan(kSide, kSide, st, count), st, 4); Seen o; o.shown.resize(pitch * kSide); o.was = p[1];
        engine.run({{{p[0].data(), pitch, kSide, kSide}, {p[1].data(), pitch, kSide, kSide}, {p[2].data(), pitch, kSide, kSide}}}, {o.shown.data(), pitch}, gr::MakeMergeConsts(sd, kSide, kSide, st), gr::Work::Merge); if (count) { o.words = *engine.at<gr::ShareWords>(engine.plan().share); gr::Amounts(sd, o.words, st.toCode, o.back); }
        size_t lit = 0; for (size_t i = 0; i < size_t(kSide) * kSide; ++i) { const double at = light(int(i % kSide), int(i / kSide)); if (at <= gr::lay::BLACK) continue; ++lit; const double c = code(o.was, i) - at, l = code(o.shown, i) - at; o.came += c * c; o.left += l * l; }
        o.missing = std::sqrt(std::max(0.0, o.came - o.left) / double(lit)); o.came = std::sqrt(o.came / double(lit)); o.left = std::sqrt(o.left / double(lit)); return o; };
    const double told[gr::kBands] = {kLevel, kLevel, kLevel, kLevel, kLevel, kLevel}; constexpr int kBand = 2; constexpr uint32_t kSeen = kSide / 8 * (kSide / 8); const fe::Img a = grain(1, kLevel), g = grain(2, kLevel), b = grain(3, kLevel);
    {   // as much as is missing from the picture itself, whatever the film's level says and whatever the three pictures share; far: how far off it may be
        const double third = kLevel / 3; struct Row { const char* name; const gr::Storage& st; Light light; std::array<fe::Img, 3> grains; double far; };
        for (const Row& r : {Row{"as strong as told", gr::kP010, even, {a, g, b}, 0.08}, {"a third of it", gr::kP010, even, {grain(1, third), grain(2, third), grain(3, third)}, 0.08}, {"weak, in steps of 4", gr::kNv12, ramp, {grain(1, 2), grain(2, 2), grain(3, 2)}, 0.08},
                             {"the picture before once more", gr::kP010, even, {g, g, b}, 0.15}, {"one picture three times: nothing went", gr::kP010, even, {g, g, g}, 0}, {"a centre unlike two that are each other's", gr::kP010, even, {a, g, a}, 0.3}}) {
            const Seen o = run(r.st, r.light, r.grains, told); const double all = std::sqrt(o.left * o.left + o.back[kBand] * o.back[kBand]);
            CHECK_MSG(std::abs(o.back[kBand] - o.missing) <= r.far * o.missing && (r.far > 0.1 || std::abs(all - o.came) <= r.far * o.came) && (r.far > 0 || o.shown == o.was), "what went, %s: %.3f, missing %.3f; with it %.3f, came %.3f", r.name, o.back[kBand], o.missing, all, o.came);
            CHECK_MSG(o.words.band[kBand].seen == kSeen, "%u pixels seen", o.words.band[kBand].seen); for (int k = 0; k < gr::kBands; ++k) CHECK_MSG(o.back[k] == o.back[kBand], "band %d was not in the picture, so it has its neighbour's: %.3f", k, o.back[k]);
        }
    }
    {   // the count changes nothing that is shown; at a cut nothing is taken
        const Seen with = run(gr::kP010, even, {a, g, b}, told), without = run(gr::kP010, even, {a, g, b}, told, false); fe::Img far = a; for (float& v : far.v) v += 400;
        const Seen cut = run(gr::kP010, even, {far, g, b}, told); CHECK_MSG(with.shown == without.shown && with.shown != with.was, "the shown picture is another with the count");
        CHECK_MSG(cut.shown == cut.was && std::all_of(cut.back, cut.back + gr::kBands, [](double v) { return v == 0; }), "at a cut: %.3f", cut.back[kBand]);
    }
    {   // black bars have no grain and say nothing of the dark; a band the film has none in gets none of its neighbour's; a handful of pixels does not speak for a band
        const Light bars = [](int, int y) { return y % 256 < 128 ? 64.0 : 130.0; }, two = [](int x, int) { return x < kSide / 2 ? 130.0 : 256.0; }; const double dark[gr::kBands] = {kLevel, 0, kLevel, kLevel, kLevel, kLevel};
        const Seen o = run(gr::kP010, bars, {a, g, b}, told), n = run(gr::kP010, two, {a, g, b}, dark);
        CHECK_MSG(std::abs(o.back[0] / o.missing - 1) < 0.08, "between black bars: %.3f, missing %.3f", o.back[0], o.missing); CHECK_MSG(n.back[0] > 1 && n.back[1] == 0, "a band without grain beside one with it: %.3f and %.3f", n.back[0], n.back[1]);
        gr::ShareWords few{}; few.band[1] = {5000, 5000, 5000}; few.band[2] = {5, 5000, 5000}; double is[gr::kBands]; gr::Amounts(told, few, 0, is); CHECK_MSG(is[2] / is[1] < 1.5 && is[3] == is[2] && is[1] == is[0], "5 pixels beside 5000: %.3f and %.3f", is[2], is[1]);
        gr::Amounts(told, {}, 0, is); CHECK(std::all_of(is, is + gr::kBands, [](double v) { return v == 0; }));
    }
    {   // stored in whole steps twice, half of the energy taken and laid again: as strong as it was, in 8 bit under the weakest grain too
        constexpr double kStep = 4, kWeak = 2; gr::ShareWords half{}; for (auto& n : half.band) n = {1, int(gr::math::SHARE_ONE / 2), int(gr::math::SHARE_ONE / 2)}; const double weak[gr::kBands] = {kWeak, kWeak, kWeak, kWeak, kWeak, kWeak}; double took[gr::kBands]; gr::Amounts(weak, half, kStep, took);
        gs::Random of{5}; const double lay = gr::ToLay(took[0], kStep); double all = 0; constexpr int kMany = 200000;
        for (int i = 0; i < kMany; ++i) { const double light = 400 + 100 * of.unit(), left = kStep * std::round((light + kWeak * std::sqrt(0.5) * of.normal()) / kStep), is = kStep * std::round((left + lay * of.normal()) / kStep); all += (is - light) * (is - light); }
        CHECK_MSG(std::abs(std::sqrt(all / kMany) / kWeak - 1) < 0.03, "grain of %g codes in steps of %g, half taken and put back: %.3f", kWeak, kStep, std::sqrt(all / kMany));
    }
    {   // the drawn films whose own grain is not what the film's level says, put back on the processor: as strong in each band as it came (BackJudge)
        constexpr int kW = 768, kH = 512; const gs::Taps film{0.5, 0.25}, fine{}; struct Film { const char* name; const gr::Storage& st; double level; gs::Own own; gs::Taps taps; }; constexpr double third = 1.0 / 3;
        for (const Film& f : {Film{"a third of the level", gr::kP010, 9, {{third, third, third, third, third, third}}, film}, {"half of it, 8 bit", gr::kNv12, 9, {{0.5, 0.5, 0.5, 0.5, 0.5, 0.5}}, film}, {"other grain in each band", gr::kP010, 8, {{0.4, 0.7, 1, 0.8, 0.5, 0.3}}, film},
                              {"half of it under strong detail", gr::kP010, 8, {{0.5, 0.5, 0.5, 0.5, 0.5, 0.5}, 110}, film}, {"more than told", gr::kP010, 5, {{1.4, 1.4, 1.4, 1.4, 1.4, 1.4}}, fine}}) {
            const gs::Scene scene(kW, kH, f.st, f.level, f.taps, f.own); gr::Reference engine(gr::MakePlan(kW, kH, f.st, true), f.st, 4); gs::BackJudge judge(scene); gr::Layer layer(4); std::vector<float> codes(size_t(kW) * kH);
            for (int i = 0; i < gs::Scene::pictures(); ++i) { std::vector<uint8_t> out(static_cast<const uint8_t*>(scene.drawn(i)), static_cast<const uint8_t*>(scene.drawn(i)) + scene.pitch() * kH);
                if (!gs::Scene::border(i)) { const gr::Back back = scene.back(engine, i, out.data()); layer.lay({out.data(), scene.pitch()}, kW, kH, f.st, back, i); }
                for (size_t k = 0; k < codes.size(); ++k) codes[k] = float(scene.sample(&out[k / kW * scene.pitch()], k % kW)) * f.st.toCode;
                judge.take(i, codes.data(), f.st.toCode); }
            CHECK_MSG(judge.ok(), "%s: %s", f.name, judge.text().c_str()); }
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
    // laid in normal memory (engines/grain/back.h): the grain of grain_lay.h sample by sample, whatever the threads; nothing taken, black and white: the bytes as they are, with what lies under a code
    for (const auto& [st, s] : {std::pair{gr::kNv12, 1}, {gr::kP010, 2}, {gr::StorageOf(10), 1}, {gr::StorageOf(16), 1}}) {
        constexpr uint32_t w = 167, h = 90; const size_t bytes = gr::SampleBytes(st), pitch = w * bytes + 6; const gr::Back back{{3, 5, 4, 6, 2, 5}, 0.4, 0.2, w / uint32_t(s), h / uint32_t(s)}; std::vector<uint8_t> was(pitch * h, 7); gs::Random of{9}; constexpr int64_t kFilm = 417083;
        const auto get = [&](const std::vector<uint8_t>& p, uint32_t x, uint32_t y) { uint16_t v = 0; std::memcpy(&v, &p[y * pitch + x * bytes], bytes); return v; };
        for (uint32_t y = 0; y < h; ++y) for (uint32_t x = 0; x < w; ++x) { const uint16_t v = uint16_t(uint32_t(of.unit() * (st.top + 1.0)) << st.shift | (st.shift ? x % 64 : 0)); std::memcpy(&was[y * pitch + x * bytes], &v, bytes); }
        auto one = was, many = was, none = was; gr::Layer(1).lay({one.data(), pitch}, w, h, st, back, kFilm); gr::Layer(5).lay({many.data(), pitch}, w, h, st, back, kFilm); gr::Layer(2).lay({none.data(), pitch}, w, h, st, {{}, 0.4, 0.2, w, h}, kFilm);
        const gr::Grid grid = gr::GridOf(back, w, h); const auto tile = gr::GrainTile(grid); const gr::LumaConsts c = gr::MakeLumaConsts(back, grid, kFilm, w, h, st, pitch); int other = 0, moved = 0, dark = 0;
        for (uint32_t y = 0; y < h; ++y) for (uint32_t x = 0; x < w; ++x) { const uint32_t in = get(was, x, y), v = in >> st.shift, is = get(one, x, y); const float code = float(v) * st.toCode, g = gr::GrainAt(c.lay, tile.data(), int(x), int(y), code);
            const uint32_t want = in + ((gr::lay::Laid(v, g, st.fromCode, st.top) - v) << st.shift); other += (is & 0xffff) != (want & 0xffff); moved += is != in; dark += is != in && (code <= gr::lay::BLACK || code >= gr::lay::WHITE); }
        bool gap = true; for (uint32_t y = 0; y < h; ++y) for (size_t x = w * bytes; x < pitch; ++x) gap = gap && one[y * pitch + x] == 7;
        CHECK_MSG(!other && one == many && none == was && gap && !dark && moved > int(w * h / 3), "laid in memory, %u bytes a sample, %u up: %d samples another, %d moved, %d of them black or white; threads alike %d, nothing taken nothing laid %d, the rows' ends kept %d", unsigned(bytes), st.shift, other, moved, dark, one == many, none == was, gap);
    }
    {   // the film pictures by their time: a real one has its own, a made one the nearer of the two that came around it, also behind a jump back; a time nobody said has none
        gr::Films<int> f; int n = 0; for (const int64_t at : {100, 200, 300, 150, 250}) f.came(at) = ++n; const auto is = [&](int64_t at) { const auto* p = f.nearest(at); return p ? p->is : 0; };
        CHECK(is(300) == 3 && is(150) == 4 && is(190) == 4 && is(210) == 5 && is(130) == 1 && is(290) == 3 && is(400) == 0 && is(50) == 0 && is(gr::kNoTime) == 0); f.came(gr::kNoTime) = 9; CHECK(is(gr::kNoTime) == 0);
        CHECK(gr::TimeBetween(100, 200, 0.25) == 125 && gr::TimeBetween(gr::kNoTime, 200, 0.5) == gr::kNoTime);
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
            const gr::ShareWords& words = *engine.at<gr::ShareWords>(plan.share); for (int b = 0; b < gr::kBands; ++b) { sum.band[b].seen += words.band[b].seen; sum.band[b].apart += words.band[b].apart; sum.band[b].alike += words.band[b].alike; }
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
            double level[gr::kBands], took[gr::kBands]; const double in = q.in / double(q.n), left = q.left / double(q.n), whole = std::max(0.0, in - q.error / double(q.n)), truth = std::sqrt(std::max(0.0, in - left)); gs::Scene::levels(scene.grain(), level); gr::Amounts(level, sum, st.toCode, took);
            std::printf("  band %d: came %.3f left %.3f | took %.3f (whole error %.3f) | share says %.3f %+.1f%% | spread with it %+.1f%% | level %.3f %s n %d\n", b, std::sqrt(in), std::sqrt(left), truth, std::sqrt(whole), took[b], 100 * (took[b] / truth - 1),
                        100 * (std::sqrt((left + took[b] * took[b]) / in) - 1), meter.b[b].levelOut, meter.b[b].decidable ? "own" : meter.b[b].stateOut.c_str(), meter.b[b].n); }
        std::printf("  likeness true %.3f %.3f %.3f %.3f | meter %.3f %.3f %.3f %.3f (%d blocks)%s | all %zu flat blocks %.3f %.3f %.3f %.3f\n", found.across1, found.across2, found.down1, found.down2, meter.likes.across1, meter.likes.across2, meter.likes.down1, meter.likes.down2, meter.gated,
                    meter.likes.same > 0 ? "" : " NOT MEASURED", blocks.size(), every.across1, every.across2, every.down1, every.down2);
    }
    return 0;
}
