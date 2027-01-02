// SPDX-License-Identifier: GPL-3.0-or-later
// VulkanBackend: the portable GPU engine (engines/gpu) on the decoder's own Vulkan device, zero copy.
//   in:  the FFmpeg Vulkan frame's planes -> import.comp -> the engine's source slot (one GPU pass, no host memory)
//   work: motion both ways, PushMPC's cut guard, k - 1 generated frames, optional NIS / FSR1 upscaling
//   out: the engine's output (device memory) -> export.comp -> a Vulkan frame of the filter's pool, which mpv shows; an ordinary film as HDR10 on a screen that shows it (show_hdr.h)
// Every step is ordered on the engine's timeline; the owner's per-image timeline semaphores are waited for and
// signalled (+1) around each import and export, so mpv / FFmpeg see the frames as they expect.
// Not here (the VapourSynth route has them): Dedup re-timing and Subtitle Hold (they need the CPU picture).
#include "../../../base/env.h"   // the one environment reader
#include <algorithm>
#include <array>
#include <future>
#include <iterator>
#include <memory>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <tuple>
#include "backend.h"
#include "engine.h"
#include "file_pace.h"
#include "gpu_backend.h"
#include "gpu_engine.h"
#include "gpu_pairs.h"
#include "cadence.h"
#include "subtitle_hold.h"
#include "vk_context.h"
#include "pme_import.h"
#include "pme_export.h"
#include "pme_thumb.h"
#include "pme_tap.h"
#include "content_tap.h"
#include "show_hdr.h"
#include "transitions.h"

namespace pme {
namespace {

using namespace pmvs;
using namespace pmvs::gpu;

bool Ten(uint32_t f) { return f == PMENG_FMT_P010 || f == PMENG_FMT_YUV420P10; }
bool TwoPlane(uint32_t f) { return f == PMENG_FMT_NV12 || f == PMENG_FMT_P010; }

struct Pipe { VkDescriptorSetLayout dsl = VK_NULL_HANDLE; VkPipelineLayout pl = VK_NULL_HANDLE; VkPipeline p = VK_NULL_HANDLE; };

struct VkOut { pmeng_out_info info; int out; };
class VulkanBackend : public QueuedBackend<VkOut> {
public:
    int Route() const override { return pm::kRouteMpvVulkan; }
    Watched Film() override { Watched w = m_pace.Film(); w.hdr = m_eng.Cfg().hdr && m_hdr.ByAuto(); return w; }
    int Describe(pmeng_output& out) override { if (!m_hdr.Describe(m_out, m_eng) && !m_seen.Asked()) return 0; m_seen.Side(m_out, m_eng.Cfg().hdr.has_value()); out = m_out; return 1; }
    bool Sees() const override { return true; }
    std::optional<pm::grain::ShownAs> InFront() const override { return {}; }
    explicit VulkanBackend(const Options& o) : QueuedBackend("Vulkan engine"), m_pace(o) {}
    ~VulkanBackend() override
    {
        std::string e;
        Empty();
        if (!m_ctx) return;
        // our own work first (never vkDeviceWaitIdle on the owner's device)
        for (auto& dp : m_pools) if (dp.ticket) m_eng.Wait(dp.ticket, e);
        const VkDevice d = m_ctx->Dev();
        for (auto& kv : m_views) vkDestroyImageView(d, kv.second, nullptr);
        for (auto& dp : m_pools) if (dp.pool) vkDestroyDescriptorPool(d, dp.pool, nullptr);
        for (auto& tb : m_thumbRing) m_ctx->Destroy(tb.buf);
        for (auto& cb : m_cellRing) m_ctx->Destroy(cb.buf);
        for (Pipe* p : { &m_import, &m_export, &m_cellPipe }) {
            if (p->p) vkDestroyPipeline(d, p->p, nullptr);
            if (p->pl) vkDestroyPipelineLayout(d, p->pl, nullptr);
            if (p->dsl) vkDestroyDescriptorSetLayout(d, p->dsl, nullptr);
        }
        if (m_sampler) vkDestroySampler(d, m_sampler, nullptr);
    }

    bool Init(const pmeng_device& dev, const pmeng_stream& st, const Options& o, pmeng_output& out, std::string& why)
    {
        if (st.fmt != PMENG_FMT_NV12 && st.fmt != PMENG_FMT_P010 && st.fmt != PMENG_FMT_YUV420P && st.fmt != PMENG_FMT_YUV420P10) {
            why = "the Vulkan engine takes NV12 / P010 / YUV 4:2:0 frames"; return false;
        }
        if (!dev.vk_device || !dev.vk_get_instance_proc_addr) { why = "no Vulkan device"; return false; }
        m_fmt = st.fmt; m_w = int(st.width); m_h = int(st.height); m_bits = Ten(st.fmt) ? 10 : 8;
        m_limited = st.range != 2;
        ExternalDevice ext;
        ext.instance = static_cast<VkInstance>(dev.vk_instance);
        ext.phys = static_cast<VkPhysicalDevice>(dev.vk_physical_device);
        ext.device = static_cast<VkDevice>(dev.vk_device);
        ext.getInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dev.vk_get_instance_proc_addr);
        ext.family = dev.vk_queue_family; ext.queueIndex = dev.vk_queue_index;
        ext.queueLock = dev.vk_lock_queue; ext.queueUnlock = dev.vk_unlock_queue; ext.lockCtx = dev.vk_lock_ctx;
        m_ctx = Context::Adopt(ext, why);
        if (!m_ctx) return false;

        // settings: the registry / ini, then the options
        PortableSettings s = SettingsOf(o, pm::kRouteMpvVulkan);   // the route: no upscaling unless asked for
        const double srcFps = st.fps_num > 0 && st.fps_den > 0 ? double(st.fps_num) / st.fps_den : 0;
        const double displayHz = OptNumber(o, "display_fps");
        const int dispW = std::atoi(Opt(o, "display_w", "0").c_str()), dispH = std::atoi(Opt(o, "display_h", "0").c_str());
        const UpscaleChoice uc = DecideUpscale(s.upscaler, s.target, dispW, dispH, m_w, m_h);

