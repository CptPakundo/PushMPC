// CpuBackend: PushFPS's portable engine (engines/portable) behind pmeng. Planar YUV 4:2:0 goes in as it is;
// NV12 / P010 (the formats hardware frames download to) are de-interleaved into scratch planes, and the output is
// written back in the caller's format. The multiplier is every portable route's rule (portable_k.h DecidePortable: the
// display's multiple within the CPU budget this machine measures); smoother=N fixes it.
// Dedup (as the GPU routes, engines/gpu/cadence.h, with the same rules): a frame that repeats the last distinct
// picture (PushFPS's duplicate test: no 4x4 block of the quarter-size luma changed by 3 codes, mean under 0.8) is not
// given to the engine; when the next distinct frame comes (within the lookahead of 3: twos, threes, fours), the outputs
// of the whole held span are made from that one pair at their own phases, so a held drawing moves smoothly over its
// span. A longer run is a still: shown as it is, only its last interval moves. Dedup=0 / dedup=no turns it off.
// HUD Lock (hud_lock=auto|on|off, the setting HudLock; default Auto): inside the portable engine (portable_engine.h).
// Film grain removal: in front of it (grain_backend.h), on the processor too. Colour vision assist: behind it (seen_backend.h). Their time is counted here.
#include "hud_planes.h"   // first path to the rule: it sets how the rule compiles
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <vector>
#include "backend.h"
#include "pushmpc/pushcore_abi.h"
static_assert(pmvs::kPortableMaxK == int(PUSHCORE_MAX_MULTIPLIER), "the portable ceiling follows PUSHCORE_MAX_MULTIPLIER");
#include "engine.h"
#include "file_pace.h"
#include "held_dedup.h"   // PushFPS's duplicate test
#include "portable_engine.h"
#include "seen_backend.h"     // AroundOf
#include "yuv_io.h"

namespace pme {
namespace {

using namespace pmvs;

// the outputs queued: t < 0 is the current real picture, else the pair at t
struct CpuItem { pmeng_out_info info; float t; };

class CpuBackend : public QueuedBackend<CpuItem> {
public:
    explicit CpuBackend(const Options& o) : QueuedBackend("CPU engine"), m_pace(o) {}
    int Route() const override { return pm::kRouteMpvCpu; }
    std::optional<pm::grain::ShownAs> InFront() const override { return pm::grain::ShownAs::Films(); }
    Watched Film() override { return m_pace.Film(); }
    bool Init(const pmeng_stream& st, const Options& o, pmeng_output& out, std::string& why)
    {
        m_fmt = st.fmt;
        if (!yuv::Supported(m_fmt)) {
            why = "the CPU engine takes YUV 4:2:0 8 / 10 bit (planar, NV12, P010)";
            return false;
        }
        m_w = int(st.width); m_h = int(st.height);
        m_bits = yuv::Ten(m_fmt) ? 10 : 8;
        PortableSettings s = SettingsOf(o);
        s.quality = pm::wire::CpuLevel(s.quality);
        const double srcFps = st.fps_num > 0 && st.fps_den > 0 ? double(st.fps_num) / st.fps_den : 0;
        const double displayHz = OptNumber(o, "display_fps");

        const gpu::Around around = AroundOf(s, o, st, srcFps);
        const int k = m_pace.Open(DecideFacts(s, o, srcFps, displayHz, m_h, Route(), portable::PlanCosts(m_w, m_h, m_bits, s.threads, s.quality, s.hudLock != 0, around.grain, around.seen.takes)));
        m_dedup = k > 1 && s.dedup != 0;
        portable::Config c; c.width = m_w; c.height = m_h; c.bits = m_bits; c.threads = s.threads; c.quality = s.quality;
        c.hudLock = hudlock::FromTri(s.hudLock);
        c.areas = s.areas;
        c.fullRange = st.range == 2;   // AVCOL_RANGE_JPEG
        if (!m_eng.Configure(c, why)) return false;
        Log(hudlock::Line(c.hudLock, c.areas));
        if (yuv::Semi(m_fmt)) { m_in.Resize(m_w, m_h, m_bits); m_out.Resize(m_w, m_h, m_bits); }
        out.mem = PMENG_MEM_CPU;
        out.fmt = m_fmt;
        out.width = st.width; out.height = st.height;
        out.multiplier = uint32_t(k);
        out.range = st.range; out.matrix = st.matrix; out.primaries = st.primaries; out.transfer = st.transfer;
        out.keep_dynamic_hdr = 1;
        std::snprintf(out.engine, sizeof(out.engine), "portable-cpu");
        std::snprintf(out.description, sizeof(out.description), "PushFPS portable engine (CPU, %d threads, quality %s), %dx%d %d-bit, HUD Lock %s; %s",
                      m_eng.Threads(), s.quality ? "balanced" : "fast", m_w, m_h, m_bits, hudlock::ModeName(c.hudLock), m_pace.plan.why.c_str());
        return true;
    }

