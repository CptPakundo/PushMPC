// tests/support/grain_scene.h: the truth set of grain removal: a drawn scene whose clean picture is known at every time, the grain laid over it, and the judge of
// what an engine makes of it. Planes of samples as they are stored, no device, no clock: the same pictures on every system and at any speed, so one scene has one result.
//   A scene: one shot for each pan of kPans, five pictures a shot, a cut between shots (first light part above, then below). Upper half: drawn detail of every size
//   down to 4 pixels over a slow swing through all luma bands; then a smooth ramp; then a dark one. Everything moves, at 4 right and 3 down.
//   The rules: the pictures at a cut (and the first and last) come out as they went in, and all of them without grain. A shot with grain is closer to the clean
//   picture than what went in, and no luma band is further. And every picture is within one stored code of the processor's reference (engines/grain/reference.h).
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <numbers>
#include <string>
#include <vector>
#include "../../engines/grain/back.h"
#include "../../engines/grain/reference.h"
#include "../../logic/picture/grain_meter.h"

namespace grain_scene {

namespace gr = pm::grain;

struct Random {   // splitmix64, so no system's own distributions
    uint64_t at;
    uint64_t bits() { uint64_t z = at += 0x9E3779B97F4A7C15u; z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9u; z = (z ^ (z >> 27)) * 0x94D049BB133111EBu; return z ^ (z >> 31); }
    double unit() { return double(bits() >> 11) / double(1ull << 53); }   // 0 up to 1
    double normal() { const double r = std::sqrt(-2 * std::log(1 - unit())); return r * std::cos(2 * std::numbers::pi * unit()); }
};

// how coarse drawn grain is: each sample takes this much of the one before and the one behind it, across and down (0: every sample for itself)
struct Taps {
    double across = 0, down = 0;
    pushmpc::grainmeter::ref::Likes likes() const { const double a = 1 + 2 * across * across, d = 1 + 2 * down * down; return {1, 2 * across / a, across * across / a, 2 * down / d, down * down / d}; }   // what is alike then, 1 and 2 apart
};
inline std::vector<double> DrawnNoise(int w, int h, Random& of, const Taps& taps)   // of deviation 1; its edges meet, so every sample is drawn the same way
{
    std::vector<double> n(size_t(w) * h), o; for (double& v : n) v = of.normal();
    auto blur = [&](double tap, int dy, int dx) { if (tap == 0) return; o = n; const double all = std::sqrt(1 + 2 * tap * tap); auto at = [&](int y, int x) { return o[size_t((y + h) % h) * w + (x + w) % w]; };
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) n[size_t(y) * w + x] = (o[size_t(y) * w + x] + tap * (at(y - dy, x - dx) + at(y + dy, x + dx))) / all; };
    blur(taps.across, 0, 1); blur(taps.down, 1, 0); return n;
}

// 48 drawn waves, the finest 4 pixels long, so a shift of any size is exact; `amplitude` is the deviation of them all. unit() gives their numbers
class Waves {
public:
    template <class Unit> Waves(double amplitude, bool downOnly, Unit unit)
    {
        double sum = 0;
        for (int i = 0; i < 48; ++i) { const double f = 0.004 * std::pow(60.0, unit()), dir = downOnly ? 0 : unit() * 2 * std::numbers::pi, a = std::pow(f, -0.5), at = unit() * 2 * std::numbers::pi;
            w.push_back({2 * std::numbers::pi * f * std::cos(dir), 2 * std::numbers::pi * f * std::sin(dir), at, a}); sum += a * a / 2; }
        for (Wave& x : w) x.a *= amplitude / std::sqrt(sum);
    }
    void add(std::vector<double>& to, int width, int height, double dy, double dx) const
    {
        std::vector<double> s(width), c(width);
        for (const Wave& q : w) {
            for (int x = 0; x < width; ++x) { s[x] = std::sin(q.kx * (x + dx)); c[x] = std::cos(q.kx * (x + dx)); }
            for (int y = 0; y < height; ++y) { const double f = q.ky * (y + dy) + q.at, sy = q.a * std::sin(f), cy = q.a * std::cos(f); for (int x = 0; x < width; ++x) to[size_t(y) * width + x] += sy * c[x] + cy * s[x]; } }
    }
private:
    struct Wave { double ky, kx, at, a; }; std::vector<Wave> w;
};

inline constexpr std::array kPans = {0.0, 0.3, 4.0, 23.6};   // pixels a picture
inline constexpr int kShot = 5;                              // pictures a shot
inline constexpr double kLow = 64, kHigh = 940;              // what a picture may store (10-bit codes)

// what this very picture has of the film's grain in each band (the levels an engine is told stay the film's), and the deviation of its detail
struct Own { std::array<double, gr::kBands> has = {1, 1, 1, 1, 1, 1}; double detail = 45; };
inline constexpr Own kOther = {{0.5, 0.7, 1, 0.8, 0.6, 0.5}};   // other grain in each band, none more than the film's: what the engines put back is judged on it

