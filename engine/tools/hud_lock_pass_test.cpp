// hud_lock_pass_test: the engine's HUD Lock passes (veyra::pipeline::PushHudLock, the class pushcore runs by default) on
// WARP against the plain C++ rule (pushmpc/hud_lock.h), over the fixed sequence of pushmpc/hud_lock_golden.h whose hash
// every port's own test checks. The Auto gate is off while each real frame is learnt and on for the second of the two
// composed frames, so every frame also shows what Auto does before and after it finds a HUD.
// The compiled shaders are taken from shaders\ beside it. CI: intel-video.yml, job hud.
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "pushmpc/hud_lock_golden.h"
#include "veyra/pipeline/GpuPassUtils.h"
#include "veyra/pipeline/PushHudLock.h"

using Microsoft::WRL::ComPtr;
namespace gold = pushmpc::hud::golden;
using Bytes = std::vector<uint8_t>;

constexpr UINT W = gold::kW, H = gold::kH, kPitch = W * 4, kSize = kPitch * H;
static_assert(kPitch % D3D12_TEXTURE_DATA_PITCH_ALIGNMENT == 0);   // rows lie tight in a copy buffer

// one queue, one list, and a mapped buffer per copy; every submit is waited for
struct Gpu {
    ComPtr<ID3D12Device> device; ComPtr<ID3D12CommandQueue> queue; ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> list; ComPtr<ID3D12Fence> fence;
    veyra::pipeline::StateTracker states;
    uint64_t value = 0;
    bool create() {
        ComPtr<IDXGIFactory4> factory; ComPtr<IDXGIAdapter> warp;
        const D3D12_COMMAND_QUEUE_DESC qd{D3D12_COMMAND_LIST_TYPE_DIRECT};
        return SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))) && SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))) &&
               SUCCEEDED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))) && SUCCEEDED(device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue))) &&
               SUCCEEDED(device->CreateCommandAllocator(qd.Type, IID_PPV_ARGS(&alloc))) &&
               SUCCEEDED(device->CreateCommandList(0, qd.Type, alloc.Get(), nullptr, IID_PPV_ARGS(&list))) && SUCCEEDED(list->Close()) &&
               SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    }
    bool begin() { return SUCCEEDED(alloc->Reset()) && SUCCEEDED(list->Reset(alloc.Get(), nullptr)); }
    bool run() {
        if (FAILED(list->Close())) return false;
        ID3D12CommandList* l[] = {list.Get()};
        queue->ExecuteCommandLists(1, l);
        return SUCCEEDED(queue->Signal(fence.Get(), ++value)) && SUCCEEDED(fence->SetEventOnCompletion(value, nullptr)) && SUCCEEDED(device->GetDeviceRemovedReason());
    }
};
struct Buffer {
    ComPtr<ID3D12Resource> r; uint8_t* mem = nullptr;
    bool create(ID3D12Device* d, bool upload) {
        const D3D12_HEAP_PROPERTIES hp{upload ? D3D12_HEAP_TYPE_UPLOAD : D3D12_HEAP_TYPE_READBACK};
        D3D12_RESOURCE_DESC bd{}; bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = kSize; bd.Height = 1; bd.DepthOrArraySize = 1;
        bd.MipLevels = 1; bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        return SUCCEEDED(d->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, upload ? D3D12_RESOURCE_STATE_GENERIC_READ : D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&r))) &&
               SUCCEEDED(r->Map(0, nullptr, reinterpret_cast<void**>(&mem)));
    }
};
static void Copy(Gpu& g, Buffer& b, ID3D12Resource* tex, bool toTexture) {
    D3D12_TEXTURE_COPY_LOCATION t{tex, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX}, m{b.r.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
    m.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, W, H, 1, kPitch};
    g.states.transition(g.list.Get(), tex, toTexture ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_COPY_SOURCE);
    g.list->CopyTextureRegion(toTexture ? &t : &m, 0, 0, 0, toTexture ? &m : &t, nullptr);
    g.states.transition(g.list.Get(), tex, D3D12_RESOURCE_STATE_COMMON);
}

// a check that must hold on every frame it is asked about; reports its first miss
struct Check {
    const char* name; int asked = 0, missed = 0; std::string first;
    void operator()(bool ok, int k, const std::string& what) { ++asked; if (!ok && !missed++) first = "frame " + std::to_string(k) + ": " + what; }
};

