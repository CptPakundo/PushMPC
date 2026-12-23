// SPDX-License-Identifier: GPL-3.0-or-later
// VulkanHostBackend: the portable GPU engine (engines/gpu) on its OWN Vulkan device, for software frames.
// For players whose frames reach the filter in host memory (Plex for Mac renders through Qt / OpenGL, so mpv has no
// Vulkan device to share): upload, motion both ways and PushMPC's cut guard on the GPU, the k - 1 generated frames read
// back; real frames are the source frame itself (copied byte for byte). On macOS the device is MoltenVK (bundled next to
// the module, see vk_context.cpp LoadVulkan). Auto picks it on macOS after the apple engine, before the CPU engine.
// Dedup (as the zero-copy backend and the VapourSynth GPU route, cadence.h): a frame that repeats the last distinct
// picture (animation drawn on twos, threes, fours) gets no pair of its own; the outputs between two distinct pictures
// are spread over the whole held span (lookahead 3 source frames), so a drawing held for several frames moves smoothly
// instead of moving in one step and stopping. Dedup=0 (setting) or dedup=no (option) turns it off.
#include <algorithm>
#include <map>
#include <memory>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <vector>
#include "backend.h"
#include "engine.h"
#include "file_pace.h"
#include "gpu_backend.h"
#include "gpu_engine.h"
#include "platform.h"
#include "vk_context.h"
#include "yuv_io.h"

namespace pme {
namespace {

using namespace pmvs;
using namespace pmvs::gpu;

// the outputs queued; pre: the picture made ahead
struct VkItem { pmeng_out_info info; Shot shot; std::shared_ptr<yuv::Planes> pre; };

class VulkanHostBackend : public QueuedBackend<VkItem> {
public:
    int Route() const override { return pm::kRouteMpvVulkan; }
    Watched Film() override { return m_pace.Film(); }
    bool TakesGrainOut() const override { return true; }
    explicit VulkanHostBackend(const Options& o) : QueuedBackend("Vulkan engine"), m_pace(o) {}
    ~VulkanHostBackend() override { ReleaseAll(); }

    bool Init(const pmeng_stream& st, const Options& o, pmeng_output& out, std::string& why)
    {
        m_fmt = st.fmt;
        if (!yuv::Supported(m_fmt)) {
            why = "the Vulkan engine takes YUV 4:2:0 8 / 10 bit (planar, NV12, P010)";
            return false;
        }
        m_w = int(st.width); m_h = int(st.height); m_bits = yuv::Ten(m_fmt) ? 10 : 8;
        PortableSettings s = PortableSettingsWith([&](const char* n) { return Opt(o, n); });
        Config c; c.width = m_w; c.height = m_h; c.bits = m_bits;
        ApplySettings(c, s.quality, s.motion, s.hudLock, s.areas);   // quality, motion, HUD Lock (options over the settings), as every GPU route
        c.hudFullRange = st.range == 2;
        c.grain = { s.grainRemoval, s.grainStrength, Log, Log, {} };
        DeviceRequest req; req.device = Opt(o, "vulkan_device", "auto"); req.allowCpu = Opt(o, "vulkan_allow_cpu") == "1";
        if (!m_eng.Configure(c, req, why)) { why = "Vulkan engine: " + why; return false; }
        const double srcFps = st.fps_num > 0 && st.fps_den > 0 ? double(st.fps_num) / st.fps_den : 0;
        const double displayHz = OptNumber(o, "display_fps");
        m_k = m_pace.Open(DecideFacts(s, o, srcFps, displayHz, m_h, Route(), [&] { return PlanCosts(m_eng); }));
        m_dedup = m_k > 1 && s.dedup != 0;
        m_cadence.Configure(m_k, m_dedup ? kDedupLookahead : 0, 0);
        m_gen.Resize(m_w, m_h, m_bits);
        out.mem = PMENG_MEM_CPU; out.fmt = m_fmt; out.width = st.width; out.height = st.height;
        out.multiplier = uint32_t(m_k);
        out.range = st.range; out.matrix = st.matrix; out.primaries = st.primaries; out.transfer = st.transfer;
        out.keep_dynamic_hdr = 1;
        std::snprintf(out.engine, sizeof(out.engine), "portable-vulkan");
        std::snprintf(out.description, sizeof(out.description), "PushFPS portable engine on %s (own device, frames in host memory), %dx%d %d-bit; %s; Dedup %s",
                      m_eng.Device().Describe().c_str(), m_w, m_h, m_bits, m_pace.plan.why.c_str(), m_dedup ? "on" : "off");
        std::snprintf(out.description + std::strlen(out.description), sizeof(out.description) - std::strlen(out.description), "; %s; %s", m_eng.HudLine().c_str(), m_eng.GrainLine().c_str());
        Log("vulkan-host: " + m_eng.HudLine()); Log("vulkan-host: " + m_eng.GrainLine());
        return true;
    }