        Config c;
        c.width = m_w; c.height = m_h; c.bits = m_bits;
        c.deviceReadback = c.onCard = true;
        c.upscaler = uc.kind == GpuUpscaler::Nis ? Upscaler::Nis : uc.kind == GpuUpscaler::Fsr ? Upscaler::Fsr : Upscaler::None;
        if (c.upscaler != Upscaler::None) { c.outWidth = uc.w; c.outHeight = uc.h; c.twoSteps = s.twoSteps; }
        ApplySettings(c, s.quality, s.motion, s.hudLock, s.areas);   // quality, motion, HUD Lock (options over the settings), as every GPU route
        c.hudFullRange = !m_limited;
        c.grain = GrainWish(s, o, srcFps);
        c.byAuto = uc.byAuto; c.film = DecideFacts(s, o, srcFps, displayHz, m_h, Route(), pm::PortableCosts{});
        m_seen.Open(st, o, pm::kRouteMpvVulkan); m_hdr.Open(st, o, m_seen.Is(), m_bits > 8, srcFps); To(c);
        if (!m_eng.Configure(c, m_ctx, why)) return false;
        if (!MakePipesOnce(why)) return false;

        m_k = m_pace.Open(AskOf(m_eng));
        m_dedup = m_k > 1 && s.dedup != 0;
        m_holdOn = m_k > 1 && s.subtitleHold == 1;
        m_transitions = m_k > 1 && s.transitions != 0;
        m_rules.holdFlashes = s.holdTransients == 1;   // Flash protection: off unless On (P51)
        // lookahead 3 (twos, threes and fours) where the output slots allow it, else 2
        const int look = m_dedup ? ((3 + 1) * m_k + 2 <= 28 ? 3 : 2) : 0;
        std::string slotNote;
        // a settle can release (lookahead + 1) x k outputs, and one picture's more while grain is removed; k: the most a pair of this stream may take (a file that switches between 24p and 30p)
        const int at = look + 1 + m_eng.Later();   // the pictures whose outputs an end settles at once
        const auto outs = [&](int k) { return at * k + 2; };
        const int most = m_pace.Most();
        if (const int needOuts = outs(std::max(m_k, most)); needOuts > c.outSlots) {
            // the output slots share one device buffer: up to 16x (50 slots with Dedup's lookahead) while they stay within
            // 1.5 GB (4K 10-bit 4:2:0: ~25 MB a slot); past that the multiplier steps down to what the slots hold
            const double slotBytes = double(m_eng.OutWidth()) * double(m_eng.OutHeight()) * (m_eng.OutBits() > 8 ? 2.0 : 1.0) * 1.5;
            const int maxSlots = std::max(28, int(1.5e9 / std::max(1.0, slotBytes)));
            if (const int needOuts = outs(m_k); needOuts > maxSlots) {
                const int k = std::max(1, (maxSlots - 2) / at);
                char b[160];
                std::snprintf(b, sizeof(b), "; x%d needs %d output slots of %.0f MB, %d fit: x%d", m_k, needOuts, slotBytes / 1e6, maxSlots, k);
                slotNote = b;
                m_k = m_pace.plan.k = k;
                m_pace.plan.plan = 0;
            }
            c.outSlots = std::clamp(needOuts, c.outSlots, std::max(c.outSlots, maxSlots));
            if (!m_eng.Configure(c, m_ctx, why) || !MakePipesOnce(why)) return false;
        }
        m_pace.Room((c.outSlots - 2) / at); m_cfg = c;
        m_cadence.Configure(m_k, look, 0);

        m_outFmt = !m_eng.Cfg().hdr || m_bits > 8 ? m_fmt : TwoPlane(m_fmt) ? uint32_t(PMENG_FMT_P010) : uint32_t(PMENG_FMT_YUV420P10);   // the pool is made for it: it stays, whatever the film is
        out.mem = PMENG_MEM_VULKAN;
        out.fmt = m_outFmt;
        out.width = uint32_t(m_eng.OutWidth()); out.height = uint32_t(m_eng.OutHeight());
        out.multiplier = uint32_t(m_k);
        out.range = st.range; out.matrix = st.matrix; out.primaries = st.primaries; out.transfer = st.transfer;
        out.keep_dynamic_hdr = 1;
        if (m_eng.Cfg().hdr) m_hdr.Describe(out, m_eng), m_seen.Side(out, true);
        Tell();
        std::snprintf(out.engine, sizeof(out.engine), "portable-vulkan");
        std::snprintf(out.description, sizeof(out.description), "PushFPS portable engine on %s (the decoder's device), %dx%d %d-bit -> %dx%d (%s); %s",
                      m_ctx->Info().Describe().c_str(), m_w, m_h, m_bits, m_eng.OutWidth(), m_eng.OutHeight(), UpscalerName(m_eng.Cfg().upscaler), (m_pace.plan.why + slotNote).c_str());
        std::snprintf(out.description + std::strlen(out.description), sizeof(out.description) - std::strlen(out.description), "; Dedup %s, Subtitle Hold %s",
                      m_dedup ? "on" : "off", m_holdOn ? "on" : "off");
        std::snprintf(out.description + std::strlen(out.description), sizeof(out.description) - std::strlen(out.description), "; %s; %s", m_eng.HudLine().c_str(), m_eng.GrainLine().c_str());
        if (const std::string& how = m_eng.Larger().words; !how.empty()) Log("vulkan: " + how);
        pm::live::Held::Lacks(m_eng.Larger().lack);
        Log("vulkan: " + m_eng.HudLine()); Log("vulkan: " + m_eng.GrainLine());
        m_out = out; return true;
    }

