// PushMPC filter: the side data of the output samples (IMediaSideData, LAV's contract): SideData, the HDR10 builder every path
// that makes its own block uses, the source-min fix and the core's output block applied per pm::OutputSideRule. The re-read of
// the core's output info (SyncOutputInfo) is shared with the other hosts in pushmpc/pushcore_outinfo.h, included from here.
#pragma once
#include <format>
#include <iterator>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include <wrl/client.h>
#include "IMediaSideData.h"
#include "pushmpc/pushcore_abi.h"
#include "pushmpc/pushcore_outinfo.h"   // SyncOutputInfo, shared with the other hosts
#include "../../../logic/hdr/side_trace.h"

// Side data (IMediaSideData, LAV's contract) travels with the sample: HDR mastering metadata and content light level
// for MPC-VR's HDR passthrough/tone mapping; HDR10+ and the Dolby Vision RPU go on every processed sample (a generated
// frame carries the earlier source frame's), except where the RPU no longer fits the picture: profile 5 (converted,
// ToP5Output), an HLG base converted to PQ and a curved picture (pm::OutputSideRule); the 3D offset as it came.
static const GUID* const kSideGuids[] = { &IID_MediaSideDataHDR, &IID_MediaSideDataHDRContentLightLevel, &IID_MediaSideDataHDR10Plus,
    &IID_MediaSideDataDOVIMetadataV2, &IID_MediaSideDataDOVIRPU, &IID_MediaSideData3DOffset };
struct SideData {
    uint32_t pairK = 0;   // CAD-4b: the k sent with this source frame = the k of the pair ENDING at it (0 = none: the deliverer paces at m_mult)
    std::map<GUID, std::vector<BYTE>, bool(*)(const GUID&, const GUID&)> m{ [](const GUID& a, const GUID& b) { return memcmp(&a, &b, sizeof(GUID)) < 0; } };
    void CopyFrom(IUnknown* src, bool all)
    {
        m.clear();
        Microsoft::WRL::ComPtr<IMediaSideData> sd;
        if (!src || FAILED(src->QueryInterface(__uuidof(IMediaSideData), (void**)&sd))) return;
        for (const GUID* g : kSideGuids) {
            if (!all && *g != IID_MediaSideDataHDR && *g != IID_MediaSideDataHDRContentLightLevel) continue;
            const BYTE* p = nullptr; size_t n = 0;
            if (SUCCEEDED(sd->GetSideData(*g, &p, &n)) && p && n) m[*g] = std::vector<BYTE>(p, p + n);
        }
    }
};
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
