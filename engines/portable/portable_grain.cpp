// portable_grain.cpp: see portable_grain.h.
#include "portable_grain.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <mutex>
#include <vector>
#include "../../base/clock.h"
#include "../../base/fmt.h"
#include "../../base/rows.h"
#include "../../logic/auto/caps.h"   // FirstCostsOf: how far the table says an estimate may be off
#include "../../platform/os/cpu_name.h"
#include "../../platform/store/engine_costs.h"
#include "../grain/reference.h"

namespace pmvs {

namespace gr = pm::grain;

namespace portable {
static gr::Home HomeOf(int threads);
namespace {

// one centre of a small drawn picture on this processor, by the pixels of the one asked for: the same steps on the same threads, in a few hundredths of a second. The best of the
// runs behind the first, which warms up, and of as many as that time holds: what else the PC does at a film's start is no part of it. Where that is too slow, but not hopelessly, it looks for
// longer: a PC may be busy for a moment. And the best of the last looks counts, as many as films do elsewhere (kFilmsKept): others can only make it slower. The plan of an engine and the
// opening of its stage ask one after the other. may: the ms it may take
double QuickMs(uint32_t w, uint32_t h, int threads, double may)
{
    constexpr uint32_t kW = 480, kH = 270; constexpr int kLeast = 3; constexpr double kFreshS = 10, kSome = 2, kTakesMs = 50, kDoubtMs = 300, kHopeless = 4;
    struct Looks { std::array<double, pm::measure::kFilmsKept> msOfPixel{}; size_t n = 0; double at = 0; }; static std::mutex m; static std::map<int, Looks> of;
    const std::lock_guard<std::mutex> lk(m); Looks& looks = of[threads]; const double pixels = double(w) * h;
    const auto best = [&] { double least = 0; for (const double v : looks.msOfPixel) if (v > 0 && (least <= 0 || v < least)) least = v; return least * pixels; };
    if (!looks.n || (best() > may && pm::MonoS() - looks.at > kFreshS)) {
        std::array<std::vector<uint8_t>, gr::kShown> film; std::vector<uint8_t> out(size_t(kW) * kH); constexpr uint32_t kStep = 3, kTurn = 97, kDark = 40, kGrain = 5, kTimes = 1664525, kPlus = 1013904223;
        for (uint32_t n = 0; n < film.size(); ++n) { film[n].resize(out.size()); uint32_t at = n + 1;   // a slope that moves, with grain over it
            for (uint32_t y = 0; y < kH; ++y) for (uint32_t x = 0; x < kW; ++x) { at = at * kTimes + kPlus; film[n][size_t(y) * kW + x] = uint8_t(kDark + (x + y / 2 + n * kStep) % kTurn + (at >> 24) % kGrain); } }
        double sd[gr::kBands]; std::fill_n(sd, gr::kBands, kSome); gr::Reference one(kW, kH, gr::kNv12, threads); double least = 0; const auto doubt = [&] { const double ms = least / (double(kW) * kH) * pixels; return ms > may && ms <= kHopeless * may; };
        const double began = pm::MonoMs(); for (int run = 0; run < kLeast || pm::MonoMs() - began < (doubt() ? kDoubtMs : kTakesMs); ++run) { const double from = pm::MonoMs();
            one.run({ gr::Raw{ film[0].data(), kW, kW, kH }, gr::Raw{ film[1].data(), kW, kW, kH }, gr::Raw{ film[2].data(), kW, kW, kH } }, { out.data(), kW }, gr::MakeMergeConsts(sd, kW, kH, gr::kNv12), gr::Work::Merge);
            if (const double ms = pm::MonoMs() - from; run == 1 || (run > 1 && ms < least)) least = ms; }
        looks.msOfPixel[looks.n++ % looks.msOfPixel.size()] = least / (double(kW) * kH); looks.at = pm::MonoS();
    }
    return best();
}

// laying it, the same way: a small grey picture's worth, by the pixels
double QuickBackMs(int w, int h, int threads)
{
    constexpr uint32_t kW = 480, kH = 270; constexpr int kRuns = 4; constexpr double kSome = 5; constexpr uint8_t kGrey = 100;
    static std::mutex m; static std::map<int, double> known; const std::lock_guard<std::mutex> lk(m);   // threads -> ms of a pixel: the best run behind the first, which makes the tile
    if (const auto at = known.find(threads); at != known.end()) return at->second * w * h;
    std::vector<uint8_t> grey(size_t(kW) * kH, kGrey); gr::Layer lays(threads); gr::Back back; back.w = kW; back.h = kH; std::fill_n(back.amount, gr::kBands, kSome); double best = 0;
    for (int run = 0; run < kRuns; ++run) { const double from = pm::MonoMs(); lays.lay({ grey.data(), kW }, kW, kH, gr::kNv12, back, run); if (const double ms = pm::MonoMs() - from; run == 1 || (run > 1 && ms < best)) best = ms; }
    return (known[threads] = best / (double(kW) * kH)) * w * h;
}

class Processor final : public gr::Remover {
public:
    Processor(uint32_t w, uint32_t h, const gr::Storage& store, int threads, bool back)
        : ref_(gr::MakePlan(w, h, store, back), store, threads), film_(pm::CostHomeOf(pm::measure::Side::Processor), HomeOf(threads), int(w), int(h), false), row_(size_t(w) * gr::SampleBytes(store)), rows_(h), made_(row_ * h) { for (auto& r : raw_) r.resize(row_ * h); }
    bool take(int place, gr::Raw picture, const Centre* c) override
    {
        for (size_t y = 0; y < rows_; ++y) std::memcpy(&raw_[size_t(place)][y * row_], static_cast<const uint8_t*>(picture.data) + y * picture.pitch, row_);
        if (!c) return true;
        auto at = [&](size_t k) { return gr::Raw{ raw_[size_t(c->places[k])].data(), row_, picture.w, picture.h }; }; const double from = pm::MonoMs();
        ref_.run({ at(gr::kBefore), at(gr::kCentre), at(gr::kAfter) }, { made_.data(), row_ }, c->merge, c->work);
        if (c->work == gr::Work::Merge) film_.add(pm::MonoMs() - from);   // a plain copy is no removal's time
        return true;
    }
    bool shown(gr::Shown to) override { for (size_t y = 0; y < rows_; ++y) std::memcpy(static_cast<uint8_t*>(to.data) + y * to.pitch, &made_[y * row_], row_); return true; }
    bool took(gr::ShareWords& words) override { const uint16_t at = ref_.plan().share; if (at) words = *ref_.at<gr::ShareWords>(at); return at != 0; }
    const std::string& why() const override { return why_; }
    double ms() const override { return film_.ms(); }
    const char* where() const override { return "the processor"; }

private:
    gr::Reference ref_; gr::FilmTakes film_; size_t row_, rows_; std::array<std::vector<uint8_t>, kPlaces> raw_; std::vector<uint8_t> made_;
    std::string why_;
};
}  // namespace

gr::Home ThisProcessor(int threads, const char* program)   // named as the processor's engine is (portable_engine.cpp KeyOf): with other threads it is another one
{
    static const std::string name = pm::platform::CpuName();
    return { name + " | " + std::to_string(pm::RowThreads(threads)), program, "processor", pm::measure::Side::Processor };
}
static gr::Home HomeOf(int threads) { return ThisProcessor(threads, kGrainRows); }

pm::GrainMs GrainOn(int w, int h, const gr::Wish& wish, std::string& why)
{
    if (!wish.on) return {};
    return gr::TakesOn(HomeOf(wish.threads), pm::cost_file::Load(), pm::Costs(pm::FirstCostsOf({}, 0)), { w, h }, wish, why, [&](double may) { return QuickMs(uint32_t(w), uint32_t(h), wish.threads, may); }).of;
}
std::unique_ptr<gr::Remover> OpenGrain(uint32_t w, uint32_t h, const gr::Storage& store, const gr::Wish& wish, std::string& why)
{
    GrainOn(int(w), int(h), wish, why);
    return why.empty() ? std::make_unique<Processor>(w, h, store, wish.threads, wish.back) : nullptr;
}
pm::GrainMs::Back BackOn(int w, int h, const gr::Wish& wish, double removal, std::string& why)
{
    if (!wish.back) return {};
    const auto t = gr::TakesOn(HomeOf(wish.threads), pm::cost_file::Load(), pm::Costs(pm::FirstCostsOf({}, 0)), { w, h, gr::What::Back, removal }, wish, why, [&](double) { return QuickBackMs(w, h, wish.threads); });
    return { t.of.ms, t.of.off, true };
}
std::unique_ptr<gr::LaysBack> OpenBack(int w, int h, const gr::Wish& wish, double removal, std::string& why)
{
    BackOn(w, h, wish, removal, why); if (!why.empty()) return nullptr;
    return std::make_unique<gr::LaysBack>(wish.threads, [film = std::make_shared<gr::FilmTakes>(pm::CostHomeOf(pm::measure::Side::Processor), HomeOf(wish.threads), w, h, false, gr::What::Back)](double ms) { film->add(ms); });
}

}  // namespace portable
}  // namespace pmvs
