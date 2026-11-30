// pushcore: the source repair of one source frame as a sequence of steps (round 7).
//
// A source frame's repair is the future frames its parts' pairs end at first (the cascade, HeldFrames.h CascadeEnds),
// then the frame itself; each step runs its span work on the D3D12 queue and its lay-in (the D3D11 pass that writes the
// repaired parts into the frame's ingress slot) right after the D3D11 context's GPU wait for that span work. The frame goes
// to the graph after the last step. The frames behind it wait in the queue as they do for a plan (in order; nothing is
// skipped); while its repair runs the frame is out of the waiting map, so its ingress slot is kept by IngressSlotQueued.
//
// Round 7 also had a deferred lay-in (issued only once the CPU saw the D3D12 fence pass the span work, no GPU wait on the
// host's context); round 9 made it test-only, round 10 removed it: 85.0 / 106.4 fps against 220.1 fps with the GPU wait
// (run 20261130-042038), the stalls after lay-ins on both paths, and in window 3 (run 20261130-063711) it stopped all
// output while the lazy VFG Low span stream was being made.
#pragma once
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace pushmpc::held {

class RepairSequence {
public:
    enum class Act {
        RepairEnd,   // repair the future end `item` (its span work and its lay-in)
        RepairOwn,   // repair the frame itself
        Done         // every step done: the frame may go to the graph
    };
    // a new frame's repair: the cascade's future ends (in order) and whether the frame itself is repaired
    void Start(std::vector<uint64_t> ends, bool own)
    {
        m_ends = std::move(ends); m_next = 0; m_own = own; m_active = true;
    }
    // what comes next
    Act Next(uint64_t& item)
    {
        item = 0;
        if (!m_active) return Act::Done;
        if (m_next < m_ends.size()) { item = m_ends[m_next++]; return Act::RepairEnd; }
        if (m_own) { m_own = false; return Act::RepairOwn; }
        m_active = false;
        return Act::Done;
    }
    bool Active() const { return m_active; }
    // a flush / seek / teardown: the frame's repair is dropped
    void Reset() { m_ends.clear(); m_next = 0; m_own = false; m_active = false; }

private:
    std::vector<uint64_t> m_ends;
    size_t m_next = 0;
    bool m_own = false, m_active = false;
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
