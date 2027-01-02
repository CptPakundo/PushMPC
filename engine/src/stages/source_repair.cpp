// source_repair.cpp: the passes of the source repair (source_repair.h): which spans a frame gets, their pictures, the lay-in, the order of the steps
#include "engine/src/stages/source_repair.h"
#include "engine/src/stages/held_pump.h"
#include "logic/settings/eabi_rules.h"   // BudgetShare
#include "veyra/Log.h"
#include <algorithm>
#include <cmath>
#include <format>
#include <string>
#include <vector>

namespace pushmpc::core {

constexpr float kMaskEdgePx = 8.0f, kMaskEdgeWidth = 3840.0f;   // the feather at the edge of a part's mask: 8 pixels at 4K
constexpr float kMaskTaps = 1.5f;            // how far the pass's taps reach, in feathers (source_repair.hlsl maskAt)
constexpr double kRepairMsFirst = 3.0;       // the GPU time of a repair before one was measured
constexpr uint32_t kLayInLines = 40;         // lay-ins logged per instance (repairLines)

// repairs the held parts of p's frame in place (its ingress slot), before the graph takes it. The full cascade
// (research P8, HeldFrames.h CascadeEnds): the frames its parts' pairs end at are repaired first, from their own
// plans, so a part's pair has repaired frames at both ends (d0 is behind p and was repaired when it went to the graph)
// Round 7 (HeldQueue.h RepairSequence): the repair of repJob.p as a sequence of steps, the same steps in the same order as before
// (the cascade's future ends, then the frame itself); each step's lay-in follows its span work at once (the GPU wait).
void SourceRepairStage::repairStart() {
    using namespace pushmpc::held;
    lowSpanPoll();
    Pending& p = repJob.p;
    repJob.own = false;
    if (keys.repairedAhead.erase(p.seq)) { repSeq.Start({}, false); return; }   // repaired already, as a future end of a frame before it
    collectRepairTimes();
    if (!on_.takePlan(p.seq, repJob.plan)) { ++repairWhy[2]; repSeq.Start({}, false); return; }
    repJob.own = true;
    repSeq.Start(cascadeOn() ? CascadeEnds(repJob.plan.groups, p.seq) : std::vector<uint64_t>{}, true);
}
// runs the steps; done = every step's lay-in issued (the frame may go to the graph; always within this call)
int SourceRepairStage::repairAdvance(bool& done) {
    using Act = pushmpc::held::RepairSequence::Act;
    done = false;
    for (;;) {
        uint64_t e = 0;
        switch (repSeq.Next(e)) {
        case Act::RepairEnd: {
            if (keys.repairedAhead.count(e)) break;
            Pending* w = on_.queue->find(e);
            if (!w) break;
            PlanResult pe;
            if (!on_.takePlan(e, pe)) { ++cascadeMissed; break; }
            const int rc = repairWith(*w, pe, false);
            if (rc != PUSHCORE_OK) return rc;
            keys.repairedAhead.insert(e); ++cascadeEnds;
            break;
        }
        case Act::RepairOwn: {
            while (keys.repairedAhead.size() > 16) keys.repairedAhead.erase(keys.repairedAhead.begin());
            const int rc = repairWith(repJob.p, repJob.plan, true);
            if (rc != PUSHCORE_OK) return rc;
            break;
        }
        case Act::Done:
            done = true;
            return PUSHCORE_OK;
        }
    }
}
// the lay-in of layIn on the D3D11 context: one pass lays every part into the frame's ingress slot (via the scratch: it
// reads the slot and writes the scratch), the masks disjoint (AssignOwners), with detail matching (research P6).
// The D3D11 context waits on the card for the span work, and with it for every frame generation group queued before it on the graph's queue (and so does
// every D3D11 command the host queues after it), but the CPU goes on and the graph's queue stays fed (the only path since round 10: see repJob)
int SourceRepairStage::issueLayIn() {
    const LayIn& j = layIn;
    Pending* target = nullptr;
    if (j.own) target = &repJob.p;
    else if (Pending* w = on_.queue->find(j.seq)) target = w;
    ++layIns;
    if (!target) return PUSHCORE_OK;   // the cascade end left the queue (not expected: it is behind the frame)
    const uint32_t w = (on_.config->stream.width + 1) & ~1u, h = (on_.config->stream.height + 1) & ~1u;
    const float feather = std::max(0.5f, kMaskEdgePx * float(on_.config->stream.width) / kMaskEdgeWidth / j.cellPx);   // in cells
    std::vector<const std::vector<uint8_t>*> partMasks;
    // the areas left alone keep the real picture: no part reaches into them (the pass's taps go 1.5 feathers and a cell out)
    for (uint32_t i = 0; i < j.produced; ++i) pm::areas::Clear(layIn.masks[i].data(), j.mw, j.mh, uint32_t(std::ceil(kMaskTaps * feather)) + 1, on_.hold->boxes());
    ID3D11Texture2D* partTex[pushmpc::RegionRepair::kMaxParts] = {};
    for (uint32_t i = 0; i < j.produced; ++i) { partMasks.push_back(&j.masks[i]); partTex[i] = repSlots[i].tex.Get(); }
    bool any = false;
    const bool masked = repairPass.setMasks(partMasks, j.mw, j.mh, feather);
    {
        const auto player = gpu_->player.held();
        player->Wait(gpu_->fence12in11.Get(), gpu_->value12);
        if (!masked || !repairPass.repair(player, on_.slots->inSlots[j.slot].tex.Get(), partTex, j.produced, repairOut.Get(), w, h, j.shifts, !repairDetailOff())) ++repairWhy[7];
        else {
            player->CopySubresourceRegion(on_.slots->inSlots[j.slot].tex.Get(), 0, 0, 0, 0, repairOut.Get(), 0, nullptr);
            if (gpu_->hrFail(player->Signal(gpu_->fence11.Get(), ++gpu_->value11), "D3D11 Signal(repair)")) return PUSHCORE_ERROR;
            for (uint32_t i = 0; i < j.produced; ++i) repSlots[i].readyValue11 = gpu_->value11;
            gpu_->flush11(player);
            any = true; repairedParts += j.produced;
        }
    }
    if (any) {
        target->copyValue = gpu_->value11;   // the graph waits for the repaired slot
        ++repairedFrames; repairedWholly += j.wholly;
        repairedSeq.insert(j.seq);   // the route block's repaired share, counted when it goes to the graph
        while (repairedSeq.size() > 64) repairedSeq.erase(repairedSeq.begin());
        on_.route->routeProof(j.seq, j.pts, j.wholly ? "a wholly held frame, by the source repair" : "a partly held frame, by the source repair");
        pendingRepairMs = on_.timing->costRepair.pct(0.5, Now100()) > 0 ? on_.timing->costRepair.pct(0.5, Now100()) : kRepairMsFirst;
        if (!repairLogged) { repairLogged = true; veyra::log::info("pushcore", std::format("source repair: first repaired frame {} ({} part(s), first pair {} -> {} at t {:.2f}, threshold {:.1f} codes)", j.seq, j.groups, j.firstFrom, j.firstTo, j.firstT, on_.planner->threshold())); }
        if (repairLines < kLayInLines || on_.planner->trace()) { ++repairLines; veyra::log::info("pushcore", std::format("source repair: lay-in for source frame {} (pts {:.3f} s), {} part(s), {}", j.seq, double(j.pts) / 1e7, j.produced, j.wholly ? "wholly held" : "partly held")); }
    }
    return PUSHCORE_OK;
}
int SourceRepairStage::repairWith(Pending& p, PlanResult& plan, bool own) {
    using namespace pushmpc::held;
    auto& groups = plan.groups;
    const bool wholly = plan.wholly; repairOf = p.seq;
    on_.route->pushDrawnEvidence(plan, p.seq, p.pts, on_.planner->trace());
    if (groups.empty()) { ++repairWhy[2]; return PUSHCORE_OK; }
    // round 18 (HeldFrames.h LayInAllowed): a partly held frame steps aside (its held parts keep their source drawing)
    if (!LayInAllowed(wholly, plan.repeat)) { ++partlyKept; return PUSHCORE_OK; }
    // round 18 (HeldFrames.h LayInPart): of a wholly held frame only the whole-frame plan (repeat, pan) is laid in; P51
    // (HoldPlan.h LayInPartFor): Camera only by its own rule, the whole-frame plan only (no hold compose: Full's rule)
    { const AnimMode rm = on_.hold->sides().on ? RepairModeOf(on_.hold->sides().mode[0], on_.hold->sides().mode[1]) : AnimMode::Full;
      const size_t before = groups.size(); groups.erase(std::remove_if(groups.begin(), groups.end(), [rm](const RepairGroup& g) { return !LayInPartFor(rm, g); }), groups.end());
      partsKept += before - groups.size(); if (groups.empty()) { ++repairWhy[2]; return PUSHCORE_OK; } }
    // Decisions per (part, span), made at the span's first frame and kept for the whole span (a part repaired at s and
    // not at s + 1 would step forward and back): the live-action gate (a wholly held frame always passes) and the
    // budget, the preset's share of a source frame at p95 for the graph and the repair together. Over it, at most one new span per
    // frame, the largest part first; when the graph alone is over it, no new partial span.
    {
        for (auto it = keys.spanDecision.begin(); it != keys.spanDecision.end();) { if (std::get<1>(it->first) <= p.seq) it = keys.spanDecision.erase(it); else ++it; }
        const double budget = eabi::BudgetShare(on_.config->settings) * SourceIntervalMs(*on_.config, *on_.interval), graphP95 = on_.costFull->pct(kP95, Now100()), repP95 = on_.timing->costRepair.pct(kP95, Now100());
        const bool graphOver = !noBudget && graphP95 > 0 && graphP95 >= budget;
        const bool over = !noBudget && (graphOver || (graphP95 > 0 && repP95 > 0 && graphP95 + repP95 > budget));
        std::sort(groups.begin(), groups.end(), [](const RepairGroup& x, const RepairGroup& y) { return x.cells > y.cells; });
        // round 17: a wholly held frame needs the drawn evidence too (a dropped frame of a game or a camera recording is
        // wholly held); a phase-locked repeat (a pulldown: a copy of the frame before by measurement) does not, nor a
        // wholly held frame inside a locked cadence (irregular dropped frames never lock)
        const RepairGateWhy gw = RepairGate(on_.route->animationGate(on_.config->settings.heldFrames), wholly, plan.repeat, on_.route->cadenceLockedSeq.count(p.seq) != 0);
        const bool gate = gw != RepairGateWhy::Closed;
        ++gateWhy[size_t(gw)];
        if (on_.planner->trace() && !groups.empty()) veyra::log::info("pushcore", std::format("repair trace: gate at source frame {} (pts {:.3f} s): {}", p.seq, double(p.pts) / 1e7,
            gw == RepairGateWhy::Drawn ? "drawn evidence" : gw == RepairGateWhy::Repeat ? "a phase-locked repeat" : gw == RepairGateWhy::LockedCadence ? "a wholly held frame in a locked cadence" : "closed"));
        // over the budget, a span that would be dropped goes to the lazy VFG Low stream when it runs and fits
        const bool lowRoute = !spanIsFlow && !spanMid && spanQuality > 0;
        const bool lowOk = lowRoute && lowReady();
        bool admittedNew = false, lowNew = false;
        std::vector<RepairGroup> keep;
        routes.clear();
        for (auto& g : groups) {
            const auto key = std::make_tuple(g.d0, g.d1, g.pairFrom);
            auto it = keys.spanDecision.find(key);
            if (it == keys.spanDecision.end()) {
                int why = -1;
                SpanRoute route = SpanRoute::Main;
                if (!gate) why = 0;
                else if (g.redrawn) why = kWhyRedrawn;   // round 16: redrawn at the span's first frame: held as drawn for the whole span
                else if (!wholly && graphOver) why = 1;
                else if (over && admittedNew) {
                    route = lowRoute ? lowPolicy.RouteOverBudget(lowOk, graphP95, repP95, 0.0, budget, lowNew) : SpanRoute::Drop;
                    if (route == SpanRoute::Low) lowNew = true; else why = 8;
                }
                if (why >= 0) route = SpanRoute::Drop;
                it = keys.spanDecision.emplace(key, uint8_t(route)).first;
                if (why >= 0) ++repairWhy[why]; else if (route == SpanRoute::Main) admittedNew = true;
            }
            if (it->second != uint8_t(SpanRoute::Drop)) { keep.push_back(std::move(g)); routes.push_back(it->second); }
        }
        groups.swap(keep);
        if (groups.empty()) return PUSHCORE_OK;
    }
    const float cellPx = plan.cellPx;
    uint32_t produced = 0;
    // round 7: what the lay-in needs, kept until it is issued (the parts' masks copied; their span frames in repSlots)
    LayIn job;
    job.seq = p.seq; job.own = own; job.slot = p.slot; job.wholly = wholly; job.pts = p.pts; job.cellPx = cellPx;
    job.groups = uint32_t(groups.size()); job.firstFrom = groups[0].pairFrom; job.firstTo = groups[0].d1; job.firstT = groups[0].t;
    for (size_t gi = 0; gi < groups.size(); ++gi) {
        const auto& g = groups[gi];
        if (produced >= pushmpc::RegionRepair::kMaxParts) break;
        RgbSlot& rs = repSlots[produced];
        const bool low = gi < routes.size() && routes[gi] == uint8_t(SpanRoute::Low);
        if (low && !lowReady()) { ++repairWhy[5]; continue; }   // released under a running span (not expected: 600 idle frames)
        // the pair: from d0, or from the substitution frame (a part redrawn inside the span and kept: HeldFrames.h)
        RgbSlot* a = rgbOf(g.pairFrom); RgbSlot* b = rgbOf(g.d1);
        const Pending* const end = on_.queue->find(g.d1); const uint32_t ahead = end ? end->timing.ahead : 0;   // the frames between are a drawing held: a cut before d1 is one of the pair
        if (!a || !b || a == b) { ++repairWhy[3]; continue; }
        // every stream ends with its picture in rs (COPY_DEST) and its last list l open; why: what failed (repairWhy)
        ID3D12GraphicsCommandList* l = nullptr; veyra::pipeline::CutGuard* guard = nullptr; unsigned gp = 1; int why = 0;
        if (spanMid) {
            // a midpoint stream: phase t by halving (twos exact; threes 0.25 / 0.75 from the cached midpoint M)
            const MidpointPlan mp = PlanMidpoints(g.t, 2);
            const uint64_t ready = std::max(a->readyValue11, b->readyValue11);
            bool ok = true;
            if (mp.calls == 1) ok = midpoint(a->res.Get(), g.pairFrom, b->res.Get(), g.d1, rs, ready);
            else {
                if (midA != g.pairFrom || midB != g.d1) {
                    midA = midB = UINT64_MAX;
                    ok = midpoint(a->res.Get(), g.pairFrom, b->res.Get(), g.d1, midSlot, ready);
                    if (ok) { midA = g.pairFrom; midB = g.d1; }
                }
                const uint64_t mKey = (1ull << 63) | (g.pairFrom << 20) | g.d1;   // M's key as an input of the stream
                if (ok) ok = mp.side[1] == 0 ? midpoint(a->res.Get(), g.pairFrom, midSlot.res.Get(), mKey, rs, ready)
                                             : midpoint(midSlot.res.Get(), mKey, b->res.Get(), g.d1, rs, ready);
            }
            if (!ok) { midA = midB = midLast = UINT64_MAX; ++repairWhy[5]; continue; }
            if (std::fabs(mp.t - g.t) > 1e-3f) { ++midApprox; midErrSum += std::fabs(mp.t - g.t); }
            l = regionBegin(); if (!l) return PUSHCORE_ERROR;
            gpu_->barrier(l, rs.res.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        } else if (spanIsFlow) {
            // PushFlow: pack the pair at t (only the time plane when the pair is the one it holds), run, resolve
            l = regionBegin(); if (!l) return PUSHCORE_ERROR;
            gpu_->ring.queue()->Wait(gpu_->fence11in12.Get(), std::max(a->readyValue11, b->readyValue11));
            if (rs.readyValue11) gpu_->ring.queue()->Wait(gpu_->fence11in12.Get(), rs.readyValue11);
            const bool same = keys.pairA == g.pairFrom && keys.pairB == g.d1;
            for (auto* r : { a->res.Get(), b->res.Get() }) gpu_->barrier(l, r, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            const bool packed = spanFlow.pack(l, a->res.Get(), b->res.Get(), g.t, same, g.pairFrom + 1, g.d1 + 1);
            if (!regionSubmit()) return PUSHCORE_ERROR;
            const bool ran = packed && spanFlow.infer();
            l = regionBegin(); if (!l) return PUSHCORE_ERROR;
            gpu_->barrier(l, rs.res.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
            why = !packed ? kWhyCapture : !ran ? kWhyGenerate : !spanFlow.resolve(l, a->res.Get(), b->res.Get(), rs.res.Get()) ? kWhyCopy : 0;
            for (auto* r : { a->res.Get(), b->res.Get() }) gpu_->barrier(l, r, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
            keys.pairA = why ? UINT64_MAX : g.pairFrom; keys.pairB = why ? UINT64_MAX : g.d1;
        } else {
        // the VFG span stream of this span: the main one, or the lazy Low one (each holds its own pair and parity)
        auto& sv = low ? spanLow : spanVfg;
        uint64_t& hA = low ? keys.lowPairA : keys.pairA; uint64_t& hB = low ? keys.lowPairB : keys.pairB; int& par = low ? lowParity : pairParity;
        // the pair into the span stream (parity: A then B), unless it holds it already
        if (hA != g.pairFrom || hB != g.d1) {
            l = regionBegin(); if (!l) return PUSHCORE_ERROR;
            gpu_->ring.queue()->Wait(gpu_->fence11in12.Get(), std::max(a->readyValue11, b->readyValue11));
            const unsigned pa = unsigned(par), pb = unsigned(par ^ 1);
            for (auto* r : { a->res.Get(), b->res.Get() }) gpu_->barrier(l, r, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
            using CaptureMode = veyra::pipeline::VfgBackend::CaptureMode;   // A: no pair test (reset); B: the A/B pair test
            const bool ok = sv.capture(l, a->res.Get(), pa, CaptureMode::ResetPair) && (sv.cutGuard() ? sv.cutGuard()->next({ ahead }) : void(), sv.capture(l, b->res.Get(), pb, CaptureMode::ComparePair));
            for (auto* r : { a->res.Get(), b->res.Get() }) gpu_->barrier(l, r, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
            if (!regionSubmit() || !ok) { hA = hB = UINT64_MAX; ++repairWhy[4]; continue; }
            hA = g.pairFrom; hB = g.d1; par ^= 1;   // B's parity is the generate parity
        }
        gp = unsigned(par);   // after the flip: the parity B went into
        if (!sv.generateAt(gp, g.t, 1)) { hA = hB = UINT64_MAX; ++repairWhy[5]; continue; }
        l = regionBegin(); if (!l) return PUSHCORE_ERROR;
        if (rs.readyValue11) gpu_->ring.queue()->Wait(gpu_->fence11in12.Get(), rs.readyValue11);   // the last repair read it
        gpu_->barrier(l, rs.res.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        why = sv.copyOutput(l, rs.res.Get(), gp) ? 0 : kWhyCopy;
        guard = sv.cutGuard();   // it tested the pair at the capture
        lowParts += low && !why;
        }
        // the ONE hold on cuts, the last step of every stream (PushCoreSpanGuard.h); the pair's first frame may be a substituted one
        spanGuard.hold(l, rs.res.Get(), { a->res.Get(), g.pairFrom }, { b->res.Get(), g.d1 }, ahead, guard, gp, keys.guardPair);
        gpu_->barrier(l, rs.res.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
        if (!regionSubmit()) return PUSHCORE_ERROR;
        spanGuard.submitted(gpu_->fence12.Get(), gpu_->value12, keys.guardPair.second);
        if (why) { ++repairWhy[why]; continue; }
        // this part's span frame is in rs: laid in below, all parts in one pass (camera residual: cells -> pixels)
        job.masks.push_back(g.mask);
        job.shifts[2 * produced] = g.shiftX * cellPx; job.shifts[2 * produced + 1] = g.shiftY * cellPx;
        job.mw = g.w; job.mh = g.h; ++produced;
        repairSubstitutions += g.pairFrom != g.d0; repairShifted += g.shiftX != 0.f || g.shiftY != 0.f; repairCarved += g.carved;
    }
    job.produced = produced;
    if (!produced) { regionEndTiming(); return PUSHCORE_OK; }
    // P51: the phase of a whole-frame lay-in, for the hold plan of the pair after it (composeHolds: CameraAfterLayIn)
    if (groups[0].whole) { on_.hold->laidWhole(p.seq, groups[0].t, groups[0].d1); }
    layIn = std::move(job);
    const int rc = issueLayIn();
    regionEndTiming();
    return rc;
}
void SourceRepairStage::logClose(uint64_t repeats) {
    if (spanVfgOk) {
        collectRepairTimes();
        veyra::log::info("pushcore", std::format("source repair: {} frames ({} wholly held), {} parts ({} substitution pairs, {} camera-residual shifts, {} cells carved); "
            "not repaired: spans gated {}, spans over budget {}, frames with no part {}, no RGB copy {}, capture {}, generate {}, copy {}, composite {}; spans held back (one new span per frame over budget) {}; "
            "GPU per repaired frame p50 {:.2f} p95 {:.2f} ms; cell threshold {:.1f} codes (noise p99 {:.2f}); animation evidence {:.1f} %; cascade: {} future ends repaired first, {} without a plan in time; midpoint stream: {} calls, {} parts at an approximate phase (mean error {:.3f} of a span)",
            repairedFrames, repairedWholly, repairedParts, repairSubstitutions, repairShifted, repairCarved,
            repairWhy[0], repairWhy[1], repairWhy[2], repairWhy[3], repairWhy[4], repairWhy[5], repairWhy[6], repairWhy[7], repairWhy[8],
            on_.timing->costRepair.pct(0.5, Now100()), on_.timing->costRepair.pct(kP95, Now100()), on_.planner->threshold(), on_.planner->noise(), 100.0 * on_.route->evidence.Ratio(), cascadeEnds, cascadeMissed, midCalls, midApprox, midApprox ? midErrSum / double(midApprox) : 0.0)
            + std::format("; round 16: {} spans held as drawn (redrawn at their first frame: not laid in), {} part judgements redrawn, {} phase-locked repeats found ({} of them with a mover of their own: planned per cell)", repairWhy[9], on_.planner->redrawn(), repeats, on_.planner->movers())
            + std::format("; round 17 gate: {} frames closed, {} by the drawn evidence, {} phase-locked repeats, {} wholly held in a locked cadence", gateWhy[0], gateWhy[1], gateWhy[2], gateWhy[3])
            + std::format("; round 18: {} partly held frames left as they are, {} per-cell parts of wholly held frames held as drawn", partlyKept, partsKept));
        // the lay-ins issued (one path since round 10: the deferred lay-in was removed)
        veyra::log::info("pushcore", std::format("source repair lay-ins: {}, each after the D3D11 context's GPU wait for its span work (the GPU wait: shipped)", layIns));
    }
}

}  // namespace pushmpc::core
