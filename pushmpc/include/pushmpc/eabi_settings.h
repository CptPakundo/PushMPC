// E-ABI (PushCoreSettings.extMask block): which engine values the newer switches resolve to. Engine-free, so auto_test
// checks the same rule pushcore applies (buildFromPushMpc / buildGraphOnce assign an engine field only when its bit is
// in `mask` below; mask 0 leaves every engine value as before the block).
#pragma once
#include "pushcore_abi.h"
#include <cstddef>
#include <cstdint>

namespace pushmpc::eabi {

// The bits whose field lies inside the caller's struct (a caller with a partial block gets nothing past its size).
inline uint32_t ClampMask(uint32_t mask, uint32_t structSize) {
    struct Bit { uint32_t bit; size_t end; };
    static const Bit bits[] = {
        {PUSHCORE_EXT_VFG_FLOW, offsetof(PushCoreSettings, vfgFlowRes) + 4}, {PUSHCORE_EXT_VFG_HIGH_FLOW, offsetof(PushCoreSettings, vfgHighFlowRes) + 4},
        {PUSHCORE_EXT_VFG_MIXED, offsetof(PushCoreSettings, vfgMixed) + 4}, {PUSHCORE_EXT_VSR_STRENGTH, offsetof(PushCoreSettings, vsrStrength) + 4},
        {PUSHCORE_EXT_SMART_SR, offsetof(PushCoreSettings, smartSr) + 4}, {PUSHCORE_EXT_DEBLUR, offsetof(PushCoreSettings, deblur) + 4},
        {PUSHCORE_EXT_FSR_RCAS, offsetof(PushCoreSettings, fsrSharpness) + 4}, {PUSHCORE_EXT_NIS_SHARP, offsetof(PushCoreSettings, nisSharpness) + 4},
        {PUSHCORE_EXT_FG_GUARDS, offsetof(PushCoreSettings, fgGuards) + 4}, {PUSHCORE_EXT_HUD_PROTECT, offsetof(PushCoreSettings, hudProtect) + 4},
        {PUSHCORE_EXT_VIDEO_DENOISE, offsetof(PushCoreSettings, videoDenoise) + 4}};
    if (structSize < offsetof(PushCoreSettings, extMask) + 4) return 0;
    uint32_t out = 0;
    for (const Bit& b : bits) if ((mask & b.bit) && b.end <= structSize) out |= b.bit;
    return out;
}

struct Resolved {
    uint32_t mask = 0;               // the bits that set an engine field (input bits that are valid and allowed here)
    uint32_t vfgFlowRes = 540, vfgHighFlowRes = 540;
    uint32_t vfgQualityCap = 2;      // VFG: 2 (today) or 5 (mixed tiers)
    bool fastFallback = false;
    uint32_t vsrStrength = 100;
    bool smartSr = false;
    uint32_t deblurTier = 0;         // 1..4 -> engine videoSrQuality 11 + tier (VideoSrFamily::Deblur)
    uint32_t fsrSharpness = 0, nisSharpness = 25;
    bool antiFlicker = false, borderGuard = false;
    uint32_t hudProtect = 0;
    bool videoDenoise = false;
};

// rtxOnRealNvidia: the run's upscaler is RTX VSR on an NVIDIA adapter (not ZLUDA, not the anime route).
// vfg: the run's frame generation is VFG (the mixed-tier lift applies to VFG only; PushFlow keeps its tier clamp).
// enlarges: the SR stage must upscale (deblur runs at the source size only).
inline Resolved Resolve(const PushCoreSettings& s, bool rtxOnRealNvidia, bool vfg, bool enlarges) {
    Resolved r;
    const uint32_t m = s.extMask;
    auto medium = [](uint32_t v) { return v == 540 || v == 720 || v == 864 || v == 1080; };
    auto high = [](uint32_t v) { return v == 540 || v == 480 || v == 448 || v == 416 || v == 384; };
    if ((m & PUSHCORE_EXT_VFG_FLOW) && medium(s.vfgFlowRes)) { r.vfgFlowRes = s.vfgFlowRes; r.mask |= PUSHCORE_EXT_VFG_FLOW; }
    if ((m & PUSHCORE_EXT_VFG_HIGH_FLOW) && high(s.vfgHighFlowRes)) { r.vfgHighFlowRes = s.vfgHighFlowRes; r.mask |= PUSHCORE_EXT_VFG_HIGH_FLOW; }
    if (m & PUSHCORE_EXT_VFG_MIXED) {
        if (vfg && (s.vfgMixed & 1u)) r.vfgQualityCap = 5;
        r.fastFallback = (s.vfgMixed & 2u) != 0;
        r.mask |= PUSHCORE_EXT_VFG_MIXED;
    }
    if (m & PUSHCORE_EXT_VSR_STRENGTH) { r.vsrStrength = s.vsrStrength > 100 ? 100 : s.vsrStrength; r.mask |= PUSHCORE_EXT_VSR_STRENGTH; }
    if ((m & PUSHCORE_EXT_SMART_SR) && rtxOnRealNvidia) { r.smartSr = s.smartSr != 0; r.mask |= PUSHCORE_EXT_SMART_SR; }
    if ((m & PUSHCORE_EXT_DEBLUR) && rtxOnRealNvidia && !enlarges && s.deblur >= 1 && s.deblur <= 4) { r.deblurTier = uint32_t(s.deblur); r.mask |= PUSHCORE_EXT_DEBLUR; }
    if (m & PUSHCORE_EXT_FSR_RCAS) { r.fsrSharpness = s.fsrSharpness > 100 ? 100 : s.fsrSharpness; r.mask |= PUSHCORE_EXT_FSR_RCAS; }
    if (m & PUSHCORE_EXT_NIS_SHARP) { r.nisSharpness = s.nisSharpness > 100 ? 100 : s.nisSharpness; r.mask |= PUSHCORE_EXT_NIS_SHARP; }
    if (m & PUSHCORE_EXT_FG_GUARDS) { r.antiFlicker = (s.fgGuards & 1u) != 0; r.borderGuard = (s.fgGuards & 2u) != 0; r.mask |= PUSHCORE_EXT_FG_GUARDS; }
    if ((m & PUSHCORE_EXT_HUD_PROTECT) && s.hudProtect <= 2) { r.hudProtect = s.hudProtect; r.mask |= PUSHCORE_EXT_HUD_PROTECT; }
    if (m & PUSHCORE_EXT_VIDEO_DENOISE) { r.videoDenoise = s.videoDenoise != 0; r.mask |= PUSHCORE_EXT_VIDEO_DENOISE; }
    return r;
}

}  // namespace pushmpc::eabi