class Scene {
public:
    // grain: its deviation in 10-bit codes (0: a clean film); taps: how coarse it is
    Scene(int w, int h, const gr::Storage& store, double grain, const Taps& taps = {}, const Own& own = {}) : w_(w), h_(h), st(store), grain_(grain), taps_(taps), own_(own)
    {
        for (int i = 0; i < pictures(); ++i) draw(i);
    }
    int width() const { return w_; }
    int height() const { return h_; }
    const gr::Storage& store() const { return st; }
    double grain() const { return grain_; }
    static int pictures() { return int(kPans.size()) * kShot; }
    static bool border(int i) { return i % kShot == 0 || i % kShot == kShot - 1; }   // a cut, the start or the end on one side of it: nothing to merge with
    const void* drawn(int i) const { return drawn_[i].data(); }                       // the samples an engine gets
    size_t pitch() const { return size_t(w_) * gr::SampleBytes(st); }
    const std::vector<float>& truth(int i) const { return truth_[i]; }                // the clean picture, in codes
    gr::Raw raw(int i) const { return {drawn(i), pitch(), uint32_t(w_), uint32_t(h_)}; }
    // the levels a right meter and the default strength give
    static void levels(double grain, double sd[gr::kBands]) { double level[gr::kBands]; std::fill_n(level, gr::kBands, grain); gr::MergeStrength(level, gr::kStrengthDefault, false, sd); }
    // what goes back over picture i, as the processor's reference counts it (ref: made with the count); nothing over one that came through whole
    gr::Back back(gr::Reference& ref, int i, uint8_t* merged = nullptr) const   // merged: and the picture without it
    {
        const auto likes = taps_.likes(); gr::Lost lost{ {}, st.toCode, { {}, likes.across1, likes.down1, uint32_t(w_), uint32_t(h_) } }; levels(grain_, lost.sD);
        if (border(i) || grain_ == 0) return {};
        std::vector<uint8_t> out(pitch() * size_t(h_)); ref.run({raw(i - 1), raw(i), raw(i + 1)}, {out.data(), pitch()}, merge(), work()); if (merged) std::copy(out.begin(), out.end(), merged); return lost.with(*ref.at<gr::ShareWords>(ref.plan().share));
    }
    const Taps& taps() const { return taps_; }
    gr::MergeConsts merge() const { double sd[gr::kBands]; levels(grain_, sd); return gr::MakeMergeConsts(sd, uint32_t(w_), uint32_t(h_), st); }
    gr::Work work() const { return grain_ > 0 ? gr::Work::Merge : gr::Work::Quiet; }
    uint32_t sample(const void* row, size_t x) const { return gr::SampleBytes(st) == sizeof(uint16_t) ? static_cast<const uint16_t*>(row)[x] >> st.shift : static_cast<const uint8_t*>(row)[x]; }

private:
    static double swing(double at, double period) { const double p = at / period - std::floor(at / period); return p < 0.5 ? 2 * p : 2 - 2 * p; }   // 0 to 1 and back
    void draw(int i)
    {
        const int shot = i / kShot; const double by = kPans[shot] * (i % kShot), dx = 0.8 * by, dy = 0.6 * by; const size_t n = size_t(w_) * h_;
        Random of{uint64_t(shot) + 1}; const Waves detail(own_.detail, false, [&] { return of.unit(); }); std::vector<double> v(n);
        detail.add(v, w_, h_, dy, dx);
        for (int y = 0; y < h_; ++y) { double down = (y + dy) / h_; if (shot % 2) down = 1 - down;
            for (int x = 0; x < w_; ++x) { const double s = swing(x + dx + 0.37 * shot * w_, w_); double& z = v[size_t(y) * w_ + x];
                z = std::clamp(down < 0.5 ? 120 + 760 * s + z : down < 0.75 ? 200 + 700 * s : 100 + 110 * s, 100.0, 900.0); } }
        truth_.emplace_back(v.begin(), v.end());
        Random of_{uint64_t(i) << 32 | 1}; const std::vector<double> noise = grain_ > 0 ? DrawnNoise(w_, h_, of_, taps_) : std::vector<double>(n); std::vector<uint8_t> out(n * gr::SampleBytes(st)); const double low = kLow * st.fromCode, high = kHigh * st.fromCode;
        for (size_t k = 0; k < n; ++k) { const double z = v[k] + grain_ * own_.has[size_t(gr::math::BandOf(float(v[k])))] * noise[k]; const uint16_t c = uint16_t(uint32_t(std::clamp(std::floor(z * st.fromCode + 0.5), low, high)) << st.shift);
            if (gr::SampleBytes(st) == sizeof c) std::memcpy(&out[k * sizeof c], &c, sizeof c); else out[k] = uint8_t(c); }
        drawn_.push_back(std::move(out));
    }
    int w_, h_; gr::Storage st; double grain_; Taps taps_; Own own_; std::vector<std::vector<uint8_t>> drawn_; std::vector<std::vector<float>> truth_;
};