    int Submit(const pmeng_image& src, int64_t ptsUs, uint32_t flags) override
    {
        if (m_broken) return PMENG_ERROR;
        if (!m_q.empty()) return PMENG_BUSY;
        CollectCells(false);
        if (src.mem != PMENG_MEM_VULKAN || src.fmt != m_fmt) { err = "Vulkan engine: unexpected input memory / format"; return PMENG_ERROR; }
        const bool two = TwoPlane(m_fmt);
        const uint32_t np = two ? 2 : 3;
        if (src.vk_planes < np) { err = "Vulkan engine: missing planes"; return PMENG_ERROR; }
        if (const bool seen = m_seen.Came(src); m_hdr.Came(m_seen.Is()) || seen) { To(m_cfg); if (!m_eng.Configure(m_cfg, m_ctx, err)) return PMENG_ERROR; Tell(); }   // nothing has gone in yet
        const int64_t s = int64_t(m_seq);
        if ((flags & PMENG_SUBMIT_DISCONTINUITY) || m_last != s - 1) {
            // a gap or a seek: the outputs that waited for the frames after them (Dedup's lookahead, grain removal) are recorded now, as
            // they stand (no next frame to wait for, no pair across the gap), into the output ring; they stay queued for
            // Write (the GPU runs them in submission order, before this frame's work). Then the state starts over.
            if (Finish() != PMENG_OK) return PMENG_ERROR;
            Drop(true);
            m_cadence.Again();   // Finish set the stream's end
        }
        ExternalSync sync;
        Semaphores(src, np, sync);
        VkImageView in[3] = {};
        for (uint32_t p = 0; p < np; ++p)
            if (!(in[p] = View(src.vk[p], PlaneFormat(p, two), VK_IMAGE_USAGE_SAMPLED_BIT))) return PMENG_ERROR;
        ThumbBuf* thumb = m_transitions ? NextThumb() : nullptr;
        if (m_transitions && !thumb) return PMENG_ERROR;
        // ContentDetect: the cell grid of this frame (+ the image model's thumbnail about once a second), read back a few
        // frames later (~0.5 MB a frame at 16:9); never the frame
        const double tSec = double(ptsUs) / 1e6;
        CellBuf* cells = content ? NextCells() : nullptr;
        const bool clip = cells && content->WantClip(tSec);
        VkDescriptorSet set = VK_NULL_HANDLE;
        Pool* pool = NextPool();
        if (!pool) return PMENG_ERROR;
        auto rec = [&](VkCommandBuffer cb, const SlotTarget& t, std::string& e) -> bool {
            ToGeneral(cb, src, np);
            if (!Alloc(*pool, m_import, set, e)) return false;
            VkDescriptorImageInfo ii[6] = {};
            for (int i = 0; i < 3; ++i) { ii[i].sampler = m_sampler; ii[i].imageView = in[i < int(np) ? i : 1]; ii[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL; }
            ii[3].imageView = t.yv; ii[4].imageView = t.uv; ii[5].imageView = t.vv;
            for (int i = 3; i < 6; ++i) ii[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            VkWriteDescriptorSet w[6] = {};
            for (int i = 0; i < 6; ++i) {
                w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[i].dstSet = set; w[i].dstBinding = uint32_t(i); w[i].descriptorCount = 1;
                w[i].descriptorType = i < 3 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; w[i].pImageInfo = &ii[i];
            }
            vkUpdateDescriptorSets(m_ctx->Dev(), 6, w, 0, nullptr);
            struct { int w, h, cw, ch, twoPlane, shift; float inScale, outScale; } pc{ t.w, t.h, t.cw, t.ch, two ? 1 : 0, m_fmt == PMENG_FMT_P010 ? 6 : 0,
                m_bits > 8 ? 65535.f : 255.f, m_bits > 8 ? 65535.f : 255.f };
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, m_import.p);
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, m_import.pl, 0, 1, &set, 0, nullptr);
            vkCmdPushConstants(cb, m_import.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
            vkCmdDispatch(cb, uint32_t((t.w + 15) / 16), uint32_t((t.h + 7) / 8), 1);
            if (thumb && !RecordThumb(cb, *pool, t, *thumb, e)) return false;
            if (cells && !RecordCells(cb, *pool, t, *cells, clip, e)) return false;
            return true;
        };
        uint64_t itk = 0;
        const int slot = m_eng.Import(rec, sync, err, &itk, pm::grain::TimeOf(ptsUs));
        if (!itk) return PMENG_ERROR;
        // the picture is in: its semaphores move on whatever comes now, so the answer is OK, and a failure from here on is the next call's to tell (pmeng.h submit)
        m_broken = true; pool->ticket = itk;
        try { m_broken = !Behind(slot, itk, thumb, cells, tSec, clip, ptsUs, flags); } catch (const std::exception& e) { err = e.what(); }
        return PMENG_OK;
    }
    int Peek(pmeng_out_info& info, uint32_t timeoutMs) override { return m_broken ? PMENG_ERROR : QueuedBackend::Peek(info, timeoutMs); }

    int Finish() override
    {
        if (m_broken || !Go(true)) return PMENG_ERROR;
        m_cadence.Finish();
        return SettleAndEmit() ? PMENG_OK : PMENG_ERROR;
    }

    int Write(const pmeng_image& dst) override
    {
        if (m_q.empty()) { err = "write without an output"; return PMENG_ERROR; }
        const VkOut it = m_q.front();
        m_q.pop_front();
        const bool two = TwoPlane(m_outFmt), ten = Ten(m_outFmt);
        const uint32_t np = two ? 2 : 3;
        if (dst.mem != PMENG_MEM_VULKAN || dst.vk_planes < np) { m_eng.ReleaseOut(it.out); err = "Vulkan engine: unexpected output frame"; return PMENG_ERROR; }
        ExternalSync sync;
        Semaphores(dst, np, sync);
        VkImageView ov[3] = {};
        for (uint32_t p = 0; p < np; ++p)
            if (!(ov[p] = View(dst.vk[p], PlaneFormatOf(p, two, ten), VK_IMAGE_USAGE_STORAGE_BIT))) { m_eng.ReleaseOut(it.out); return PMENG_ERROR; }
        Pool* pool = NextPool();
        if (!pool) { m_eng.ReleaseOut(it.out); return PMENG_ERROR; }
        auto rec = [&](VkCommandBuffer cb, const OutSource& s, std::string& e) -> bool {
            ToGeneral(cb, dst, np);
            VkDescriptorSet set = VK_NULL_HANDLE;
            if (!Alloc(*pool, m_export, set, e)) return false;
            VkDescriptorBufferInfo bi{ s.buffer, 0, VK_WHOLE_SIZE };
            VkDescriptorImageInfo ii[3] = {};
            for (int i = 0; i < 3; ++i) { ii[i].imageView = ov[i < int(np) ? i : 1]; ii[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL; }
            VkWriteDescriptorSet w[4] = {};
            for (int i = 0; i < 4; ++i) { w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[i].dstSet = set; w[i].dstBinding = uint32_t(i); w[i].descriptorCount = 1; }
            w[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; w[0].pBufferInfo = &bi;
            for (int i = 1; i < 4; ++i) { w[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; w[i].pImageInfo = &ii[i - 1]; }
            vkUpdateDescriptorSets(m_ctx->Dev(), 4, w, 0, nullptr);
            struct { uint32_t offY, offU, offV, pitchY, pitchC; int w, h, cw, ch, bps, twoPlane, shift; float outScale; } pc{
                uint32_t(s.offset), uint32_t(s.offset + s.offU), uint32_t(s.offset + s.offV), uint32_t(s.pitchY), uint32_t(s.pitchC),
                s.w, s.h, s.cw, s.ch, s.bits > 8 ? 2 : 1, two ? 1 : 0, (m_outFmt == PMENG_FMT_P010 ? 6 : 0) + (ten && s.bits == 8 ? 2 : 0), ten ? 65535.f : 255.f };
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, m_export.p);
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, m_export.pl, 0, 1, &set, 0, nullptr);
            vkCmdPushConstants(cb, m_export.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
            vkCmdDispatch(cb, uint32_t((s.w + 15) / 16), uint32_t((s.h + 7) / 8), 1);
            return true;
        };
        uint64_t tk = 0;
        if (!m_eng.Export(it.out, rec, sync, tk, err)) { m_eng.ReleaseOut(it.out); return PMENG_ERROR; }
        pool->ticket = tk;
        m_lastTicket = tk;
        if (m_hostSync && !m_eng.Wait(tk, err)) m_broken = true;   // the same: the frame was written and signalled
        ++m_written;
        if (it.info.generated) ++m_generated;
        return PMENG_OK;
    }

    int Flush() override { Drop(); return PMENG_OK; }
    std::string Stats() override
    {
        char b[600];
        const auto& t = m_eng.Times();
        std::snprintf(b, sizeof(b), "portable-vulkan: %llu sources (%llu duplicates), %llu outputs (%llu generated, %llu held), %llu cuts, %llu flashes held, %llu dissolves blended, %llu pairs with Subtitle Hold, grain taken out of %llu; import %.2f ms, motion %.2f ms (means)",
                      (unsigned long long)m_seq, (unsigned long long)m_dups, (unsigned long long)m_written, (unsigned long long)m_generated, (unsigned long long)m_holds,
                      (unsigned long long)m_cuts, (unsigned long long)m_flashes, (unsigned long long)m_linear, (unsigned long long)m_heldPairs, (unsigned long long)t.cleaned,
                      t.uploads ? t.uploadMs / double(t.uploads) : 0.0, t.pairs ? t.meMs / double(t.pairs) : 0.0);
        return b;
    }

private:
    void To(Config& c) { m_hdr.To(c); SeenTo(m_seen, c); }   // what the film gets last, as it is known now
    void Tell() { m_hdr.Tell(m_eng); m_seen.Went(m_eng.Seen().words, m_eng.Seen().lack); }
    void Unwanted(VkOut& q) override { m_eng.ReleaseOut(q.out); }
    struct Pool { VkDescriptorPool pool = VK_NULL_HANDLE; uint64_t ticket = 0; };
    struct ThumbBuf { Buffer buf; int64_t src = -1; uint64_t ticket = 0; int tw = 0, th = 0, rowWords = 0; };

    struct Came { int64_t s; int slot, k; };
    // the pictures that are whole now (all: nothing follows them), and the outputs they settle
    bool Go(bool all)
    {
        while (m_came.size() > (all ? 0 : size_t(m_eng.Later()))) { const Came c = m_came.front(); m_came.pop_front(); if (!TakeIn(c)) return false; }
        if (!SettleAndEmit()) return false;
        Prune();
        return true;
    }
    bool TakeIn(const Came& c)
    {
        const auto [s, slot, k] = c;
        // Dedup (PushFPS portable's rule on the GPU: the quarter-size luma against the last distinct picture)
        bool dup = false;
        if (m_dedup && m_lastDistinctSlot >= 0) {
            DedupStats ds;
            if (!m_eng.Duplicate(m_lastDistinctSlot, slot, ds, err)) return false;
            dup = ds.duplicate;
        }
        if (dup) { if (m_eng.Cleaned(slot)) m_repeats.Keep(s, slot); else m_eng.ReleaseSlot(slot); ++m_dups; }
        else {
            m_slotOf[s] = slot;
            m_lastDistinctSlot = slot;
            if (!m_pairs.Came(m_prevDistinct, s, k, err)) return false;
            m_prevDistinct = s;
            if (m_holdOn && !HoldFrame(s, slot)) return false;
        }
        m_cadence.Push(s, dup, k);
        return true;
    }
    struct CellBuf { Buffer buf; uint64_t ticket = 0, seq = 0; double t = 0; bool busy = false, clip = false, disc = false; };

    // of a submit: what follows once picture m_seq is in slot (-1: its job was sent, and what the engine does with it then failed)
    bool Behind(int slot, uint64_t itk, ThumbBuf* thumb, CellBuf* cells, double tSec, bool clip, int64_t ptsUs, uint32_t flags)
    {
        const int64_t s = int64_t(m_seq);
        if (slot < 0) return false;
        if (thumb) { thumb->src = int64_t(m_seq); thumb->ticket = itk; }
        if (cells) { cells->ticket = itk; cells->t = tSec; cells->clip = clip; cells->disc = (flags & PMENG_SUBMIT_DISCONTINUITY) != 0; cells->seq = m_cellSeq++; cells->busy = true; }
        m_lastTicket = itk;
        if (m_hostSync && !m_eng.Wait(itk, err)) return false;   // diagnostics: PUSHMPC_VK_SYNC=1

        ++m_seq;
        m_last = s;
        const auto [k, moved] = m_pace.Pair(pm::grain::TimeOf(ptsUs), (flags & PMENG_SUBMIT_DISCONTINUITY) != 0);   // the count of the pair ending here
        if (moved) Log("vulkan: " + m_pace.plan.why);
        m_came.push_back({ s, slot, k });
        return Go(false);
    }
    // ContentDetect's readback ring: the oldest finished entries go to the tap in recording order
    bool CollectOne(bool wait)
    {
        CellBuf* o = nullptr;
        for (auto& c : m_cellRing) if (c.busy && (!o || c.seq < o->seq)) o = &c;
        if (!o) return false;
        if (!wait && !m_eng.Done(o->ticket)) return false;
        std::string e;
        o->busy = false;
        if (!m_eng.Wait(o->ticket, e)) { content->Discontinuity(); return true; }
        const auto* words = static_cast<const uint32_t*>(o->buf.map);
        const int ch = pushmpc::content::CellsHeight(m_w, m_h), cn = pushmpc::content::kCellsW * ch;
        if (o->clip) content->OfferClip(pushmpc::content::ClipInputFromPacked(words + cn, 224, m_h >= 720, m_limited), o->t);
        if (o->disc) content->Discontinuity();
        content->Push(pushmpc::content::CellsFromPacked(words, pushmpc::content::kCellsW, pushmpc::content::kCellsW, ch, m_limited), o->t, false);
        return true;
    }
    void CollectCells(bool wait) { if (content) while (CollectOne(wait)) {} }
    CellBuf* NextCells()
    {
        CellBuf& c = m_cellRing[m_nextCell];
        while (c.busy && CollectOne(true)) {}   // the ring is full: read the oldest now (long finished)
        m_nextCell = (m_nextCell + 1) % m_cellRing.size();
        if (!c.buf.buf) {
            const VkDeviceSize words = VkDeviceSize(pushmpc::content::kCellsW) * VkDeviceSize(pushmpc::content::CellsHeight(m_w, m_h)) + 224 * 224;
            std::string e;
            if (!m_ctx->CreateBuffer(words * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, c.buf, e)) { Log("vulkan: content not measured (" + e + ")"); content = nullptr; return nullptr; }
        }
        return &c;
    }
    bool RecordCells(VkCommandBuffer cb, Pool& pool, const SlotTarget& t, const CellBuf& c, bool clip, std::string& e)
    {
        VkMemoryBarrier mb{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
        mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        VkDescriptorSet set = VK_NULL_HANDLE;
        if (!Alloc(pool, m_cellPipe, set, e)) return false;
        VkDescriptorImageInfo ii[3] = { { m_sampler, t.yv, VK_IMAGE_LAYOUT_GENERAL }, { m_sampler, t.uv, VK_IMAGE_LAYOUT_GENERAL }, { m_sampler, t.vv, VK_IMAGE_LAYOUT_GENERAL } };
        VkDescriptorBufferInfo bi{ c.buf.buf, 0, VK_WHOLE_SIZE };
        VkWriteDescriptorSet w[4] = {};
        for (int i = 0; i < 4; ++i) { w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[i].dstSet = set; w[i].dstBinding = uint32_t(i); w[i].descriptorCount = 1; }
        for (int i = 0; i < 3; ++i) { w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[i].pImageInfo = &ii[i]; }
        w[3].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; w[3].pBufferInfo = &bi;
        vkUpdateDescriptorSets(m_ctx->Dev(), 4, w, 0, nullptr);
        const uint32_t cw = uint32_t(pushmpc::content::kCellsW), ch = uint32_t(pushmpc::content::CellsHeight(m_w, m_h)), side = uint32_t(std::min(m_w, m_h));
        struct { uint32_t w, h, cw, ch, mode, base, side, x0, y0; float kRaw, maxCode; } pc{ uint32_t(m_w), uint32_t(m_h), cw, ch, 0u, 0u, side,
            uint32_t((m_w - int(side)) / 2), uint32_t((m_h - int(side)) / 2), m_bits > 8 ? 65535.f : 255.f, float((1 << m_bits) - 1) };
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, m_cellPipe.p);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, m_cellPipe.pl, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(cb, m_cellPipe.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        vkCmdDispatch(cb, (cw * ch + 63) / 64, 1, 1);
        if (clip) {
            pc.mode = 1; pc.base = cw * ch;
            vkCmdPushConstants(cb, m_cellPipe.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
            vkCmdDispatch(cb, (224 * 224 + 63) / 64, 1, 1);
        }
        VkMemoryBarrier hb{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
        hb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT; hb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hb, 0, nullptr, 0, nullptr);
        return true;
    }

    // the next thumbnail buffer of the ring (its last use finished; sized at the first use)
    ThumbBuf* NextThumb()
    {
        ThumbBuf& tb = m_thumbRing[m_nextThumb];
        m_nextThumb = (m_nextThumb + 1) % m_thumbRing.size();
        if (tb.ticket && !m_eng.Wait(tb.ticket, err)) return nullptr;
        if (tb.src >= 0 && !m_thumbs.count(tb.src)) ThumbFromBuf(tb);   // keep what an older pair may still ask for
        tb.src = -1; tb.ticket = 0;
        if (!tb.buf.buf) {
            tb.tw = std::max(1, m_w / 8); tb.th = std::max(1, m_h / 8); tb.rowWords = (tb.tw + 3) / 4;
            if (!m_ctx->CreateBuffer(VkDeviceSize(tb.rowWords) * VkDeviceSize(tb.th) * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, tb.buf, err)) return nullptr;
        }
        return &tb;
    }
    bool RecordThumb(VkCommandBuffer cb, Pool& pool, const SlotTarget& t, const ThumbBuf& tb, std::string& e)
    {
        VkMemoryBarrier mb{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
        mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        VkDescriptorSet set = VK_NULL_HANDLE;
        if (!Alloc(pool, m_thumbPipe, set, e)) return false;
        VkDescriptorImageInfo ii{ m_sampler, t.yv, VK_IMAGE_LAYOUT_GENERAL };
        VkDescriptorBufferInfo bi{ tb.buf.buf, 0, VK_WHOLE_SIZE };
        VkWriteDescriptorSet w[2] = {};
        for (int i = 0; i < 2; ++i) { w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[i].dstSet = set; w[i].dstBinding = uint32_t(i); w[i].descriptorCount = 1; }
        w[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[0].pImageInfo = &ii;
        w[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; w[1].pBufferInfo = &bi;
        vkUpdateDescriptorSets(m_ctx->Dev(), 2, w, 0, nullptr);
        struct { int tw, th, rowWords, shift; float kRaw; } pc{ tb.tw, tb.th, tb.rowWords, std::max(0, m_bits - 8), m_bits > 8 ? 65535.f : 255.f };
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, m_thumbPipe.p);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, m_thumbPipe.pl, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(cb, m_thumbPipe.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
        vkCmdDispatch(cb, uint32_t((tb.rowWords * tb.th + 63) / 64), 1, 1);
        return true;
    }
    void ThumbFromBuf(const ThumbBuf& tb)
    {
        Thumb t;
        t.w = tb.tw; t.h = tb.th;
        t.px.resize(size_t(t.w) * size_t(t.h));
        const uint8_t* p = static_cast<const uint8_t*>(tb.buf.map);
        double sum = 0;
        for (int y = 0; y < t.h; ++y)
            for (int x = 0; x < t.w; ++x) { const uint8_t v = p[size_t(y) * size_t(tb.rowWords) * 4 + size_t(x)]; t.px[size_t(y) * size_t(t.w) + size_t(x)] = v; sum += v; }
        t.mean = sum / double(t.px.size());
        m_thumbs[tb.src] = std::move(t);
    }
    // the thumbnail of source frame s, or null (not imported yet, or too old)
    const Thumb* ThumbAt(int64_t s)
    {
        if (auto it = m_thumbs.find(s); it != m_thumbs.end()) return &it->second;
        for (auto& tb : m_thumbRing)
            if (tb.src == s) {
                if (tb.ticket && !m_eng.Wait(tb.ticket, err)) return nullptr;
                ThumbFromBuf(tb);
                return &m_thumbs[s];
            }
        return nullptr;
    }
    // a seek or gap: every picture forgotten, and the queued outputs too unless keepQueue (outputs already recorded into
    // the output ring for the frames before a discontinuity: they need no source picture any more)
    void Drop(bool keepQueue = false)
    {
        if (!keepQueue) Empty();
        if (m_holdChain.valid()) m_holdChain.wait();
        m_holdChain = {};
        m_holdOf.clear();
        m_hold.Reset();
        m_thumbs.clear();
        m_pairs.Drop();
        for (auto& [s, slot] : m_slotOf) m_eng.ReleaseSlot(slot);
        m_slotOf.clear();
        m_repeats.Drop(INT64_MAX, [&](int slot) { m_eng.ReleaseSlot(slot); });
        for (const Came& c : m_came) m_eng.ReleaseSlot(c.slot);
        m_came.clear();
        m_eng.Restart();
        m_lastDistinctSlot = -1; m_prevDistinct = -1;
        m_cadence.Reset();
        m_last = -1000000;
    }
    // the GPU picture of source frame s: its own, or the distinct frame it repeats
    int SlotAt(int64_t s) const
    {
        auto it = m_slotOf.upper_bound(s);
        if (it == m_slotOf.begin()) return m_slotOf.empty() ? -1 : m_slotOf.begin()->second;
        return std::prev(it)->second;
    }
    bool PairFor(int64_t d0, int64_t d1, PairInfo& out)
    {
        return m_pairs.For(d0, d1, out, err, [&](const PairStats& st, PairInfo& pi) {
            pi.cut = m_transitions ? DecidePair(st, m_rules, ThumbAt(d0 - 1), ThumbAt(d0), ThumbAt(d1), ThumbAt(d1 + 1)) : DecideCut(st);
            if (pi.cut == 3) ++m_flashes;
            if (pi.cut == 4) ++m_linear;
            if (pi.cut == 1 || pi.cut == 2) ++m_cuts;
            if (!m_holdOn || pi.cut) return true;
            const auto ha = m_holdOf.find(d0), hb = m_holdOf.find(d1);
            if (ha == m_holdOf.end() || hb == m_holdOf.end()) return true;
            const auto fa = ha->second.get(), fb = hb->second.get();
            if (!fa || !fb) return true;
            const auto hp = SubtitleHoldYuv::Pair(*fa, *fb, m_bits);
            if (!m_eng.SetHold(pi.id, hp.get(), err)) return false;
            if (hp && hp->held > 0) ++m_heldPairs;
            return true;
        });
    }
    // Subtitle Hold: only the subtitle band comes back to the host (about 1.4 MB at 4K 8-bit), the rule runs on a worker
    bool HoldFrame(int64_t s, int slot)
    {
        const veyra::pipeline::overlay::Zone z = veyra::pipeline::overlay::subtitleZoneFor(uint32_t(m_w), uint32_t(m_h));
        if (z.size == 0) return true;
        auto band = std::make_shared<std::array<std::vector<uint8_t>, 3>>();
        std::vector<uint8_t> planes[3];
        if (!m_eng.ReadRect(slot, int(z.x), int(z.y), int(z.w), int(z.h), planes, err)) return false;
        for (int p = 0; p < 3; ++p) (*band)[size_t(p)] = std::move(planes[p]);
        const int bps = m_bits > 8 ? 2 : 1, zx = int(z.x), zy = int(z.y), zw = int(z.w), w = m_w, h = m_h, bits = m_bits;
        std::shared_future<std::shared_ptr<const HoldFrameYuv>> prev = m_holdChain;
        SubtitleHoldYuv* hold = &m_hold;
        m_holdChain = std::async(std::launch::async, [prev, hold, band, bps, zx, zy, zw, w, h, bits]() {
            if (prev.valid()) prev.wait();
            // a full-size view whose rows inside the band point into the band copy (the rule reads only the band)
            portable::YuvView v;
            v.width = w; v.height = h; v.bits = bits;
            v.stride[0] = ptrdiff_t(zw) * bps; v.stride[1] = v.stride[2] = ptrdiff_t(zw / 2) * bps;
            v.data[0] = (*band)[0].data() - (ptrdiff_t(zy) * v.stride[0] + ptrdiff_t(zx) * bps);
            v.data[1] = (*band)[1].data() - (ptrdiff_t(zy / 2) * v.stride[1] + ptrdiff_t(zx / 2) * bps);
            v.data[2] = (*band)[2].data() - (ptrdiff_t(zy / 2) * v.stride[2] + ptrdiff_t(zx / 2) * bps);
            return hold->Frame(v);
        }).share();
        m_holdOf[s] = m_holdChain;
        return true;
    }
    // the outputs Cadence settles: GPU work recorded now, exported into the filter's frames by Write
    bool SettleAndEmit()
    {
        std::vector<Settled> settled;
        m_cadence.Settle(settled);
        for (const Settled& st : settled) {
            pmeng_out_info info = OutOf(uint64_t(st.src), uint32_t(st.j), st.k, 0);
            const Shot& sh = st.shot;
            int o = -1; uint64_t tk = 0;
            if (sh.kind != Shot::Generated) {
                const int own = m_repeats.At(sh.src), slot = own >= 0 ? own : SlotAt(sh.src);
                if (slot < 0) { err = "Vulkan engine: no picture for frame " + std::to_string(sh.src); return false; }
                if (!m_eng.Real(slot, o, tk, err)) return false;
                info.generated = sh.kind == Shot::Hold ? kHeld : 0;
                if (sh.kind == Shot::Hold) ++m_holds;
            } else {
                PairInfo pi;
                if (!PairFor(sh.d0, sh.d1, pi)) return false;
                // 1, 2 cuts and 3 flashes: the nearer real frame (never a morph); 4 a dissolve or fade: the plain linear blend
                const int mode = pi.cut == 4 ? 3 : pi.cut ? (sh.t < 0.5f ? 1 : 2) : 0;
                if (!m_eng.Generate(pi.id, sh.t, mode, o, tk, err)) return false;
                info.generated = 1;
            }
            m_q.push_back({ info, o });
        }
        if (!settled.empty()) m_repeats.Drop(settled.back().src, [&](int slot) { m_eng.ReleaseSlot(slot); });   // a later output shows none before the last position
        return true;
    }
    // forget what no later output can need (as the VapourSynth GPU backend)
    void Prune()
    {
        const auto& dist = m_cadence.Distinct();
        const int64_t front = dist.empty() ? m_last : dist.front();
        m_pairs.Prune(front);
        for (auto it = m_slotOf.begin(); it != m_slotOf.end();) {
            if (it->first < front && !m_pairs.Uses(it->first) && it->second != m_lastDistinctSlot) { m_eng.ReleaseSlot(it->second); it = m_slotOf.erase(it); }
            else ++it;
        }
        for (auto it = m_thumbs.begin(); it != m_thumbs.end();) { if (it->first < front - 2) it = m_thumbs.erase(it); else ++it; }
        for (auto it = m_holdOf.begin(); it != m_holdOf.end();) {
            if (it->first < front - 1) { it->second.wait(); it = m_holdOf.erase(it); }
            else ++it;
        }
    }

    static VkFormat PlaneFormatOf(uint32_t p, bool two, bool ten)
    {
        if (p == 0) return ten ? VK_FORMAT_R16_UNORM : VK_FORMAT_R8_UNORM;
        if (two) return ten ? VK_FORMAT_R16G16_UNORM : VK_FORMAT_R8G8_UNORM;
        return ten ? VK_FORMAT_R16_UNORM : VK_FORMAT_R8_UNORM;
    }
    VkFormat PlaneFormat(uint32_t p, bool two) const { return PlaneFormatOf(p, two, m_bits > 8); }

    // one view per (image, aspect, usage), kept while the owner's pool reuses its images
    VkImageView View(const pmeng_image::pmeng_vk_plane& pl, VkFormat f, VkImageUsageFlags usage)
    {
        const auto key = std::make_tuple(reinterpret_cast<uintptr_t>(pl.image), pl.aspect, uint32_t(usage));
        auto it = m_views.find(key);
        if (it != m_views.end()) return it->second;
        if (m_views.size() > 256) {   // a new pool (seek, size change): drop the old views once our work is done
            std::string e;
            if (m_lastTicket) m_eng.Wait(m_lastTicket, e);
            for (auto& kv : m_views) vkDestroyImageView(m_ctx->Dev(), kv.second, nullptr);
            m_views.clear();
        }
        VkImageViewUsageCreateInfo uci{ VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO };
        uci.usage = usage;
        VkImageViewCreateInfo vi{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
        vi.pNext = &uci;
        vi.image = static_cast<VkImage>(pl.image); vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = f;
        vi.subresourceRange = { VkImageAspectFlags(pl.aspect ? pl.aspect : VK_IMAGE_ASPECT_COLOR_BIT), 0, 1, 0, 1 };
        VkImageView v = VK_NULL_HANDLE;
        const VkResult r = vkCreateImageView(m_ctx->Dev(), &vi, nullptr, &v);
        if (r != VK_SUCCESS) { err = "Vulkan engine: vkCreateImageView on the frame failed (" + std::to_string(int(r)) + ")"; return VK_NULL_HANDLE; }
        m_views[key] = v;
        return v;
    }
    void Semaphores(const pmeng_image& im, uint32_t np, ExternalSync& s) const
    {
        for (uint32_t p = 0; p < np; ++p) {
            auto sem = static_cast<VkSemaphore>(im.vk[p].semaphore);
            if (!sem || std::find(s.wait.begin(), s.wait.end(), sem) != s.wait.end()) continue;
            s.wait.push_back(sem); s.waitValue.push_back(im.vk[p].value);
            s.signal.push_back(sem); s.signalValue.push_back(im.vk[p].value + 1);
        }
    }
    void ToGeneral(VkCommandBuffer cb, const pmeng_image& im, uint32_t np) const
    {
        VkImageMemoryBarrier b[3] = {};
        uint32_t n = 0;
        for (uint32_t p = 0; p < np; ++p) {
            bool dup = false;
            for (uint32_t q = 0; q < n; ++q) if (b[q].image == static_cast<VkImage>(im.vk[p].image)) dup = true;
            if (dup) continue;
            VkImageMemoryBarrier& x = b[n++];
            x.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            x.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT;
            x.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
            x.oldLayout = VkImageLayout(im.vk[p].layout); x.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            x.srcQueueFamilyIndex = x.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;   // FFmpeg's pools: concurrent sharing
            x.image = static_cast<VkImage>(im.vk[p].image);
            const bool multi = im.vk[p].aspect & (VK_IMAGE_ASPECT_PLANE_0_BIT | VK_IMAGE_ASPECT_PLANE_1_BIT | VK_IMAGE_ASPECT_PLANE_2_BIT);
            x.subresourceRange = { VkImageAspectFlags(multi ? (np == 2 ? VK_IMAGE_ASPECT_PLANE_0_BIT | VK_IMAGE_ASPECT_PLANE_1_BIT
                                                                       : VK_IMAGE_ASPECT_PLANE_0_BIT | VK_IMAGE_ASPECT_PLANE_1_BIT | VK_IMAGE_ASPECT_PLANE_2_BIT)
                                                         : VK_IMAGE_ASPECT_COLOR_BIT), 0, 1, 0, 1 };
        }
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, n, b);
    }

    bool MakePipe(Pipe& p, const uint32_t* code, size_t bytes, const std::vector<VkDescriptorType>& types, uint32_t push, std::string& e)
    {
        const VkDevice d = m_ctx->Dev();
        std::vector<VkDescriptorSetLayoutBinding> b(types.size());
        for (size_t k = 0; k < b.size(); ++k) { b[k].binding = uint32_t(k); b[k].descriptorType = types[k]; b[k].descriptorCount = 1; b[k].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT; }
        VkDescriptorSetLayoutCreateInfo li{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        li.bindingCount = uint32_t(b.size()); li.pBindings = b.data();
        if (vkCreateDescriptorSetLayout(d, &li, nullptr, &p.dsl) != VK_SUCCESS) { e = "vkCreateDescriptorSetLayout failed"; return false; }
        VkPushConstantRange pr{ VK_SHADER_STAGE_COMPUTE_BIT, 0, push };
        VkPipelineLayoutCreateInfo pli{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        pli.setLayoutCount = 1; pli.pSetLayouts = &p.dsl; pli.pushConstantRangeCount = 1; pli.pPushConstantRanges = &pr;
        if (vkCreatePipelineLayout(d, &pli, nullptr, &p.pl) != VK_SUCCESS) { e = "vkCreatePipelineLayout failed"; return false; }
        VkShaderModuleCreateInfo si{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
        si.codeSize = bytes; si.pCode = code;
        VkShaderModule mod = VK_NULL_HANDLE;
        if (vkCreateShaderModule(d, &si, nullptr, &mod) != VK_SUCCESS) { e = "vkCreateShaderModule failed"; return false; }
        VkComputePipelineCreateInfo ci{ VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
        ci.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, mod, "main", nullptr };
        ci.layout = p.pl;
        const VkResult r = vkCreateComputePipelines(d, VK_NULL_HANDLE, 1, &ci, nullptr, &p.p);
        vkDestroyShaderModule(d, mod, nullptr);
        if (r != VK_SUCCESS) { e = "vkCreateComputePipelines failed (" + std::to_string(int(r)) + ")"; return false; }
        return true;
    }
    bool MakePipesOnce(std::string& e) { return m_import.p ? true : MakePipes(e); }
    bool MakePipes(std::string& e)
    {
        const VkDescriptorType CIS = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, SI = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, SB = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        if (!MakePipe(m_import, kSpv_pme_import, sizeof(kSpv_pme_import), { CIS, CIS, CIS, SI, SI, SI }, 32, e)) return false;
        if (!MakePipe(m_export, kSpv_pme_export, sizeof(kSpv_pme_export), { SB, SI, SI, SI }, 52, e)) return false;
        if (!MakePipe(m_thumbPipe, kSpv_pme_thumb, sizeof(kSpv_pme_thumb), { CIS, SB }, 20, e)) return false;
        if (!MakePipe(m_cellPipe, kSpv_pme_tap, sizeof(kSpv_pme_tap), { CIS, CIS, CIS, SB }, 44, e)) return false;
        VkSamplerCreateInfo s{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
        s.magFilter = s.minFilter = VK_FILTER_NEAREST; s.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        s.addressModeU = s.addressModeV = s.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (vkCreateSampler(m_ctx->Dev(), &s, nullptr, &m_sampler) != VK_SUCCESS) { e = "vkCreateSampler failed"; return false; }
        m_pools.resize(24);
        for (auto& p : m_pools) {
            const VkDescriptorPoolSize sizes[] = { { CIS, 9 }, { SI, 6 }, { SB, 3 } };   // + ContentDetect's cells pass
            VkDescriptorPoolCreateInfo dpi{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
            dpi.maxSets = 3; dpi.poolSizeCount = 3; dpi.pPoolSizes = sizes;
            if (vkCreateDescriptorPool(m_ctx->Dev(), &dpi, nullptr, &p.pool) != VK_SUCCESS) { e = "vkCreateDescriptorPool failed"; return false; }
        }
        return true;
    }
    // a descriptor pool whose last use the GPU has finished (ring)
    Pool* NextPool()
    {
        Pool& p = m_pools[m_nextPool];
        m_nextPool = (m_nextPool + 1) % m_pools.size();
        if (p.ticket && !m_eng.Wait(p.ticket, err)) return nullptr;
        vkResetDescriptorPool(m_ctx->Dev(), p.pool, 0);
        p.ticket = 0;
        return &p;
    }
    bool Alloc(Pool& p, const Pipe& pipe, VkDescriptorSet& set, std::string& e)
    {
        VkDescriptorSetAllocateInfo ai{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
        ai.descriptorPool = p.pool; ai.descriptorSetCount = 1; ai.pSetLayouts = &pipe.dsl;
        if (vkAllocateDescriptorSets(m_ctx->Dev(), &ai, &set) != VK_SUCCESS) { e = "vkAllocateDescriptorSets failed"; return false; }
        return true;
    }

    bool m_hostSync = pm_env("PUSHMPC_VK_SYNC") && pm_env("PUSHMPC_VK_SYNC")[0] == '1';
    std::shared_ptr<Context> m_ctx;
    Engine m_eng;
    FilmSeen m_seen; HdrShown m_hdr; Config m_cfg; pmeng_output m_out{}; uint32_t m_outFmt = 0;   // m_cfg: as the open left it; m_out: what the filter was told
    bool m_broken = false;   // it failed behind a picture that was in: no call goes on from here, each says so
    int m_w = 0, m_h = 0, m_bits = 8, m_k = 1;   // m_k: the count at the source's rate
    // Dedup / Cadence / Subtitle Hold (the VapourSynth GPU backend's scheduling)
    FilePace m_pace;
    Cadence m_cadence;
    bool m_dedup = false, m_holdOn = false;
    int64_t m_last = -1000000, m_prevDistinct = -1;
    int m_lastDistinctSlot = -1;
    std::deque<Came> m_came;   // imported, and not whole yet (Engine::Later)
    std::map<int64_t, int> m_slotOf;   // the distinct ones
    Repeats m_repeats;
    Pairs m_pairs{ m_eng, m_slotOf };
    SubtitleHoldYuv m_hold;
    std::shared_future<std::shared_ptr<const HoldFrameYuv>> m_holdChain;
    std::map<int64_t, std::shared_future<std::shared_ptr<const HoldFrameYuv>>> m_holdOf;
    uint64_t m_dups = 0, m_holds = 0, m_heldPairs = 0, m_flashes = 0, m_linear = 0;
    // transition rules (dissolves / fades blended, flashes held) on GPU thumbnails read back, a few KB per frame
    bool m_transitions = false;
    TransitionRules m_rules;
    std::array<ThumbBuf, 12> m_thumbRing;
    size_t m_nextThumb = 0;
    std::map<int64_t, Thumb> m_thumbs;
    uint64_t m_seq = 0, m_written = 0, m_generated = 0, m_cuts = 0, m_lastTicket = 0;
    Pipe m_import, m_export, m_thumbPipe, m_cellPipe;
    // ContentDetect's GPU tap (content_tap.h): the cells (+ thumbnail) of each imported frame, read back later
    std::array<CellBuf, 6> m_cellRing;
    size_t m_nextCell = 0;
    uint64_t m_cellSeq = 0;
    bool m_limited = true;
    VkSampler m_sampler = VK_NULL_HANDLE;
    std::vector<Pool> m_pools;
    size_t m_nextPool = 0;
    std::map<std::tuple<uintptr_t, uint32_t, uint32_t>, VkImageView> m_views;
};

} // namespace

Backend* OpenVulkan(const pmeng_device& dev, const pmeng_stream& st, const Options& o, pmeng_output& out, std::string& why)
{
    auto* b = new VulkanBackend(o);
    if (!b->Init(dev, st, o, out, why)) { delete b; return nullptr; }
    return b;
}

} // namespace pme
