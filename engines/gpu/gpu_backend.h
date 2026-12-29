// SPDX-License-Identifier: GPL-3.0-or-later
// pushmpc.Enhance, backend "portable" on a GPU: the GPU engine (gpu_engine.h) behind the same Pipeline (schedule.h) as
// the other backends. Per source frame: upload, the duplicate test (Dedup), then the outputs Cadence settles (with Dedup
// they come `lookahead` source frames later, see cadence.h). Real frames without upscaling are copied from the source
// frame unchanged (byte for byte); generated frames, upscaled real frames and those whose grain was taken out come from the
// GPU, each with its own ticket, and are copied out when the GPU has them (Poll), so the CPU copies one while the GPU makes
// the next. While grain is removed every step after the upload is one source frame later (Engine::Later).
//
// The cut guard (the rule and its limits: logic/picture/cut.h): a cut pair's outputs show the nearer real frame (no morph).
#pragma once
#include <algorithm>
#include <array>
#include "../../base/clock.h"   // the one monotonic clock
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>
#include "../portable/hud_planes.h"   // hudlock::FromTri (first path to hud_lock.h: it sets how the rule compiles)
#include "../../logic/picture/cut.h"
#include "../../logic/settings/core_wire.h"   // wire::MotionLevel, wire::Parse
#include "../../logic/settings/settings.h"    // pm::PortableMotion
#include "cadence.h"
#include "gpu_engine.h"
#include "gpu_pairs.h"
#include "schedule.h"
#include "subtitle_hold.h"
#include "transitions.h"

