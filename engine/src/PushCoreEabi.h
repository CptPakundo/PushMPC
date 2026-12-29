// E-ABI application (PushCoreSettings.extMask, eabi::Resolve): the resolved values and source picks into the engine's
// EnhancementSettings, in one place for buildFromPushMpc. Each engine field only when its bit is set, else the engine
// default as before. The graph-time picks (HUD / subtitle / what runs) are eabi::PicksRun (engine-free, contract-checked).
#pragma once
#include "logic/auto/methods.h"   // PickSrWay
#include "logic/settings/eabi_rules.h"
#include "veyra/Log.h"
#include "veyra/engine/EnhancementSettings.h"
#include <cmath>
#include <format>

namespace pushmpc::eabi {

// rtxReal / enlarges: Resolve's facts (Smart SR / deblur only for RTX VSR on a real NVIDIA adapter; deblur only at the source size)
inline void Apply(veyra::engine::EnhancementSettings& s, const Resolved& e, uint32_t asked, bool rtxReal, bool enlarges) {
    namespace ve = veyra::engine;
    const uint32_t m = e.mask;
    if (m & PUSHCORE_EXT_VFG_FLOW) s.vfgFlowResolution = e.vfgFlowRes;
    if (m & PUSHCORE_EXT_VFG_HIGH_FLOW)   // one fact: AMD's DirectML VFG reads its flow resolution from its own engine field
        (s.frameGenerationBackend == ve::FrameGenerationBackend::AmdVfg ? s.amdVfgFlowResolution : s.vfgHighFlowResolution) = e.vfgHighFlowRes;
    if (m & PUSHCORE_EXT_VSR_STRENGTH) s.vsrStrength = e.vsrStrength;
    if (m & PUSHCORE_EXT_SMART_SR) s.smartSr = e.smartSr;
    if (m & PUSHCORE_EXT_DEBLUR) s.videoSrQuality = ve::videoSrQualityFor(ve::VideoSrFamily::Deblur, e.deblurTier);
    if (m & PUSHCORE_EXT_FSR_RCAS) s.fsrSrSharpness = e.fsrSharpness;
    if (m & PUSHCORE_EXT_NIS_SHARP) s.nisSharpness = e.nisSharpness;
    if (m & PUSHCORE_EXT_FG_GUARDS) { s.fgAntiFlicker = e.antiFlicker; s.fgBorderGuard = e.borderGuard; }
    if (m & PUSHCORE_EXT_HUD_PROTECT) s.hudProtect = ve::HudProtectMode(e.hudProtect);
    if (m & PUSHCORE_EXT_VIDEO_DENOISE) s.videoDenoiseEnabled = e.videoDenoise;
    if (m & PUSHCORE_EXT_FLOW_QUALITY) s.flow = ve::FlowQuality(e.flowQuality);
    if (m & PUSHCORE_EXT_FLOW_GRID) s.nvidiaFlowGrid = e.nvidiaFlowGrid;
    if (m & PUSHCORE_EXT_FLOW_HALF) s.amdFlowHalfResolution = e.amdFlowHalfRes;
    if (e.color != PUSHCORE_COLOR_UNCHANGED) {   // the engine's grade stage exists only for a figure off 100 (ColorSettings: exposure in EV, the rest -100..100)
        const auto percent = [&](uint32_t shift) { return float((e.color >> shift) & 255u); };
        s.color.enabled = true;
        s.color.exposure = std::log2(percent(PUSHCORE_COLOR_BRIGHTNESS_SHIFT) / 100.0f);
        s.color.contrast = percent(PUSHCORE_COLOR_CONTRAST_SHIFT) - 100.0f;
        s.color.saturation = percent(PUSHCORE_COLOR_SATURATION_SHIFT) - 100.0f;
        s.color.temperature = percent(PUSHCORE_COLOR_WARMTH_SHIFT) - 100.0f;
    }
    if (asked != 0)
        veyra::log::info("pushcore", std::format("E-ABI: asked {:#x}, applied {:#x}: VFG flow {} / high {}, VFG quality cap {}, fast fallback {}, VSR strength {}, "
            "Smart SR {}, deblur {}, FSR RCAS {}, NIS {}, anti-flicker {}, border guard {}, HUD protect {}, video denoise {}, flow {} / grid {} / half {}, picks {:#x}, colour {:#x}",
            asked, m, e.vfgFlowRes, e.vfgHighFlowRes, e.vfgQualityCap, int(e.fastFallback), e.vsrStrength, e.smartSr, e.deblurTier,
            e.fsrSharpness, e.nisSharpness, e.antiFlicker, e.borderGuard, e.hudProtect, e.videoDenoise, e.flowQuality, e.nvidiaFlowGrid, e.amdFlowHalfRes, e.implKey(), e.color));
    if ((asked & (PUSHCORE_EXT_SMART_SR | PUSHCORE_EXT_DEBLUR)) & ~m)
        veyra::log::info("pushcore", std::format("E-ABI: Smart SR / deblur not applied ({})", !rtxReal ? "needs RTX VSR on an NVIDIA GPU" : enlarges ? "deblur: an upscale is needed" : "value out of range"));
}

// The optional way to enlarge (EXT_SR_EXTRA), as methods.h PickSrWay answers for the upscaler that runs, and DLSS's model by the size of one step.
// asked: the host's settings; lost: the ways that did not start in this instance (PUSHCORE_SRLOST_*)
inline pm::SrWayPick ApplyWay(veyra::engine::EnhancementSettings& s, const Resolved& e, const PushCoreSettings& asked, uint32_t runSr, uint32_t family, bool nvidia, uint32_t lost, pm::Extent src) {
    const auto stage = veyra::pipeline::srStageExtents({src.w, src.h}, s.srTarget).evaluated;
    const pm::Upscaler up = pm::UpscalerOfCore(runSr); const pm::Extent out{stage.width, stage.height};
    const pm::SrWayPick way = pm::PickSrWay(pm::UpRowOf(up), {e.twoSteps, e.above, e.smartSr, pm::SrOutside(up, nvidia, family), lost}, src, out);
    const bool two = way.way == pm::SrWay::TwoSteps;
    if (way.way != pm::SrWay::Once) s.srVia = {way.via.w, way.via.h};
    if (two) {
        if (runSr == PUSHCORE_SR_METHOD_NIS) s.videoSrQuality = veyra::engine::kVideoSrNis;   // PushFPS's runs as a single pass only
        s.dualSrEnabled = true; s.dualSrQuality = s.videoSrQuality;
    }
    if (runSr == PUSHCORE_SR_METHOD_DLSS) {   // srQuality = PUSHCORE_DLSS_SR_MODEL_* (pinned)
        constexpr double kModelLFrom = 2.5;   // unset: DLSS SDK 310.9 preset defaults (Performance 2x -> M, Ultra Performance 3x -> L), split at the midpoint
        const bool pinned = asked.srQuality >= PUSHCORE_DLSS_SR_MODEL_K && asked.srQuality <= PUSHCORE_DLSS_SR_MODEL_L;
        s.dlssSrModel = (pinned ? asked.srQuality : (two ? way.via.w : out.w) >= kModelLFrom * src.w ? PUSHCORE_DLSS_SR_MODEL_L : PUSHCORE_DLSS_SR_MODEL_M) - PUSHCORE_DLSS_SR_MODEL_K;
    }
    return way;
}

}  // namespace pushmpc::eabi
