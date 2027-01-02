// grain_hold.cpp: the core's side of the grain stage (engine/src/stages/grain.h): which source frame waits for the merge and how it goes on,
// into the graph, into the queue of held frames, or away. Out-of-line members of struct PushCore (core.h).
#include "engine/src/core.h"
    void PushCore::gmHeldDrop(const char* why) {
        if (!gmHeld.on) return;
        veyra::log::info("pushcore", std::format("grain merge: held frame (pts {}) dropped: {}", gmHeld.pts, why));
        gmHeld = GmHeld{}; gmQPending = {}; gmSkipPts = INT64_MIN; ++gmHeldDropped;
    }
    // P686g (route Q): the q held frame goes into the queue (pump.admit) behind the frames before it; merged or as it is
    auto PushCore::gmQOut(bool merged, uint64_t copyValue) -> int {
        if (!gmDebandOut(copyValue)) return PUSHCORE_ERROR;
        const GmHeld h = gmHeld; Pending p = gmQPending; gmHeld = GmHeld{}; gmQPending = {};
        ++(merged ? gmHeldMerged : gmHeldPlain);
        p.copyValue = copyValue;
        pump.admit(p);
        return PUSHCORE_OK;
    }
    // P423: drain (seamless swap), reload, close: the held frame goes on unmerged when the graph slot is free, else it is dropped
    auto PushCore::gmHeldHandOn(const char* why, bool dropIfBusy) -> bool {
        if (!gmHeld.on) return true;
        if (gmHeld.q) {   // P686g: into the queue, the drain pump takes it (no graph slot needed)
            veyra::log::info("pushcore", std::format("grain merge: {}: the held frame (pts {}) goes into the queue unmerged; merged {} unmerged {} so far", why, gmHeld.pts, gmHeldMerged, gmHeldPlain + 1));
            return gmQOut(false, gmHeld.copyValue) == PUSHCORE_OK;
        }
        if (graph && graph->nextFrameSlotAvailable()) {
            veyra::log::info("pushcore", std::format("grain merge: {}: the held frame (pts {}) goes on unmerged; merged {} unmerged {} so far", why, gmHeld.pts, gmHeldMerged, gmHeldPlain + 1));
            return gmHeldOut(false, gmHeld.copyValue, Clock::now()) == PUSHCORE_OK;
        }
        if (dropIfBusy) gmHeldDrop(std::format("{} (graph slot busy)", why).c_str());
        return false;
    }
    // P567 (N12): NV12 with the deband on and the hold: the held frame's slot holds the merged centre (or the raw frame) and the deband
    // has not run on it yet; it runs once now, on the slot, with the frame's pts, and the slot takes its output (merge first, then the deband).
    // ... in a hold of its own, for a held frame that goes on without a merge; false: the fence failed
    auto PushCore::gmDebandOut(uint64_t& copyValue) -> bool {
        if (!gmHeld.debandPending) return true;
        const auto c = player.held();
        if (!gmDebandHeld(c)) return true;
        if (hrFail(c->Signal(fence11.Get(), ++value11), "D3D11 Signal(held deband)")) return false;
        copyValue = value11;
        return true;
    }
    auto PushCore::gmDebandHeld(const PlayerContext::Held& c) -> bool {
        if (!gmHeld.on || !gmHeld.debandPending) return false;
        gmHeld.debandPending = false;
        if (!deband.ready()) return false;
        D3D11_TEXTURE2D_DESC hd{}; inSlots[gmHeld.slot].tex->GetDesc(&hd);
        if (!deband.run(c, *this, inSlots[gmHeld.slot].tex.Get(), 0, hd.Width, hd.Height, gmHeld.seq, gmHeld.pts)) return false;
        c->CopySubresourceRegion(inSlots[gmHeld.slot].tex.Get(), 0, 0, 0, 0, deband.out(), 0, nullptr);
        ++gmDebandHeldRuns; return true;
    }
    auto PushCore::gmShownToSlot(const PlayerContext::Held& c) -> void {   // the merged centre into the held frame's slot, then its deband when one is pending (N12)
        D3D11_TEXTURE2D_DESC hd{}; inSlots[gmHeld.slot].tex->GetDesc(&hd);
        const D3D11_BOX box{0, 0, 0, std::min(hd.Width, grain.gmm.w) & ~1u, std::min(hd.Height, grain.gmm.h) & ~1u, 1};
        c->CopySubresourceRegion(inSlots[gmHeld.slot].tex.Get(), 0, 0, 0, 0, grain.gmm.shown.r.Get(), 0, &box);
        grain.shownAs(c, gmHeld.pts);
        gmDebandHeld(c);
    }
    // a route switch: the held frame is merged now, with the frame that waits (its resubmit skips the merge) as its neighbour; false: the fence failed
    auto PushCore::gmMergeHeldNow(ID3D11Texture2D* src, UINT srcSub, const D3D11_TEXTURE2D_DESC& sd, int64_t pts, uint32_t submitFlags, bool& merged, uint64_t& cv) -> bool {
        const int64_t centre = grain.gmm.prevPts;
        grain.grainMergeRun(src, srcSub, sd, ingestSeq, pts, submitFlags, true);
        gmSkipPts = pts;
        if (!grain.gmm.merged || centre != gmHeld.pts) return true;
        const auto c = player.held();
        gmShownToSlot(c);
        if (hrFail(c->Signal(fence11.Get(), ++value11), "D3D11 Signal(held merge)")) return false;
        cv = value11; merged = true;
        return true;
    }
    auto PushCore::gmHeldOut(bool merged, uint64_t copyValue, Clock::time_point t0) -> int {
        if (gmHeld.q) return gmQOut(merged, copyValue);   // P686g: a queue-entered held frame never goes straight to the graph
        if (!gmDebandOut(copyValue)) return PUSHCORE_ERROR;   // P567 (N12): flush paths
        const GmHeld h = gmHeld; gmHeld = GmHeld{};
        ++(merged ? gmHeldMerged : gmHeldPlain);
        const int rc = processFrame(h.slot, copyValue, h.pts, h.flags, h.haveTiming ? &h.timing : nullptr, multiplier, 1, multiplier, h.seq, t0);
        if (rc == PUSHCORE_OK && heldDetecting(routeReads())) pump.detectorRead(h.seq);   // P664g (route E): the held-frame results up to the frame that left
        return rc;
    }
