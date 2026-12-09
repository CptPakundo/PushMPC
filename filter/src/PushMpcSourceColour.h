// PushMpcSourceColour.h: what colour the source signals, the filter's one owner of it: the Dolby Vision profile 5
// conversion from LAV's parsed RPU (MediaSideDataDOVIMetadata, IMediaSideData.h) to the per-submit data pushcore and the
// warm-up shaders apply, and the colour description of an HEVC SPS (connect time, before the first sample). Both moved
// verbatim out of PushMpcFilter.cpp (FILTER-ROOM) and included there at the spot the first sat, after the side data types
// and the colour enums (kTransPQ, kTransHLG); no includes of its own.
#pragma once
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
    bool exact = false;                 // the exact reshaping below (pushcore PUSHCORE_FEATURE_DV_P5_EXACT, the warm-up shader)
    float exactCurve[3][59][4] = {};    // PushFPS's P7 curve-texture layout, see DvPackExact
};
static constexpr double kDvP5LmsToRgb[9] = { 3.06441879, -2.16597676, 0.10155818, -0.65612108, 1.78554118, -0.12943749, 0.01736321, -0.04725154, 1.03004253 };
using DvCurve = std::remove_reference_t<decltype(std::declval<MediaSideDataDOVIMetadata>().Mapping.curves[0])>;
static int DvPiece(const DvCurve& c, double maxCode, double x)
{
    if (c.num_pivots < 2) return -1;
    for (int i = 0; i + 1 < int(c.num_pivots); ++i) if (x <= double(c.pivots[i + 1]) / maxCode) return i;
    return int(c.num_pivots) - 2;
}
static bool DvFit(const MediaSideDataDOVIMetadata& m, int component, float coeffs[3])
{
    const DvCurve& c = m.Mapping.curves[component];
    if (c.num_pivots < 2 || c.num_pivots > LAV_DOVI_MAX_PIECES + 1) return false;
    if (m.Header.bl_bit_depth == 0 || m.Header.bl_bit_depth > 16) return false;
    const double maxCode = double((1u << m.Header.bl_bit_depth) - 1u);
    const double denom = std::ldexp(1.0, int(m.Header.coef_log2_denom));
    double normal[3][3] = {}, rhs[3] = {};
    for (int s = 0; s < 64; ++s) {
        const double x = double(s) / 63.0;
        const int piece = DvPiece(c, maxCode, x);
        if (piece < 0 || c.mapping_idc[piece] != 0 /* polynomial */ || c.poly_order[piece] > 2) return false;
        double y = 0.0;
        for (int k = int(c.poly_order[piece]); k >= 0; --k) y = y * x + double(c.poly_coef[piece][k]) / denom;
        const double basis[3] = { 1.0, std::sqrt(x), x };
        for (int a = 0; a < 3; ++a) { for (int b = 0; b < 3; ++b) normal[a][b] += basis[a] * basis[b]; rhs[a] += basis[a] * y; }
    }
    double mm[3][4] = {};
    for (int a = 0; a < 3; ++a) { for (int b = 0; b < 3; ++b) mm[a][b] = normal[a][b]; mm[a][3] = rhs[a]; }
    for (int col = 0; col < 3; ++col) {
        int pivot = col;
        for (int row = col + 1; row < 3; ++row) if (std::fabs(mm[row][col]) > std::fabs(mm[pivot][col])) pivot = row;
        if (std::fabs(mm[pivot][col]) < 1e-12) return false;
        if (pivot != col) for (int k = col; k <= 3; ++k) std::swap(mm[col][k], mm[pivot][k]);
        for (int row = col + 1; row < 3; ++row) { const double f = mm[row][col] / mm[col][col]; for (int k = col; k <= 3; ++k) mm[row][k] -= f * mm[col][k]; }
    }
    double sol[3] = {};
    for (int row = 2; row >= 0; --row) {
        double v = mm[row][3];
        for (int k = row + 1; k < 3; ++k) v -= mm[row][k] * sol[k];
        sol[row] = v / mm[row][row];
    }
    for (int k = 0; k < 3; ++k) { if (!std::isfinite(sol[k])) return false; coeffs[k] = float(sol[k]); }
    return true;
}
// The exact reshaping of one RPU (piece-wise polynomial order 1-2 and MMR order 1-3, up to 8 pieces) in PushFPS's P7
// curve-texture layout, evaluated by its PickSegment / PolyEvaluate / MmrEvaluate (and the same code in the warm-up
// shader): per component 8 segments x 7 vec4 + 3 pivot vec4; segment row 6 = (kind 0 poly / 1 MMR, order, MMR
// constant, 0); row 58 = (9th pivot, mode 0 identity / 1 single MMR / 2 segmented, 0, pieces). The polynomial is the
// RPU's on the normalised signal (as libplacebo and MPC-VR evaluate it); PolyEvaluate works on 0..1023 codes, so the
// coefficients are stored as (c0 x 1023, c1, c2 / 1023). False: a mapping outside the specification (a broken RPU).
static bool DvPackExact(const MediaSideDataDOVIMetadata& m, float out[3][59][4])
{
    if (m.Header.bl_bit_depth < 8 || m.Header.bl_bit_depth > 16 || m.Header.coef_log2_denom > 32) return false;
    const double maxCode = double((1u << m.Header.bl_bit_depth) - 1u), scale = std::ldexp(1.0, -int(m.Header.coef_log2_denom));
    std::memset(out, 0, sizeof(float) * 3 * 59 * 4);
    for (int comp = 0; comp < 3; ++comp) {
        const DvCurve& c = m.Mapping.curves[comp];
        const int pieces = int(c.num_pivots) - 1;
        if (pieces < 1 || pieces > LAV_DOVI_MAX_PIECES) return false;
        for (int i = 1; i < int(c.num_pivots); ++i) if (c.pivots[i] < c.pivots[i - 1]) return false;
        bool anyPoly = false, identity = pieces == 1;
        for (int seg = 0; seg < pieces; ++seg) {
            const int base = seg * 7;
            if (c.mapping_idc[seg] == 0) {
                const int order = c.poly_order[seg];
                if (order < 1 || order > 2) return false;
                const double c0 = double(c.poly_coef[seg][0]) * scale, c1 = double(c.poly_coef[seg][1]) * scale, c2 = order >= 2 ? double(c.poly_coef[seg][2]) * scale : 0.0;
                out[comp][base][0] = float(c0 * 1023.0); out[comp][base][1] = float(c1); out[comp][base][2] = float(c2 / 1023.0);
                out[comp][base + 6][0] = 0.0f; out[comp][base + 6][1] = float(order);
                identity = identity && std::fabs(c0) < 1e-9 && std::fabs(c1 - 1.0) < 1e-9 && std::fabs(c2) < 1e-9;
                anyPoly = true;
            } else if (c.mapping_idc[seg] == 1) {
                const int order = c.mmr_order[seg];
                if (order < 1 || order > 3) return false;
                out[comp][base + 6][0] = 1.0f; out[comp][base + 6][1] = float(order); out[comp][base + 6][2] = float(double(c.mmr_constant[seg]) * scale);
                for (int j = 0; j < order; ++j) {
                    for (int k = 0; k < 3; ++k) out[comp][base + j * 2][k] = float(double(c.mmr_coef[seg][j][k]) * scale);
                    for (int k = 0; k < 4; ++k) out[comp][base + j * 2 + 1][k] = float(double(c.mmr_coef[seg][j][3 + k]) * scale);
                }
                identity = false;
            } else return false;
        }
        for (int i = 0; i < int(c.num_pivots); ++i) out[comp][56 + i / 4][i % 4] = float(double(c.pivots[i]) / maxCode);
        out[comp][58][3] = float(pieces);
        out[comp][58][1] = identity ? 0.0f : (pieces > 1 || anyPoly) ? 2.0f : 1.0f;
    }
    return true;
}
static DvP5 BuildDvP5(const MediaSideDataDOVIMetadata& m)
{
    DvP5 out;
    double yccEnergy = 0, lmsEnergy = 0;
    for (int i = 0; i < 9; ++i) { yccEnergy += std::fabs(m.ColorMetadata.ycc_to_rgb_matrix[i]); lmsEnergy += std::fabs(m.ColorMetadata.rgb_to_lms_matrix[i]); }
    if (yccEnergy < 1e-6 || lmsEnergy < 1e-6) return out; // no colour block: not usable
    out.active = true;
    for (int i = 0; i < 9; ++i) out.ycc[i] = float(m.ColorMetadata.ycc_to_rgb_matrix[i]);
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) {
            double sum = 0;
            for (int k = 0; k < 3; ++k) sum += kDvP5LmsToRgb[r * 3 + k] * m.ColorMetadata.rgb_to_lms_matrix[k * 3 + c];
            out.lms[r * 3 + c] = float(sum);
        }
    bool placeholder = true;
    int described = 0;
    for (int comp = 0; comp < 3; ++comp) {
        float p[3] = { 0, 0, 1 };
        if (!DvFit(m, comp, p)) { if (m.Mapping.curves[comp].num_pivots >= 2) out.unsupported = true; placeholder = false; continue; }
        ++described;
        if (std::fabs(p[1]) < 1e-4f && std::fabs(p[2]) < 1e-4f) continue; // flat placeholder: identity
        placeholder = false;
        for (int k = 0; k < 3; ++k) out.curve[comp][k] = p[k];
    }
    out.placeholder = placeholder;
    out.usable = described == 3;
    // the exact reshaping: every valid RPU (MMR included); only a broken one falls back to the projection / holding
    out.exact = DvPackExact(m, out.exactCurve);
    if (out.exact) { out.usable = true; out.unsupported = false; out.placeholder = false; }
    return out;
}

