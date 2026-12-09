// PushMPC filter: the HDR10 side data of the output samples (IMediaSideData, LAV's contract). The builder every path that makes
// its own block uses, the source-min fix, the core's output block applied per pm::OutputSideRule, and the one re-read of the core's
// output info when its generation moved. Included after SideData (PushMpcFilter.cpp); the filter keeps only the call sites.
#pragma once
#include <format>
#include <iterator>
#include <string>
#include "IMediaSideData.h"
#include "pushmpc/pushcore_abi.h"
#include "../../logic/hdr/side_trace.h"

// mastering display primaries (x, y of G, B, R, IMediaSideData's order) and D65 white; the min stated instead of 0 ("unknown")
inline constexpr double kBt2020Gbr[6] = {0.170, 0.797, 0.131, 0.046, 0.708, 0.292}, kP3Gbr[6] = {0.265, 0.690, 0.150, 0.060, 0.680, 0.320};
inline constexpr double kD65[2] = {0.3127, 0.3290}, kMinNonZero = 0.0001;
// One HDR10 static metadata builder for every path that makes its own (Dolby Vision P5, SDR to HDR, HLG): mastering
// display (primaries: 0 = P3-D65, 1 = BT.2020; max / min cd/m2, min never 0: MPC-VR then ignores MaxCLL) and content
// light levels (cll 0 = none)
inline void SetHdr10Side(SideData& s, int primaries, double maxLum, double minLum, unsigned cll, unsigned fall)
{
    MediaSideDataHDR h = {};
    const double* xy = primaries == 1 ? kBt2020Gbr : kP3Gbr;
    for (size_t i = 0; i < std::size(h.display_primaries_x); ++i) { h.display_primaries_x[i] = xy[2 * i]; h.display_primaries_y[i] = xy[2 * i + 1]; }
    h.white_point_x = kD65[0]; h.white_point_y = kD65[1];
    h.max_display_mastering_luminance = maxLum; h.min_display_mastering_luminance = minLum > 0.0 ? minLum : kMinNonZero;
    s.m[IID_MediaSideDataHDR] = std::vector<BYTE>((const BYTE*)&h, (const BYTE*)&h + sizeof(h));
    if (cll) { MediaSideDataHDRContentLightLevel l = { cll, fall }; s.m[IID_MediaSideDataHDRContentLightLevel] = std::vector<BYTE>((const BYTE*)&l, (const BYTE*)&l + sizeof(l)); }
}
// a source's mastering metadata with min 0 ("unknown"): 0.0001, so MPC-VR uses its MaxCLL (it skips MaxCLL when min is 0)
inline void FixHdrMin(SideData& s)
{
    auto it = s.m.find(IID_MediaSideDataHDR);
    if (it == s.m.end() || it->second.size() != sizeof(MediaSideDataHDR)) return;
    auto* h = reinterpret_cast<MediaSideDataHDR*>(it->second.data());
    if (h->min_display_mastering_luminance <= 0.0) h->min_display_mastering_luminance = kMinNonZero;
}
// pm::OutputSideRule's actions on one sample: a stale RPU goes; rewritten (HDR curve): the core's whole static block (oi, BT.2020 +
// D65 as the core sends; 0 CLL = none) replaces the sample's and HDR10+ goes, never a mix of source and core values
inline void ApplyOutputSide(SideData& s, const pm::OutputSide& rule, const PushCoreOutputInfo& oi)
{
    if (rule.dv == pm::DvRpu::Strip) { s.m.erase(IID_MediaSideDataDOVIMetadataV2); s.m.erase(IID_MediaSideDataDOVIRPU); }   // profile 5 lost it at submit
    if (!rule.rewritten) return;
    const auto& h = oi.hdr10Metadata;
    s.m.erase(IID_MediaSideDataHDR10Plus);
    s.m.erase(IID_MediaSideDataHDRContentLightLevel);
    SetHdr10Side(s, 1, h.maxMasteringLuminance, h.minMasteringLuminance / 10000.0, h.maxContentLightLevel, h.maxFrameAverageLightLevel);
}
// PASS-4: the one re-read of the running core's output info (the copier thread, under the filter's core lock): cur takes it when
// its generation moved (the core publishes one at open, at every live apply and on a failed HDR curve pass); false = no read
template <class LogFn>
inline bool SyncOutputInfo(const PushCoreApi* api, PushCore* c, PushCoreOutputInfo& cur, LogFn log)
{
    PushCoreOutputInfo oi = {};
    if (!c || api->outputInfo(c, &oi) != PUSHCORE_OK) return false;
    if (oi.generation == cur.generation) return true;
    if (oi.hdrOutput) log(std::format("output info generation {} (was {}): HDR metadata rewritten={} peak={} min={} cll={} fall={}", oi.generation, cur.generation,
        oi.hdrMetaRewritten, oi.hdr10Metadata.maxMasteringLuminance, oi.hdr10Metadata.minMasteringLuminance, oi.hdr10Metadata.maxContentLightLevel, oi.hdr10Metadata.maxFrameAverageLightLevel));
    cur = oi;
    return true;
}
