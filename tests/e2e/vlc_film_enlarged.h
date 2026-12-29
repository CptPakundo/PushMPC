// vlc_film_enlarged.h: pm_vlc_film_test's eyes for the enlarged pictures (routes/vlc/pushcore_bridge/pm_enlarged.h): what an output finds on a picture's texture, and what the
// process holds of memory and handles
#pragma once
#include <wrl/client.h>
#include <psapi.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>
#include "../../platform/gpu/adapter.h"
#include "../../routes/vlc/pushcore_bridge/pm_enlarged.h"

// the enlarged picture that came on this texture, its light at the w x h places of the film's own; empty: none came
inline std::vector<uint8_t> EnlargedLuma(ID3D11DeviceContext* ctx, ID3D11Texture2D* on, int w, int h)
{
    using Microsoft::WRL::ComPtr;
    const ComPtr<pmpc::Enlarged> e = pmpc::EnlargedOf(on);
    if (!e) return {};
    pmpc::EnlargedLook l; e->Look(&l);
    ComPtr<ID3D11Resource> r; l.y->GetResource(&r);
    ComPtr<ID3D11Texture2D> t, s; r.As(&t);
    ComPtr<ID3D11Device> dev; ctx->GetDevice(&dev);
    D3D11_TEXTURE2D_DESC d; t->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(dev->CreateTexture2D(&d, nullptr, &s))) return {};
    ctx->CopyResource(s.Get(), t.Get());
    if (FAILED(ctx->Map(s.Get(), 0, D3D11_MAP_READ, 0, &m))) return {};
    std::vector<uint8_t> v; v.reserve(size_t(w) * size_t(h));
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
        const uint8_t* const row = static_cast<const uint8_t*>(m.pData) + size_t(y * 2 + 1) * l.h / size_t(2 * h) * m.RowPitch;
        const size_t c = size_t(x * 2 + 1) * l.w / size_t(2 * w);
        v.push_back(l.bits > 8 ? uint8_t(std::min(255, (reinterpret_cast<const uint16_t*>(row)[c] / 64 + 2) / 4)) : row[c]);
    }
    ctx->Unmap(s.Get(), 0);
    return v;
}

// what the bridge said at each film's close: how many films had enlarged pictures, and how many of those left some with nobody to give them back
struct Left { int films = 0, with = 0; };
inline Left LeftOver()
{
    Left l; std::error_code ec; const wchar_t* const data = _wgetenv(L"PUSHMPC_DATA_DIR"); if (!data) return l;
    for (const auto& f : std::filesystem::directory_iterator(std::filesystem::path(data) / L"logs", ec)) {
        std::ifstream in(f.path(), std::ios::binary);
        for (std::string line; std::getline(in, line);) if (line.find(" still on their way to the player's output") != std::string::npos) { ++l.films; l.with += line.find(", 0 still") == std::string::npos; }
    }
    return l;
}

// heapMb: what is in use in the heaps, which grows evenly; outsideMb: the private bytes beside that, a saw of some 40 MB where a graphics driver keeps its own; blocks: how many pieces of the
// address space there are of each size, whoever took them
struct Used { double handles = 0, heapMb = 0, outsideMb = 0, cardMb = 0; std::map<size_t, int> blocks; };
inline Used Uses(ID3D11Device* dev)
{
    constexpr double kMb = 1048576;
    Used u; DWORD handles = 0; GetProcessHandleCount(GetCurrentProcess(), &handles); u.handles = handles;
    std::vector<HANDLE> heaps(GetProcessHeaps(0, nullptr)); heaps.resize(std::min<size_t>(heaps.size(), GetProcessHeaps(DWORD(heaps.size()), heaps.data())));
    for (const HANDLE h : heaps) { HEAP_SUMMARY s{ sizeof(s) }; if (HeapSummary(h, 0, &s)) u.heapMb += double(s.cbAllocated) / kMb; }
    PROCESS_MEMORY_COUNTERS_EX m = {};
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&m), sizeof(m))) u.outsideMb = double(m.PrivateUsage) / kMb - u.heapMb;
    MEMORY_BASIC_INFORMATION b; const void* piece = nullptr; size_t size = 0; const auto whole = [&] { if (size) ++u.blocks[size]; size = 0; };
    for (const char* p = nullptr; VirtualQuery(p, &b, sizeof(b)); p = static_cast<const char*>(b.BaseAddress) + b.RegionSize) {
        if (b.State == MEM_FREE || b.Type != MEM_PRIVATE) continue;
        if (b.AllocationBase != piece) whole(), piece = b.AllocationBase;
        size += b.RegionSize;
    }
    whole();
    uint64_t budget = 0, usage = 0;
    if (pm::VideoMemoryOfDevice(dev, budget, usage)) u.cardMb = double(usage) / kMb;
    return u;
}