    // the first GPU steps of a stream in the engine log (PUSHMPC_ENGINE_LOG; one line each, written as it happens): a
    // device that stalls or aborts (MoltenVK on the macOS runners' paravirtual GPU) shows the step it stopped in
    void Trace(const char* step, int64_t f)
    {
        if (m_traced >= 48) return;
        ++m_traced;
        Log(std::string("vulkan-host: ") + step + " (frame " + std::to_string(f) + ")");
    }

    int Submit(const pmeng_image& src, int64_t ptsUs, uint32_t flags) override
    {
        if (!m_q.empty()) return PMENG_BUSY;
        if (!Fits(src, "input")) return PMENG_ERROR;
        const int64_t s = int64_t(m_seq++);
        const bool contiguous = !(flags & PMENG_SUBMIT_DISCONTINUITY) && m_last == s - 1;
        if (!contiguous) {
            if (!FlushLookahead()) return PMENG_ERROR;
            ReleaseAll();
            m_cadence.Again();   // Finish set the stream's end
        }
        m_last = s;
        const auto [k, moved] = m_pace.Pair(ptsUs * 10, (flags & PMENG_SUBMIT_DISCONTINUITY) != 0);   // the count of the pair ending here
        if (moved) Log("vulkan-host: " + m_pace.plan.why);
        yuv::Planes& pl = m_src[s];
        pl.Resize(m_w, m_h, m_bits);
        yuv::ToPlanar(src, m_fmt, pl);
        YuvView v; v.width = m_w; v.height = m_h; v.bits = m_bits;
        yuv::PointAt(pl, v);
        Trace("upload", s);
        const int slot = m_eng.Upload(v, err);
        if (slot < 0) return PMENG_ERROR;
        Trace("uploaded", s);
        m_came.push_back({ s, slot, k });
        return Go(false) ? PMENG_OK : PMENG_ERROR;
    }
    int Finish() override
    {
        if (!Go(true)) return PMENG_ERROR;
        m_cadence.Finish();
        Settle();
        return PMENG_OK;
    }
    int Write(const pmeng_image& dst) override
    {
        VkItem it;
        if (!Take(dst, it)) return PMENG_ERROR;
        const yuv::Planes* pic = it.pre.get();   // made ahead (a discontinuity, Submit)
        if (!pic && Produce(it.shot, pic) != PMENG_OK) return PMENG_ERROR;
        yuv::FromPlanar(*pic, m_fmt, dst);
        ++m_written;
        return PMENG_OK;
    }
    int Flush() override { m_q.clear(); ReleaseAll(); return PMENG_OK; }
    std::string Stats() override
    {
        char b[384];
        const auto& t = m_eng.Times();
        std::snprintf(b, sizeof(b), "portable-vulkan (%s): %llu sources (%llu repeats, Dedup), %llu outputs (%llu generated), %llu scene cuts, grain taken out of %llu; upload %.2f ms, motion %.2f ms a pair",
                      m_eng.Device().name.c_str(), (unsigned long long)m_seq, (unsigned long long)m_dups, (unsigned long long)m_written, (unsigned long long)m_generated,
                      (unsigned long long)m_cuts, (unsigned long long)t.cleaned, t.uploads ? t.uploadMs / double(t.uploads) : 0.0, t.pairs ? t.meMs / double(t.pairs) : 0.0);
        return b;
    }

private:
    static constexpr int kDedupLookahead = 3;   // twos, threes and fours (HeldFrames.h kLookahead)
    struct PairInfo { int id = -1; bool cut = false; };
    struct Came { int64_t s; int slot, k; };
    // the pictures that are whole now (all: nothing follows them), and the outputs they settle
    bool Go(bool all)
    {
        while (m_came.size() > (all ? 0 : size_t(m_eng.Later()))) { const Came c = m_came.front(); m_came.pop_front(); if (!TakeIn(c)) return false; }
        Settle();
        Prune();
        return true;
    }
    bool TakeIn(const Came& c)
    {
        const auto [s, slot, k] = c;
        bool dup = false;
        if (m_dedup && m_lastDistinctSlot >= 0) {
            DedupStats ds;
            if (!m_eng.Duplicate(m_lastDistinctSlot, slot, ds, err)) { m_eng.ReleaseSlot(slot); return false; }
            dup = ds.duplicate;
            Trace("duplicate test done", s);
        }
        if (dup) { if (m_eng.Cleaned(slot)) m_repeats.Keep(s, slot); else m_eng.ReleaseSlot(slot); ++m_dups; }
        else {
            m_slotOf[s] = slot;
            m_lastDistinctSlot = slot;
            if (m_prevDistinct >= 0 && (m_dedup || k > 1) && !StartPair(m_prevDistinct, s)) return false;   // no motion where nothing is made between two pictures
            m_prevDistinct = s;
        }
        m_cadence.Push(s, dup, k);
        Trace("submitted", s);
        return true;
    }
    // the picture m_src holds, or the engine's where its grain was taken out
    bool Shown(int64_t f, const yuv::Planes*& pic)
    {
        int slot = m_repeats.At(f);
        if (const auto it = m_slotOf.find(f); slot < 0 && it != m_slotOf.end()) slot = it->second;
        if (!m_eng.Cleaned(slot)) return true;
        int o = -1; uint64_t tk = 0;
        if (!m_eng.Real(slot, o, tk, err) || !m_eng.Wait(tk, err)) return false;
        YuvOut yo;
        yuv::PointAt(m_gen, yo);
        m_eng.Read(o, yo);
        pic = &m_gen;
        return true;
    }
    // The picture of one output in the engine's planar layout: pic points at a source picture (m_src) or at m_gen
    // (generated); valid until the next call
    int Produce(const Shot& sh, const yuv::Planes*& pic)
    {
        auto real = [&](int64_t f) -> int {
            auto p = m_src.find(f);
            if (p == m_src.end()) { err = "Vulkan engine: no picture for frame " + std::to_string(f); return PMENG_ERROR; }
            pic = &p->second;
            return Shown(f, pic) ? PMENG_OK : PMENG_ERROR;
        };
        if (sh.kind != Shot::Generated) return real(sh.src);
        auto pi = m_pairs.find({ sh.d0, sh.d1 });
        if (pi == m_pairs.end()) { err = "Vulkan engine: the pair is gone"; return PMENG_ERROR; }
        if (pi->second.cut) return real(sh.t < 0.5f ? sh.d0 : sh.d1);   // never morph a cut
        int o = -1; uint64_t tk = 0;
        Trace("generate", sh.d1);
        if (!m_eng.Generate(pi->second.id, sh.t, 0, o, tk, err) || !m_eng.Wait(tk, err)) return PMENG_ERROR;
        Trace("generated", sh.d1);
        YuvOut yo;
        yuv::PointAt(m_gen, yo);
        m_eng.Read(o, yo);
        pic = &m_gen;
        ++m_generated;
        return PMENG_OK;
    }
    // A discontinuity (a gap or a seek): the outputs Dedup's lookahead still held back for the frames before it are made
    // now, as they stand (no next frame to wait for), so none is lost; then the state starts over
    bool FlushLookahead()
    {
        if (!Go(true)) return false;
        m_cadence.Finish();
        Settle();
        for (VkItem& it : m_q) {
            const yuv::Planes* pic = nullptr;
            if (Produce(it.shot, pic) != PMENG_OK) return false;
            it.pre = std::make_shared<yuv::Planes>(*pic);
        }
        return true;
    }
    void ReleaseAll()
    {
        for (auto& [key, p] : m_pairs) m_eng.ReleasePair(p.id);
        m_pairs.clear();
        for (auto& [f, slot] : m_slotOf) m_eng.ReleaseSlot(slot);
        m_slotOf.clear();
        m_repeats.Drop(INT64_MAX, [&](int slot) { m_eng.ReleaseSlot(slot); });
        for (const Came& c : m_came) m_eng.ReleaseSlot(c.slot);
        m_came.clear();
        m_eng.Restart();
        m_src.clear();
        m_lastDistinctSlot = -1; m_prevDistinct = -1; m_lastPair = -1; m_last = -1000000;
        m_cadence.Reset();
    }
    bool StartPair(int64_t d0, int64_t d1)
    {
        auto a = m_slotOf.find(d0), b = m_slotOf.find(d1);
        if (a == m_slotOf.end() || b == m_slotOf.end()) { err = "Vulkan engine: a picture of the pair is gone"; return false; }
        PairStats ps;
        Trace("estimate", d1);
        const int id = m_eng.Estimate(a->second, b->second, m_lastPair, ps, err);
        if (id < 0) return false;
        Trace("estimated", d1);
        PairInfo pi; pi.id = id; pi.cut = DecideCut(ps) != 0;
        if (pi.cut) ++m_cuts;
        m_pairs[{ d0, d1 }] = pi;
        m_lastPair = id;
        return true;
    }
    // the outputs Cadence settles now, tagged as the zero-copy backend's
    void Settle()
    {
        std::vector<Settled> settled;
        m_cadence.Settle(settled);
        for (const Settled& st : settled) {
            pmeng_out_info info = OutOf(uint64_t(st.src), uint32_t(st.j), st.k, st.shot.kind == Shot::Real ? 0u : 1u);
            if (st.shot.kind == Shot::Hold) ++m_holds;
            m_q.push_back({ info, st.shot });
            m_settled = st.src;
        }
    }
    // forget what no later output can need
    void Prune()
    {
        const auto& dist = m_cadence.Distinct();
        const int64_t front = dist.empty() ? m_last : dist.front();
        int64_t oldestQueued = m_last;
        for (const VkItem& it : m_q) oldestQueued = std::min(oldestQueued, it.shot.kind == Shot::Generated ? it.shot.d0 : it.shot.src);
        const int64_t keep = std::min(front, oldestQueued);
        m_repeats.Drop(std::min(m_settled, oldestQueued), [&](int slot) { m_eng.ReleaseSlot(slot); });   // a later output shows none before the last position
        for (auto it = m_pairs.begin(); it != m_pairs.end();) {
            if (it->first.first < keep && it->second.id != m_lastPair) { m_eng.ReleasePair(it->second.id); it = m_pairs.erase(it); }
            else ++it;
        }
        for (auto it = m_slotOf.begin(); it != m_slotOf.end();) {
            bool used = false;
            for (auto& [key, p] : m_pairs) used = used || key.first == it->first || key.second == it->first;
            if (it->first < keep && !used && it->second != m_lastDistinctSlot) { m_eng.ReleaseSlot(it->second); it = m_slotOf.erase(it); }
            else ++it;
        }
        for (auto it = m_src.begin(); it != m_src.end();) { if (it->first < keep) it = m_src.erase(it); else ++it; }
    }