namespace pmvs::gpu {

// the user's settings in a GPU route's Config, the one mapping of every route (VapourSynth, mpv Vulkan and Vulkan-host,
// Kodi, VLC), before Engine::Configure so the seed's trial runs with them: PortableQuality's motion level; PortableMotion
// (auto = hybrid where the device has NVIDIA optical flow, the release test matrix's best; blocks / nvof / hybrid by
// hand; the word by the row's own table, any case; "" = Auto, a word it does not take = the block matcher); HudLock (-1 Auto,
// 0 off, 1 on) as hud::Mode; areas: the boxes added pictures leave alone. The stream's size, slots and upscaling stay the route's.
inline void ApplySettings(Config& c, int quality, pm::PortableMotion motion, int hudLock, const pm::areas::Wish& areas)
{
    c.quality = pm::wire::MotionLevel(quality);
    c.nvofHybrid = motion == pm::PortableMotion::Auto || motion == pm::PortableMotion::Hybrid;
    c.blockMatcherOnly = motion != pm::PortableMotion::Nvof && !c.nvofHybrid;
    c.hudLock = hudlock::FromTri(hudLock);
    c.areas = areas;
}
inline void ApplySettings(Config& c, int quality, std::string_view motion, int hudLock, const pm::areas::Wish& areas)
{
    int m = int(pm::PortableMotion::Auto);
    if (!motion.empty() && !pm::wire::Parse(pm::settings::kTable[pm::settings::kRow_portableMotion], motion, m)) m = int(pm::PortableMotion::Blocks);
    ApplySettings(c, quality, pm::PortableMotion(m), hudLock, areas);
}

// the decision for a pair of real frames (d0, d1), with the thumbnails of d0 - 1, d0, d1, d1 + 1 (any may be null):
// 0 interpolate, 1 cut by PushFPS's rule, 2 cut by the guard, 3 a flash on either side (hold; only with r.holdFlashes), 4 a dissolve or fade that
// a cut rule fired on (the plain blend instead of a jump). transitions.h says why.
inline int DecidePair(const PairStats& st, const TransitionRules& r, const Thumb* t0m, const Thumb* t0, const Thumb* t1, const Thumb* t1p)
{
    int cut = DecideCut(st);
    if (cut && ((t0m && t0 && t1 && LinearTransition(*t0m, *t0, *t1, r)) || (t0 && t1 && t1p && LinearTransition(*t0, *t1, *t1p, r)))) cut = 4;
    if (r.holdFlashes && ((t0m && t0 && t1 && Flash(*t0m, *t0, *t1, r)) || (t0 && t1 && t1p && Flash(*t0, *t1, *t1p, r)))) cut = 3;
    return cut;
}

// A trial on a configured engine (left empty afterwards), on a synthetic moving picture at the real size. It runs in the engine's own reserve (an open stream's slots stay) and with HUD Lock
// as configured, in a state of its own (the stream's stays; the seed counts HUD Lock's passes). E: Engine (gpu_test passes an Engine whose Wait fails on demand)
template <class E> struct TrialOn {
    E& e; const bool ok; std::vector<uint8_t> planes[2][3], sink[3]; YuvView v[2]; YuvOut o;
    explicit TrialOn(E& on) : e(on), ok(e.SetTrial(true)) { if (ok) Pictures(); }
    ~TrialOn() { e.SetTrial(false); }
    TrialOn(const TrialOn&) = delete;
    TrialOn& operator=(const TrialOn&) = delete;
private:
    void Pictures()
    {
        const Config& c = e.Cfg();
        const int bps = c.bits > 8 ? 2 : 1, cw = (c.width + 1) / 2, ch = (c.height + 1) / 2;
        for (int f = 0; f < 2; ++f)
            for (int i = 0; i < 3; ++i) {
                const int w = i ? cw : c.width, h = i ? ch : c.height;
                planes[f][i].assign(size_t(w) * size_t(h) * size_t(bps), 0);
                for (int y = 0; y < h; ++y)
                    for (int x = 0; x < w; ++x) {
                        const int xs = x + f * (i ? 3 : 6);
                        int v = i ? 128 : ((xs * 7 + y * 3) & 255) ^ ((xs / 16 + y / 16) & 1 ? 0x55 : 0);
                        v <<= (c.bits - 8);
                        if (bps == 1) planes[f][i][size_t(y) * size_t(w) + size_t(x)] = uint8_t(v);
                        else std::memcpy(&planes[f][i][(size_t(y) * size_t(w) + size_t(x)) * 2], &v, 2);
                    }
            }
        for (int f = 0; f < 2; ++f) {
            v[f].width = c.width; v[f].height = c.height; v[f].bits = c.bits;
            for (int i = 0; i < 3; ++i) { v[f].data[i] = planes[f][i].data(); v[f].stride[i] = ptrdiff_t(i ? cw : c.width) * bps; }
        }
        const int ow = e.OutWidth(), oh = e.OutHeight(), ocw = (ow + 1) / 2, och = (oh + 1) / 2, obps = e.OutBits() > 8 ? 2 : 1;
        // NV12 / P010 output (semiPlanarOut): U and V interleaved in plane 1, twice as wide; no plane 2
        const int cmul = c.semiPlanarOut ? 2 : 1;
        for (int i = 0; i < 3; ++i) { sink[i].resize(size_t(i ? ocw * cmul * och : ow * oh) * size_t(obps)); o.data[i] = sink[i].data(); o.stride[i] = ptrdiff_t(i ? ocw * cmul : ow) * obps; }
        if (c.semiPlanarOut) { o.data[2] = nullptr; o.stride[2] = 0; }
    }
};
// Auto's budget on the GPU: one source frame's cost (upload, the duplicate test, motion both ways) and one output's
// (generation, the wait and the copy out). The seed's method: pm::measure::WarmMedian of kSeedSamples runs.
// why: what went wrong, where it is not ok
template <class E> GpuCalibration CalibrateGpu(E& e, std::string* why = nullptr)
{
    GpuCalibration cal; TrialOn<E> on(e); const YuvView (&v)[2] = on.v; const YuvOut& o = on.o;
    if (!on.ok) { if (why) *why = "its reserve is in use"; return cal; }
    std::string err;
    std::array<double, GpuCalibration::kCosts.size()> med{};
    cal.ok = pm::measure::WarmMedian(pmvs::portable::kSeedSamples, [&](auto& s) {
        const int a = e.Upload(v[0], err);
        const int b = a >= 0 ? e.Upload(v[1], err) : -1;
        DedupStats ds; PairStats ps;
        const int p = b >= 0 && e.Duplicate(a, b, ds, err) ? e.Estimate(a, b, -1, ps, err) : -1;
        int out = -1; uint64_t ticket = 0;
        const bool ok = p >= 0 && e.Generate(p, 0.5f, 0, out, ticket, err) && e.Wait(ticket, err);
        if (ok) e.Read(out, o);
        e.ReleaseOut(out);   // every path frees the reserve (a failed Wait's output too; after Read a no-op)
        if (p >= 0) e.ReleasePair(p);
        if (a >= 0) e.ReleaseSlot(a);
        if (b >= 0) e.ReleaseSlot(b);
        const GpuCalibration c1 = e.TrialCost(err);
        s = { c1.meMs, c1.genMs };
        const bool timed = c1.meMs > 0 && c1.genMs > 0;
        if (ok && !timed && err.empty()) err = "no time was measured for its " + std::string(c1.meMs > 0 ? "picture" : c1.genMs > 0 ? "motion" : "motion and its picture");
        return ok && timed;
    }, med);
    if (cal.ok) { cal.meMs = med[0]; cal.genMs = med[1]; }
    else if (why) *why = err;
    return cal;
}

// ... and what each shown picture gets, enlarging or HDR alone, of an engine that does it: one picture of the film's at a time. cost: what the trial's work took of it
template <class V, class E, class Cost> std::optional<V> CalibrateShown(E& e, Cost cost, const char* what, std::string* why)
{
    TrialOn<E> on(e); std::string err; if (!on.ok) { if (why) *why = "its reserve is in use"; return std::nullopt; }
    std::array<double, 1> med{};
    const bool ok = pm::measure::WarmMedian(pmvs::portable::kSeedSamples, [&](auto& s) {
        const int a = e.Upload(on.v[0], err); int out = -1; uint64_t ticket = 0;
        const bool made = a >= 0 && e.Real(a, out, ticket, err) && e.Wait(ticket, err);
        if (made) e.Read(out, on.o);
        e.ReleaseOut(out); if (a >= 0) e.ReleaseSlot(a);
        s = { cost(err).ms };
        if (made && !(s[0] > 0) && err.empty()) err = std::string("no time was measured for its ") + what;
        return made && s[0] > 0;
    }, med);
    if (!ok && why) *why = err;
    return ok ? std::optional(V{ med[0] }) : std::nullopt;
}
template <class E> std::optional<EnlargeCost> CalibrateEnlarging(E& e, std::string* why = nullptr) { return CalibrateShown<EnlargeCost>(e, [&](std::string& err) { return e.EnlargeTrialCost(err); }, "enlarging", why); }
template <class E> std::optional<CurveCost> CalibrateCurve(E& e, std::string* why = nullptr) { return CalibrateShown<CurveCost>(e, [&](std::string& err) { return e.CurveTrialCost(err); }, "HDR", why); }

// what every GPU route plans with (CostsOf). No trial: what runs is measured (logic/measure/live_cost.h), and who measures beside no film calls Measure
inline pm::PortableCosts PlanCosts(const Engine& e)
{
    pm::PortableCosts c = CostsOf(e.Device(), e.Cfg()); c.grain = e.GrainTakes();   // film grain removal runs on the same card, a cost of its own
    return c;
}
inline pm::PortableAsk AskOf(const Engine& e) { return AskOf(e.Cfg(), PlanCosts(e)); }   // the film's question (Config::film), of the engine that opened for it
// the ways the routes' pictures travel, each a cost of its own (KeyOf): through host memory (software frames of every player), the player's own Vulkan
// pictures (mpv's Vulkan filter, capture), one interleaved frame buffer (Kodi)
struct Travel { bool deviceReadback = false, semiPlanar = false; void To(Config& c) const { c.deviceReadback = deviceReadback; c.semiPlanarOut = c.msbOut = semiPlanar; } };
inline constexpr Travel kTravels[] = { {}, { true, false }, { false, true } };

// a trial on a configured engine, its figure in the one store (nullopt: it failed, why). others: what other programs did meanwhile (account.h State)
inline std::optional<GpuCalibration> Measure(Engine& e, uint32_t* others = nullptr, std::string* why = nullptr)
{
    return Costs().Try(KeyOf(e.Device(), e.Cfg()), [&] { const GpuCalibration c = CalibrateGpu(e, why); return c.ok ? std::optional(c) : std::nullopt; }, others);
}

// ... and enlarging's, on one that enlarges
inline std::optional<EnlargeCost> MeasureEnlarging(Engine& e, uint32_t* others = nullptr, std::string* why = nullptr)
{
    return EnlargeCosts().Try(EnlargeKeyOf(e.Device(), e.Cfg()), [&] { return CalibrateEnlarging(e, why); }, others);
}
inline std::optional<CurveCost> MeasureCurve(Engine& e, uint32_t* others = nullptr, std::string* why = nullptr)   // ... and HDR's
{
    return CurveCosts().Try(CurveKeyOf(e.Device(), e.Cfg()), [&] { return CalibrateCurve(e, why); }, others);
}

template <class Frame> class GpuBackend : public Backend<Frame> {
public:
    // the source frame s (valid during Submit): its planes, and a reference the backend keeps until unkeep
    std::function<bool(int64_t s, YuvView& v, void*& keep)> source;
    std::function<void(void* keep)> unkeep;
    // a new output frame (the output size), with its properties from the kept source frame propSrc
    std::function<bool(YuvOut& o, Frame& f, void* propSrc)> alloc;
    std::function<void(Frame f)> release;
    std::function<void(int64_t pts, int kind, Frame f)> tag;   // kind 0 real, 1 generated, 2 held real (a still picture)

    Engine engine;
    Cadence cadence;
    const Grid* grid = nullptr;   // the pipeline's numbers (Pipeline::GridOf())
    bool dedup = true, subtitleHold = true;
    struct Stats { uint64_t pushed = 0, duplicates = 0, pairs = 0, cuts = 0, guardCuts = 0, generated = 0, holds = 0, heldPairs = 0, heldPixels = 0, flashes = 0, linearBlends = 0; double meMs = 0, waitMs = 0; };
    TransitionRules transitions;
    bool transitionRules = true;   // dissolves and fades blended instead of held, flashes held (transitions.h)
    Stats stats;

    // the lookahead the Pipeline must request (schedule.h SetLookahead)
    int Lookahead() const { return cadence.Lookahead() + engine.Later(); }
    // the stream ends before frame e (an unknown-length source, eof_guard.h): what waits is settled as at a known end
    bool End(int64_t e, std::string& err)
    {
        cadence.SetEnd(e);
        return m_last < e - 1 || Go(err);   // the rest settles as it is pushed
    }

    bool CanSubmit() override { return true; }
    bool Submit(int64_t s, int64_t pts, bool discontinuity, std::string& err) override
    {
        YuvView v; void* keep = nullptr;
        if (!source || !source(s, v, keep)) { err = "GPU engine: source frame " + std::to_string(s) + " is not available"; return false; }
        v.at = pts;
        const bool contiguous = !discontinuity && m_last == s - 1;
        if (!contiguous) { if (!Drop(err)) { Unkeep(keep); return false; } }
        m_last = s;
        m_kept[s] = { keep, v };
        if (transitionRules) m_thumbs[s] = Thumb::Of(v);
        const int slot = engine.Upload(v, err);
        if (slot < 0) return false;
        m_came.push_back({ s, slot });
        return Go(err);
    }
    bool Poll(uint32_t timeoutMs, std::vector<Out<Frame>>& out, std::string& err) override
    {
        if (!Collect(false, err)) return false;
        if (m_ready.empty() && !m_pending.empty() && timeoutMs > 0 && !Complete(m_pending.front(), err)) return false;
        for (auto& q : m_ready) out.push_back(q);
        m_ready.clear();
        return true;
    }
    bool Flush(std::string& err) override
    {
        for (auto& q : m_ready) Release(q.frame);
        m_ready.clear();
        return Drop(err);
    }
    void Release(Frame f) override { if (release) release(f); }
    ~GpuBackend() override { std::string e; Drop(e); }

private:
    struct Kept { void* keep = nullptr; YuvView v; };
    struct Pending { uint64_t ticket = 0; int out = -1; Out<Frame> o; };
    struct Came { int64_t s; int slot; };

    // the pictures that are whole now, one by one (at the end all), and the outputs they settle
    bool Go(std::string& err)
    {
        for (const size_t wait = cadence.Ends(m_last) ? 0 : size_t(engine.Later()); m_came.size() > wait;) { const Came c = m_came.front(); m_came.pop_front(); if (!Take(c, err)) return false; }
        std::vector<Settled> settled;
        cadence.Settle(settled);
        for (const Settled& st : settled) if (!Emit(st, err)) return false;
        if (!settled.empty()) m_repeats.Drop(settled.back().src, [&](int slot) { engine.ReleaseSlot(slot); });   // a later output shows none before the last position
        Prune();
        return Collect(false, err);
    }
    bool Take(const Came& c, std::string& err)
    {
        const auto [s, slot] = c;
        bool dup = false;
        if (dedup && m_lastDistinctSlot >= 0) {
            DedupStats ds;
            if (!engine.Duplicate(m_lastDistinctSlot, slot, ds, err)) return false;
            dup = ds.duplicate;
        }
        const int k = s > 0 ? grid->K(s - 1) : 0;   // the count of the pair ending here
        stats.pushed++;
        if (dup) { if (engine.Cleaned(slot)) m_repeats.Keep(s, slot); else engine.ReleaseSlot(slot); stats.duplicates++; }
        else {
            m_slotOf[s] = slot;
            m_lastDistinctSlot = slot;
            if (!m_pairs.Came(m_prevDistinct, s, k, err)) return false;
            m_prevDistinct = s;
            if (subtitleHold) {
                // the rule runs over the distinct frames in order, on a worker (the frame stays kept until it is used)
                std::shared_future<std::shared_ptr<const HoldFrameYuv>> prev = m_holdChain;
                SubtitleHoldYuv* h = &m_hold;
                m_holdChain = std::async(std::launch::async, [prev, h, v = m_kept[s].v]() { if (prev.valid()) prev.wait(); return h->Frame(v); }).share();
                m_holdOf[s] = m_holdChain;
            }
        }
        cadence.Push(s, dup, k);
        return true;
    }

    void Unkeep(void* k) { if (k && unkeep) unkeep(k); }
    // a seek or gap: every queued output is finished and dropped, every picture forgotten
    bool Drop(std::string& err)
    {
        bool ok = true;
        for (auto& p : m_pending) {
            if (p.out >= 0) { if (!engine.Wait(p.ticket, err)) ok = false; engine.ReleaseOut(p.out); m_outPlanes.erase(p.o.frame); }
            Release(p.o.frame);
        }
        m_pending.clear();
        if (m_holdChain.valid()) m_holdChain.wait();
        m_holdChain = {};
        m_holdOf.clear();
        m_hold.Reset();
        for (auto& [s, k] : m_kept) Unkeep(k.keep);
        m_kept.clear();
        m_thumbs.clear();
        m_pairs.Drop();
        for (auto& [s, slot] : m_slotOf) engine.ReleaseSlot(slot);
        m_slotOf.clear();
        m_repeats.Drop(INT64_MAX, [&](int slot) { engine.ReleaseSlot(slot); });
        for (const Came& c : m_came) engine.ReleaseSlot(c.slot);
        m_came.clear();
        engine.Restart();
        m_lastDistinctSlot = -1;
        m_prevDistinct = -1;
        cadence.Reset();
        m_last = -1000000;
        return ok;
    }
    int64_t PtsOf(const Settled& st) const { return st.j ? grid->Pts(st.src - 1, st.j) : grid->Pts(st.src); }
    const Kept* KeptAt(int64_t s) const
    {
        auto it = m_kept.find(s);
        if (it != m_kept.end()) return &it->second;
        auto lo = m_kept.upper_bound(s);   // the nearest kept frame (it only happens for a frame dropped as too old)
        if (lo != m_kept.begin()) return &std::prev(lo)->second;
        return m_kept.empty() ? nullptr : &m_kept.begin()->second;
    }
    // the GPU picture of source frame s: its own, or the distinct frame it repeats
    int SlotAt(int64_t s) const
    {
        auto it = m_slotOf.upper_bound(s);
        if (it == m_slotOf.begin()) return m_slotOf.empty() ? -1 : m_slotOf.begin()->second;
        return std::prev(it)->second;
    }
    bool CopyReal(int64_t src, Frame& f, const Kept& k, std::string& err)
    {
        YuvOut o;
        if (!alloc(o, f, k.keep)) { err = "GPU engine: could not allocate an output frame"; return false; }
        const int bps = k.v.bits > 8 ? 2 : 1;
        for (int p = 0; p < 3; ++p) {
            const int w = p ? (k.v.width + 1) / 2 : k.v.width, h = p ? (k.v.height + 1) / 2 : k.v.height;
            for (int y = 0; y < h; ++y) std::memcpy(o.data[p] + ptrdiff_t(y) * o.stride[p], k.v.data[p] + ptrdiff_t(y) * k.v.stride[p], size_t(w) * size_t(bps));
        }
        (void)src;
        return true;
    }
    bool PairFor(int64_t d0, int64_t d1, PairInfo& out, std::string& err)
    {
        return m_pairs.For(d0, d1, out, err, [&](const PairStats& st, PairInfo& pi) {
            pi.cut = transitionRules ? DecidePair(st, transitions, ThumbAt(d0 - 1), ThumbAt(d0), ThumbAt(d1), ThumbAt(d1 + 1)) : DecideCut(st);
            if (pi.cut == 4) stats.linearBlends++;
            if (pi.cut == 3) stats.flashes++;
            stats.pairs++; stats.meMs += st.ms;
            if (pi.cut == 1 || pi.cut == 2) { stats.cuts++; if (pi.cut == 2) stats.guardCuts++; }
            if (!subtitleHold || pi.cut) return true;
            const auto ha = m_holdOf.find(d0), hb = m_holdOf.find(d1);
            if (ha == m_holdOf.end() || hb == m_holdOf.end()) return true;
            const auto fa = ha->second.get(), fb = hb->second.get();
            if (!fa || !fb) return true;
            const auto hp = SubtitleHoldYuv::Pair(*fa, *fb, engine.Cfg().bits);
            if (!engine.SetHold(pi.id, hp.get(), err)) return false;
            if (hp && hp->held > 0) { stats.heldPairs++; stats.heldPixels += uint64_t(hp->held); }
            return true;
        });
    }
    bool NeedOut(std::string& err)
    {
        while (engine.FreeOuts() == 0 && !m_pending.empty()) if (!Complete(m_pending.front(), err)) return false;
        return true;
    }
    bool Emit(const Settled& st, std::string& err)
    {
        const int64_t pts = PtsOf(st);
        const Shot& sh = st.shot;
        Frame f{};
        if (sh.kind != Shot::Generated) {
            const Kept* k = KeptAt(sh.src);
            if (!k) { err = "GPU engine: source frame " + std::to_string(sh.src) + " is gone"; return false; }
            const int kind = sh.kind == Shot::Real ? 0 : 2;
            if (sh.kind == Shot::Hold) stats.holds++;
            int slot = m_repeats.At(sh.src);
            if (const auto it = m_slotOf.find(sh.src); slot < 0 && it != m_slotOf.end()) slot = it->second;
            if (!engine.Changes(slot)) {   // as it came
                if (!CopyReal(sh.src, f, *k, err)) return false;
                if (tag) tag(pts, kind, f);
                // queued behind the GPU outputs before it: the Pipeline must see the outputs in order (a real frame
                // ahead of the generated ones before it would end its wait for them)
                Pending p; p.o = { pts, false, f };
                m_pending.push_back(p);
                return true;
            }
            if (slot < 0) slot = SlotAt(sh.src);
            if (slot < 0 || !NeedOut(err)) { if (err.empty()) err = "GPU engine: no picture for frame " + std::to_string(sh.src); return false; }
            YuvOut o;
            if (!alloc(o, f, k->keep)) { err = "GPU engine: could not allocate an output frame"; return false; }
            Pending p; p.o = { pts, false, f };
            if (!engine.Real(slot, p.out, p.ticket, err)) { Release(f); return false; }
            m_outPlanes[f] = o;
            if (tag) tag(pts, kind, f);
            m_pending.push_back(p);
            return true;
        }
        PairInfo pi;
        if (!PairFor(sh.d0, sh.d1, pi, err)) return false;
        const Kept* k = KeptAt(sh.t < 0.5f ? sh.d0 : sh.d1);
        if (!k || !NeedOut(err)) { if (err.empty()) err = "GPU engine: the pair's frames are gone"; return false; }
        YuvOut o;
        if (!alloc(o, f, k->keep)) { err = "GPU engine: could not allocate an output frame"; return false; }
        Pending p; p.o = { pts, st.j != 0, f };   // a source position's own output counts as its real frame for the Pipeline
        // cut: 1 PushFPS's rule, 2 the guard, 3 a flash: the nearer real frame; 4 a dissolve or fade: the plain blend
        const int mode = pi.cut == 4 ? 3 : pi.cut ? (sh.t < 0.5f ? 1 : 2) : 0;
        if (!engine.Generate(pi.id, sh.t, mode, p.out, p.ticket, err)) { Release(f); return false; }
        m_outPlanes[f] = o;
        stats.generated++;
        if (tag) tag(pts, pi.cut && pi.cut != 4 ? 2 : 1, f);
        m_pending.push_back(p);
        return true;
    }
    bool Complete(Pending& p, std::string& err)
    {
        if (p.out >= 0) {   // a GPU output (a copied real frame has out -1 and is complete)
            if (!engine.Wait(p.ticket, err)) return false;
            auto it = m_outPlanes.find(p.o.frame);
            if (it != m_outPlanes.end()) { engine.Read(p.out, it->second); m_outPlanes.erase(it); }
            else engine.ReleaseOut(p.out);
        }
        m_ready.push_back(p.o);
        m_pending.pop_front();
        return true;
    }
    // the finished outputs, in order (all = wait for every one)
    bool Collect(bool all, std::string& err)
    {
        while (!m_pending.empty() && (all || m_pending.front().out < 0 || engine.Done(m_pending.front().ticket)))
            if (!Complete(m_pending.front(), err)) return false;
        return true;
    }
    // forget what no later output can need: pairs before the first referenced distinct frame (but the last pair: the
    // next one's temporal predictor), their pictures, and kept source frames older than lookahead + 2
    void Prune()
    {
        const auto& dist = cadence.Distinct();
        const int64_t front = dist.empty() ? m_last : dist.front();
        m_pairs.Prune(front);
        for (auto it = m_slotOf.begin(); it != m_slotOf.end();) {
            if (it->first < front && !m_pairs.Uses(it->first) && it->second != m_lastDistinctSlot) { engine.ReleaseSlot(it->second); it = m_slotOf.erase(it); }
            else ++it;
        }
        const int64_t keepFrom = m_last - (Lookahead() + 2);
        for (auto it = m_kept.begin(); it != m_kept.end();) {
            if (it->first < keepFrom) {
                // a frame still feeding Subtitle Hold's worker stays until that is done
                auto h = m_holdOf.find(it->first);
                if (h != m_holdOf.end()) { h->second.wait(); m_holdOf.erase(h); }
                m_thumbs.erase(it->first);
                Unkeep(it->second.keep); it = m_kept.erase(it);
            } else ++it;
        }
        stats.waitMs = engine.Times().waitMs;
    }

    int64_t m_last = -1000000;
    int m_lastDistinctSlot = -1;
    int64_t m_prevDistinct = -1;
    std::map<int64_t, Kept> m_kept;
    std::map<int64_t, Thumb> m_thumbs;
    const Thumb* ThumbAt(int64_t s) const { auto it = m_thumbs.find(s); return it == m_thumbs.end() ? nullptr : &it->second; }
    std::deque<Came> m_came;           // uploaded, and not whole yet (Engine::Later)
    std::map<int64_t, int> m_slotOf;   // the distinct ones
    Repeats m_repeats;
    Pairs m_pairs{ engine, m_slotOf };
    SubtitleHoldYuv m_hold;
    std::shared_future<std::shared_ptr<const HoldFrameYuv>> m_holdChain;
    std::map<int64_t, std::shared_future<std::shared_ptr<const HoldFrameYuv>>> m_holdOf;
    std::deque<Pending> m_pending;
    std::vector<Out<Frame>> m_ready;
    std::map<Frame, YuvOut> m_outPlanes;
};

} // namespace pmvs::gpu
