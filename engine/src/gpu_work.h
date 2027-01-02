// gpu_work.h: the two devices with their fences, and what a stage that works on the graph's queue asks of them: was the call right (a lost device is
// noticed there), is a command list's allocator free again, a texture of the graph on the host's device. A stage is given this, never the core.
#pragma once
#include "engine/src/core_device.h"
#include "engine/src/FenceWait.h"   // P71: CPU fence waits decide by the completed value, not by the shared event
#include "veyra/Log.h"
#include <chrono>
#include <format>
#include <string>
#include <unordered_map>

namespace pushmpc::core {

// the D3D11 texture of a graph frame (DIRECT egress): found, or opened once and kept until the egress build; false = not opened
// (logged); forget = the egress build or teardown drops them all. The seam every stage asks (the contract test answers it without a device)
struct DirectOpen {
    virtual bool direct(ID3D12Resource* r, ID3D11Texture2D*& t) = 0;
    virtual void forget() = 0;
protected:
    ~DirectOpen() = default;
};

struct GpuWork : Device11, Device12, Fences12, DirectOpen {
    std::string error;   // the last failure (pushcore_lastError)
    double openTime(bool reset) { const double ms = openMs; if (reset) openMs = 0; return ms; }   // P419: the poll's start resets

    int fail(std::string message) {
        error = std::move(message);
        if (checkDeviceLost()) error = "device lost: " + error;
        veyra::log::error("pushcore", error);
        return deviceLost ? PUSHCORE_DEVICE_LOST : PUSHCORE_ERROR;
    }
    // P71 (Veyra 2.2.3 FenceEventWait): pushcore's CPU waits on the shared auto-reset waitEvent (FenceWait.h). A wake is
    // no proof: an earlier poll wait that timed out leaves its registration armed and sets the event later. The completed
    // value decides; 25 ms slices notice a removed device at once instead of after 10 s.
    pushmpc::fence::Wait waitFence(ID3D12Fence* f, uint64_t value, DWORD ms) {
        player.waits("a fence of the graph's queue");
        return pushmpc::fence::WaitFor(f, waitEvent, value, ms, pushmpc::fence::AliveOf(ctx.initialized() ? ctx.device() : nullptr));
    }
    // A command allocator may be reset once the fence value of its last list is reached. false = not reached in 10 s, or
    // the device is lost: the allocator is NOT reset (the GPU may still execute its lists) and the caller fails the call.
    bool allocatorFree(uint64_t value, const char* what) {
        if (!value) return true;
        const auto w = waitFence(fence12.Get(), value, 10000);
        if (w == pushmpc::fence::Wait::Done) return true;
        if (w == pushmpc::fence::Wait::Lost) checkDeviceLost();
        veyra::log::error("pushcore", std::format("{}: the wait for fence value {} {} (completed {}): its allocator is not reset", what, value,
                                                  pushmpc::fence::WaitName(w), fence12->GetCompletedValue()));
        return false;
    }
    // TDR or driver reset: either device reports a removed reason.
    bool checkDeviceLost() {
        if (deviceLost) return true;
        HRESULT r12 = S_OK, r11 = S_OK;
        if (ctx.initialized() && ctx.device()) r12 = ctx.device()->GetDeviceRemovedReason();
        if (d11) r11 = d11->GetDeviceRemovedReason();
        if (FAILED(r12) || FAILED(r11)) {
            deviceLost = true;
            veyra::log::error("pushcore", std::format("device removed: D3D12 reason 0x{:08X}, D3D11 reason 0x{:08X}", unsigned(r12), unsigned(r11)));
        }
        return deviceLost;
    }
    bool hrFail(HRESULT hr, const char* what) {
        if (SUCCEEDED(hr)) return false;
        fail(std::format("{} failed hr=0x{:08X}", what, unsigned(hr)));
        return true;
    }
    bool direct(ID3D12Resource* r, ID3D11Texture2D*& t) override {
        if (const auto it = opened.find(r); it != opened.end()) { t = it->second.Get(); return true; }
        const auto t0 = std::chrono::steady_clock::now(); HANDLE h = nullptr;
        HRESULT hr = ctx.device()->CreateSharedHandle(r, nullptr, GENERIC_ALL, nullptr, &h);
        if (hrFail(hr, "D3D12 CreateSharedHandle(graph output)")) return false;
        ComPtr<ID3D11Texture2D> o;
        hr = d11_1->OpenSharedResource1(h, IID_PPV_ARGS(&o));
        CloseHandle(h);
        openMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (hrFail(hr, "D3D11 OpenSharedResource1(graph output)")) return false;
        t = o.Get();
        opened.emplace(r, std::move(o));
        return true;
    }
    void forget() override { opened.clear(); }
    uint64_t freeVideoMemory() const { uint64_t b = 0, u = 0; return ctx.videoMemoryInfo(b, u) && b > u ? b - u : 0; }
    static void barrier(ID3D12GraphicsCommandList* l, ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) {
        D3D12_RESOURCE_BARRIER x{}; x.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; x.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, a, b};
        l->ResourceBarrier(1, &x);
    }
private:
    std::unordered_map<ID3D12Resource*, ComPtr<ID3D11Texture2D>> opened;  // direct: graph pool in D3D11
    double openMs = 0;   // P419: the time of the actual opens (not the found ones); openTime reads and resets it
};

}  // namespace pushmpc::core
