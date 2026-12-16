// pushcore's outputs onto pmeng's (source, subframe, multiplier), by their timestamps (d3d11_backend.cpp).
//
// pmeng (engine.h, pmeng.h): for source s, the generated frames of the pair (s - 1, s), then s's real frame; the filter
// (vf_pushmpc.c emit_one) times a generated frame at pts(s - 1) + (pts(s) - pts(s - 1)) x subframe / multiplier. pushcore
// keeps that order, and with held-frame re-timing (PushCoreSettings.heldFrames) it may give one pair for a whole span of
// held frames: a held frame then has no real output of its own, and the span's generated frames fall on the 1/k grid of
// the whole span (HeldFrames.h Retimer). Counting real outputs ("the n-th real output is the n-th submit") would shift every
// later output onto the wrong source there; mapping by timestamp is exact in both cases:
//   - an output at a submitted frame's own pts (within a quarter of an output step) is that frame's subframe 0 (its real
//     frame, or the span's generated frame that lands on a held frame's time);
//   - any other output belongs to the first submitted frame after it, at the phase of its pts inside that interval.
// The pushcore lookahead (up to a dozen source frames) only delays the outputs: the map keeps the submits until their
// outputs are out.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>

namespace pmeng_core {

class OutMap {
public:
    // a submit, in order (seq: pmeng's source number, pts: what pushcore was given, 100 ns)
    // k: the outputs of the pair ending at it where that is not the stream's count (a file of two cadences), 0 = the stream's
    void Submitted(uint64_t seq, int64_t pts, uint32_t k = 0)
    {
        if (!m_s.empty() && pts <= m_s.back().pts) m_s.clear();   // a discontinuity backwards: start over
        m_s.push_back({ seq, pts, k });
        while (m_s.size() > 96) m_s.pop_front();
    }
    // a flush / seek: nothing submitted before it comes out any more; the next submit starts a new run
    void Reset(uint64_t nextSeq) { m_s.clear(); m_done = nextSeq; }
    // sources whose subframe-0 output came out (or that can no longer get one): pending = submitted - Done()
    uint64_t Done() const { return m_done; }
    // k: the stream's outputs per source frame. false = nothing submitted to map it to (the caller skips it)
    bool Map(int64_t pts, uint32_t k, uint64_t& source, uint32_t& subframe, uint32_t& multiplier)
    {
        if (m_s.empty()) return false;
        size_t j = 0;
        while (j < m_s.size() && m_s[j].pts < pts) ++j;
        if (j == m_s.size()) j = m_s.size() - 1;   // after the newest submit (cannot happen with pushcore): its slot
        k = std::max<uint32_t>(1, m_s[j].k ? m_s[j].k : k);
        const int64_t pj = m_s[j].pts;
        const int64_t step = j > 0 ? pj - m_s[j - 1].pts : 0;
        const double tol = step > 0 ? double(step) / (4.0 * double(k)) : 0.5;
        source = m_s[j].seq; multiplier = k;
        if (std::fabs(double(pts - pj)) <= tol || j == 0) {
            subframe = 0;
            m_done = std::max(m_done, source + 1);
        } else {
            const double ph = double(pts - m_s[j - 1].pts) / double(step);
            subframe = uint32_t(std::clamp<long long>(std::llround(ph * double(k)), 1, (long long)k - 1));
        }
        // a source before this one that never got its slot (a frame given to no graph pair) is done too
        while (m_s.size() > 2 && m_s[1].seq < source) m_s.pop_front();
        return true;
    }
private:
    struct Sent { uint64_t seq; int64_t pts; uint32_t k; };
    std::deque<Sent> m_s;
    uint64_t m_done = 0;
};

// A content re-decide (d3d11_backend.cpp Submit) reloads pushcore, and a reload drops what pushcore still holds (the
// held-frame route's look-ahead). With source frames inside (submitted, their own output not out yet) it waits: no new
// submit, and pushcore sends them on while the filter takes the outputs: at once with pushcore_drain (PUSHCORE_FEATURE_DRAIN,
// round 5; it also refuses submits until the reload), else after its no-ingest flush (250 ms, PushCoreGpu.cpp poll).
// The bound keeps a core that never empties from blocking the re-decide (and stays well inside vf_pushmpc's wait_ms
// busy limit, 10 s by default): then it applies with what is left inside dropped, as before.
enum class Redecide { Apply, Wait, ApplyLosing };
inline constexpr uint64_t kRedecideDrainMs = 1500;
inline Redecide RedecideGate(uint64_t inside, uint64_t waitedMs, uint64_t boundMs)
{
    if (inside == 0) return Redecide::Apply;
    return waitedMs < boundMs ? Redecide::Wait : Redecide::ApplyLosing;
}

} // namespace pmeng_core
