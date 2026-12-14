// outflow.cpp: the outflow's pass (outflow.h): the poll's one pass over the finished batches into the egress, and its wait
#include "engine/src/stages/outflow.h"
#include <algorithm>
#include <chrono>
#include <format>
#include <vector>

namespace pushmpc::core {

int Outflow::pass(PushCoreFrame* frames, uint32_t capacity, uint32_t& count) {
    using namespace veyra::pipeline;
    auto& egress = *on_.egress; auto& w = *on_.gpu; auto& graph = *on_.graph->graph; auto& intel = *on_.intel; auto& vpl = intel.vpl;
    auto& st = on_.counters->st; auto& c = *on_.community; constexpr uint64_t kPortSelfTestFrames = CommunityState::kPortSelfTestFrames;
    egress.beginPoll();
    while (count < capacity && !batches.empty()) {
        auto& b = batches.front();
        if (b.next >= b.out.batch.count) { batches.pop_front(); continue; }
        const uint32_t i = b.next;
        if (b.hold.pending) {   // round 6b: the deferred hold compose first (issued only once the GPU has the batch; no wait)
            bool ok = true;
            const auto tc = Clock::now(); const int rc = on_.hold->composeDeferred(w, graph, b, ok); composeMs += msSince(tc);
            if (rc != PUSHCORE_OK) return PUSHCORE_ERROR;
            if (!ok) break;
        }
        const auto tr = Clock::now(); const bool rf = graph.resolveFrame(b.out, i); resolveMs += msSince(tr);
        if (!rf) break;
        auto& f = b.out.batch.frames[i];
        if (intel.vplOn && f.kind == FrameKind::Real && f.lease) {
            // Intel VPL: the frames between the previous real frame and this one first (VplEgress job on the bridge)
            if (!b.vplDone) {
                std::string why;
                if (!b.vplStarted) {
                    if (vpl.start(f.lease->texture.Get(), b.readyValue, b.vplReset, why)) b.vplStarted = true;
                    else if (why.empty()) break;   // busy: the caller holds the generated textures; return frames first
                    else on_.calls->outflowVplFailed(why);
                }
                if (intel.vplOn && b.vplStarted) {   // read live: a failure above turned it off
                    if (vpl.busy()) break;         // poll() waits for the job
                    if (vpl.finish(w.value12, b.vplGen, why)) {
                        b.vplReady = w.value12;
                        if (vpl.lastMs() > 0 && on_.counters->vplMs.size() < 64) on_.counters->vplMs.push_back(vpl.lastMs());
                        // the renderer's level: 1 = the 2X midpoint only, 2 = none (VPL's history is kept either way)
                        const uint32_t m = vpl.multiplier();
                        for (uint32_t k = 0; k < b.vplGen.size(); ++k) b.vplGen[k].slot |= int((k + 1) << 16);   // + the subframe
                        if (b.fgLevel >= 1 && !b.vplGen.empty()) {
                            std::vector<pushmpc::VplEgress::Gen> keep;
                            for (uint32_t k = 0; k < b.vplGen.size(); ++k) {
                                const bool mid = b.fgLevel == 1 && k == (m % 2 == 0 ? m / 2 - 1 : 0);
                                if (mid) keep.push_back(b.vplGen[k]); else { vpl.released(b.vplGen[k].slot & 0xFFFF, 0); ++st.skippedGenerated; }
                            }
                            b.vplGen.swap(keep);
                        }
                    } else on_.calls->outflowVplFailed(why);
                }
                b.vplDone = true;
            }
            while (count < capacity && b.vplNext < b.vplGen.size()) {
                const auto& g = b.vplGen[b.vplNext++];
                const uint32_t sub = uint32_t(g.slot >> 16), m = std::max(2u, vpl.multiplier());
                const PushCoreFrame o{.texture = g.texture, .readyFence = w.fence12in11.Get(), .readyValue = b.vplReady,
                    .pts100ns = b.prevPts + (b.realPts - b.prevPts) * int64_t(sub) / int64_t(m), .sourceIndex = b.sourceIndex,
                    .kind = PUSHCORE_FRAME_GENERATED, .subframe = sub};
                const int rv = egress.handOut(frames, count, o, Lease{.vplSlot = g.slot & 0xFFFF}, nullptr, &b.curve, g.res);
                if (rv == Egress::kHandoutFull) { --b.vplNext; break; }   // the host holds the curve ring: this frame next poll
                if (rv != PUSHCORE_OK) return PUSHCORE_ERROR;
            }
            if (b.vplNext < b.vplGen.size() || count >= capacity) break;   // the caller's array is full: the real frame next time
        }
        if (f.kind == FrameKind::Generated && f.validity != GenerationValidity::Valid) {
            ++st.skippedGenerated; f.lease.reset(); ++b.next; continue;
        }
        if (c.helixFgGraph && f.kind == FrameKind::Generated && !c.helixFgTest.recorded && ++c.helixFgTest.count == kPortSelfTestFrames)
            on_.calls->outflowSelfTest(c.helixFgTest, std::format("HelixSR frame generation ran: {} valid generated frames", kPortSelfTestFrames));
        if (c.dmlVfgGraph && f.kind == FrameKind::Generated && !c.dmlVfgTest.recorded && ++c.dmlVfgTest.count == kPortSelfTestFrames)
            on_.calls->outflowSelfTest(c.dmlVfgTest, std::format("DirectML VFG ran: {} valid generated frames", kPortSelfTestFrames));
        if (c.portGraph && f.kind == FrameKind::Generated && !c.portTest.recorded && ++c.portTest.count == kPortSelfTestFrames)
            on_.calls->outflowSelfTest(c.portTest, std::format("DLSS-G ran on the community port: {} valid generated frames", kPortSelfTestFrames));
        // a deferred hold compose: its own D3D11 fence value (the GPU had the batch before it was issued); a copied
        // frame's value is the copy's (flushCopies)
        const bool composed = egress.mode() == PUSHCORE_EGRESS_DIRECT && b.hold.done11;
        const bool real = f.kind == FrameKind::Real;
        const PushCoreFrame o{.readyFence = composed ? w.fence11.Get() : w.fence12in11.Get(),
            .readyValue = composed ? b.hold.done11 : b.readyValue, .pts100ns = real ? b.realPts : f.pts100ns,
            .sourceIndex = b.sourceIndex, .kind = uint32_t(real ? PUSHCORE_FRAME_REAL : PUSHCORE_FRAME_GENERATED), .subframe = f.subframe};
        const int rh = egress.handOut(frames, count, o, Lease{.parity = uint32_t(f.lease->slot)}, &f.lease, &b.curve);
        if (rh == Egress::kHandoutFull) break;   // caller holds the whole ring: return frames first
        if (rh != PUSHCORE_OK) return PUSHCORE_ERROR;
        ++b.next;
        if (!real) {
            on_.calls->outflowGenerated(b, o, !b.handoutSampled);
            b.handoutSampled = true;
        }
    }
    if (egress.flushCopies(frames) != PUSHCORE_OK) return PUSHCORE_ERROR;
    while (!batches.empty() && batches.front().next >= batches.front().out.batch.count) batches.pop_front();
    return PUSHCORE_OK;
}

Outflow::Wait Outflow::wait(Clock::time_point deadline) {
    if (batches.empty()) return Wait::Stop;
    auto& w = *on_.gpu; auto& vpl = on_.intel->vpl;
    // Wait for the GPU (fence event), or yield while the async VFG verdict lands.
    auto& b = batches.front();
    const auto& f = b.out.batch.frames[b.next];
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
    // the poll's own waits (CPU) end at the deadline (a timeout is normal here); a lost device fails the poll
    if (b.hold.pending && w.fence12->GetCompletedValue() < b.readyValue) {
        // the batch's deferred hold compose comes next
        if (w.waitFence(w.fence12.Get(), b.readyValue, DWORD(std::max<long long>(1, left))) == pushmpc::fence::Wait::Lost) return Wait::Lost;
    } else if (on_.intel->vplOn && vpl.busy()) {
        vpl.waitDone(uint32_t(std::max<long long>(1, left)));
    } else if (f.lease && !f.lease->ready() && f.lease->readyFenceObject) {
        if (w.waitFence(f.lease->readyFenceObject.Get(), f.lease->readyFence, DWORD(std::max<long long>(1, left))) == pushmpc::fence::Wait::Lost) return Wait::Lost;
    } else if (on_.egress->ringFull(&b.curve)) {
        return Wait::Stop;   // nothing will change until the caller returns frames
    } else {
        Sleep(0);
    }
    return Wait::Again;
}

uint64_t Outflow::pending() const {
    uint64_t n = 0;
    for (const auto& b : batches) n += b.out.batch.count - b.next;
    return n;
}

}  // namespace pushmpc::core
