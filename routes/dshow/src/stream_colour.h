// What colour the source signals, the DirectShow route's one owner of it: the Dolby Vision profile 5 conversion from LAV's parsed RPU
// (MediaSideDataDOVIMetadata) to the per-submit data pushcore and the warm-up shaders apply, its level 6 metadata, and the colour
// description of an HEVC SPS (connect time, before the first sample).
#pragma once
#include <windows.h>
#include <cstddef>
#include <cstdint>
#include "IMediaSideData.h"
#include "../../../logic/picture/out_yuv.h"

static constexpr UINT kTransPQ = 15, kTransHLG = 16; // MFVideoTransFunc_2084 / _HLG
static constexpr UINT kPrimBt2020 = 9;                // MFVideoPrimaries_BT2020
// ------------------------------------------------------------------------------------------------ Dolby Vision profile 5
// PushFPS's own player converts a profile-5 base layer per frame from its RPU (include/veyra/source/DolbyVisionRpu.h,
// buildDolbyVisionP5, from FFmpeg's AVDOVIMetadata). LAV hands the same parsed RPU as MediaSideDataDOVIMetadata
// (field for field the FFmpeg structure, matrices already as doubles), so this is that function on LAV's layout:
// same 64-sample least-squares projection of each reshaping curve on {1, sqrt(x), x}, same placeholder rule, same
// fixed HPE LMS->BT.2020 matrix folded with the RPU's rgb_to_lms. The result goes to pushcore with each submit and is
// applied on the GPU by PushFPS's YUV pass (and by this filter's warm-up shaders).
struct DvP5 {
    bool active = false, usable = false, unsupported = false, placeholder = false;
    float ycc[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
    float lms[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
    float curve[3][3] = { { 0, 0, 1 }, { 0, 0, 1 }, { 0, 0, 1 } };
    bool exact = false;                 // the exact reshaping below (the warm-up shader)
    float exactCurve[3][59][4] = {};    // PushFPS's P7 curve-texture layout, see DvPackExact
};
DvP5 BuildDvP5(const MediaSideDataDOVIMetadata& m);

// ------------------------------------------------------------------------------------------------ HEVC SPS colour
// The colour description in an HEVC sequence parameter set's VUI (ITU-T H.265 7.3.2.2 / E.2.1), for streams whose
// container carries none: the splitter's type holds the SPS (hvcC arrays or Annex B), so the HDR10 output format can be
// chosen at connect time, before LAV's first sample. Returns false when no complete SPS with a colour description parses.
static constexpr int kH273Bt2020 = 9, kH273Hlg = 18;   // ITU-T H.273: the matrix and the primaries of BT.2020; the HLG transfer
struct SpsColour { int primaries = 2, transfer = 2, matrix = 2; bool full = false; uint32_t w = 0, h = 0; };
bool FindHevcSpsColour(const BYTE* p, size_t n, SpsColour& c);
DWORD CtrlFromH273(const SpsColour& c);
double PqToNits(double e);
bool DvLevel6(const MediaSideDataDOVIMetadata& m, double& maxLum, double& minLum, unsigned& cll, unsigned& fall);

pm::FilmColour ColourOfCtrl(DWORD ctrl);   // what a media type's control flags (DXVA2_ExtendedFormat) say of the film; 0: nothing
