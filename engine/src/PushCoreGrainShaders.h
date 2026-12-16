#pragma once
// The grain removal stage's D3D11 compute shaders (the stage: engine/src/stages/grain.h): the passes' handles and, per input format,
// which of the shaders compiled with the core (shaders/d3d11.cmake) each pass runs. Only the lists: PushCoreShaderBlobs.h Create makes them.
#include "PushCoreShaderBlobs.h"
#include "d3d11_built.h"

namespace pushmpc::grainshaders {

namespace sh = pushmpc::shaders::built;
using Shader = Microsoft::WRL::ComPtr<ID3D11ComputeShader>;
using List = std::vector<pushmpc::shaders::Want>;

struct Ring { Shader cs[4], csCut, csEp; };   // the merge on the frame ring: its 4 passes, the cut statistic, the cut epoch
struct Chain {                                        // the align + merge chain
    Shader gh, gv, bm, wb, blS, pk, pkP16, pkP64, md, me, ca, fd, wc, qm, ci, warp, mf[4], cutW;   // P620g cutW = GmCut on float Ws
    Shader pcMean, pcPrep, pcFft, pcCross, pcArg, ci2, px2;   // the GPU phasecorr seed, only with Doubles()
};

// D3D11 doubles + extended doubles: the GPU phasecorr seed needs both
inline bool Doubles(ID3D11Device* dev)
{
    D3D11_FEATURE_DATA_DOUBLES fdd{}; D3D11_FEATURE_DATA_D3D11_OPTIONS fo{};
    return SUCCEEDED(dev->CheckFeatureSupport(D3D11_FEATURE_DOUBLES, &fdd, sizeof fdd)) && fdd.DoublePrecisionFloatShaderOps
        && SUCCEEDED(dev->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &fo, sizeof fo)) && fo.ExtendedDoublesShaderInstructions;
}

inline List For(Ring& g, bool nv)
{
    return {{&g.csCut, nv ? &sh::GmCut_NV12 : &sh::GmCut}, {&g.csEp, &sh::GmEpoch}, {&g.cs[0], nv ? &sh::GmH1_NV12 : &sh::GmH1},
        {&g.cs[1], &sh::GmV1}, {&g.cs[2], &sh::GmH2}, {&g.cs[3], nv ? &sh::GmV2_NV12 : &sh::GmV2}};
}

// the align + merge set; dbl = with the seed (D3D11 doubles)
// P655g (R3b / N10): an NV12 stream: GA_NV12 (GaCodesIn reads 8-bit luma, code << 2) and GM_NV12 (8-bit in x4, round(q / 4) out); P010: neither
// A name without the suffix = the define changes nothing in that pass (the same bytecode).
inline List For(Chain& g, bool nv, bool dbl)
{
    List l{{&g.gh, &sh::GaGaussH}, {&g.gv, &sh::GaGaussV}, {&g.bm, &sh::GaBmean}, {&g.wb, &sh::GaWarpBil},
        {&g.pk, &sh::GaPick}, {&g.md, &sh::GaMed3}, {&g.me, &sh::GaMedian}, {&g.ca, &sh::GaCand}, {&g.fd, &sh::GaField}, {&g.wc, &sh::GaWarpBic},
        {&g.qm, &sh::GaQuarterMean}, {&g.ci, nv ? &sh::GaCodesIn_NV12 : &sh::GaCodesIn}};
    l.insert(l.end(), {{&g.blS, &sh::GaBlockS}, {&g.pkP16, &sh::GaPickP_PK_L16}, {&g.pkP64, &sh::GaPickP_PK_L64}});   // P562 B1 / P564 A2
    l.insert(l.end(), {{&g.warp, nv ? &sh::GmWarp_NV12 : &sh::GmWarp}, {&g.mf[0], nv ? &sh::GmH1_WSF_NV12 : &sh::GmH1_WSF}, {&g.mf[1], &sh::GmV1}, {&g.mf[2], &sh::GmH2},
        {&g.mf[3], nv ? &sh::GmV2_WSF_NV12 : &sh::GmV2_WSF}, {&g.cutW, nv ? &sh::GmCut_WSF_NV12 : &sh::GmCut_WSF}});   // P620g cutW
    if (dbl) l.insert(l.end(), {{&g.pcMean, &sh::PcMean}, {&g.pcPrep, &sh::PcPrep}, {&g.pcFft, &sh::PcFft}, {&g.pcCross, &sh::PcCross}, {&g.pcArg, &sh::PcArg},   // the GPU phasecorr seed
        {&g.ci2, nv ? &sh::GaCodesIn_SD_SEED_NV12 : &sh::GaCodesIn_SD_SEED}, {&g.px2, &sh::GaPix_SD_SEED}});
    return l;
}

}  // namespace pushmpc::grainshaders
