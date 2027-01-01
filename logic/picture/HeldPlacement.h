// SPDX-License-Identifier: GPL-3.0-or-later
// PushMPC: what every output frame shows with held frames removed (Dedup: a frame that repeats the last different one is
// not a new picture), placed by output index. Pure C++, no GPU: portable_test checks it (engines/gpu/cadence.h's users).
//
// Anime is drawn "on twos" or "on threes": a 24 fps file shows each drawing for 2 or 3 frames. Interpolating each pair
// of source frames then moves the picture in one step and holds it in the next (judder at every multiplier). With
// Dedup the outputs are placed between the distinct pictures instead: an output at time tau (in source frames) between
// distinct frames d0 <= tau < d1 shows the generated frame at phase (tau - d0) / (d1 - d0), so a drawing held for two
// frames moves smoothly over both. That needs the next distinct frame before the outputs of a duplicate are known: the
// placement looks `lookahead` source frames ahead. Spans and stills are the one rule's (HeldFrames.h Retimer::Next): a
// run of repeats longer than the lookahead is a still picture, shown as it is, and only its last interval moves.
// Without Dedup every frame is distinct and the rule is plain frame interpolation: output tau between s and s + 1
// shows the generated frame at phase tau - s. A pair with a count of 1 gets no made picture at all.
//
// Output n = s k + j (j = 0: source frame s's own place; j > 0: between s and s + 1). k may change from pair to pair (a file that
// switches between 24p and 30p, logic/auto/pair_rate.h: Push takes the count of the pair ending there). The outputs of position p (the
// generated frames between p - 1 and p, and p's own) are settled when source frame p + lookahead has been pushed, or at
// the end of the clip.
#pragma once
#include <algorithm>
#include <cstdint>
#include <deque>
#include <set>
#include <vector>
#include "HeldFrames.h"

namespace pushmpc::held {

struct Shot {
    enum Kind { Real, Generated, Hold } kind = Real;
    int64_t src = 0;           // Real / Hold: the source frame shown as it is
    int64_t d0 = 0, d1 = 0;    // Generated: the two distinct frames
    float t = 0;               // Generated: the phase between them
};
// n: the output's running number (s k + j while k stays); it is picture j of k in the pair ending at source frame src (j = 0: that frame's own place)
struct Settled { int64_t n = 0; Shot shot; int64_t src = 0; int j = 0, k = 1; };

class Placement {
public:
    void Configure(int k, int lookahead, int64_t srcFrames)
    {
        m_k = std::max(1, k); m_look = std::max(0, lookahead); m_frames = srcFrames;
        m_rule.Configure(uint32_t(m_k), uint32_t(m_k), m_look);
        Reset();
    }
    int Lookahead() const { return m_look; }
    // the stream ends after the newest frame (when the length was not known): the next Settle gives the rest
    void Finish() { if (m_newest >= 0) m_frames = m_newest + 1; }
    // the stream ends before frame `frames` (learnt while playing: an unknown-length source's end, eof_guard.h)
    void SetEnd(int64_t frames) { if (frames > 0 && (m_frames <= 0 || frames < m_frames)) m_frames = frames; }
    bool Ends(int64_t s) const { return m_frames > 0 && s >= m_frames - 1; }   // no frame comes after s
    // after a Finish the stream goes on somewhere else: as Configure left it
    void Again() { m_frames = 0; Reset(); }
    // a seek or a gap: nothing before the next pushed frame is known
    void Reset() { m_distinct.clear(); m_stillEnds.clear(); m_counts.clear(); m_rule.Reset(); m_first = -1; m_next = -1; m_newest = -1; }
    // the next source frame in order (after a Reset, any frame); dup: it repeats the last distinct frame; k: the count of the pair ending at it (0 = Configure's)
    void Push(int64_t s, bool dup, int k = 0)
    {
        const bool gap = m_first < 0 || s != m_newest + 1;
        if (gap) { Reset(); m_first = s; m_next = s; m_n = s * m_k; dup = false; }
        m_newest = s; m_counts.push_back(k > 0 ? k : m_k);
        if (m_rule.Next(uint64_t(s), dup, gap).kind == Retimer::Step::StillEnd) m_stillEnds.insert(s);
        if (!dup) m_distinct.push_back(s);
    }
    bool IsDistinct(int64_t s) const { return std::binary_search(m_distinct.begin(), m_distinct.end(), s); }
    // the outputs that are settled now, in output order; end: no frame comes after the newest (the clip's end)
    void Settle(std::vector<Settled>& out)
    {
        if (m_first < 0) return;
        const int64_t upto = Ends(m_newest) ? m_newest : m_newest - m_look;
        for (; m_next <= upto; ++m_next) {
            const int64_t p = m_next;
            const int k = m_counts.front(); m_counts.pop_front();
            if (p > m_first)
                for (int j = 1; j < k; ++j) out.push_back({ m_n++, ShotAt(double(p - 1) + double(j) / double(k), p - 1, j, k), p, j, k });
            out.push_back({ m_n++, ShotAt(double(p), p, 0, k), p, 0, k });
        }
        // keep the last distinct frame before the next position and everything after it
        while (m_distinct.size() > 1 && m_distinct[1] <= m_next - 1) m_distinct.pop_front();
        if (!m_distinct.empty()) m_stillEnds.erase(m_stillEnds.begin(), m_stillEnds.lower_bound(m_distinct.front()));
    }
    // the distinct frames still referenced (the engine keeps their pictures)
    const std::deque<int64_t>& Distinct() const { return m_distinct; }

private:
    // tau: the output's time; base, j, k: its place (base + j / k)
    Shot ShotAt(double tau, int64_t base, int j, int k) const
    {
        Shot s;
        if (j == 0 && IsDistinct(base)) { s.kind = Shot::Real; s.src = base; return s; }
        if (k == 1) { s.kind = Shot::Hold; s.src = base; return s; }   // no added pictures: a repeat is shown as it came, or the drawings would move though frame generation is off
        // d0: the last distinct frame at or before tau; d1: the first one after tau
        int64_t d0 = -1, d1 = -1;
        for (int64_t d : m_distinct) {
            if (double(d) <= tau) d0 = d;
            else { d1 = d; break; }
        }
        const int64_t nearest = j == 0 ? base : (j * 2 <= k ? base : base + 1);
        if (d0 < 0 || d1 < 0) { s.kind = Shot::Hold; s.src = nearest; return s; }
        if (!m_stillEnds.count(d1)) {   // the span the rule gave d1's pair
            s.kind = Shot::Generated; s.d0 = d0; s.d1 = d1; s.t = float((tau - double(d0)) / double(d1 - d0));
            return s;
        }
        // d1 ends a still (a run longer than the lookahead): only its last interval moves to the next distinct frame
        if (tau > double(d1 - 1)) { s.kind = Shot::Generated; s.d0 = d0; s.d1 = d1; s.t = float(tau - double(d1 - 1)); return s; }
        s.kind = Shot::Hold; s.src = nearest;
        return s;
    }
    int m_k = 1, m_look = 0;
    int64_t m_frames = 0;
    std::deque<int64_t> m_distinct;
    std::deque<int> m_counts;        // the counts of the positions not settled yet (m_next on)
    std::set<int64_t> m_stillEnds;   // distinct frames that ended a still (the rule's StillEnd)
    Retimer m_rule;
    int64_t m_first = -1, m_next = -1, m_newest = -1, m_n = 0;
};

} // namespace pushmpc::held
