// core_device.h: the two devices a stage works on, the fences between them and the rings a source frame passes through. The order of
// the structs in struct PushCore's base list is the order their members are made in (and, backwards, destroyed in).
#pragma once
#include "engine/src/core_types.h"
#include "engine/src/FenceWait.h"
#include "engine/src/player_context.h"
#include "veyra/engine/EngineController.h"   // PlayerOptions
#include "veyra/gfx/CommandSlotRing.h"
#include "veyra/gfx/D3D12DeviceContext.h"
#include "veyra/ngx/NgxCoreCache.h"

namespace pushmpc::core {

// the D3D11-on-12 bridge and its fences
struct InteropBridge {
    // ---- Intel video methods (PushCoreIntel.h): a D3D11 device beside the graph on the same adapter (the bridge),
    // Intel VSR on it before the graph (the graph then takes the upscaled frame, its own upscaler off), Intel VPL frame
    // interpolation on it after the graph (graph frame generation off)
    pushmpc::D3D11Bridge bridge;
    ComPtr<ID3D11Fence> fence11inBridge, fence12inBridge;   // pushcore's two fences as the bridge device sees them
};

// the player's D3D11 device, its context and the fences both devices share
struct Device11 {
    // ---- D3D11 side (borrowed device, our objects) ----
    ComPtr<ID3D11Device> d11;
    ComPtr<ID3D11Device1> d11_1;
    ComPtr<ID3D11Device5> d11_5;
    PlayerContext player;                 // the way to its immediate context
    ComPtr<ID3D11Fence> fence11;          // D3D11 signals (ingress copy done, presentation done)
    ComPtr<ID3D11Fence> fence12in11;      // D3D12 signals (ingress consumed, outputs ready)
    uint64_t value11 = 0;                 // last value signalled on fence11
    uint64_t sent11 = 0;                  // the signals up to here are on their way to the card (flush11)
    HANDLE event11 = nullptr;             // for reached11 alone
    void flush11(const PlayerContext::Held& c) { c->Flush(); sent11 = value11; }
    // the processor waits until the player's card has reached that value, before what was recorded up to there is read back: a Map that waits would hold the whole device.
    // A signal still in the context's buffer goes out first: this wait, unlike a Map, sends nothing itself
    bool reached11(uint64_t value, DWORD ms) {
        player.waits("the player's card");
        if (value > sent11) flush11(player.held());
        if (!event11) event11 = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        return pushmpc::fence::WaitFor(fence11.Get(), event11, value, ms, pushmpc::fence::AliveOf(d11.Get())) == pushmpc::fence::Wait::Done;
    }
};

// the D3D12 device, its command ring and the NGX core
struct Device12 {
    // ---- D3D12 side ----
    veyra::gfx::D3D12DeviceContext ctx;
    veyra::gfx::CommandSlotRing ring;
    veyra::ngx::NgxCoreCache ownCache;     // used when the shared cache is taken (or warm cache is off)
    veyra::ngx::NgxCoreCache* cache = nullptr;
    bool sharedCache = false;
    bool deviceLost = false;
};

// the engine graph and what it was built from
struct GraphState {
    std::unique_ptr<veyra::pipeline::EnhanceGraph> graph;
    veyra::pipeline::EnhanceGraphDesc gd;
    veyra::engine::PlayerOptions options;
};

// the shared fences on the D3D12 side and the waits on them
struct Fences12 {
    ComPtr<ID3D12Fence> fence11in12;      // fence11 opened in D3D12
    ComPtr<ID3D12Fence> fence12;          // D3D12 signals on the graph queue
    uint64_t value12 = 0;
    HANDLE waitEvent = nullptr;
};

// round 19: the source of the last frames while the deband applies (the held-frame tests read it)
struct SourceCopies {
    // ---- round 19 (HeldFrames.h SourceRing): the source of the last frames while the deband applies (the tests read it) ----
    pushmpc::held::SourceRing srcRing;
    ComPtr<ID3D11Texture2D> srcTex[pushmpc::held::SourceRing::kSize];
    UINT srcW = 0, srcH = 0; DXGI_FORMAT srcFmt = DXGI_FORMAT_UNKNOWN;
};

// the slots a source frame is copied into for the graph
struct IngressRing {
    // ---- ingress ring ----
    static constexpr uint32_t kIngressSlots = 17;   // held-frame re-timing keeps up to kMaxQueued frames ahead of the graph and d0 behind it (12 + 3 + 2; 14 before the cascade)
    struct InSlot { ComPtr<ID3D11Texture2D> tex; ComPtr<ID3D12Resource> res; uint64_t freeValue = 0; ComPtr<ID3D11Texture2D> br; /* on the bridge (Intel VSR) */ };
    InSlot inSlots[kIngressSlots];
    uint32_t inW = 0, inH = 0; DXGI_FORMAT inFormat = DXGI_FORMAT_UNKNOWN;
    uint64_t inIndex = 0;
};

}  // namespace pushmpc::core