    Engine m_eng;
    FilePace m_pace;
    Cadence m_cadence;
    bool m_dedup = false;
    int m_w = 0, m_h = 0, m_bits = 8, m_k = 1;   // m_k: the count at the source's rate
    int m_lastDistinctSlot = -1, m_lastPair = -1;
    int m_traced = 0;
    int64_t m_prevDistinct = -1, m_last = -1000000;
    uint64_t m_seq = 0, m_written = 0, m_generated = 0, m_cuts = 0, m_dups = 0, m_holds = 0;
    std::map<int64_t, yuv::Planes> m_src;                    // source pictures still shown (real frames, holds, cut frames)
    std::deque<Came> m_came;                                 // uploaded, and not whole yet (Engine::Later)
    std::map<int64_t, int> m_slotOf;                         // distinct frame -> engine slot
    Repeats m_repeats;
    int64_t m_settled = 0;                                   // the last position whose outputs are queued or out
    std::map<std::pair<int64_t, int64_t>, PairInfo> m_pairs; // (d0, d1) -> motion pair
    yuv::Planes m_gen;
};

} // namespace

Backend* OpenVulkanHost(const pmeng_stream& st, const Options& o, pmeng_output& out, std::string& why)
{
    auto* b = new VulkanHostBackend(o);
    if (!b->Init(st, o, out, why)) { delete b; return nullptr; }
    return b;
}

} // namespace pme
