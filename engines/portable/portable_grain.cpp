// portable_grain.cpp: see portable_grain.h.
#include "portable_grain.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <mutex>
#include <vector>
#include "../../base/clock.h"
#include "../../base/fmt.h"
#include "../../base/rows.h"
#include "../../logic/auto/caps.h"   // FirstCostsOf: how far the table says an estimate may be off
#include "../../logic/auto/learned_costs.h"
#include "../../logic/number.h"   // Printed
#include "../../platform/os/cpu_name.h"
#include "../../platform/store/engine_costs.h"
#include "../grain/reference.h"

namespace pmvs {

namespace gr = pm::grain;

GrainTakes GrainOn(const GrainHome& home, pm::Costs c, int w, int h, const gr::Wish& wish, std::string& why, const std::function<double()>& here)
{
    pm::learned::Load(pm::cost_file::Load(), { home.name, home.driver, home.engine }, c);
    const uint32_t uw = uint32_t(w), uh = uint32_t(h); const bool known = pm::GrainMeasured(c, uw, uh); const double ms = !known && here ? here() : pm::GrainCost(c, uw, uh);
    const double may = wish.fps > 0 ? 1000.0 / wish.fps * pm::policy::NumberOf(pm::policy::OrderOf(wish.preset).policy, pm::policy::Num::Share) : 0;
    if (may > 0 && !pm::GrainFits(ms, known ? pm::GrainJudged(c, uw, uh) : bool(here), may)) { why = pm::Printed("too slow here: %.1f ms a picture, %.1f ms are left for it", ms, may); return {}; }
    return { { ms, known ? 1 : c.off[size_t(pm::costs::Id::Grain4k)], home.side == pm::measure::Side::Processor }, known };
}
GrainFilm::GrainFilm(const GrainHome& home, int w, int h, bool wall)
    : film_(pm::CostHomeOf(home.side), home.driver, { { { pm::measure::element::Grain, home.side }, { home.name, home.engine, pm::learned::kGrain, "", 0, w, h, w, h } } }, wall) {}
void GrainFilm::add(double ms) { film_.Add(pm::measure::element::Grain, ms); last_.add(ms, pm::Mono100ns()); }
double GrainFilm::ms() const { return last_.empty() ? 0 : last_.pct(0.5, pm::Mono100ns()); }

namespace portable {
namespace {

GrainHome HomeOf(int threads)   // named as the processor's engine is (portable_engine.cpp KeyOf): with other threads it is another one
{
    static const std::string name = pm::platform::CpuName();
    return { name + " | " + std::to_string(pm::RowThreads(threads)), "", "processor", pm::measure::Side::Processor };
}

// one centre of a small drawn picture on this processor, by the pixels of the one asked for: the same steps on the same threads, in a few hundredths of a second. The best of the
// runs behind the first, which warms up, and of as many as that time holds: what else the PC does at a film's start is no part of it. The plan of an engine and the opening of its stage ask one after the other
double QuickMs(uint32_t w, uint32_t h, int threads)
{
    constexpr uint32_t kW = 480, kH = 270; constexpr int kLeast = 3; constexpr double kFreshS = 10, kSome = 2, kTakesMs = 50;
    static std::mutex m; static struct { int threads = 0; double msOfPixel = 0, at = 0; } last;
    const std::lock_guard<std::mutex> lk(m);
    if (last.threads != threads || pm::MonoS() - last.at > kFreshS) {
        std::array<std::vector<uint8_t>, gr::kShown> film; std::vector<uint8_t> out(size_t(kW) * kH); constexpr uint32_t kStep = 3, kTurn = 97, kDark = 40, kGrain = 5, kTimes = 1664525, kPlus = 1013904223;
        for (uint32_t n = 0; n < film.size(); ++n) { film[n].resize(out.size()); uint32_t at = n + 1;   // a slope that moves, with grain over it
            for (uint32_t y = 0; y < kH; ++y) for (uint32_t x = 0; x < kW; ++x) { at = at * kTimes + kPlus; film[n][size_t(y) * kW + x] = uint8_t(kDark + (x + y / 2 + n * kStep) % kTurn + (at >> 24) % kGrain); } }
        double sd[gr::kBands]; std::fill_n(sd, gr::kBands, kSome); gr::Reference one(kW, kH, gr::kNv12, threads); double best = 0;
        const double began = pm::MonoMs(); for (int run = 0; run < kLeast || pm::MonoMs() - began < kTakesMs; ++run) { const double from = pm::MonoMs();
            one.run({ gr::Raw{ film[0].data(), kW }, gr::Raw{ film[1].data(), kW }, gr::Raw{ film[2].data(), kW } }, { out.data(), kW }, gr::MakeMergeConsts(sd, kW, kH, gr::kNv12), gr::Work::Merge);
            if (const double ms = pm::MonoMs() - from; run == 1 || (run > 1 && ms < best)) best = ms; }
        last = { threads, best / (double(kW) * kH), pm::MonoS() };
    }
    return last.msOfPixel * w * h;
}

class Processor final : public gr::Remover {
public:
    Processor(uint32_t w, uint32_t h, const gr::Storage& store, int threads)
        : ref_(w, h, store, threads), film_(HomeOf(threads), int(w), int(h), false), row_(size_t(w) * gr::SampleBytes(store)), rows_(h), made_(row_ * h) { for (auto& r : raw_) r.resize(row_ * h); }
    bool take(int place, gr::Raw picture, const Centre* c) override
    {
        for (size_t y = 0; y < rows_; ++y) std::memcpy(&raw_[size_t(place)][y * row_], static_cast<const uint8_t*>(picture.data) + y * picture.pitch, row_);
        if (!c) return true;
        auto at = [&](size_t k) { return gr::Raw{ raw_[size_t(c->places[k])].data(), row_ }; }; const double from = pm::MonoMs();
        ref_.run({ at(gr::kBefore), at(gr::kCentre), at(gr::kAfter) }, { made_.data(), row_ }, c->merge, c->work);
        film_.add(pm::MonoMs() - from); return told_ = true;
    }
    bool shown(gr::Shown to) override { for (size_t y = 0; y < rows_; ++y) std::memcpy(static_cast<uint8_t*>(to.data) + y * to.pitch, &made_[y * row_], row_); return true; }
    bool counted(gr::CutWords& words) override { if (!std::exchange(told_, false)) return false; words = *ref_.at<gr::CutWords>(ref_.plan().cut); return true; }
    void restart() override { ref_.clear(ref_.plan().cut, sizeof(gr::CutWords) / sizeof(uint32_t)); told_ = false; }
    const std::string& why() const override { return why_; }
    double ms() const override { return film_.ms(); }
    const char* where() const override { return "the processor"; }

private:
    gr::Reference ref_; GrainFilm film_; size_t row_, rows_; std::array<std::vector<uint8_t>, kPlaces> raw_; std::vector<uint8_t> made_;
    bool told_ = false; std::string why_;   // told_: the counts of the centre made last were not given yet
};
}  // namespace

pm::GrainMs GrainOn(int w, int h, const gr::Wish& wish, std::string& why)
{
    if (!wish.on) return {};
    return pmvs::GrainOn(HomeOf(wish.threads), pm::Costs(pm::FirstCostsOf({}, 0)), w, h, wish, why, [&] { return QuickMs(uint32_t(w), uint32_t(h), wish.threads); }).of;
}
std::unique_ptr<gr::Remover> OpenGrain(uint32_t w, uint32_t h, const gr::Storage& store, const gr::Wish& wish, std::string& why)
{
    GrainOn(int(w), int(h), wish, why);
    return why.empty() ? std::make_unique<Processor>(w, h, store, wish.threads) : nullptr;
}

}  // namespace portable
}  // namespace pmvs
