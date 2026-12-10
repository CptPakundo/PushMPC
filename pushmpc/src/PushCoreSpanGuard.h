// PushCoreSpanGuard.h: the source repair's one hold on cuts, the last step of every span stream (VFG, PushFlow, the midpoint streams).
// The pair d0 -> d1 of a repaired frame is ahead of the graph (d1 has not reached it yet), so the graph's own cut answer does not
// exist there. A VFG stream has tested its pair itself (VfgBackend::cutGuard); for the others this guard tests it, once per pair:
// two copies at source size and the pair test, only where a repair is made. The decision stays on the GPU (CutGuard::holdOnCut):
// over a cut the picture becomes one whole real frame of the pair, however the stream made it (a midpoint of a midpoint too).
#pragma once
#include "veyra/pipeline/PushMpcCutGuard.h"

#include <cstdint>
#include <memory>
#include <utility>

namespace pushmpc {
class SpanGuard {
public:
    using Guard = veyra::pipeline::CutGuard;
    void set(std::unique_ptr<Guard> own) { own_ = std::move(own); forget(); }   // null: the setting is off, or it did not start
    void forget() { a_ = b_ = UINT64_MAX; }                                       // a seek: the pair's frame numbers start over
    struct Frame { ID3D12Resource* res; uint64_t seq; };
    // out (COPY_DEST): the stream's picture between the real frames a and b (COMMON, and again after it); late: past their middle.
    // stream: the stream's own guard with b's parity, else null
    void hold(ID3D12GraphicsCommandList* l, ID3D12Resource* out, Frame a, Frame b, bool late, Guard* stream, unsigned parity)
    {
        Guard* g = stream ? stream : own_.get();
        if (!g) return;
        move(l, a.res, b.res, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
        if (!stream && (a_ != a.seq || b_ != b.seq)) {
            g->captureAndTest(l, a.res, parity ^ 1u, false);   // no pair test: a starts the pair
            g->captureAndTest(l, b.res, parity, true);
            a_ = a.seq; b_ = b.seq; fed_ = true;
        }
        g->holdOnCut(l, out, a.res, parity, b.res, late);
        move(l, a.res, b.res, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    }
    // after the list went to the queue: the test's own trace line (PUSHMPC_CUT_TRACE)
    void submitted(ID3D12Fence* fence, uint64_t value) { if (fed_) own_->submitted(fence, value, b_); fed_ = false; }

private:
    static void move(ID3D12GraphicsCommandList* l, ID3D12Resource* a, ID3D12Resource* b, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
    {
        D3D12_RESOURCE_BARRIER x[2]{};
        x[0].Transition = { a, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from, to };
        x[1].Transition = { b, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from, to };
        l->ResourceBarrier(2, x);
    }
    std::unique_ptr<Guard> own_;
    uint64_t a_ = UINT64_MAX, b_ = UINT64_MAX;   // the pair the last test was for
    bool fed_ = false;
};
}
