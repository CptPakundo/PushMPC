// SPDX-License-Identifier: GPL-3.0-or-later
// What Auto plans the portable GPU engine with, and the one rule that makes it of the engine's times, a trial's and a film's alike. Pure: no
// Vulkan, no clock. Contract: tests/contract/live_cost.cpp
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <set>
#include <string>
#include "../../logic/auto/caps.h"             // FirstCostsOf, FamilyOf
#include "../../logic/auto/methods.h"          // SrCost
#include "../../logic/auto/portable_costs.h"   // PortableCosts
#include "../../logic/measure/live_cost.h"

namespace pmvs::gpu {

// One source frame (upload, the duplicate test, motion both ways, HUD Lock's update) and one output (generation, the copy out; enlarging: EnlargeCost). Each
// costs the larger of the GPU's time of its jobs and the processor's own work for it: the two run side by side, so the slower one sets the rate,
// and waiting for the other, for a ticket or for a lock is no cost
struct GpuCalibration {
    double meMs = 0, genMs = 0; bool ok = false;
    static const std::array<double GpuCalibration::*, 2> kCosts;
    // the jobs' times on the GPU; Host + a job: the processor's recording of it; then its work outside the jobs: the copy in, the fit of the
    // pair's global motion, the copy out
    enum Stage { Motion, Gen, Upload, Dedup, Hud, Export, Host, CopyIn = 2 * Host, Fit, CopyOut, kStages };
    static const std::array<pm::measure::Work, kStages> kWork;
    static GpuCalibration OfStages(const std::array<double, kStages>& ms)   // without a motion or a generation time: not measured
    {
        const double pair = ms[Motion] + ms[Upload] + ms[Dedup] + ms[Hud], out = ms[Gen] + ms[Export];
        const double hostPair = ms[Host + Motion] + ms[Host + Upload] + ms[Host + Dedup] + ms[Host + Hud] + ms[CopyIn] + ms[Fit];
        const double hostOut = ms[Host + Gen] + ms[Host + Export] + ms[CopyOut];
        return { ms[Motion] > 0 ? std::max(pair, hostPair) : 0, ms[Gen] > 0 ? std::max(out, hostOut) : 0, true };
    }
};
inline constexpr std::array<double GpuCalibration::*, 2> GpuCalibration::kCosts = { &GpuCalibration::meMs, &GpuCalibration::genMs };
inline constexpr std::array<pm::measure::Work, GpuCalibration::kStages> GpuCalibration::kWork = [] {
    using namespace pm::measure;
    constexpr Element jobs[Host] = { element::Flow, element::FgNext, element::Ingress, element::HeldTest, element::Logo, element::Export };
    std::array<Work, kStages> w{};
    for (size_t i = 0; i < Host; ++i) { w[i] = { jobs[i], Side::Card }; w[Host + i] = { jobs[i], Side::Processor }; }
    w[CopyIn] = { element::CopyIn, Side::Processor }; w[Fit] = { element::MotionFit, Side::Processor }; w[CopyOut] = { element::CopyOut, Side::Processor };
    return w;
}();

// What enlarging takes for one shown picture, the film's own as a made one: a work of its own beside the two above, from the picture at the film's size to the one that has left (upscaling,
// packing, the copy out). So one figure serves whatever quality made the picture, and a film without added ones measures it too
struct EnlargeCost {
    double ms = 0;
    static constexpr bool kOfOutput = true;   // live_cost.h PixelsOf
    static const std::array<double EnlargeCost::*, 1> kCosts;
    enum Stage { Enlarge, Gen = Enlarge, Export, Host, CopyOut = 2 * Host, kStages };   // as above: Host + a job, the processor's recording of it
    static const std::array<pm::measure::Work, kStages> kWork;
    static EnlargeCost OfStages(const std::array<double, kStages>& ms)
    {
        return { ms[Enlarge] > 0 ? std::max(ms[Enlarge] + ms[Export], ms[Host + Enlarge] + ms[Host + Export] + ms[CopyOut]) : 0 };
    }
    // which of these a stage of GpuCalibration's is where the engine enlarges: what leaves is the enlarged picture; -1: none
    static int Of(int stage) { return stage == GpuCalibration::Export ? int(Export) : stage == GpuCalibration::Host + GpuCalibration::Export ? Host + Export : stage == GpuCalibration::CopyOut ? int(CopyOut) : -1; }
};
inline constexpr std::array<double EnlargeCost::*, 1> EnlargeCost::kCosts = { &EnlargeCost::ms };
inline constexpr std::array<pm::measure::Work, EnlargeCost::kStages> EnlargeCost::kWork = [] {
    using namespace pm::measure;
    return std::array<Work, kStages>{ { { element::Sr, Side::Card }, { element::Export, Side::Card }, { element::Sr, Side::Processor }, { element::Export, Side::Processor }, { element::CopyOut, Side::Processor } } };
}();

// ... and what the last step takes for one shown picture (Config::hdr, seen: an ordinary film shown in HDR, Colour vision assist, or both), whoever made or enlarged it: the engine's last job, from the picture as it is drawn to the one that leaves
struct CurveCost {
    double ms = 0;
    static constexpr bool kOfOutput = true;
    static const std::array<double CurveCost::*, 1> kCosts;
    enum Stage { Curve, Gen = Curve, Host, kStages };   // Host: the processor's recording of it
    static const std::array<pm::measure::Work, kStages> kWork;
    static CurveCost OfStages(const std::array<double, kStages>& ms) { return { ms[Curve] > 0 ? std::max(ms[Curve], ms[Host]) : 0 }; }
};
inline constexpr std::array<double CurveCost::*, 1> CurveCost::kCosts = { &CurveCost::ms };
inline constexpr std::array<pm::measure::Work, CurveCost::kStages> CurveCost::kWork = { { { pm::measure::element::Curve, pm::measure::Side::Card }, { pm::measure::element::Curve, pm::measure::Side::Processor } } };

// what a plan counts with on a card nothing was measured on: the first estimates (first_costs.json, as every other method's), each work by its pixels
struct FirstMs {
    pm::first::Base b;
    FirstMs(uint32_t vendor, const std::string& card) { const std::wstring name(card.begin(), card.end()); b = pm::FirstCostsOf(name, pm::FamilyOf(vendor, name)); }
    double ms(pm::first::Id id, double pixels) const { const auto& v = b.ms[size_t(id)]; return b.card * (v[0] + v[1] * pixels / pm::first::kPixels4k); }
    double off(pm::first::Id id) const { return b.off[size_t(id)]; }
};
inline pm::PortableCosts FirstCosts(uint32_t vendor, const std::string& card, int w, int h)
{
    using pm::first::Id; const FirstMs f(vendor, card); const double pixels = double(w) * h;
    return { f.ms(Id::VulkanPair, pixels), f.ms(Id::VulkanPicture, pixels), true, std::max(f.off(Id::VulkanPair), f.off(Id::VulkanPicture)) };
}
// ... and enlarging: what a made picture of the finished size takes more than one of the film's. via: the size between two steps of this upscaler (none: one step), whose further pass costs what
// the core's plan says (methods.h SrCost)
inline pm::ShownMs FirstEnlarge(uint32_t vendor, const std::string& card, pm::Extent in, pm::Extent out, pm::Upscaler up, pm::Extent via = {})
{
    using pm::first::Id; const FirstMs f(vendor, card); const auto pixels = [](pm::Extent e) { return double(e.w) * e.h; };
    const auto pass = [&](pm::SrWay way) { return pm::SrCost(pm::Costs(f.b), way, pm::Pix(via.w, via.h), 1, false, pm::Pix(out.w, out.h), 0, up, 0); };
    return { f.ms(Id::VulkanPicture, pixels(out)) - f.ms(Id::VulkanPicture, pixels(in)) + (via.w ? pass(pm::SrWay::TwoSteps) - pass(pm::SrWay::Once) : 0), f.off(Id::VulkanPicture), true };
}
// ... and the last step: the curve and the assist as on the core (first_costs.json's own figures for them) and, where pictures leave through normal memory, their way there, which is this step's own: at most what a made picture
// of that size takes, most of which is that way
inline pm::ShownMs FirstLast(uint32_t vendor, const std::string& card, pm::Extent out, bool onCard, bool hdr, bool seen)
{
    using pm::first::Id; const FirstMs f(vendor, card); const double pixels = double(out.w) * out.h;
    return { (hdr ? f.ms(Id::Itm4k, pixels) : 0) + (seen ? f.ms(Id::Vision4k, pixels) : 0) + (onCard ? 0 : f.ms(Id::VulkanPicture, pixels)), std::max({ hdr ? f.off(Id::Itm4k) : 1, seen ? f.off(Id::Vision4k) : 1, onCard ? 1 : f.off(Id::VulkanPicture) }), true };
}
// nobody did it here yet: that estimate, times how far the one of a made picture was off on this card
inline pm::ShownMs ByThisCard(pm::ShownMs e, const pm::PortableCosts& first, const GpuCalibration& made) { e.ms *= made.genMs / first.genMs; e.here = true; return e; }

// Whose enlarging went in this process (by the key of its cost and the film's rate): it comes back only with so much of a picture's time to spare. A player makes its filter anew at every seek, and a film at the
// limit would have its picture change size at each
class LeftOut {
public:
    static constexpr double kSpare = 0.1;   // declared, not measured
    double Spare(const pm::measure::CostKey& key) const { return gone_.contains(key) ? kSpare : 0; }
    void Now(const pm::measure::CostKey& key, bool gone) { if (gone) gone_.insert(key); else gone_.erase(key); }
private:
    std::set<pm::measure::CostKey> gone_;
};

}  // namespace pmvs::gpu