    int Submit(const pmeng_image& src, int64_t ptsUs, uint32_t flags) override
    {
        if (!m_q.empty()) return PMENG_BUSY;
        if (!Fits(src, "input")) return PMENG_ERROR;
        portable::YuvView v;
        v.width = m_w; v.height = m_h; v.bits = m_bits;
        if (yuv::Semi(m_fmt)) { yuv::ToPlanar(src, m_fmt, m_in); yuv::PointAt(m_in, v); } else yuv::PointAt(src, v);
        const bool contiguous = !(flags & PMENG_SUBMIT_DISCONTINUITY) && m_seq > 0;
        if (!contiguous) { m_eng.Forget(); m_pending.clear(); m_still = false; m_haveDistinct = false; }
        const uint64_t s = m_seq++;
        const auto [k, moved] = m_pace.Pair(ptsUs * 10, (flags & PMENG_SUBMIT_DISCONTINUITY) != 0);   // the count of the pair ending here
        if (moved) Log("portable-cpu: " + m_pace.plan.why);
        // Dedup: the quarter-size luma against the last distinct frame's
        bool dup = false;
        if (m_dedup) {
            held::QuarterLuma(v.data[0], v.stride[0], m_w, m_h, m_bits > 8 ? 2 : 1, m_bits - 8, m_cur);
            dup = m_haveDistinct && held::QuarterDuplicate(m_lastQ, m_cur, m_w, m_h);
        }
        if (dup) {
            ++m_dups;
            m_pending.push_back({ s, k });
            // a run longer than the lookahead is a still: its frames are shown as they are (the last distinct picture)
            if (!m_still && m_pending.size() > size_t(held::kLookahead)) m_still = true;
            if (m_still) { for (const Held& h : m_pending) HoldPosition(h); m_pending.clear(); }
            return PMENG_OK;
        }
        if (!m_eng.Push(v, contiguous && k > 1, err)) return PMENG_ERROR;   // a late film that takes no added pictures: no motion is searched either
        if (m_eng.HavePair() && m_eng.PairIsCut()) ++m_cuts;
        if (m_dedup) { std::swap(m_lastQ, m_cur); m_haveDistinct = true; }
        if (!m_eng.HavePair()) { for (const Held& h : m_pending) HoldPosition(h); m_q.push_back({ OutOf(s, 0, k, 0), -1.f }); m_pending.clear(); m_still = false; return PMENG_OK; }
        // the outputs from the last distinct frame d0 to this one: g source intervals (the held span), each output at its
        // own phase; after a still only the last interval moves
        const uint64_t g = m_still ? 1 : uint64_t(m_pending.size()) + 1, d0 = s - g;
        for (uint64_t p = d0 + 1; p <= s; ++p) {
            const int kp = p < s ? m_pending[size_t(p - d0 - 1)].k : k;
            for (int j = 1; j < kp; ++j) {
                const double tau = double(p - 1 - d0) + double(j) / double(kp);
                m_q.push_back({ OutOf(p, uint32_t(j), kp, 1), float(tau / double(g)) });
            }
            if (p < s) m_q.push_back({ OutOf(p, 0, kp, 1), float(double(p - d0) / double(g)) });
            else m_q.push_back({ OutOf(p, 0, kp, 0), -1.f });
        }
        m_pending.clear(); m_still = false;
        return PMENG_OK;
    }
    int Finish() override
    {
        for (const Held& h : m_pending) HoldPosition(h);   // the end of the stream: what waited for a next drawing is shown as it is
        m_pending.clear();
        return PMENG_OK;
    }
    int Write(const pmeng_image& dst) override
    {
        CpuItem item;
        if (!Take(dst, item)) return PMENG_ERROR;
        portable::YuvOut o;
        if (yuv::Semi(m_fmt)) yuv::PointAt(m_out, o); else yuv::PointAt(dst, o);
        // t < 0: the current real picture (a real frame, or a held one: the last distinct frame); else the pair at t
        if (item.t > 0.f && item.t < 1.f && m_eng.HavePair()) { m_eng.Generate(item.t, o); ++m_generated; }
        else m_eng.Current(o);
        if (yuv::Semi(m_fmt)) yuv::FromPlanar(m_out, m_fmt, dst);
        ++m_written;
        return PMENG_OK;
    }
    int Flush() override { m_q.clear(); m_eng.Forget(); m_pending.clear(); m_still = false; m_haveDistinct = false; return PMENG_OK; }
    std::string Stats() override
    {
        char b[448];
        const auto& s = m_eng.Stat();
        const auto h = m_eng.Hud();
        std::snprintf(b, sizeof(b), "portable-cpu: %llu sources (%llu repeats, Dedup %s), %llu outputs (%llu generated), %llu scene cuts; motion %.2f ms, each generated frame %.2f ms; "
                      "HUD Lock %s state %u (locked %u max %u, moving %u; %llu composed; %.2f ms a real frame)",
                      (unsigned long long)m_seq, (unsigned long long)m_dups, m_dedup ? "on" : "off", (unsigned long long)m_written, (unsigned long long)m_generated, (unsigned long long)s.cuts, s.meMs, s.genMs,
                      hudlock::ModeName(h.mode), h.state, h.locked, h.maxLocked, h.moving, (unsigned long long)h.composed, h.updateMs);
        return b;
    }

private:
    struct Held { uint64_t src; int k; };            // a repeat and the count of the pair ending at it
    // a held position: all its outputs show the last distinct picture
    void HoldPosition(const Held& h)
    {
        for (int j = 1; j < h.k; ++j) m_q.push_back({ OutOf(h.src, uint32_t(j), h.k, kHeld), -1.f });
        m_q.push_back({ OutOf(h.src, 0, h.k, kHeld), -1.f });
    }

    portable::Engine m_eng;
    int m_w = 0, m_h = 0, m_bits = 8;
    FilePace m_pace;
    uint64_t m_seq = 0, m_written = 0, m_generated = 0, m_cuts = 0, m_dups = 0;
    bool m_dedup = false, m_still = false, m_haveDistinct = false;
    std::deque<Held> m_pending;                    // repeats waiting for the next distinct frame
    std::vector<uint8_t> m_lastQ, m_cur;           // quarter-size luma: the last distinct frame, the new one
    yuv::Planes m_in, m_out;                       // NV12 / P010 as the engine takes and gives it
};

} // namespace

Backend* OpenCpu(const pmeng_stream& st, const Options& o, pmeng_output& out, std::string& why)
{
    auto* b = new CpuBackend(o);
    if (!b->Init(st, o, out, why)) { delete b; return nullptr; }
    return b;
}

} // namespace pme
