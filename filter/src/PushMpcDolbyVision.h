// PushMpcDolbyVision.h: the filter's Dolby Vision profile 5 conversion from LAV's parsed RPU (MediaSideDataDOVIMetadata,
// IMediaSideData.h) to the per-submit data pushcore and the warm-up shaders apply. Moved verbatim out of PushMpcFilter.cpp
// (FILTER-ROOM) and included there at the spot it sat, after the side data types; no includes of its own.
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
