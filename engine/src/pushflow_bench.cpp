// pushflow_bench.cpp: pushcore_pushFlowBench, a unit of its own (C8b, out of the core unit): its own device, queue, textures and
// PushFlow backend; from the core it reads only the module folder and the adapter by LUID (core_types.h).
#include "engine/src/core_types.h"
#include "veyra/gfx/D3D12DeviceContext.h"
#include "veyra/pipeline/GpuPassUtils.h"
#include "veyra/pushflow/PushFlowBackend.h"
#include "veyra/RuntimePaths.h"
#include "../../base/utf8.h"
#include <algorithm>
#include <cstdio>
#include <format>
#include <string>
#include <vector>

using namespace pushmpc::core;

namespace {
constexpr int kTiers = 3;                                // Fast, Balanced, Quality (PushCoreFlowBench's arrays)
constexpr DWORD kWaitMs = 60000;                         // one fence wait at most
constexpr int kTint[2][2] = { { 9, 12 }, { 8, 25 } };    // the synthetic frame's green and blue from its red: v * x / 10 + y
constexpr float kAt[2] = { 1.0f / 3.0f, 2.0f / 3.0f };   // a pair's two timed frames: the first (full pack) and a further one (time only)
constexpr double kP95 = 0.95;
constexpr int kRebuildAt = 8;                            // the rebuild's positions: i % 7 + 1 eighths
}  // namespace

