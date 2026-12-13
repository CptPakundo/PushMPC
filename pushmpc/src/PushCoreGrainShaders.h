#pragma once
// The grain removal stage's D3D11 compute shaders (the stage: engine/src/stages/grain.h): the passes' handles and, per input format and test arm,
// which of the shaders compiled with the core (shaders/d3d11.cmake) each pass runs. Only the lists: PushCoreShaderBlobs.h Create makes them.
#include "PushCoreShaderBlobs.h"
#include "d3d11_built.h"

namespace pushmpc::grainshaders {

namespace sh = pushmpc::shaders::built;
using Shader = Microsoft::WRL::ComPtr<ID3D11ComputeShader>;
using List = std::vector<pushmpc::shaders::Want>;

struct Ring { Shader cs[4], csCut, csCutG, csEp; };   // the merge on the frame ring: its 4 passes, the cut statistic, the cut epoch
struct Chain {                                        // the align + merge chain
    Shader gh, gv, bm, wb, bl, blS, pk, pkP16, pkP64, md, me, ca, fd, wc, px, qm, ci, warp, mf[4], cutW;   // P620g cutW = GmCut on float Ws
    Shader pcMean, pcPrep, pcFft, pcCross, pcArg, ci2, px2;   // the GPU phasecorr seed, only with Doubles()
    Shader pcSub, meS;   // P641g TEST ONLY (CUT=g); the strided median stand-in or the exact median (full)
};
// what the chain runs as: meter = the TEST ONLY meter align set, alignDbl = its double kernels; full, medExact, cutG, blockPerturb = the stage's switches
struct Arm { bool meter, alignDbl, full, medExact, cutG, blockPerturb; };

// D3D11 doubles + extended doubles: the GA_DOUBLE kernels and the GPU phasecorr seed need both
inline bool Doubles(ID3D11Device* dev)
{
    D3D11_FEATURE_DATA_DOUBLES fdd{}; D3D11_FEATURE_DATA_D3D11_OPTIONS fo{};
    return SUCCEEDED(dev->CheckFeatureSupport(D3D11_FEATURE_DOUBLES, &fdd, sizeof fdd)) && fdd.DoublePrecisionFloatShaderOps
        && SUCCEEDED(dev->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &fo, sizeof fo)) && fo.ExtendedDoublesShaderInstructions;
}

inline List For(Ring& g, bool nv, bool cutG)
{
    List l{{&g.csCut, nv ? &sh::GmCut_NV12 : &sh::GmCut}, {&g.csEp, &sh::GmEpoch}, {&g.cs[0], nv ? &sh::GmH1_NV12 : &sh::GmH1},
        {&g.cs[1], &sh::GmV1}, {&g.cs[2], &sh::GmH2}, {&g.cs[3], nv ? &sh::GmV2_NV12 : &sh::GmV2}};
    if (cutG && !nv) l.push_back({&g.csCutG, &sh::GmCut_SHIFT});   // P632g TEST ONLY: the seed-shifted statistic (P010 only)
    return l;
}

// the align + merge set. P515: meter = the TEST ONLY meter align set (no merge passes); alignDbl = the GA_DOUBLE kernels; dbl = with the seed (D3D11 doubles)
// P655g (R3b / N10): an NV12 stream: GA_NV12 (GaCodesIn reads 8-bit luma, code << 2) and GM_NV12 (8-bit in x4, round(q / 4) out); P010 and the meter sets: neither
// A name without the suffix = the define changes nothing in that pass (the same bytecode).
inline List For(Chain& g, bool nv, bool dbl, const Arm& a)
{
    const bool ad = a.alignDbl;
    List l{{&g.gh, &sh::GaGaussH}, {&g.gv, &sh::GaGaussV}, {&g.bm, &sh::GaBmean}, {&g.wb, ad ? &sh::GaWarpBil_DOUBLE : &sh::GaWarpBil}, {&g.bl, ad ? &sh::GaBlock_DOUBLE : &sh::GaBlock},
        {&g.pk, ad ? &sh::GaPick_DOUBLE : &sh::GaPick}, {&g.md, &sh::GaMed3}, {&g.me, &sh::GaMedian}, {&g.ca, &sh::GaCand}, {&g.fd, &sh::GaField}, {&g.wc, ad ? &sh::GaWarpBic_DOUBLE : &sh::GaWarpBic},
        {&g.px, &sh::GaPix}, {&g.qm, &sh::GaQuarterMean}, {&g.ci, nv ? &sh::GaCodesIn_NV12 : &sh::GaCodesIn}};
    if (!ad) l.insert(l.end(), {{&g.blS, a.blockPerturb ? &sh::GaBlockS_BLK_PERTURB : &sh::GaBlockS}, {&g.pkP16, &sh::GaPickP_PK_L16}, {&g.pkP64, &sh::GaPickP_PK_L64}});   // P562 B1 / P564 A2 (float set)
    if (!a.meter) l.insert(l.end(), {{&g.warp, nv ? &sh::GmWarp_NV12 : &sh::GmWarp}, {&g.mf[0], nv ? &sh::GmH1_WSF_NV12 : &sh::GmH1_WSF}, {&g.mf[1], &sh::GmV1}, {&g.mf[2], &sh::GmH2},
        {&g.mf[3], nv ? &sh::GmV2_WSF_NV12 : &sh::GmV2_WSF}, {&g.cutW, nv ? &sh::GmCut_WSF_NV12 : &sh::GmCut_WSF}});   // P620g cutW
    if (!a.meter && a.full) l.push_back({&g.meS, a.medExact ? &sh::GaMedian_MED_EXACT : &sh::GaMedian_MED_STRIDE});   // P560 / P588g
    if (dbl) l.insert(l.end(), {{&g.pcMean, &sh::PcMean}, {&g.pcPrep, &sh::PcPrep}, {&g.pcFft, &sh::PcFft}, {&g.pcCross, &sh::PcCross}, {&g.pcArg, &sh::PcArg},   // the GPU phasecorr seed
        {&g.ci2, nv ? &sh::GaCodesIn_SD_SEED_NV12 : &sh::GaCodesIn_SD_SEED}, {&g.px2, &sh::GaPix_SD_SEED}});
    if (dbl && a.cutG) l.push_back({&g.pcSub, &sh::PcSub});   // P644g: PcSub only with CUT=g
    return l;
}

}  // namespace pushmpc::grainshaders
