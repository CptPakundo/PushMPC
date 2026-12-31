// SPDX-License-Identifier: GPL-3.0-or-later
// The engine's doors for a host that keeps its pictures on the card (gpu_engine.h: VA-API surfaces in VLC): the host records its own commands into the engine's
// jobs, a source on its way in, a finished frame on its way out (a real one here; a made one: GenerateWith, beside Generate).
#include "engines/gpu/gpu_engine_impl.h"

namespace pmvs::gpu {

// packed rows, planes at 256-byte offsets
Engine::Impl::Sheet Engine::Impl::SheetOf(int bits, bool one, bool high, int unit) const
{
    Sheet s; s.bits = bits; s.bps = bits > 8 ? 2 : 1; s.one = one; s.shift = high && s.bps == 2 ? 16 - bits : 0;
    const auto row = [&](int samples, int to) { return int(Align(VkDeviceSize(samples) * VkDeviceSize(s.bps), VkDeviceSize(to))); }; s.pitchY = row(outW, unit); s.pitchC = one ? row(ocw * 2, 16) : row(ocw, unit);   // U V pairs: whole 8-byte groups
    const VkDeviceSize align = std::max<VkDeviceSize>(256, ctx->Limits().minStorageBufferOffsetAlignment), chroma = VkDeviceSize(s.pitchC) * VkDeviceSize(och);
    s.offU = Align(VkDeviceSize(s.pitchY) * VkDeviceSize(outH), align); s.offV = one ? s.offU : Align(s.offU + chroma, align);
    s.stride = Align(s.offV + chroma, align);
    return s;
}

int Engine::UploadWith(const std::function<bool(VkCommandBuffer, const PlanarDesc&, std::string&)>& rec, uint64_t& ticket, std::string& err, int64_t at)
{
    Impl& I = *m;
    ticket = 0;
    const int slot = I.FreeSlot();
    if (slot < 0) { err = "GPU engine: no free picture slot"; return -1; }
    const double t0 = pm::MonoMs();
    const VkDeviceSize cSz = VkDeviceSize(I.cw) * VkDeviceSize(I.ch) * VkDeviceSize(I.bps);
    if (!I.gpuPlanar.buf && !I.ctx->CreateBuffer(I.stOffV + Align(cSz, 4), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                                 VK_BUFFER_USAGE_TRANSFER_DST_BIT, false, I.gpuPlanar, err)) return -1;
    if (!I.WaitValue(I.gpuPlanarUse, err)) return -1;
    bool ok = true;
    Impl::Job& j = I.Begin(err, ok, GpuCalibration::Upload);
    if (!ok) return -1;
    PlanarDesc d;
    d.buffer = I.gpuPlanar.buf; d.offU = I.stOffU; d.offV = I.stOffV;
    d.width = I.cfg.width; d.height = I.cfg.height; d.cw = I.cw; d.ch = I.ch; d.bps = I.bps;
    if (!rec(j.cb, d, err)) { I.Submit(j, err); return -1; }   // submitted empty: the job's buffer is recycled in order
    I.Barrier(j.cb);
    I.PlanesIn(j, I.gpuPlanar.buf, I.slots[size_t(slot)]);
    const uint64_t val = I.Arrive(j, slot, at, err, [&](Impl::Job& sent) { return I.gpuPlanarUse = I.Submit(sent, err); });
    if (!val) return -1;
    I.times.uploads++;
    I.times.uploadMs += pm::MonoMs() - t0;
    ticket = val;
    return slot;
}

bool Engine::Impl::HandPacked(Job& j, const PackedRecorder& rec, int out, uint64_t& ticket, std::string& err)
{
    Barrier(j.cb);
    PackedDesc d;
    d.buffer = readback.buf; d.offset = leaves.stride * VkDeviceSize(out); d.offU = leaves.offU; d.offV = leaves.offV;
    d.pitchY = leaves.pitchY; d.pitchC = leaves.pitchC; d.width = outW; d.height = outH; d.cw = ocw; d.ch = och; d.bps = leaves.bps;
    const bool recOk = rec(j.cb, d, err);
    ticket = Submit(j, err);
    if (!ticket) return false;
    outUsed[size_t(out)] = true;
    times.outputs++;
    return recOk;
}

Engine::Impl::Job* Engine::Impl::RealJob(int slot, int out, int64_t shown, std::string& err)
{
    if (out < 0) { err = "GPU engine: no free readback slot"; return nullptr; }
    if (!Whole(slot, err)) return nullptr;
    bool ok = true;
    const bool up = cfg.upscaler != Upscaler::None;
    Job& j = Begin(err, ok, up ? Job::kEnlarge : Job::kNothing);   // with the copy before it: all that a picture of the film's costs here
    if (!ok) return nullptr;
    if (Interp(j, slot, slot, nullptr, 0.f, 1, up ? 1 : 0, out, err) && (!up || UpscaleAndPack(j, out, err))) {
        Job* last = &j; return Finish(last, slot, shown != pm::grain::kNoTime ? shown : slots[size_t(slot)].at, out, err) ? last : nullptr;
    }
    Submit(j, err);   // submitted as it is: the job's buffer is recycled in order
    return nullptr;
}

bool Engine::RealWith(int slot, const PackedRecorder& rec, int& out, uint64_t& ticket, std::string& err)
{
    Impl& I = *m;
    out = I.FreeOut();
    ticket = 0;
    Impl::Job* const j = I.RealJob(slot, out, pm::grain::kNoTime, err);
    return j && I.HandPacked(*j, rec, out, ticket, err);
}

} // namespace pmvs::gpu
