// SPDX-License-Identifier: GPL-3.0-or-later
// What Auto plans the portable GPU engine with, and the one rule that makes it of the engine's times, a trial's and a film's alike. Pure: no
// Vulkan, no clock. Contract: tests/contract/live_cost.cpp
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <string>
#include "../../logic/auto/caps.h"             // FirstCostsOf, FamilyOf
#include "../../logic/auto/methods.h"          // SrCost
#include "../../logic/auto/portable_costs.h"   // PortableCosts
#include "../../logic/measure/live_cost.h"

namespace pmvs::gpu {

// One source frame (upload, the duplicate test, motion both ways, HUD Lock's update) and one output (generation, upscaling, the copy out). Each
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

// what a plan counts with on a card nothing was measured on: the first estimate (first_costs.json, as every other method's); via: the size between two
// steps of this upscaler (none: one step), whose further pass costs what the core's plan says (methods.h SrCost)
inline pm::PortableCosts FirstCosts(uint32_t vendor, const std::string& card, int w, int h, int outW, int outH, pm::Upscaler up = pm::Upscaler::Auto, pm::Extent via = {})
{
    const std::wstring name(card.begin(), card.end());
    const pm::first::Base b = pm::FirstCostsOf(name, pm::FamilyOf(vendor, name));
    const auto ms = [&](pm::first::Id id, double pixels) { const auto& v = b.ms[size_t(id)]; return b.card * (v[0] + v[1] * pixels / pm::first::kPixels4k); };
    const auto enlarge = [&](pm::SrWay way) { return pm::SrCost(pm::Costs(b), way, pm::Pix(via.w, via.h), 1, false, pm::Pix(outW, outH), 0, up, 0); };
    const double further = via.w ? enlarge(pm::SrWay::TwoSteps) - enlarge(pm::SrWay::Once) : 0;
    return { ms(pm::first::Id::VulkanPair, double(w) * h), ms(pm::first::Id::VulkanPicture, double(outW) * outH) + further, true, std::max(b.off[size_t(pm::first::Id::VulkanPair)], b.off[size_t(pm::first::Id::VulkanPicture)]) };
}

}  // namespace pmvs::gpu
