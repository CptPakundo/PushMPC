// pushcore's egress rings (HDRC-2d3, moved verbatim out of PushCoreGpu.cpp): the copy ring (COPY egress) and the HDR
// curve ring (PushCoreHdrCurve.h's pass, any egress mode), the one D3D12 list that fills them, and the per-poll jobs.
// Core = PushCore (CRTP base: the core keeps its names; the bodies reach the core's device, graph, queue and fences via core()).
// The ONE handout (PushCore::handOut) stays in the core: it owns the leases, the stats and the DIRECT open path.
#pragma once
#include "PushCoreHdrCurve.h"
#include "StageCost.h"
#include "veyra/pipeline/FrameBatch.h"   // FrameLease
#include "pushmpc/pushcore_abi.h"
#include <d3d11_4.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <utility>
#include <vector>

namespace pushmpc::egress {

template <class Core>
struct Egress {
    struct OutSlot { Microsoft::WRL::ComPtr<ID3D12Resource> res; Microsoft::WRL::ComPtr<ID3D11Texture2D> tex; uint64_t releaseValue = 0; bool held = false; };
    std::vector<OutSlot> outSlots;        // copy mode ring
    uint32_t outNext = 0;
    std::vector<OutSlot> curveSlots;      // HDRC-2d2b: the HDR curve's destination ring (made on first use, any egress mode)
    uint32_t curveNext = 0;
    pushmpc::hdrcurve::Pass curvePass;
    static constexpr uint32_t kCopyLists = 8;
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> copyAlloc[kCopyLists];
    uint64_t copyAllocValue[kCopyLists]{};
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> copyList;
    uint32_t copyNext = 0;
    std::atomic<bool> curveFailed{false}; // HDRC-2d3 (atomic: the resolve reads it via curveMode on any thread): the curve ring or pass was not made: the curve stays off until the next egress build
    // HDRC-9: the curve pass's GPU time (StageCost Curve): a timestamp pair per copy list (span of a list of only curve passes / its
    // passes), read when that list's allocator is next reused (its fence passed: allocatorFree). No heap = not measured
    Microsoft::WRL::ComPtr<ID3D12QueryHeap> curveQ;
    Microsoft::WRL::ComPtr<ID3D12Resource> curveQBuf;
    const uint64_t* curveQMap = nullptr;
    double curveTsPerMs = 0;
    uint32_t curveQPasses[kCopyLists]{};
    void clearRings() {
        outSlots.clear();
        outNext = 0;
        curveSlots.clear();
        curveNext = 0;
        curvePass = {};
        curveFailed = false;
        for (auto& n : curveQPasses) n = 0;
    }
    // The curve ring + pass, made on first use. false = not made (logged once): the caller hands the frame out without the curve
    bool curveReady(uint32_t count) {
        if (!curveSlots.empty()) return true;
        if (curveFailed) return false;
        const char* t = std::getenv("PUSHMPC_TEST_CURVE_FAIL");   // TEST ONLY: =1 forces this failure
        if (!(t && *t == '1') && makeRing(curveSlots, count, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS |
                D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS) && curvePass.make(core().ctx.device(), count * kCopyLists)) {
            if (!curveQ) makeCurveTimer();
            return true;
        }
        curveSlots.clear();
        curvePass = {};
        curveFailed = true;
        core().resolveHdrHint();   // the output info now says not rewritten + the source's values (hosts re-read it)
        veyra::log::error("pushcore", "HDR curve: ring or pass not made: the curve is off until the next egress build");
        return false;
    }
    void makeCurveTimer() {
        Core& c = core();
        D3D12_QUERY_HEAP_DESC qh{}; qh.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP; qh.Count = 2 * kCopyLists;
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC bd{}; bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = 16 * kCopyLists; bd.Height = 1; bd.DepthOrArraySize = 1;
        bd.MipLevels = 1; bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        uint64_t freq = 0; void* map = nullptr;
        if (SUCCEEDED(c.ctx.device()->CreateQueryHeap(&qh, IID_PPV_ARGS(&curveQ))) &&
            SUCCEEDED(c.ctx.device()->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&curveQBuf))) &&
            SUCCEEDED(c.ring.queue()->GetTimestampFrequency(&freq)) && freq > 0 && SUCCEEDED(curveQBuf->Map(0, nullptr, &map))) {
            curveQMap = static_cast<const uint64_t*>(map); curveTsPerMs = double(freq) / 1000.0;
        } else { curveQ.Reset(); curveQBuf.Reset(); curveQMap = nullptr; veyra::log::warn("pushcore", "HDR curve: no GPU timestamps (its cost is not measured)"); }
    }
    // The ring the next graph frame (mode = curveMode, as handOut's) goes into is held by the host: the curve ring for a curved
    // frame, else the copy ring in COPY mode (a ring not made yet is not full). Nothing changes until frames return
    bool ringFull(int mode, bool copyMode) const {
        const auto& r = mode >= 0 ? curveSlots : outSlots;
        return (mode >= 0 || copyMode) && !r.empty() && r[(mode >= 0 ? curveNext : outNext) % r.size()].held;
    }
    // Free curve ring slots in handout order (size = the ring a first use makes); XeFG takes no more outputs than this
    uint32_t curveRoom(uint32_t size) const {
        if (curveSlots.empty()) return size;
        uint32_t n = 0;
        while (n < curveSlots.size() && !curveSlots[(curveNext + n) % curveSlots.size()].held) ++n;
        return n;
    }
    // A host lease's ring slot (curve ring, else copy ring) is free once value (the host's draw) is done. A lease never
    // outlives its ring: no egress rebuild while a lease is out (reload returns BUSY with leases out, close clears them)
    void release(int curveSlot, int outSlot, uint64_t value) {
        OutSlot& s = curveSlot >= 0 ? curveSlots[size_t(curveSlot)] : outSlots[size_t(outSlot)];
        s.releaseValue = value;
        s.held = false;
    }

    // One shared D3D12 ring the host opens in D3D11 (the copy egress and the HDR curve), plus the list that fills it
    bool makeRing(std::vector<OutSlot>& r, uint32_t count, D3D12_RESOURCE_FLAGS flags) {
        Core& c = core();
        r.resize(count);
        for (auto& slot : r) {
            D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
            D3D12_RESOURCE_DESC td{}; td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            td.Width = c.graph->workWidth(); td.Height = c.graph->workHeight(); td.DepthOrArraySize = 1; td.MipLevels = 1;
            td.Format = c.graph->outputFormat(); td.SampleDesc.Count = 1; td.Flags = flags;
            if (c.hrFail(c.ctx.device()->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_SHARED, &td, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                                 IID_PPV_ARGS(&slot.res)), "egress ring texture")) return false;
            HANDLE h = nullptr;
            if (c.hrFail(c.ctx.device()->CreateSharedHandle(slot.res.Get(), nullptr, GENERIC_ALL, nullptr, &h), "egress ring handle")) return false;
            const HRESULT hr = c.d11_1->OpenSharedResource1(h, IID_PPV_ARGS(&slot.tex));
            CloseHandle(h);
            if (c.hrFail(hr, "D3D11 OpenSharedResource1(egress ring)")) return false;
        }
        if (!copyList) {
            for (auto& a : copyAlloc)
                if (c.hrFail(c.ctx.device()->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a)), "copy allocator")) return false;
            if (c.hrFail(c.ctx.device()->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, copyAlloc[0].Get(), nullptr, IID_PPV_ARGS(&copyList)), "copy list"))
                return false;
            copyList->Close();
        }
        return true;
    }

    // The egress list for the frames handed out in this poll (copy or curve pass into a ring slot); readyValue = its signal.
    struct CopyJob { ID3D12Resource* src; OutSlot* dst; int mode; pushmpc::hdrcurve::Constants k; };
    std::vector<CopyJob> copyJobs;
    std::vector<uint32_t> copyWaiting;   // indices into the poll's frames[] awaiting the copy's fence value
    std::vector<std::shared_ptr<veyra::pipeline::FrameLease>> pendingCopyLeases;
    int flushCopies(PushCoreFrame* frames) {
        Core& c = core();
        if (copyJobs.empty()) return PUSHCORE_OK;
        const uint32_t a = copyNext++ % kCopyLists;
        if (!c.allocatorFree(copyAllocValue[a], "copy egress list")) return c.fail("copy egress: the copy list's last copies did not finish");
        if (c.hrFail(copyAlloc[a]->Reset(), "copy allocator reset")) return PUSHCORE_ERROR;
        if (c.hrFail(copyList->Reset(copyAlloc[a].Get(), nullptr), "copy list reset")) return PUSHCORE_ERROR;
        if (const uint32_t n = std::exchange(curveQPasses[a], 0); n && curveQMap && curveQMap[2 * a + 1] > curveQMap[2 * a])   // list a's last use
            c.stage.push(pushmpc::stagecost::Curve, double(curveQMap[2 * a + 1] - curveQMap[2 * a]) / curveTsPerMs / n);
        const bool timed = curveQ && std::all_of(copyJobs.begin(), copyJobs.end(), [](const CopyJob& j) { return j.mode >= 0; });
        if (timed) copyList->EndQuery(curveQ.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2 * a);
        for (const auto& j : copyJobs) {
            auto* dst = j.dst->res.Get();
            const bool pass = j.mode >= 0;
            D3D12_RESOURCE_BARRIER b[2]{};
            b[0].Type = b[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b[0].Transition = {j.src, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON, pass ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_COPY_SOURCE};
            b[1].Transition = {dst, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON, pass ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : D3D12_RESOURCE_STATE_COPY_DEST};
            copyList->ResourceBarrier(2, b);
            if (pass) curvePass.record(c.ctx.device(), copyList.Get(), a * uint32_t(curveSlots.size()) + uint32_t(j.dst - curveSlots.data()), j.src, dst,
                                       c.graph->outputFormat(), c.graph->workWidth(), c.graph->workHeight(), j.mode, j.k);   // pair (list, slot): free once list a is
            else copyList->CopyResource(dst, j.src);
            std::swap(b[0].Transition.StateBefore, b[0].Transition.StateAfter);
            std::swap(b[1].Transition.StateBefore, b[1].Transition.StateAfter);
            copyList->ResourceBarrier(2, b);
        }
        if (timed) {
            copyList->EndQuery(curveQ.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2 * a + 1);
            copyList->ResolveQueryData(curveQ.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2 * a, 2, curveQBuf.Get(), 16ull * a);
            curveQPasses[a] = uint32_t(copyJobs.size());
        }
        if (c.hrFail(copyList->Close(), "copy list close")) return PUSHCORE_ERROR;
        // The D3D11 side must be done with every destination before the copy overwrites it.
        uint64_t release = 0;
        for (const auto& j : copyJobs) release = std::max(release, j.dst->releaseValue);
        release = std::max(release, c.composeAfter11);   // round 6b: outputs composed on the D3D11 context (a deferred hold compose)
        if (release) c.ring.queue()->Wait(c.fence11in12.Get(), release);
        ID3D12CommandList* lists[] = {copyList.Get()};
        c.ring.queue()->ExecuteCommandLists(1, lists);
        if (c.hrFail(c.ring.queue()->Signal(c.fence12.Get(), ++c.value12), "D3D12 Signal(copy)")) return PUSHCORE_ERROR;
        copyAllocValue[a] = c.value12;
        for (auto k : copyWaiting) frames[k].readyValue = c.value12;
        copyJobs.clear();
        copyWaiting.clear();
        pendingCopyLeases.clear();
        return PUSHCORE_OK;
    }

private:
    Core& core() { return static_cast<Core&>(*this); }
};

}  // namespace pushmpc::egress
