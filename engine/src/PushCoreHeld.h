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
#include "d3d11_built.h"   // the shaders as bytecode (generated, shaders/d3d11.cmake)
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>

#include "../../logic/picture/HeldFrames.h"

namespace pushmpc {

class HeldDetector {
public:
    static constexpr uint32_t kResults = 8;
    static constexpr uint32_t kMaxCells = 512 * 320;   // f = width / 480: about 480 x 270 cells at 16:9
    static constexpr uint32_t kCounters = 12, kCounterBytes = kCounters * 4;   // 10 used (P40: 8 full groups, 9 moved), 16-byte multiple
    bool init(ID3D11Device* device)
    {
        dev_ = device;
        if (FAILED(dev_.As(&dev3_))) return failWith("no ID3D11Device3 (plane views)");
        HRESULT hr = S_OK;
        if (const char* e = shaders::Create(dev_.Get(), {{&cs_, &shaders::built::CS_Held}}, hr)) return failWith(shaders::Failed(e, hr));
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
        const bool there = fetch(imm, index, out, wait, grid);
        if (there && grid) unpack(*grid);
        return there;
    }
    // ... in two steps: what needs the context, then what does not
    void unpack(held::CellGrid& grid) const { if (grid.ok() && !auxWords_.empty()) grid.unpackAux(auxWords_.data()); }
    bool fetch(ID3D11DeviceContext* imm, uint64_t index, held::DiffStats& out, bool wait, held::CellGrid* grid = nullptr)
    {
        auxWords_.clear();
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
            if (grid->ok() && SUCCEEDED(imm->Map(r.auxStaging.Get(), 0, D3D11_MAP_READ, 0, &x))) { const auto* w = static_cast<const uint32_t*>(x.pData); auxWords_.assign(w, w + grid->v.size()); imm->Unmap(r.auxStaging.Get(), 0); }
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
    std::vector<uint32_t> auxWords_;   // the extras of the result fetched last
    std::unordered_map<ID3D11Texture2D*, Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>> views_, uvViews_;
    bool ready_ = false;
    std::string why_;
};

}  // namespace pushmpc
