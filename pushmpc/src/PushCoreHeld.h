// PushMPC: the held-frame test on pushcore's ingress (our own; not part of PushFPS). One D3D11 compute pass per source
// frame, on the caller's device, compares the luma of the new ingress slot with the one before it: the picture is
// cut into cells of f x f pixels (f = width / 480, at least 2: 4 at 1080p, 8 at 4K), each cell's mean is compared,
// and the pass sums the result into counters (HeldFrames.h DiffStats). Cell means average away grain and
// compression noise (a 4x4 mean moves well under one code on a repeated drawing) while a moving line of a drawing
// shifts the mean of every cell it crosses by tens of codes. A thread group collects its 8x8 cells in group memory,
// one thread sums them and adds them to the counters with one atomic each. P40: that thread also fits the group's 8 x 8
// cells of this frame from the frame before with their own gain and offset (least squares) and counts the full groups
// whose fit leaves more than kLocalResidualCodes rms: a brightness-independent "did structure move here" (a lighting
// change on a still picture leaves it at the noise; moved or new structure raises it; a flat block stays low).
// No CPU wait in the pass: the counters are copied into one of 8 staging buffers and read back later (the frame waits
// in pushcore's pending queue meanwhile; a read only waits when the queue would otherwise grow). Recorded on a deferred
// context and executed with RestoreContextState, as the deband pass is, so the shared immediate context keeps its state.
#pragma once
#include <windows.h>
#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>

#include "HeldFrames.h"

namespace pushmpc {

inline constexpr const char* kHeldHlsl = R"HLSL(
cbuffer Params : register(b0)
{
    uint2 cells;       // cells across, down
    uint cellSize;     // f: pixels per cell side
    uint pad;
};
Texture2D<float> cur : register(t0);
Texture2D<float> prev : register(t1);
Texture2D<float2> curUV : register(t2);         // the current frame's chroma plane (half size)
RWByteAddressBuffer counters : register(u0);   // 0 cells, 1 max, 2..5 over 2/4/8/16 codes, 6 sum, 7 sum of the cell means (1/16 code),
                                               // 8 full 8 x 8 groups, 9 of them moved (P40: local gain / offset fit residual > 4 codes rms)
RWStructuredBuffer<float> grid : register(u1);  // the current frame's cell means (codes), cells.x * cells.y (region tracking)
RWStructuredBuffer<uint> aux : register(u2);    // per cell: bits 0-9 the largest 2x2 sub-cell change x 4 (codes), 10-20 Cb x 8, 21-31 Cr x 8

groupshared uint sQ[64];
groupshared uint sIn[64];
groupshared uint sM[64];
groupshared float sA[64];   // P40: the cell means of this frame and the frame before (codes)
groupshared float sB[64];

[numthreads(8, 8, 1)]
void CS_Held(uint3 id : SV_DispatchThreadID, uint gi : SV_GroupIndex)
{
    uint q = 0, inside = 0, mq = 0;
    float ca0 = 0, cb0 = 0;
    if (id.x < cells.x && id.y < cells.y) {
        const int2 o = int2(id.xy * cellSize);
        float a = 0, b = 0;
        float4 sa = 0, sb = 0, sn = 0;   // the four sub-cells (a thin line that moves inside the cell leaves its mean as it is)
        for (uint y = 0; y < cellSize; ++y)
            for (uint x = 0; x < cellSize; ++x) {
                const float ca = cur.Load(int3(o + int2(x, y), 0)), cb = prev.Load(int3(o + int2(x, y), 0));
                a += ca; b += cb;
                const bool rt = x * 2 >= cellSize, bt = y * 2 >= cellSize;
                const float4 sel = float4(!rt && !bt, rt && !bt, !rt && bt, rt && bt);
                sa += sel * ca; sb += sel * cb; sn += sel;
            }
        ca0 = a * 255.0 / float(cellSize * cellSize); cb0 = b * 255.0 / float(cellSize * cellSize);
        const float codes = abs(a - b) * 255.0 / float(cellSize * cellSize);
        q = uint(codes * 16.0 + 0.5);
        inside = 1;
        grid[id.y * cells.x + id.x] = a * 255.0 / float(cellSize * cellSize);
        mq = uint(a * 255.0 * 16.0 / float(cellSize * cellSize) + 0.5);
        const float subMax = max(max(abs(sa.x - sb.x) / sn.x, abs(sa.y - sb.y) / sn.y), max(abs(sa.z - sb.z) / sn.z, abs(sa.w - sb.w) / sn.w)) * 255.0;
        const uint cs = max(1u, cellSize / 2);
        const int2 oc = o / 2;
        float2 uv = 0;
        for (uint cy = 0; cy < cs; ++cy) for (uint cx = 0; cx < cs; ++cx) uv += curUV.Load(int3(oc + int2(cx, cy), 0));
        uv *= 255.0 / float(cs * cs);
        aux[id.y * cells.x + id.x] = min(uint(subMax * 4.0 + 0.5), 1023u) | (min(uint(uv.x * 8.0 + 0.5), 2047u) << 10) | (min(uint(uv.y * 8.0 + 0.5), 2047u) << 21);
    }
    sQ[gi] = q; sIn[gi] = inside; sM[gi] = mq; sA[gi] = ca0; sB[gi] = cb0;
    GroupMemoryBarrierWithGroupSync();
    if (gi == 0) {
        uint n = 0, mx = 0, sum = 0, o0 = 0, o1 = 0, o2 = 0, o3 = 0, ms = 0;
        for (uint i = 0; i < 64; ++i) {
            if (!sIn[i]) continue;
            const uint v = sQ[i];
            n += 1; mx = max(mx, v); sum += v; ms += sM[i];
            o0 += v > 32 ? 1 : 0; o1 += v > 64 ? 1 : 0; o2 += v > 128 ? 1 : 0; o3 += v > 256 ? 1 : 0;
        }
        // P40: the local fit (full groups only: the offline replica crops to whole 8 x 8 blocks): this frame (sA) from
        // the frame before (sB), residual = var(a) - cov(a, b)^2 / var(b); a flat frame before (var < 1e-4) leaves var(a)
        uint full = 0, moved = 0;
        if (n == 64) {
            float ma = 0, mb = 0;
            for (uint k = 0; k < 64; ++k) { ma += sA[k]; mb += sB[k]; }
            ma /= 64.0; mb /= 64.0;
            float va = 0, vb = 0, cv = 0;
            for (uint k2 = 0; k2 < 64; ++k2) { const float da = sA[k2] - ma, db = sB[k2] - mb; va += da * da; vb += db * db; cv += da * db; }
            va /= 64.0; vb /= 64.0; cv /= 64.0;
            const float ssr = vb > 1e-4 ? va - cv * cv / vb : va;
            full = 1; moved = ssr > 16.0 ? 1 : 0;   // kLocalResidualCodes = 4: 4^2
        }
        uint d;
        counters.InterlockedAdd(0, n, d);
        counters.InterlockedMax(4, mx, d);
        counters.InterlockedAdd(8, o0, d);
        counters.InterlockedAdd(12, o1, d);
        counters.InterlockedAdd(16, o2, d);
        counters.InterlockedAdd(20, o3, d);
        counters.InterlockedAdd(24, sum, d);
        counters.InterlockedAdd(28, ms, d);
        if (full) { counters.InterlockedAdd(32, full, d); counters.InterlockedAdd(36, moved, d); }
    }
}
)HLSL";