class Judge {
public:
    struct Part { double in = 0, out = 0; size_t n = 0; bool closer() const { return n && out < in; } bool noWorse() const { return n && out <= in; } };   // squared errors against the truth
    struct Shot { Part all; std::array<Part, gr::kBands> band{}; bool bands() const { return std::all_of(band.begin(), band.end(), [](const Part& p) { return p.noWorse(); }); } };

    // threads: of the reference (0: no compare with it, for an engine that is it)
    explicit Judge(const Scene& scene, int threads) : s(scene), seen(size_t(Scene::pictures())) { if (threads) ref = std::make_unique<gr::Reference>(uint32_t(s.width()), uint32_t(s.height()), s.store(), threads); }
    // picture i as the engine shows it; each one once, in any order
    void take(int i, const void* shown, size_t pitch)
    {
        if (i < 0 || i >= Scene::pictures()) { ++strange; return; }
        ++seen[size_t(i)]; const std::vector<float>& truth = s.truth(i); const size_t w = size_t(s.width()); const bool kept = Scene::border(i) || s.grain() == 0; Shot& shot = shots[size_t(i / kShot)];
        std::vector<uint8_t> want; if (ref) want = reference(i);
        for (int y = 0; y < s.height(); ++y) { const uint8_t *row = static_cast<const uint8_t*>(shown) + size_t(y) * pitch, *was = static_cast<const uint8_t*>(s.drawn(i)) + size_t(y) * s.pitch();
            for (size_t x = 0; x < w; ++x) { const uint32_t is = s.sample(row, x), in = s.sample(was, x);
                if (ref) { const uint32_t r = s.sample(want.data() + size_t(y) * s.pitch(), x), off = is > r ? is - r : r - is; most = std::max(most, off); other += off != 0; ++compared; }
                if (kept) { changed += is != in; continue; }
                const float t = truth[size_t(y) * w + x]; auto add = [&](Part& p) { const double a = in * double(s.store().toCode) - t, b = is * double(s.store().toCode) - t; p.in += a * a; p.out += b * b; ++p.n; };
                add(shot.all); add(shot.band[size_t(gr::math::BandOf(t))]); } }
    }
    const Shot& shot(size_t k) const { return shots[k]; }
    bool all() const { return !strange && std::all_of(seen.begin(), seen.end(), [](int n) { return n == 1; }); }   // every picture, once
    bool kept() const { return changed == 0; }
    bool nearReference() const { return most <= 1; }
    bool ok() const { return all() && kept() && nearReference() && (s.grain() == 0 || std::all_of(shots.begin(), shots.end(), [](const Shot& k) { return k.all.closer() && k.bands(); })); }
    std::string text() const
    {
        char b[256]; std::string t; auto line = [&](auto... a) { std::snprintf(b, sizeof b, a...); t += b; }; auto gain = [](const Part& p) { return p.n && p.out > 0 ? 10 * std::log10(p.in / p.out) : 0; };
        line("TRUTH %dx%d %d bit grain %g: %s\n", s.width(), s.height(), gr::SampleBytes(s.store()) == 2 ? 10 : 8, s.grain(), ok() ? "ok" : "RED");
        line("  pictures %s; kept ones changed in %zu samples; reference: most %u codes off, %zu of %zu samples differ\n", all() ? "each once" : "MISSING OR TWICE", changed, most, other, compared);
        if (s.grain() > 0) for (size_t k = 0; k < shots.size(); ++k) { const Shot& q = shots[k];
            line("  pan %4.1f: error %.3f was %.3f, %+.2f dB %s; bands", kPans[k], q.all.out / double(std::max<size_t>(q.all.n, 1)), q.all.in / double(std::max<size_t>(q.all.n, 1)), gain(q.all), q.all.closer() ? "closer" : "NOT CLOSER");
            for (const Part& p : q.band) line(" %+.2f%s", gain(p), p.n == 0 ? " EMPTY" : p.noWorse() ? "" : " WORSE");
            t += "\n"; }
        return t;
    }

private:
    std::vector<uint8_t> reference(int i)
    {
        std::vector<uint8_t> out(s.pitch() * size_t(s.height())); if (i == 0 || i == Scene::pictures() - 1) { std::memcpy(out.data(), s.drawn(i), out.size()); return out; }   // no neighbour on one side
        ref->run({s.raw(i - 1), s.raw(i), s.raw(i + 1)}, {out.data(), s.pitch()}, s.merge(), s.work()); return out;
    }
    const Scene& s; std::unique_ptr<gr::Reference> ref; std::vector<int> seen; std::array<Shot, kPans.size()> shots{}; size_t changed = 0, other = 0, compared = 0; uint32_t most = 0; int strange = 0;
};

