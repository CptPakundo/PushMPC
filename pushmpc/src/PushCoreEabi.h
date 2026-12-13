// E-ABI application (PushCoreSettings.extMask, eabi::Resolve): the resolved values and source picks into the engine's
// EnhancementSettings, in one place for buildFromPushMpc. Each engine field only when its bit is set, else the engine
// default as before. The graph-time picks (HUD / subtitle / what runs) are eabi::PicksRun (engine-free, contract-checked).
#pragma once
#include "pushmpc/eabi_settings.h"
#include "veyra/Log.h"
#include "veyra/engine/EnhancementSettings.h"
#include "../../logic/picture/grain.h"   // the one grain strength rule (Intake)
#include <algorithm>
#include <cstring>
#include <format>

namespace pushmpc::eabi {

// The core's intake of a host's settings (open, settings change, prewarm2): the defaults of the fields a shorter struct lacks, the
// caller's bytes up to its size, only the E-ABI bits its struct holds, the HDR curve off for an old host or the bit clear and its id
// terminated before any lookup, grain removal clamped to 0..2 with a sane strength. false: a struct older than the base block.
inline bool Intake(const PushCoreSettings* in, PushCoreSettings& out) {
    if (!in || in->structSize < PUSHCORE_SETTINGS_SIZE_BASE) return false;
    PushCoreSettings s{};
    s.srFamily = PUSHCORE_SR_FAMILY_STANDARD; s.deband = 0; s.debandStrength = PUSHCORE_DEBAND_MEDIUM;
    s.fgBackend = PUSHCORE_FG_VFG; s.fgTier = 1; s.srMethod = PUSHCORE_SR_METHOD_RTX; s.cutGuard = 1; s.fgLite = 0; s.heldFrames = 0;
    s.grainRemoval = 0; s.grainStrength = PUSHCORE_GRAIN_STRENGTH_DEFAULT;
    std::memcpy(&s, in, std::min<size_t>(in->structSize, sizeof(PushCoreSettings)));
    s.structSize = sizeof(PushCoreSettings);
    s.extMask = ClampMask(s.extMask, in->structSize);
    if (!(s.extMask & PUSHCORE_EXT_HDR_CURVE)) { std::memset(s.hdrCurve, 0, sizeof(s.hdrCurve)); s.hdrCurvePeakNits = 0; }
    s.hdrCurve[sizeof(s.hdrCurve) - 1] = 0;
    if (s.grainRemoval < 0 || s.grainRemoval > 2) s.grainRemoval = 0;   // engine/src/stages/grain.h grainOn
    s.grainStrength = float(pm::grain::StrengthOf(s.grainStrength));
    out = s;
    return true;
}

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
    if (asked != 0)
        veyra::log::info("pushcore", std::format("E-ABI: asked {:#x}, applied {:#x}: VFG flow {} / high {}, VFG quality cap {}, fast fallback {}, VSR strength {}, "
            "Smart SR {}, deblur {}, FSR RCAS {}, NIS {}, anti-flicker {}, border guard {}, HUD protect {}, video denoise {}, flow {} / grid {} / half {}, picks {:#x}",
            asked, m, e.vfgFlowRes, e.vfgHighFlowRes, e.vfgQualityCap, int(e.fastFallback), e.vsrStrength, e.smartSr, e.deblurTier,
            e.fsrSharpness, e.nisSharpness, e.antiFlicker, e.borderGuard, e.hudProtect, e.videoDenoise, e.flowQuality, e.nvidiaFlowGrid, e.amdFlowHalfRes, e.implKey()));
    if ((asked & (PUSHCORE_EXT_SMART_SR | PUSHCORE_EXT_DEBLUR)) & ~m)
        veyra::log::info("pushcore", std::format("E-ABI: Smart SR / deblur not applied ({})", !rtxReal ? "needs RTX VSR on an NVIDIA GPU" : enlarges ? "deblur: an upscale is needed" : "value out of range"));
}

}  // namespace pushmpc::eabi
