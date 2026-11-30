// pushcore: the source repair's lay-in without a GPU wait on the host's D3D11 context (round 7).
//
// Measured on the a38e0ce window (run 20261130-003008, mpcfix F2 anime2s / F3 mixed at 10x), per pushcore instance (split
// at its "armed at" line): on the full graph 7 of 40 (F2) and 6 of 40 (F3) logged lay-ins were followed within 60 ms by
// a renderer Deliver longer than two output intervals, against 9 % and 5 % of random 61 ms windows over the same
// stretch, and 4 of its 5 (F2) and 2 of 2 (F3) such stalls came within 60 ms after a lay-in; while the D3D12 queue kept
// up (F2 8.5-10.6 s) the lay-ins left every Deliver at 0.1-0.5 ms. On the quick graph (3840x2160 input) 26 of 35 (F2)
// against 51 % random, and 7 of 9 (F3) against 72 %: stalls there have other causes too. The association is modest;
// what makes it the hold compose's mechanism is the code: repairWith queued ID3D11DeviceContext4::Wait(D3D12 fence,
// value12) on the D3D11 immediate context the host shares with pushcore, and value12 comes after every frame generation
// group already on the graph's queue, so when the queue ran behind, every D3D11 command the host queued after it waited
// for those groups too: what round 6b removed from the hold compose (harness -Step mpchold: the old wait 16.8 ms,
// deferred 0.2 / 1.0 ms). Harness -Step mpcrepair measures it for the lay-in A-B-A.
//
// Deferred: the span work still goes on the D3D12 queue when the frame is due; its lay-in (the D3D11 pass that writes the
// repaired parts into the frame's ingress slot) is issued only once the CPU sees, without waiting, that the D3D12 fence
// has passed the span work. The frame goes to the graph after it (the graph's D3D12 wait for the lay-in's D3D11 fence
// value stays: that wait is on pushcore's own queue). A source frame's repair is a sequence: the future frames its parts'
// pairs end at first (the cascade, HeldFrames.h CascadeEnds), then the frame itself; each step starts only after the
// previous step's lay-in was issued (the next step may read the frame just repaired, and every step reuses the same span
// output slots). The frames behind it wait in the queue as they do for a plan (in order; nothing is skipped).
// Round 9: NOT shipped. The A-B-A on c108bec (run 20261130-042038, anime2s at 4K x10, the full graph armed) measured the
// deferred lay-in at 85.0 / 106.4 fps steady against 220.1 fps with the GPU wait, and the stalls after lay-ins on both paths
// (24 of 27 deferred, 27 of 28 with the wait). The span work sits on the graph's own D3D12 queue behind the frame
// generation groups already queued, so the CPU wait for it lets that queue run empty before the next group goes (inferred
// from the code). The GPU wait is the default again; this path runs only with the test-only switch PUSHMPC_REPAIR_DEFER=1
// or HKCU\Software\PushMPC\Test RepairDefer 1 (kept for a later A-B, e.g. with the span work on a queue of its own).
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace pushmpc::held {

class RepairSequence {
public:
    enum class Act {
        RepairEnd,   // repair the future end `item` (its span work; the caller reports a deferred lay-in with LayInQueued)
        RepairOwn,   // repair the frame itself
        Wait,        // a lay-in waits for the GPU: ask again later (no CPU wait here)
        IssueLayIn,  // the GPU has the span work: issue the pending lay-in now, then LayInIssued
        Done         // every step done: the frame may go to the graph
    };
    // a new frame's repair: the cascade's future ends (in order) and whether the frame itself is repaired
    void Start(std::vector<uint64_t> ends, bool own)
    {
        m_ends = std::move(ends); m_next = 0; m_own = own; m_layIn = false; m_need = 0; m_active = true;
    }
    // what comes next; completed12 = the D3D12 fence's completed value now
    Act Next(uint64_t completed12, uint64_t& item)
    {
        item = 0;
        if (!m_active) return Act::Done;
        if (m_layIn) return completed12 >= m_need ? Act::IssueLayIn : Act::Wait;
        if (m_next < m_ends.size()) { item = m_ends[m_next++]; return Act::RepairEnd; }
        if (m_own) { m_own = false; return Act::RepairOwn; }
        m_active = false;
        return Act::Done;
    }
    // the step just run queued its span work up to the D3D12 value need12 and left its lay-in pending
    void LayInQueued(uint64_t need12) { m_layIn = true; m_need = need12; }
    void LayInIssued() { m_layIn = false; }
    bool Active() const { return m_active; }
    bool LayInPending() const { return m_layIn; }
    uint64_t Need() const { return m_need; }
    // a flush / seek / teardown: the frame and its pending lay-in are dropped (the span work already queued only wrote
    // pushcore's own span output slots)
    void Reset() { m_ends.clear(); m_next = 0; m_own = false; m_layIn = false; m_need = 0; m_active = false; }

private:
    std::vector<uint64_t> m_ends;
    size_t m_next = 0;
    bool m_own = false, m_layIn = false, m_active = false;
    uint64_t m_need = 0;
};

// An ingress slot may take a new source frame only when no queued frame still uses it: the tested, the waiting and the
// frame whose repair is under way (it left the waiting map when it was taken for the graph, its slot is not written yet)
template <class PendingIn, class Waiting>
inline bool IngressSlotQueued(uint32_t slot, const PendingIn& pendingIn, const Waiting& waiting, bool repairActive, uint32_t repairSlot)
{
    for (const auto& p : pendingIn) if (p.slot == slot) return true;
    for (const auto& kv : waiting) if (kv.second.slot == slot) return true;
    return repairActive && repairSlot == slot;
}

}  // namespace pushmpc::held