// ... and of what is shown when the grain goes back: over the merged pictures of a shot the grain, which is all that is not the clean picture, is as strong in each band (kNear) and as fine
// as it came, and no band is lighter or darker (kMean codes). The pictures at a cut came through whole: they are as they went in
class BackJudge {
public:
    static constexpr double kNear = 0.15, kFine = 0.05, kMean = 0.5;   // prereg G10
    struct Grain { double sum = 0, square = 0; size_t n = 0; void add(double v) { sum += v; square += v * v; ++n; } double mean() const { return n ? sum / double(n) : 0; } double spread() const { return n ? std::sqrt(std::max(0.0, square / double(n) - mean() * mean())) : 0; } };
    struct Side { std::array<Grain, gr::kBands> band{}; double same = 0, across = 0, down = 0; };   // the last three: products of samples 0 and 1 apart
    explicit BackJudge(const Scene& scene) : s(scene), seen(size_t(Scene::pictures())) {}
    void take(int i, const float* shown, double step)   // luma in 10-bit codes, stored in steps of `step`; each picture once, in any order
    {
        if (i < 0 || i >= Scene::pictures()) { ++strange; return; }
        ++seen[size_t(i)]; const std::vector<float>& truth = s.truth(i); const size_t w = size_t(s.width()), n = truth.size(); const auto* row = static_cast<const uint8_t*>(s.drawn(i)); std::vector<float> was(n), is(n);
        for (size_t k = 0; k < n; ++k) { const float in = float(s.sample(row + k / w * s.pitch(), k % w)) * s.store().toCode; was[k] = in - truth[k]; is[k] = shown[k] - truth[k]; if (Scene::border(i) || s.grain() == 0) kept = std::max(kept, std::abs(double(shown[k]) - in) - step); }
        if (Scene::border(i) || s.grain() == 0) return;
        for (int out = 0; out < 2; ++out) { Side& d = shots[size_t(i / kShot)][size_t(out)]; const std::vector<float>& v = out ? is : was;
            for (size_t k = 0; k < n; ++k) { d.band[size_t(gr::math::BandOf(truth[k]))].add(v[k]); d.same += double(v[k]) * v[k]; if (k % w + 1 < w) d.across += double(v[k]) * v[k + 1]; if (k + w < n) d.down += double(v[k]) * v[k + w]; } }
    }
    bool ok() const { std::string t; return judge(t); }
    std::string text() const { std::string t; const bool good = judge(t); char b[256]; std::snprintf(b, sizeof b, "TRUTH BACK %dx%d %d bit grain %g: %s\n", s.width(), s.height(), gr::SampleBytes(s.store()) == 2 ? 10 : 8, s.grain(), good ? "ok" : "RED"); return b + t; }

private:
    bool judge(std::string& t) const
    {
        char b[256]; bool good = true; auto line = [&](bool right, auto... a) { std::snprintf(b, sizeof b, a...); t += b; if (!right) t += " MISSED"; good = good && right; };
        line(!strange && std::all_of(seen.begin(), seen.end(), [](int n) { return n == 1; }), "  pictures each once"); line(kept <= 0, "; those at a cut off by %.2f codes more than a stored step", std::max(kept, 0.0)); t += "\n";
        if (s.grain() > 0) for (size_t k = 0; k < shots.size(); ++k) { const Side &in = shots[k][0], &out = shots[k][1]; std::snprintf(b, sizeof b, "  pan %4.1f: spread", kPans[k]); t += b;
            for (size_t i = 0; i < in.band.size(); ++i) line(in.band[i].n && std::abs(out.band[i].spread() / in.band[i].spread() - 1) <= kNear, " %.2f of %.2f (%+.1f%%)", out.band[i].spread(), in.band[i].spread(), 100 * (out.band[i].spread() / in.band[i].spread() - 1));
            t += "; mean"; for (size_t i = 0; i < in.band.size(); ++i) line(std::abs(out.band[i].mean() - in.band[i].mean()) < kMean, " %+.2f", out.band[i].mean() - in.band[i].mean());
            for (auto of : {&Side::across, &Side::down}) { const double was = in.*of / in.same, is = out.*of / out.same; line(std::abs(is - was) <= std::max(kFine, kNear * was), "; alike %s %.3f was %.3f", of == &Side::across ? "across" : "down", is, was); }
            t += "\n"; }
        return good;
    }
    const Scene& s; std::vector<int> seen; std::array<std::array<Side, 2>, kPans.size()> shots{}; double kept = 0; int strange = 0;   // shots: what came, what is shown
};

}  // namespace grain_scene