// ------------------------------------------------------------------------------------------------ HEVC SPS colour
// The colour description in an HEVC sequence parameter set's VUI (ITU-T H.265 7.3.2.2 / E.2.1), for streams whose
// container carries none: the splitter's type holds the SPS (hvcC arrays or Annex B), so the HDR10 output format can be
// chosen at connect time, before LAV's first sample. Returns false when no complete SPS with a colour description parses.
struct SpsColour { int primaries = 2, transfer = 2, matrix = 2; bool full = false; uint32_t w = 0, h = 0; };
class BitReader
{
public:
    BitReader(const BYTE* p, size_t n) { rbsp.reserve(n); for (size_t i = 0; i < n; i++) { if (i >= 2 && p[i] == 3 && p[i - 1] == 0 && p[i - 2] == 0 && rbsp.size() >= 2 && rbsp[rbsp.size() - 1] == 0 && rbsp[rbsp.size() - 2] == 0) continue; rbsp.push_back(p[i]); } }
    uint32_t u(int n) { uint32_t v = 0; while (n-- > 0) { if (pos >= rbsp.size() * 8) { bad = true; return 0; } v = (v << 1) | ((rbsp[pos >> 3] >> (7 - (pos & 7))) & 1); pos++; } return v; }
    uint32_t ue() { int z = 0; while (!bad && u(1) == 0) { if (++z > 31) { bad = true; return 0; } } return z ? ((1u << z) - 1 + u(z)) : 0; }
    int32_t se() { const uint32_t v = ue(); return (v & 1) ? int32_t((v + 1) / 2) : -int32_t(v / 2); }
    bool bad = false;
private:
    std::vector<BYTE> rbsp;
    size_t pos = 0;
};
static bool ParseHevcSps(const BYTE* p, size_t n, SpsColour& c)
{
    BitReader b(p, n);
    if (b.u(1) != 0 || b.u(6) != 33) return false; // forbidden zero, nal_unit_type SPS
    b.u(6); b.u(3);                               // nuh_layer_id, temporal_id_plus1
    b.u(4);
    const uint32_t maxSub = b.u(3);
    b.u(1);
    b.u(32); b.u(32); b.u(32); // general profile_tier_level: 88 bits + level_idc 8
    std::vector<int> prof(maxSub), lev(maxSub);
    for (uint32_t i = 0; i < maxSub; i++) { prof[i] = b.u(1); lev[i] = b.u(1); }
    if (maxSub > 0) for (uint32_t i = maxSub; i < 8; i++) b.u(2);
    for (uint32_t i = 0; i < maxSub; i++) { if (prof[i]) { b.u(32); b.u(32); b.u(24); } if (lev[i]) b.u(8); }
    b.ue();
    const uint32_t chroma = b.ue();
    if (chroma == 3) b.u(1);
    c.w = b.ue(); c.h = b.ue();
    if (b.u(1)) { b.ue(); b.ue(); b.ue(); b.ue(); }
    b.ue(); b.ue();
    const uint32_t log2PocLsb = b.ue() + 4;
    const uint32_t ordering = b.u(1);
    for (uint32_t i = ordering ? 0 : maxSub; i <= maxSub; i++) { b.ue(); b.ue(); b.ue(); }
    b.ue(); b.ue(); b.ue(); b.ue(); b.ue(); b.ue();
    if (b.u(1) && b.u(1)) { // scaling_list_enabled, sps_scaling_list_data_present
        for (int sizeId = 0; sizeId < 4; sizeId++)
            for (int m = 0; m < 6; m += sizeId == 3 ? 3 : 1) {
                if (!b.u(1)) b.ue();
                else { const int num = std::min(64, 1 << (4 + (sizeId << 1))); if (sizeId > 1) b.se(); for (int k = 0; k < num && !b.bad; k++) b.se(); }
            }
    }
    b.u(1); b.u(1);
    if (b.u(1)) { b.u(4); b.u(4); b.ue(); b.ue(); b.u(1); } // pcm
    const uint32_t numSets = b.ue();
    if (numSets > 64) return false;
    std::vector<uint32_t> numDelta(numSets, 0);
    for (uint32_t i = 0; i < numSets && !b.bad; i++) {
        if (i != 0 && b.u(1)) { // inter_ref_pic_set_prediction_flag
            b.u(1); b.ue();
            uint32_t cnt = 0;
            for (uint32_t j = 0; j <= numDelta[i - 1] && !b.bad; j++) { const uint32_t used = b.u(1); const uint32_t useDelta = used ? 1 : b.u(1); if (used || useDelta) cnt++; }
            numDelta[i] = cnt;
        } else {
            const uint32_t neg = b.ue(), pos = b.ue();
            if (neg > 16 || pos > 16) return false;
            for (uint32_t k = 0; k < neg + pos && !b.bad; k++) { b.ue(); b.u(1); }
            numDelta[i] = neg + pos;
        }
    }
    if (b.u(1)) { const uint32_t lt = b.ue(); if (lt > 32) return false; for (uint32_t i = 0; i < lt && !b.bad; i++) { b.u(int(log2PocLsb)); b.u(1); } }
    b.u(1); b.u(1);
    if (!b.u(1)) return false; // no VUI
    if (b.u(1)) { if (b.u(8) == 255) { b.u(16); b.u(16); } }
    if (b.u(1)) b.u(1);
    if (!b.u(1)) return false; // no video_signal_type
    b.u(3);
    c.full = b.u(1) != 0;
    if (!b.u(1)) return false; // no colour description
    c.primaries = int(b.u(8)); c.transfer = int(b.u(8)); c.matrix = int(b.u(8));
    return !b.bad;
}
// scans a format block for an HEVC SPS NAL (hvcC: 16-bit length before it; Annex B: start code before it)
static bool FindHevcSpsColour(const BYTE* p, size_t n, SpsColour& c)
{
    for (size_t i = 2; i + 4 < n; i++) {
        if (p[i] != 0x42 || p[i + 1] != 0x01) continue; // nal_unit_type 33, layer 0, tid 1
        size_t len = 0;
        const size_t l16 = (size_t(p[i - 2]) << 8) | p[i - 1];
        if (l16 >= 8 && i + l16 <= n) len = l16;
        else if (i >= 3 && p[i - 1] == 1 && p[i - 2] == 0 && p[i - 3] == 0) { len = n - i; for (size_t k = i + 2; k + 2 < n; k++) if (p[k] == 0 && p[k + 1] == 0 && (p[k + 2] == 1 || p[k + 2] == 0)) { len = k - i; break; } }
        if (!len) continue;
        if (ParseHevcSps(p + i, len, c)) return true;
    }
    return false;
}
// H.273 code points -> the DXVA2_ExtendedFormat fields the media types carry
static DWORD CtrlFromH273(const SpsColour& c)
{
    DXVA2_ExtendedFormat ex; ex.value = 0;
    ex.SampleFormat = AMCONTROL_USED | AMCONTROL_COLORINFO_PRESENT;
    ex.NominalRange = c.full ? DXVA2_NominalRange_0_255 : DXVA2_NominalRange_16_235;
    ex.VideoTransferMatrix = c.matrix == 9 || c.matrix == 10 ? 4 : c.matrix == 5 || c.matrix == 6 ? 2 : c.matrix == 7 ? 3 : 1;
    ex.VideoPrimaries = c.primaries == 9 ? 9 : c.primaries == 5 ? 4 : c.primaries == 6 ? 5 : c.primaries == 7 ? 6 : 2;
    ex.VideoTransferFunction = c.transfer == 16 ? kTransPQ : c.transfer == 18 ? kTransHLG : c.transfer == 8 ? 1 : 5;
    return ex.value;
}