extern "C" {

// PushFPS's PushFlowBench (tools/pushflow_bench/main.cpp), ported: the product's settings (static shapes, queued
// inference), synthetic textured frames shifted by 8 px, warm-up, then per pair the first generated frame (full pack)
// and one further frame (time-only pack), each bracketed by D3D12 timestamps around pack, network and rebuild.
int pushcore_pushFlowBench(uint64_t adapterLuid, const wchar_t* rootDir, PushCoreFlowBench* io) {
    if (!io || io->structSize < offsetof(PushCoreFlowBench, rebuildMsP50)) return PUSHCORE_ERROR;
    // the appended rebuild timings (PUSHCORE_FEATURE_PUSHFLOW16) only for a caller whose struct has them
    const bool wantRebuild = io->structSize >= sizeof(PushCoreFlowBench);
    for (int t = 0; t < kTiers; ++t) io->firstMsP50[t] = io->firstMsP95[t] = io->nextMsP50[t] = io->nextMsP95[t] = io->initMs[t] = -1;
    if (wantRebuild) for (int t = 0; t < kTiers; ++t) io->rebuildMsP50[t] = io->rebuildMsP95[t] = -1;
    io->adapter[0] = 0; io->note[0] = 0;
    std::string note;
    auto finish = [&](int r) { std::snprintf(io->note, sizeof(io->note), "%s", note.c_str()); return r; };
    try {
        const std::filesystem::path root = rootDir && *rootDir ? std::filesystem::path(rootDir) : moduleDirectory();
        veyra::runtime::setApplicationRootOverride(root);
        const std::wstring runtimeDir = veyra::runtime::localRuntimeDirectory().wstring();
        std::wstring why;
        if (!veyra::pushflow::runtimeInstalled(runtimeDir, &why)) { note = "PushFlow is not installed: " + pm::stored::Bytes(why); return finish(PUSHCORE_ERROR); }
        DXGI_ADAPTER_DESC1 d{};
        if (!findAdapter(adapterLuid, d)) { note = "no adapter"; return finish(PUSHCORE_ERROR); }
        std::snprintf(io->adapter, sizeof(io->adapter), "%s", pm::stored::Bytes(d.Description).c_str());
        ComPtr<IDXGIFactory6> factory; ComPtr<IDXGIAdapter1> adapter; ComPtr<ID3D12Device> device;
        if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))) || FAILED(factory->EnumAdapterByLuid(d.AdapterLuid, IID_PPV_ARGS(&adapter))) ||
            FAILED(veyra::gfx::createDeviceWithDred(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device), "pushcore PushFlow bench"))) { note = "no D3D12 device"; return finish(PUSHCORE_ERROR); }
        ComPtr<ID3D12CommandQueue> queue; ComPtr<ID3D12CommandAllocator> alloc[2]; ComPtr<ID3D12GraphicsCommandList> list;
        ComPtr<ID3D12Fence> fence; ComPtr<ID3D12QueryHeap> queries; ComPtr<ID3D12Resource> readback;
        D3D12_COMMAND_QUEUE_DESC qd{}; qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (FAILED(device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)))) return finish(PUSHCORE_ERROR);
        for (auto& a : alloc) if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a)))) return finish(PUSHCORE_ERROR);
        if (FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc[0].Get(), nullptr, IID_PPV_ARGS(&list))) || FAILED(list->Close())) return finish(PUSHCORE_ERROR);
        if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) return finish(PUSHCORE_ERROR);
        D3D12_QUERY_HEAP_DESC qh{}; qh.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP; qh.Count = 8;
        if (FAILED(device->CreateQueryHeap(&qh, IID_PPV_ARGS(&queries)))) return finish(PUSHCORE_ERROR);
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC bd{}; bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = 64; bd.Height = 1; bd.DepthOrArraySize = 1;
        bd.MipLevels = 1; bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback)))) return finish(PUSHCORE_ERROR);
        uint64_t frequency = 1; queue->GetTimestampFrequency(&frequency);
        HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        uint64_t value = 0; int current = 0;
        auto begin = [&] { current ^= 1; return SUCCEEDED(alloc[current]->Reset()) && SUCCEEDED(list->Reset(alloc[current].Get(), nullptr)); };
        auto submit = [&] { if (FAILED(list->Close())) return false; ID3D12CommandList* l[] = {list.Get()}; queue->ExecuteCommandLists(1, l); return SUCCEEDED(queue->Signal(fence.Get(), ++value)); };
        auto wait = [&] { if (fence->GetCompletedValue() < value) { fence->SetEventOnCompletion(value, event); WaitForSingleObject(event, kWaitMs); } return fence->GetCompletedValue() >= value; };
        const uint32_t w = std::clamp<uint32_t>(io->width ? io->width : 3840, 64, 7680), h = std::clamp<uint32_t>(io->height ? io->height : 2160, 64, 4320);
        auto frameTexture = [&](double shift) -> ComPtr<ID3D12Resource> {
            auto tex = veyra::pipeline::makeTexture(device.Get(), w, h, DXGI_FORMAT_R8G8B8A8_UNORM, false);
            const UINT pitch = (w * 4 + 255) & ~255u;
            auto upload = veyra::pipeline::makeUploadBuffer(device.Get(), uint64_t(pitch) * h);
            if (!tex || !upload) return nullptr;
            uint8_t* mapped = nullptr;
            upload->Map(0, nullptr, reinterpret_cast<void**>(&mapped));
            for (uint32_t y = 0; y < h; ++y)
                for (uint32_t x = 0; x < w; ++x) {
                    uint8_t* p = mapped + size_t(y) * pitch + size_t(x) * 4;
                    const double u = x - shift;
                    const uint32_t hsh = uint32_t(int64_t(u) * 73856093) ^ (y * 19349663u);
                    const int v = 60 + int((hsh ^ (hsh >> 13)) * 1274126177u >> 25);
                    p[0] = uint8_t(v); p[1] = uint8_t(v * kTint[0][0] / 10 + kTint[0][1]); p[2] = uint8_t(v * kTint[1][0] / 10 + kTint[1][1]); p[3] = 255;
                }
            upload->Unmap(0, nullptr);
            if (!begin()) return nullptr;
            D3D12_TEXTURE_COPY_LOCATION from{}, to{};
            from.pResource = upload.Get(); from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            from.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, w, h, 1, pitch};
            to.pResource = tex.Get(); to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            D3D12_RESOURCE_BARRIER b{}; b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; b.Transition.pResource = tex.Get();
            b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            b.Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON; b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
            list->ResourceBarrier(1, &b);
            list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
            b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST; b.Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            list->ResourceBarrier(1, &b);
            if (!submit() || !wait()) return nullptr;
            return tex;
        };
        auto a = frameTexture(0), b = frameTexture(8);
        auto output = veyra::pipeline::makeTexture(device.Get(), w, h, DXGI_FORMAT_R8G8B8A8_UNORM, false);
        if (!a || !b || !output) { CloseHandle(event); note = "textures failed"; return finish(PUSHCORE_ERROR); }
        const int pairs = int(std::clamp<uint32_t>(io->pairs ? io->pairs : 12, 2, 200));
        const uint32_t mask = io->tierMask ? io->tierMask : 7u;
        const char* tierName[] = {"Fast", "Balanced", "Quality"};
        bool any = false;
        for (uint32_t tier = 0; tier < kTiers; ++tier) {
            if (!(mask & (1u << tier))) continue;
            if (device->GetDeviceRemovedReason() != S_OK) { note += "device removed; "; break; }
            veyra::pushflow::PushFlowBackend flow;
            const auto t0 = Clock::now();
            if (!flow.initialize(device.Get(), queue.Get(), runtimeDir, w, h, DXGI_FORMAT_R8G8B8A8_UNORM, veyra::pushflow::Encoding::Encoded, tier)) {
                note += std::format("{}: did not start; ", tierName[tier]);
                continue;
            }
            io->initMs[tier] = msSince(t0);
            std::vector<double> first, next;
            bool outputState = false, good = true;
            auto one = [&](float t, bool timeOnly, std::vector<double>* into) {
                if (!begin()) return false;
                list->EndQuery(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0);
                if (!flow.pack(list.Get(), a.Get(), b.Get(), t, timeOnly)) return false;
                if (!submit() || !flow.infer() || !begin()) return false;
                D3D12_RESOURCE_BARRIER bar{}; bar.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; bar.Transition.pResource = output.Get();
                bar.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                if (!outputState) { bar.Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON; bar.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST; list->ResourceBarrier(1, &bar); outputState = true; }
                if (!flow.resolve(list.Get(), a.Get(), b.Get(), output.Get())) return false;
                list->EndQuery(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1);
                list->ResolveQueryData(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, readback.Get(), 0);
                if (!submit() || !wait()) return false;
                if (into) {
                    uint64_t* ts = nullptr;
                    readback->Map(0, nullptr, reinterpret_cast<void**>(&ts));
                    into->push_back(double(ts[1] - ts[0]) * 1000.0 / double(frequency));
                    const D3D12_RANGE none{0, 0}; readback->Unmap(0, &none);
                }
                return true;
            };
            for (int i = 0; i < 4 && good; ++i) good = one(0.5f, false, nullptr);   // warm-up
            for (int i = 0; i < pairs && good; ++i) { good = one(kAt[0], false, &first) && one(kAt[1], true, &next); }
            if (!good || first.empty()) { note += std::format("{}: a run failed; ", tierName[tier]); continue; }
            auto pct = [](std::vector<double> v, double p) { std::sort(v.begin(), v.end()); return v[std::min(v.size() - 1, size_t(p * double(v.size() - 1) + 0.5))]; };
            io->firstMsP50[tier] = pct(first, 0.5); io->firstMsP95[tier] = pct(first, kP95);
            io->nextMsP50[tier] = pct(next, 0.5); io->nextMsP95[tier] = pct(next, kP95);
            // flow once (PUSHCORE_FEATURE_PUSHFLOW16): a frame rebuilt from the last run's grids, no network
            if (wantRebuild && flow.status().grids) {
                std::vector<double> rebuild;
                for (int i = 0; i < pairs && good; ++i) {
                    good = begin();
                    if (!good) break;
                    list->EndQuery(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0);
                    good = flow.resolveAt(list.Get(), a.Get(), b.Get(), output.Get(), float(i % (kRebuildAt - 1) + 1) / float(kRebuildAt), 0.5f);
                    list->EndQuery(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1);
                    list->ResolveQueryData(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, readback.Get(), 0);
                    good = submit() && wait() && good;
                    if (!good) break;
                    uint64_t* ts = nullptr;
                    readback->Map(0, nullptr, reinterpret_cast<void**>(&ts));
                    rebuild.push_back(double(ts[1] - ts[0]) * 1000.0 / double(frequency));
                    const D3D12_RANGE none{0, 0}; readback->Unmap(0, &none);
                }
                if (!rebuild.empty()) { io->rebuildMsP50[tier] = pct(rebuild, 0.5); io->rebuildMsP95[tier] = pct(rebuild, kP95); }
                good = true;   // a failed rebuild run leaves the first/next results of this tier standing
            }
            note += std::format("{}: {} {}; ", tierName[tier], flow.status().model, flow.status().precision);
            any = true;
        }
        CloseHandle(event);
        return finish(any ? PUSHCORE_OK : PUSHCORE_ERROR);
    } catch (const std::exception& e) { note = std::string("exception: ") + e.what(); return finish(PUSHCORE_ERROR); }
    catch (...) { note = "exception"; return finish(PUSHCORE_ERROR); }
}

}  // extern "C"
