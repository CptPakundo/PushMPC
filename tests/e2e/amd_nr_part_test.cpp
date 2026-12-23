// amd_nr_part: Neural Rendering on AMD cards as the graph meets it, through its part, on Windows' software adapter and the engine's own
// stand-in runtime (identity copy, no network, no HIP): what a PC without the files or with a HIP that fails gets, and what becomes of a
// picture left half done.
#include "../contract/logic_test.h"
#include "engine/tools/warp_adapter.h"
#include "pushmpc/method_host.h"
#include "veyra/pipeline/AmdHipPreflight.h"
#include "veyra/pipeline/LmxxfNrBackend.h"
#include <d3d12.h>
#include <filesystem>

namespace fs = std::filesystem;
using namespace pushmpc::parts;
using Microsoft::WRL::ComPtr;
using veyra::pipeline::LmxxfNrBackend;
using veyra::pipeline::amdhip::setPreflightExecutable;

LOGIC_MODULE(amd_nr_part)
{
    if (const std::string only = logic_test::Option("part"); !only.empty() && only != "core-amd-nr") return logic_test::Skip(lt_counts_, "core-amd-nr is not in this build");
    wchar_t self[MAX_PATH * 4]{};
    GetModuleFileNameW(nullptr, self, DWORD(std::size(self)));
    const fs::path here = fs::path(self).parent_path(), runtime = here.parent_path() / L"lmxxf-test-runtime";
    const std::wstring nowhere = (here / L"no files").wstring();
    ComPtr<ID3D12Device> device; ComPtr<ID3D12CommandQueue> queue; ComPtr<ID3D12CommandAllocator> allocator; ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Resource> color, out;
    const D3D12_COMMAND_QUEUE_DESC direct{};
    D3D12_HEAP_PROPERTIES heap{}; heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC d{D3D12_RESOURCE_DIMENSION_TEXTURE2D, 0, 128, 72, 1, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, {1, 0}, D3D12_TEXTURE_LAYOUT_UNKNOWN, D3D12_RESOURCE_FLAG_NONE};
    const auto warp = WarpAdapter();
    const bool up = warp && SUCCEEDED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))) && SUCCEEDED(device->CreateCommandQueue(&direct, IID_PPV_ARGS(&queue))) &&
        SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))) &&
        SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list))) &&
        SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&color))) &&
        SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&out)));
    CHECK_MSG(up, "no D3D12 device, list and pictures on WARP");
    if (!up) return;
    const auto opened = [&](LmxxfNrBackend& nr, const fs::path& files) { return nr.open(files, device.Get(), queue.Get(), 0x1002, true); };

    LmxxfNrBackend refused;
    CHECK_MSG(!opened(refused, nowhere) && !refused.error().empty() && !refused.ready(), "opened without its runtime");
    SetEnvironmentVariableW(L"VEYRA_TEST_AMD_HIP_DLL", L"no-such-hip.dll");
    setPreflightExecutable((here / L"pushcore_hip_preflight.exe").wstring());
    CHECK_MSG(!opened(refused, runtime) && !refused.error().empty(), "opened although the HIP try-out program failed");
    setPreflightExecutable(L"");

    auto nr = std::make_unique<LmxxfNrBackend>();
    CHECK_MSG(opened(*nr, runtime), "the stand-in runtime: %s", nr->error().c_str());
    if (!nr->ready()) return;
    const auto picture = [&](uint64_t frame) {
        return nr->recordInputs(list.Get(), color.Get(), frame, false, 1) && !nr->idle() && nr->enqueue() && nr->recordOutputs(list.Get(), out.Get()) && nr->retireSubmitted() && nr->idle();
    };
    CHECK(nr->idle() && nr->admits(1920, 1080) && !nr->admits(3840, 2160));
    CHECK_MSG(picture(1), "one picture: %s", nr->error().c_str());
    CHECK(nr->recordInputs(list.Get(), color.Get(), 2, false, 1) && !nr->idle());   // left half done, as a failed frame leaves it
    const auto key = nr->parkKey();
    const LmxxfNrBackend* same = nr.get();
    CHECK(LmxxfNrBackend::park(std::move(nr)));
    nr = LmxxfNrBackend::takeParked(key);
    CHECK_MSG(nr && nr.get() == same && nr->idle() && picture(3), "a session parked with a picture left half done");
    CHECK(LmxxfNrBackend::park(std::move(nr)) && !LmxxfNrBackend::takeParked({key.device, key.queue, key.directory, !key.performance}) && !LmxxfNrBackend::takeParked(key));
}
