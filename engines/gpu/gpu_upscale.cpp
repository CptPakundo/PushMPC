// SPDX-License-Identifier: GPL-3.0-or-later
// How the portable GPU engine enlarges a picture: which upscaler runs and in how many steps (EnlargingOf), its pictures, and the passes: NIS 1.0.3 or
// FSR1's EASU and RCAS on luma, bicubic chroma, packed into the output (nis, easu, rcas, pack).
#include "engines/gpu/gpu_engine_impl.h"
#include "../../logic/auto/methods.h"   // PickSrWay
#include "../../logic/settings/stored.h"   // Bytes
#include "NIS_Config.h"

namespace pmvs::gpu {

namespace {
enum NisSlot : uint32_t { kNisSet, kNisSampler, kNisIn, kNisScale, kNisUsm, kNisOut };   // the bindings as nis.comp and pack.comp have them
enum PackSlot : uint32_t { kPkY, kPkU, kPkV, kPkOut, kPkPairs };   // the last two: one buffer, by single words and by two
constexpr VkDeviceSize kNisUbo = 256;                        // its settings' buffer: any device's offset alignment
constexpr size_t kNisSettings = 28 * sizeof(float);          // nis.comp's block: NISConfig without its padding
constexpr int kNisW = 32, kNisH = 24, kFsrGroup = 8;         // the shaders' blocks, in output pixels
constexpr int kTexel = 4;                                    // values a texel of NIS's tables holds
uint32_t AsU(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }
// NIS's own settings for one step; false: a scale it does not take (NIS_Config.h: at most 2 times)
bool NisSettings(NISConfig& nc, float sharpness, pm::Extent from, pm::Extent to)
{
    return NVScalerUpdateConfig(nc, std::clamp(sharpness, 0.f, 1.f), 0, 0, from.w, from.h, from.w, from.h, 0, 0, to.w, to.h, to.w, to.h, NISHDRMode::None);
}
} // namespace

Enlarging EnlargingOf(const Config& c)
{
    Enlarging r; r.kind = c.upscaler;
    if (c.upscaler == Upscaler::None) return r;
    const pm::Extent src{ uint32_t(c.width), uint32_t(c.height) }, out{ uint32_t(c.outWidth), uint32_t(c.outHeight) };
    const auto way = [&](pm::Upscaler u) { return pm::PickSrWay(pm::UpRowOf(u), { c.twoSteps }, src, out); };
    pm::SrWayPick w = way(c.upscaler == Upscaler::Nis ? pm::Upscaler::Nis : pm::Upscaler::Fsr);
    if (c.upscaler == Upscaler::Nis) {
        NISConfig nc{}; const pm::Extent first = w.way == pm::SrWay::TwoSteps ? w.via : out;
        if (!NisSettings(nc, c.sharpness, src, first) || !NisSettings(nc, c.sharpness, first, out)) {
            r.kind = Upscaler::Fsr; r.words = std::string(UpscalerName(r.kind)) + " instead of NIS, which enlarges at most 2 times in one step";
            w = way(pm::Upscaler::Fsr);
        }
    }
    r.via = w.via;
    if (!w.note.empty()) r.words += (r.words.empty() ? "" : "; ") + pm::stored::Bytes(w.note);
    return r;
}

// the pictures of each step, and what NIS needs
bool Engine::Impl::MakeSteps(std::string& err)
{
    const VkImageUsageFlags midUse = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    const bool nis = cfg.upscaler == Upscaler::Nis;
    std::vector<pm::Extent> to{ { uint32_t(outW), uint32_t(outH) } };
    if (enlarging.TwoSteps()) to.insert(to.begin(), enlarging.via);
    upSteps.resize(to.size());
    pm::Extent from{ uint32_t(cfg.width), uint32_t(cfg.height) };
    for (size_t i = 0; i < to.size(); from = to[i++]) {
        UpStep& u = upSteps[i];
        if ((!nis && !ctx->CreateImage(int(to[i].w), int(to[i].h), VK_FORMAT_R16_UNORM, midUse, false, u.tmp, err))
            || !ctx->CreateImage(int(to[i].w), int(to[i].h), VK_FORMAT_R16_UNORM, midUse, i + 1 < to.size(), u.y, err)) return false;
        if (!nis) continue;
        NISConfig nc{};
        if (!NisSettings(nc, cfg.sharpness, from, to[i])) { err = "NIS: unsupported scale"; return false; }
        if (!ctx->CreateBuffer(kNisUbo, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true, u.nis, err)) return false;
        std::memcpy(u.nis.map, &nc, kNisSettings);
    }
    if (nis) {
        if (!ctx->CreateImage(kFilterSize / kTexel, kPhaseCount, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, false, coefScale, err)
            || !ctx->CreateImage(kFilterSize / kTexel, kPhaseCount, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, false, coefUsm, err)) return false;
    }
    return true;
}

// NIS's two tables, through `stage` (freed by the caller once the job is done)
bool Engine::Impl::LoadNis(Job& j, Buffer& stage, std::string& err)
{
    if (!coefScale.img) return true;
    if (!ctx->CreateBuffer(sizeof(coef_scale_fp16) + sizeof(coef_usm_fp16), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true, stage, err)) return false;
    std::memcpy(stage.map, coef_scale_fp16, sizeof(coef_scale_fp16));
    std::memcpy(static_cast<uint8_t*>(stage.map) + sizeof(coef_scale_fp16), coef_usm_fp16, sizeof(coef_usm_fp16));
    VkBufferImageCopy r{};
    r.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }; r.imageExtent = { uint32_t(kFilterSize / kTexel), uint32_t(kPhaseCount), 1 };
    vkCmdCopyBufferToImage(j.cb, stage.buf, coefScale.img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    r.bufferOffset = sizeof(coef_scale_fp16);
    vkCmdCopyBufferToImage(j.cb, stage.buf, coefUsm.img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    return true;
}

bool Engine::Impl::Enlarge(Job*& j, int out, std::string& err)
{
    if (!Submit(*j, err)) return false;
    bool ok = true; j = &Begin(err, ok, Job::kEnlarge); if (!ok) return false;
    if (UpscaleAndPack(*j, out, err)) return true;
    Submit(*j, err); return false;   // as it is: the job's buffer is recycled in order
}

bool Engine::Impl::UpscaleAndPack(Job& j, int out, std::string& err)
{
    const Image* from = &midY;
    for (const UpStep& u : upSteps) {
        Barrier(j.cb);
        if (cfg.upscaler == Upscaler::Nis) {
            Bind b(*this, j, PNis);
            b.Buf(kNisSet, u.nis, 0, kNisUbo).Img(kNisSampler, VK_NULL_HANDLE, linear).Img(kNisIn, from->viewRRR).Img(kNisScale, coefScale.view).Img(kNisUsm, coefUsm.view).Img(kNisOut, u.y.view);
            if (!b.Run(nullptr, Groups(u.y.w, kNisW), Groups(u.y.h, kNisH), err)) return false;
        } else {
            const float iw = float(from->w), ih = float(from->h), ow = float(u.y.w), oh = float(u.y.h);
            // EASU's four constants (FidelityFX's FsrEasuCon)
            const struct { uint32_t con[16]; int ow, oh; } pe{ { AsU(iw / ow), AsU(ih / oh), AsU(0.5f * iw / ow - 0.5f), AsU(0.5f * ih / oh - 0.5f),
                                                                 AsU(1.f / iw), AsU(1.f / ih), AsU(1.f / iw), AsU(-1.f / ih),
                                                                 AsU(-1.f / iw), AsU(2.f / ih), AsU(1.f / iw), AsU(2.f / ih),
                                                                 AsU(0.f), AsU(4.f / ih), 0, 0 }, u.y.w, u.y.h };
            if (!Bind(*this, j, PEasu).Img(0, from->view, linear).Img(1, u.tmp.view).Run(&pe, Groups(u.y.w, kFsrGroup), Groups(u.y.h, kFsrGroup), err)) return false;
            Barrier(j.cb);
            struct { uint32_t con[4]; int w, h; } pr{};
            const float stops = 2.f * (1.f - std::clamp(cfg.sharpness, 0.f, 1.f));
            pr.con[0] = AsU(std::exp2(-stops)); pr.w = u.y.w; pr.h = u.y.h;
            if (!Bind(*this, j, PRcas).Img(0, u.tmp.view).Img(1, u.y.view).Run(&pr, Groups(u.y.w, kFsrGroup), Groups(u.y.h, kFsrGroup), err)) return false;
        }
        from = &u.y;
    }
    Barrier(j.cb);
    struct { int OW, OH, OCW, OCH, SW, SH, SCW, SCH, plane, bps, pitchY, pitchC, offU, offV; float maxV; int outFlags; } pp{
        outW, outH, ocw, och, cfg.width, cfg.height, cw, ch, 0, bps, pitchY, pitchC, int(offU), int(offV), maxV, OutFlags() };
    const int per = 4 / bps; const Buffer& to = extOut ? *extOut : readback; const VkDeviceSize at = extOut ? 0 : outStride * VkDeviceSize(out);
    for (int plane = 0; plane < 2; ++plane) {
        pp.plane = plane;
        const int w = plane ? ocw : outW, h = plane ? och : outH;
        if (!Bind(*this, j, PPack).Img(kPkY, from->view).Img(kPkU, midU.view).Img(kPkV, midV.view).Buf(kPkOut, to, at, outStride).Buf(kPkPairs, to, at, outStride)
                 .Run(&pp, Groups(Groups(w, per), 16), Groups(h, 8), err)) return false;
    }
    return true;
}

} // namespace pmvs::gpu
