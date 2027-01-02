// The core's output HDR state (PASS-5, one owner, one lock): the HDR curve record in force (Resolve(settings) at open and at
// every pushcore_setSettings) and the output HDR info the one resolve publishes for hosts (PushCoreOutputInfo: hdrMetaRewritten,
// hdr10Metadata, generation). Writers: open + setSettings (setCurve), the resolve at open / setSettings / applySettingsLive / a
// failed curve pass on the poll thread (Publish); readers: submit (the Batch's curve stamp), pushcore_outputInfo (Read). All under `lock`.
#pragma once
#include "PushCoreHdrCurve.h"
#include "../../logic/hdr/mastering.h"   // DeclaredLight
#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>

namespace pushmpc::hdrout {

// BT.2020 primaries + D65 white (x, y in 0.00002 units, DXGI_HDR_METADATA_HDR10), as Veyra sends them
// kP3*: P3-D65, the mastering colours an SDR picture shown as HDR10 is sent with (its content is BT.709)
inline constexpr UINT16 kP3Red[2] = {34000, 16000}, kP3Green[2] = {13250, 34500}, kP3Blue[2] = {7500, 3000};
inline constexpr UINT16 kRed[2] = {35400, 14600}, kGreen[2] = {8500, 39850}, kBlue[2] = {6550, 2300}, kWhite[2] = {15635, 16450};

struct State {
    void setCurve(const hdrcurve::Resolved& r) { std::lock_guard<std::mutex> lk(lock); curve = r; }
    hdrcurve::Constants k() const { std::lock_guard<std::mutex> lk(lock); return curve.k; }
    // Every HDR10 output; curve off: the source's own values (0 = absent: hosts keep the source's side data). Curve pass on an HDR
    // source (mode(k) >= 0: the egress's curveMode): Veyra's resolve of the preset's metadata block (hdrCurve.meta, the one Veyra
    // sends with its curve, VideoPresenter.cpp:560 + 1717-1718; not its swap-chain "send" gate: hosts own no swap chain) through
    // clampMetadataToCurve (CLL/FALL to the curve's cap): rewritten, so hosts replace the static block and drop HDR10+ / Dolby Vision
    // (pm::OutputSideRule). hdr10Out false (no graph yet / SDR output): all 0. The generation (PASS-6) = "the output info's
    // content changed": +1 only when {rewritten, recoloured, the block, the multiplier} differs from the last published (or none was yet);
    // the multiplier is part of it because hosts take a live apply's multiplier on the generation (the filter's TryApplyLive).
    // Returns the generation in force
    // recolours(k): Colour vision assist runs over what leaves (the egress's recolours)
    template <class ModeFn, class SeenFn>
    uint32_t Publish(bool hdr10Out, bool hdrIn, double peak, double cll, double fall, uint32_t multiplier, ModeFn mode, SeenFn recolours) {
        using namespace veyra::engine;
        std::lock_guard<std::mutex> lk(lock);
        const bool wasRewritten = rewritten, wasRecoloured = recoloured; const DXGI_HDR_METADATA_HDR10 wasMeta = meta; const uint32_t wasK = k_;
        rewritten = false; recoloured = recolours(curve.k); meta = {}; k_ = multiplier;
        if (hdr10Out) {
            HdrSourceMetadata src;
            src.observe(1, hdrIn, peak, cll, fall);
            rewritten = hdrIn && mode(curve.k) >= 0;
            HdrMetadataLuminance light{ src.peak, 0, src.cll, src.fall };   // curve off: the source's values as they are (0 = absent)
            if (rewritten) light = clampMetadataToCurve(resolveHdrMetadataLuminance(curve.meta, src), curve.base, {});
            std::memcpy(meta.RedPrimary, kRed, sizeof kRed); std::memcpy(meta.GreenPrimary, kGreen, sizeof kGreen);
            std::memcpy(meta.BluePrimary, kBlue, sizeof kBlue); std::memcpy(meta.WhitePoint, kWhite, sizeof kWhite);
            meta.MaxMasteringLuminance = light.peak; meta.MinMasteringLuminance = light.minX10000;
            meta.MaxContentLightLevel = uint16_t(light.cll); meta.MaxFrameAverageLightLevel = uint16_t(light.fall);
        }
        if (mode(curve.k) == hdrcurve::kSdrToPq) {   // PushMPC's SDR to HDR curve: its own light, as the DirectShow filter sends it
            const pm::hdr::HdrLight light = pm::hdr::DeclaredLight(curve.k.sdr.Peak(), curve.k.sdr.average);
            rewritten = true;
            std::memcpy(meta.RedPrimary, kP3Red, sizeof kP3Red); std::memcpy(meta.GreenPrimary, kP3Green, sizeof kP3Green);
            std::memcpy(meta.BluePrimary, kP3Blue, sizeof kP3Blue); std::memcpy(meta.WhitePoint, kWhite, sizeof kWhite);
            meta.MaxMasteringLuminance = light.peak; meta.MinMasteringLuminance = 1;   // 0.0001 cd/m2
            meta.MaxContentLightLevel = UINT16(light.peak); meta.MaxFrameAverageLightLevel = UINT16(light.average);
        }
        const bool changed = gen == 0 || rewritten != wasRewritten || recoloured != wasRecoloured || k_ != wasK || std::memcmp(&meta, &wasMeta, sizeof meta) != 0;
        if (changed) ++gen;
        veyra::log::info("display-color", std::format("output HDR10 metadata (generation {}{}): peak={} min={} cll={} fall={} rewritten={} recoloured={}", gen,
            changed ? "" : ", unchanged", meta.MaxMasteringLuminance, meta.MinMasteringLuminance, meta.MaxContentLightLevel, meta.MaxFrameAverageLightLevel, int(rewritten), int(recoloured)));
        return gen;
    }
    void Read(PushCoreOutputInfo& info) const {
        static_assert(sizeof(info.hdr10Metadata) == sizeof(DXGI_HDR_METADATA_HDR10), "HDR10 metadata layout");
        std::lock_guard<std::mutex> lk(lock);
        info.generation = gen;
        info.hdrMetaRewritten = rewritten ? 1 : 0; info.recoloured = recoloured ? 1 : 0;
        std::memcpy(&info.hdr10Metadata, &meta, sizeof(meta));
    }
private:
    mutable std::mutex lock;
    hdrcurve::Resolved curve;
    bool rewritten = false;   // meta is the curve-clamped one
    bool recoloured = false;  // Colour vision assist runs
    DXGI_HDR_METADATA_HDR10 meta{};
    uint32_t k_ = 0;          // the multiplier published with it (compared only: pushcore_outputInfo reads the live one)
    uint32_t gen = 0;         // PushCoreOutputInfo.generation
};

}  // namespace pushmpc::hdrout
