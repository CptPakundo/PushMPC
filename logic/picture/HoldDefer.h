// PushMPC: the hold compose without a GPU wait on the host's D3D11 context (round 6b): the pure rules pushcore's
// hold compose (engine/src/stages/hold_compose.h) calls.
//
// Measured on the 9bf476f retest (run 20261129-201916, F5, a live clip with flashes at 8x): each pair the live flash test
// held whole was followed 8-16 ms later by one 10-20 ms Deliver call into the renderer (5 of 5 holds), after which the
// renderer stayed one refresh behind and every generated frame counted late. The compose queued
// ID3D11DeviceContext4::Wait(D3D12 fence, the pair's group) on the D3D11 immediate context the host shares with pushcore
// at the moment the pair went to the graph, so every D3D11 command queued after it, the host's copies of the outputs
// already handed out among them, waited for that whole frame generation group (inferred from the timing; the A/B step
// -Step mpchold measures it).
//
// Deferred: when the pair goes to the graph, only D3D12 work is queued (a copy of the previous real frame, the one other
// frame the compose reads, into a pushcore-owned snapshot: the graph may reuse the original's texture once the host has
// presented it). The compose itself is issued on the D3D11 context when the host polls the batch and the CPU sees, without
// waiting, that the D3D12 fence has passed the batch: nothing is queued on the D3D11 context that waits for the GPU. The
// batch's outputs go out only after it, in their order, with the compose's own D3D11 fence value as their ready value.
// A test-only switch keeps the old path (PUSHMPC_HOLD_DEFER=0 or HKCU\Software\PushMPC\Test HoldDefer 0; ships on).
#pragma once
#include <cstdint>
#include <vector>

namespace pushmpc::held {

// The previous-real snapshots. A slot is taken for one held pair when the pair goes to the graph and stays taken until its
// compose has been issued on the D3D11 context (Composed: that compose's D3D11 fence value, which the next D3D12 copy into
// the slot waits for). No free slot: the pair is composed the old way (correct, with the wait), never skipped.
class SnapshotRing {
public:
    explicit SnapshotRing(int slots = 4) : m_s(size_t(slots)) {}
    // a free slot for job (-1: every slot still waits for its compose)
    int Acquire(uint64_t job)
    {
        for (size_t k = 0; k < m_s.size(); ++k) {
            const size_t i = (m_next + k) % m_s.size();
            if (m_s[i].pending) continue;
            m_s[i].pending = true; m_s[i].job = job;
            m_next = (i + 1) % m_s.size();
            return int(i);
        }
        return -1;
    }
    // the compose that reads slot was issued; done11 = its D3D11 fence value
    void Composed(int slot, uint64_t done11)
    {
        if (slot < 0 || size_t(slot) >= m_s.size()) return;
        m_s[size_t(slot)].pending = false; m_s[size_t(slot)].readDone11 = done11;
    }
    // what a new copy into slot waits for (0: nothing read it yet)
    uint64_t ReadDone(int slot) const { return slot < 0 || size_t(slot) >= m_s.size() ? 0 : m_s[size_t(slot)].readDone11; }
    bool Pending(int slot) const { return slot >= 0 && size_t(slot) < m_s.size() && m_s[size_t(slot)].pending; }
    uint64_t JobOf(int slot) const { return slot < 0 || size_t(slot) >= m_s.size() ? 0 : m_s[size_t(slot)].job; }
    // the batches were dropped (a flush, a reload): their composes never come; the read values stay (a compose already
    // issued may still be reading on the GPU, the next copy keeps waiting for it)
    void Release() { for (auto& s : m_s) s.pending = false; }
    size_t Size() const { return m_s.size(); }

private:
    struct Slot { bool pending = false; uint64_t job = 0, readDone11 = 0; };
    std::vector<Slot> m_s;
    size_t m_next = 0;
};

// May the outputs of a batch go out? A batch with a deferred compose waits (without a CPU wait in the poll's own step) until
// the D3D12 fence has passed its last value, then its compose is issued and its outputs go, in their order.
inline bool HoldBatchReady(bool composePending, uint64_t completed12, uint64_t batchReady12)
{
    return !composePending || completed12 >= batchReady12;
}

}  // namespace pushmpc::held