class HeldDetector {
public:
    static constexpr uint32_t kResults = 8;
    static constexpr uint32_t kMaxCells = 512 * 320;   // f = width / 480: about 480 x 270 cells at 16:9
    static constexpr uint32_t kCounters = 12, kCounterBytes = kCounters * 4;   // 10 used (P40: 8 full groups, 9 moved), 16-byte multiple
    bool init(ID3D11Device* device)
    {
        dev_ = device;
        if (FAILED(dev_.As(&dev3_))) return failWith("no ID3D11Device3 (plane views)");
        Microsoft::WRL::ComPtr<ID3DBlob> cs, err;
        if (FAILED(D3DCompile(kHeldHlsl, std::strlen(kHeldHlsl), "PushMpcHeld", nullptr, nullptr, "CS_Held", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &cs, &err)))
            return failWith(std::string("compile CS_Held: ") + (err ? static_cast<const char*>(err->GetBufferPointer()) : "?"));
        if (FAILED(dev_->CreateComputeShader(cs->GetBufferPointer(), cs->GetBufferSize(), nullptr, &cs_))) return failWith("CreateComputeShader");
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = 16; bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(dev_->CreateBuffer(&bd, nullptr, &cb_))) return failWith("CreateBuffer(constants)");
        bd = {};
        bd.ByteWidth = kCounterBytes; bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_UNORDERED_ACCESS; bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
        if (FAILED(dev_->CreateBuffer(&bd, nullptr, &counters_))) return failWith("CreateBuffer(counters)");
        D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
        ud.Format = DXGI_FORMAT_R32_TYPELESS; ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        ud.Buffer.FirstElement = 0; ud.Buffer.NumElements = kCounters; ud.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
        if (FAILED(dev_->CreateUnorderedAccessView(counters_.Get(), &ud, &uav_))) return failWith("CreateUnorderedAccessView(counters)");
        bd = {};
        bd.ByteWidth = kCounterBytes; bd.Usage = D3D11_USAGE_STAGING; bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        for (auto& r : results_) if (FAILED(dev_->CreateBuffer(&bd, nullptr, &r.staging))) return failWith("CreateBuffer(staging)");
        // the cell grid (structured, up to kMaxCells floats) and its staging copies
        bd = {};
        bd.ByteWidth = kMaxCells * 4; bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; bd.StructureByteStride = 4;
        if (FAILED(dev_->CreateBuffer(&bd, nullptr, &grid_))) return failWith("CreateBuffer(grid)");
        D3D11_UNORDERED_ACCESS_VIEW_DESC gu{};
        gu.Format = DXGI_FORMAT_UNKNOWN; gu.ViewDimension = D3D11_UAV_DIMENSION_BUFFER; gu.Buffer.NumElements = kMaxCells;
        if (FAILED(dev_->CreateUnorderedAccessView(grid_.Get(), &gu, &gridUav_))) return failWith("CreateUnorderedAccessView(grid)");
        bd = {};
        bd.ByteWidth = kMaxCells * 4; bd.Usage = D3D11_USAGE_STAGING; bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        for (auto& r : results_) if (FAILED(dev_->CreateBuffer(&bd, nullptr, &r.gridStaging))) return failWith("CreateBuffer(grid staging)");
        // the extras (sub-cells, chroma): one uint per cell, and their staging copies
        bd = {};
        bd.ByteWidth = kMaxCells * 4; bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; bd.StructureByteStride = 4;
        if (FAILED(dev_->CreateBuffer(&bd, nullptr, &aux_))) return failWith("CreateBuffer(aux)");
        if (FAILED(dev_->CreateUnorderedAccessView(aux_.Get(), &gu, &auxUav_))) return failWith("CreateUnorderedAccessView(aux)");
        bd = {};
        bd.ByteWidth = kMaxCells * 4; bd.Usage = D3D11_USAGE_STAGING; bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        for (auto& r : results_) if (FAILED(dev_->CreateBuffer(&bd, nullptr, &r.auxStaging))) return failWith("CreateBuffer(aux staging)");
        if (FAILED(dev_->CreateDeferredContext(0, &deferred_))) return failWith("CreateDeferredContext");
        ready_ = true;
        return true;
    }
    bool ready() const { return ready_; }
    const std::string& why() const { return why_; }
    void forgetViews() { views_.clear(); uvViews_.clear(); }

    // Records "compare cur with prev" into result `index` (mod kResults). Both are ingress textures (NV12 / P010).
    bool run(ID3D11DeviceContext* imm, ID3D11Texture2D* cur, ID3D11Texture2D* prev, uint32_t width, uint32_t height, uint64_t index)
    {
        if (!ready_ || !cur || !prev) return false;
        ID3D11ShaderResourceView* a = view(cur);
        ID3D11ShaderResourceView* b = view(prev);
        ID3D11ShaderResourceView* c = view(cur, 1);
        if (!a || !b || !c) return false;
        const uint32_t f = std::max<uint32_t>(2, (width + 479) / 480);
        const uint32_t cx = width / f, cy = height / f;
        if (!cx || !cy || uint64_t(cx) * cy > kMaxCells) return false;
        const uint32_t params[4] = { cx, cy, f, 0 };
        imm->UpdateSubresource(cb_.Get(), 0, nullptr, params, 0, 0);
        const UINT zero[4] = { 0, 0, 0, 0 };
        deferred_->ClearUnorderedAccessViewUint(uav_.Get(), zero);
        ID3D11ShaderResourceView* srv[] = { a, b, c };
        ID3D11UnorderedAccessView* uav[] = { uav_.Get(), gridUav_.Get(), auxUav_.Get() };
        ID3D11Buffer* cb[] = { cb_.Get() };
        deferred_->CSSetShaderResources(0, 3, srv);
        deferred_->CSSetUnorderedAccessViews(0, 3, uav, nullptr);
        deferred_->CSSetConstantBuffers(0, 1, cb);
        deferred_->CSSetShader(cs_.Get(), nullptr, 0);
        deferred_->Dispatch((cx + 7) / 8, (cy + 7) / 8, 1);
        auto& r = results_[index % kResults];
        deferred_->CopyResource(r.staging.Get(), counters_.Get());
        deferred_->CopyResource(r.gridStaging.Get(), grid_.Get());
        deferred_->CopyResource(r.auxStaging.Get(), aux_.Get());
        r.cx = cx; r.cy = cy; r.cell = f;
        Microsoft::WRL::ComPtr<ID3D11CommandList> list;
        if (FAILED(deferred_->FinishCommandList(FALSE, &list))) return false;
        imm->ExecuteCommandList(list.Get(), TRUE);
        r.pending = true; r.index = index;
        return true;
    }
    // Result `index` is recorded and not read yet (a read without a wait can then only answer "not done yet")
    bool pending(uint64_t index) const { const auto& r = results_[index % kResults]; return r.pending && r.index == index; }
    // Reads result `index`; false = not there (never recorded, overwritten) or not done yet when !wait.
    bool read(ID3D11DeviceContext* imm, uint64_t index, held::DiffStats& out, bool wait, held::CellGrid* grid = nullptr)
    {
        auto& r = results_[index % kResults];
        if (!r.pending || r.index != index) return false;
        D3D11_MAPPED_SUBRESOURCE m{};
        const HRESULT hr = imm->Map(r.staging.Get(), 0, D3D11_MAP_READ, wait ? 0 : D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
        if (hr == DXGI_ERROR_WAS_STILL_DRAWING) return false;
        if (FAILED(hr)) { r.pending = false; out = {}; out.valid = false; return true; }   // answered: not comparable
        uint32_t c[kCounters]; std::memcpy(c, m.pData, sizeof(c));
        imm->Unmap(r.staging.Get(), 0);
        r.pending = false;
        out = {};
        out.cells = c[0]; out.maxQ = c[1];
        for (int i = 0; i < 4; ++i) out.over[i] = c[2 + i];
        out.sumQ = c[6];
        out.sumMean = c[7];
        out.blocks = c[8]; out.blocksMoved = c[9];
        out.valid = out.cells > 0;
        if (grid) {
            grid->w = r.cx; grid->h = r.cy; grid->cell = r.cell; grid->v.assign(size_t(r.cx) * r.cy, 0.f);
            D3D11_MAPPED_SUBRESOURCE g{};
            if (SUCCEEDED(imm->Map(r.gridStaging.Get(), 0, D3D11_MAP_READ, 0, &g))) { std::memcpy(grid->v.data(), g.pData, grid->v.size() * 4); imm->Unmap(r.gridStaging.Get(), 0); }
            else grid->v.clear();
            grid->sub.clear(); grid->cb.clear(); grid->cr.clear();
            D3D11_MAPPED_SUBRESOURCE x{};
            if (grid->ok() && SUCCEEDED(imm->Map(r.auxStaging.Get(), 0, D3D11_MAP_READ, 0, &x))) { grid->unpackAux(static_cast<const uint32_t*>(x.pData)); imm->Unmap(r.auxStaging.Get(), 0); }
        }
        return true;
    }

private:
    bool failWith(std::string w) { why_ = std::move(w); ready_ = false; return false; }
    // plane 0: luma (R8 / R16), plane 1: chroma (R8G8 / R16G16)
    ID3D11ShaderResourceView* view(ID3D11Texture2D* t, UINT plane = 0)
    {
        auto& map = plane ? uvViews_ : views_;
        auto it = map.find(t);
        if (it != map.end()) return it->second.Get();
        D3D11_TEXTURE2D_DESC d{}; t->GetDesc(&d);
        const bool nv12 = d.Format == DXGI_FORMAT_NV12;
        D3D11_SHADER_RESOURCE_VIEW_DESC1 sv{};
        sv.Format = plane ? (nv12 ? DXGI_FORMAT_R8G8_UNORM : DXGI_FORMAT_R16G16_UNORM) : (nv12 ? DXGI_FORMAT_R8_UNORM : DXGI_FORMAT_R16_UNORM);
        sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        sv.Texture2D.MipLevels = 1; sv.Texture2D.PlaneSlice = plane;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView1> s;
        if (FAILED(dev3_->CreateShaderResourceView1(t, &sv, &s))) { failWith(plane ? "chroma plane SRV" : "luma plane SRV"); return nullptr; }
        if (map.size() > 32) map.clear();
        map[t] = s;
        return s.Get();
    }
    struct Result { Microsoft::WRL::ComPtr<ID3D11Buffer> staging, gridStaging, auxStaging; bool pending = false; uint64_t index = 0; uint32_t cx = 0, cy = 0, cell = 0; };
    Microsoft::WRL::ComPtr<ID3D11Device> dev_;
    Microsoft::WRL::ComPtr<ID3D11Device3> dev3_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> deferred_;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> cs_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> cb_, counters_;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> uav_, gridUav_, auxUav_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> grid_, aux_;
    std::array<Result, kResults> results_{};
    std::unordered_map<ID3D11Texture2D*, Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>> views_, uvViews_;
    bool ready_ = false;
    std::string why_;
};

}  // namespace pushmpc
