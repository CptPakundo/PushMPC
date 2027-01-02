// portable_vision.cpp: see portable_vision.h.
#include "portable_vision.h"
#include <map>
#include <mutex>
#include <vector>
#include "../../base/clock.h"
#include "../../logic/auto/caps.h"   // FirstCostsOf: how far the table says an estimate may be off
#include "../../platform/store/engine_costs.h"
#include "portable_grain.h"   // ThisProcessor

namespace pmvs::portable {
namespace {

namespace gr = pm::grain;

// a small coloured picture's worth, by the pixels: the best run behind the first, as laying grain is estimated (portable_grain.cpp)
double QuickMs(int w, int h, int threads)
{
    constexpr int kW = 480, kH = 270, kRuns = 4; constexpr uint8_t kGrey = 100, kBlue = 90, kRed = 160;
    static std::mutex m; static std::map<int, double> known; const std::lock_guard<std::mutex> lk(m);   // threads -> ms of a pixel
    if (const auto at = known.find(threads); at != known.end()) return at->second * w * h;
    constexpr int cw = (kW + 1) / 2, ch = (kH + 1) / 2; std::vector<uint8_t> luma(size_t(kW) * kH, kGrey), u(size_t(cw) * ch, kBlue), v(size_t(cw) * ch, kRed), to[3] = { luma, u, v };
    const pm::vision::Rows rows({ {}, pm::Light::Sdr, 8, 0 }, threads); double best = 0;
    for (int run = 0; run < kRuns; ++run) {
        const double from = pm::MonoMs(); rows({ luma.data(), kW, u.data(), v.data(), cw }, { to[0].data(), kW, to[1].data(), to[2].data(), cw }, kW, kH, { pm::vision::Kind::Green });
        if (const double ms = pm::MonoMs() - from; run == 1 || (run > 1 && ms < best)) best = ms;
    }
    return (known[threads] = best / (double(kW) * kH)) * w * h;
}

}  // namespace

Seen SeenOn(const Seeing& s)
{
    Seen r; r.film = s.film; if (!s.film.On()) return r;
    gr::Wish by; by.byHand = true; by.fps = s.fps; by.preset = s.preset; by.film = s.name;   // the user's own word, whatever default it stands beside
    const gr::Takes t = gr::TakesOn(ThisProcessor(s.threads, kSeenRows), pm::cost_file::Load(), pm::Costs(pm::FirstCostsOf({}, 0)), { s.w, s.h, gr::What::Seen, s.beside }, by, r.why, [&](double) { return QuickMs(s.w, s.h, s.threads); });
    if (!r.why.empty()) { r.lack.why = pm::live::kStays; r.lack.takes = t.of.wants; r.lack.left = t.of.left; }   // it is the user's own: it stays, and the app says so
    r.takes.ms = r.why.empty() ? t.of.ms : t.of.wants; r.takes.off = t.of.off; r.takes.guess = !t.known; r.takes.processor = true; return r;
}

SeenLayer::SeenLayer(const Seeing& s, int bits, int shift)
    : wish_(s.film.wish), rows_({ s.film.codes, s.film.light, bits, shift }, s.threads), w_(s.w), h_(s.h), film_(std::make_shared<gr::FilmTakes>(pm::CostHomeOf(pm::measure::Side::Processor), ThisProcessor(s.threads, kSeenRows), s.w, s.h, false, gr::What::Seen)) {}
void SeenLayer::over(const pm::vision::PlanesOf<uint8_t>& on, int w, int h)
{
    const double from = pm::MonoMs(); rows_(on, w, h, wish_); if (w == w_ && h == h_) film_->add(pm::MonoMs() - from);
}

}  // namespace pmvs::portable