int main() {
    Gpu g; veyra::pipeline::PushHudLock lock; veyra::pipeline::DescriptorStager stager;
    ComPtr<ID3D12Resource> tex[4];   // the two real frames by parity, then the composed frames: gate off, gate on
    Buffer real, made, off, on;
    bool ok = g.create();
    for (auto& t : tex) ok = ok && (t = veyra::pipeline::makeTexture(g.device.Get(), W, H, DXGI_FORMAT_R8G8B8A8_UNORM, true));
    ok = ok && real.create(g.device.Get(), true) && made.create(g.device.Get(), true) && off.create(g.device.Get(), false) && on.create(g.device.Get(), false) &&
         stager.initialize(g.device.Get(), 64) && lock.initialize(g.device.Get(), W, H, DXGI_FORMAT_R8G8B8A8_UNORM, 0) && lock.counting();
    if (!ok) { std::puts("FAIL WARP device, textures or HUD Lock's passes (the count included)"); return 1; }
    ID3D12Resource* reals[] = {tex[0].Get(), tex[1].Get()}; ID3D12Resource* gens[] = {tex[2].Get(), tex[3].Get()};
    lock.createViews(g.device.Get(), stager, reals, gens, 2);

    Check count{"the count and the proof are the rule's"}, bytes{"the composed frame is the rule's, byte for byte"},
        gate{"with the Auto gate off the generated frame is left as it was made"}, none{"nothing is locked without a HUD (still, starting to move, HUD gone) or after a reset"},
        around{"the picture around a HUD is never touched"}, held{"a HUD over a moving picture is held, and counted"};
    Check* const checks[] = {&count, &bytes, &gate, &none, &around, &held};
    const auto script = gold::Script();
    Bytes cur, gen;
    int pan = 0;   // real frames in a row in which the picture moves under a HUD
    const uint64_t hash = gold::Run([&](int k, const pushmpc::hud::Lock& rule, const Bytes& want, const Bytes& older) {
        if (!ok) return;
        const auto& st = script[size_t(k)];
        const unsigned parity = unsigned(k) & 1u;
        gold::Picture(st.shift, st.hud, st.drift, cur); std::memcpy(real.mem, cur.data(), kSize);
        gold::Generated(k, gen); std::memcpy(made.mem, gen.data(), kSize);
        auto* list = g.list.Get();
        ok = g.begin();
        Copy(g, real, reals[parity], true); Copy(g, made, gens[0], true); Copy(g, made, gens[1], true);
        lock.setLockCompose(false);
        ok = ok && lock.update(list, g.states, parity, st.reset) && lock.compose(list, g.states, 0, 1 - parity);
        lock.setLockCompose(true);
        ok = ok && lock.compose(list, g.states, 1, 1 - parity);
        Copy(g, off, gens[0], false); Copy(g, on, gens[1], false);
        ok = ok && g.run();
        if (!ok) { std::printf("FAIL frame %d did not run\n", k); return; }

        count(lock.lockedPixels() == rule.LockedPixels() && lock.movingPixels() == rule.MovingPixels() && lock.proofMode() == rule.ProofMode(), k,
              "locked " + std::to_string(lock.lockedPixels()) + " (rule " + std::to_string(rule.LockedPixels()) + "), moving " + std::to_string(lock.movingPixels()) + " (" +
              std::to_string(rule.MovingPixels()) + "), proof " + std::to_string(lock.proofMode()) + " (" + std::to_string(rule.ProofMode()) + ")");
        bytes(!std::memcmp(on.mem, want.data(), kSize), k, "differs");
        gate(!std::memcmp(off.mem, gen.data(), kSize), k, "changed");
        int inside = 0, outside = 0, kept = 0, hud = 0;   // pixels changed in the HUD (grown by the compose's one pixel) and around it; HUD pixels that are the older real frame's
        for (int y = 0; y < int(H); ++y)
            for (int x = 0; x < int(W); ++x) {
                const size_t i = size_t(y) * kPitch + size_t(x) * 4;
                const bool grown = st.hud && (gold::HudAt(x, y) || gold::HudAt(x - 1, y - 1) || gold::HudAt(x + 1, y + 1) || gold::HudAt(x - 1, y + 1) || gold::HudAt(x + 1, y - 1));
                if (std::memcmp(on.mem + i, gen.data() + i, 4)) ++(grown ? inside : outside);
                if (gold::HudAt(x, y)) { ++hud; kept += !std::memcmp(on.mem + i, older.data() + i, 3); }
            }
        if (!st.hud || st.reset) none(inside + outside == 0, k, std::to_string(inside + outside) + " pixels changed");
        else around(outside == 0, k, std::to_string(outside) + " pixels changed");
        auto moves = [&](size_t i) { return i && i < script.size() && script[i].hud && !script[i].reset && script[i].shift == script[i - 1].shift + 5; };
        pan = moves(size_t(k)) ? pan + 1 : 0;
        if (pan && !moves(size_t(k) + 1))   // the last frame of a pan under a HUD
            held(kept * 100 >= hud * 95 && int(lock.lockedPixels()) * 100 >= hud * 95, k,
                 std::to_string(kept) + " of " + std::to_string(hud) + " pixels held, " + std::to_string(lock.lockedPixels()) + " counted");
    });
    int failed = ok ? 0 : 1;
    for (auto* c : checks) {
        const bool pass = c->asked && !c->missed;
        failed += !pass;
        std::printf("%s %s (%d frames%s)\n", pass ? "PASS" : "FAIL", c->name, c->asked, pass ? "" : (", " + std::to_string(c->missed) + " missed; " + c->first).c_str());
    }
    std::printf("hud_lock_pass_test: %zu real frames on WARP, rule hash %016llx: %s\n", script.size(), static_cast<unsigned long long>(hash), failed ? "FAILED" : "all passed");
    return failed ? 1 : 0;
}
