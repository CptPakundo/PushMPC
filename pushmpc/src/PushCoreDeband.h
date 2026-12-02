// PushMPC's deband pass (our own; not part of PushFPS). Runs in pushcore's ingress on the caller's D3D11 device, on the
// 8-bit NV12 source before the graph: banding is a compression artifact of the source, so it is removed where it
// arises, at the source size (a quarter of the pixels of a 4K output), before RTX VSR could sharpen the band edges into
// steps and before frame generation interpolates them. GPU only: copy the source slice into a scratch texture, two
// compute passes (luma, chroma) into a second scratch texture, which then replaces the plain ingress copy. Recorded on
// a deferred context and executed with RestoreContextState, so the immediate context's state (shared with the filter
// and other threads) is left as it was. No CPU wait: the timing comes from D3D11 timestamp queries read back frames
// later with DONOTFLUSH.
//
// Algorithm: the libplacebo / mpv deband (described there as iterative random-offset sampling with a threshold, then
// grain), implemented here from that description: per pixel and iteration i = 1..N, a random direction and a random
// distance up to i x radius; the average of the four samples at quarter turns around the pixel replaces the pixel
// when it differs from it by less than threshold / i (a smooth gradient), else the pixel is kept (an edge or detail).
// Where a pixel was replaced, triangular grain of +-grain code values is added before the 8-bit store, so the
// smoothed gradient is dithered and not quantised back into the same bands. Pixels that kept their value (edges,
// texture, flat areas with no nearby step) are stored unchanged, so clean sources stay bit-exact outside gradients.
// The random numbers are a PCG hash of the pixel, the plane and a seed per 16 x 16 block of the picture that advances
// only where the source changed (anime round 5, "grain seeded per drawing"): a pass compares each block with the frame
// before (mean |change| above 0.75 code or any pixel above 6 codes) and keeps the block's seed where it did not, so a held
// drawing gets the same samples and the same grain on every repeat. With a per-frame seed the grain and the smoothed
// values "boiled" on held drawings, frame generation interpolated the boiling, and the held-frame test saw changes that
// are not in the source.
#pragma once
#include <windows.h>
#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <format>
#include <string>
#include <vector>

namespace pushmpc {

inline constexpr const char* kDebandHlsl = R"HLSL(
cbuffer Params : register(b0)
{
    uint2 size;        // plane size in texels
    float threshold;   // normalised code difference below which the average replaces the pixel (iteration 1)
    float radius;      // texels, iteration 1 (iteration i reaches i x radius)
    float grain;       // normalised triangular grain amplitude where a pixel was replaced
    uint iterations;
    uint seed;         // the frame's stream position (pts hash)
    uint plane;        // 0 luma, 1 chroma (a chroma pixel's block is id / 8); CS_Seed: 1 = every block takes the seed
};
Texture2D<float4> src : register(t0);
Texture2D<uint> blockSeed : register(t1);
Texture2D<float> prevY : register(t2);
SamplerState linearClamp : register(s0);
RWTexture2D<unorm float> outY : register(u0);
RWTexture2D<unorm float2> outUV : register(u1);
RWTexture2D<uint> seedOut : register(u2);

uint pcg(uint v)
{
    const uint state = v * 747796405u + 2891336453u;
    const uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}
float rnd(inout uint s) { s = pcg(s); return float(s >> 8) * (1.0 / 16777216.0); }

float4 at(float2 p) { return src.SampleLevel(linearClamp, p / float2(size), 0); }

float4 deband(uint2 id, out bool replaced)
{
    const float2 p = float2(id) + 0.5;
    const float4 original = src.Load(int3(id, 0));
    float4 res = original;
    uint s = pcg(id.x + pcg(id.y + pcg(blockSeed.Load(int3(id / (plane != 0 ? 8u : 16u), 0)) * 2u + plane)));
    [loop] for (uint i = 1; i <= iterations; ++i) {
        const float d = rnd(s) * float(i) * radius;
        float sn, cs;
        sincos(rnd(s) * 6.2831853, sn, cs);
        const float2 o = d * float2(cs, sn);
        const float4 avg = 0.25 * (at(p + o) + at(p - o) + at(p + float2(-o.y, o.x)) + at(p + float2(o.y, -o.x)));
        const float4 diff = abs(res - avg);
        const float limit = threshold / float(i);
        res = float4(diff.x > limit ? res.x : avg.x, diff.y > limit ? res.y : avg.y,
                     diff.z > limit ? res.z : avg.z, diff.w > limit ? res.w : avg.w);
    }
    replaced = any(abs(res - original) > 1e-6);
    if (replaced && grain > 0) {
        const float4 g = float4(rnd(s) + rnd(s) - 1.0, rnd(s) + rnd(s) - 1.0, 0, 0);
        res += g * grain;
    }
    return res;
}

// one thread per 16 x 16 luma block (size = blocks): the block's seed advances to this frame where the source changed
[numthreads(8, 8, 1)] void CS_Seed(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= size.x || id.y >= size.y) return;
    float sum = 0, peak = 0;
    [loop] for (uint y = 0; y < 16; ++y)
        [loop] for (uint x = 0; x < 16; ++x) {
            const int3 p = int3(id.xy * 16u + uint2(x, y), 0);
            const float d = abs(src.Load(p).x - prevY.Load(p));
            sum += d; peak = max(peak, d);
        }
    if (plane != 0 || sum / 256.0 > 0.75 / 255.0 || peak > 6.0 / 255.0) seedOut[id.xy] = seed;
}
[numthreads(8, 8, 1)] void CS_DebandY(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= size.x || id.y >= size.y) return;
    bool replaced;
    const float4 v = deband(id.xy, replaced);
    outY[id.xy] = replaced ? saturate(v.x) : src.Load(int3(id.xy, 0)).x;
}
[numthreads(8, 8, 1)] void CS_DebandUV(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= size.x || id.y >= size.y) return;
    bool replaced;
    const float4 v = deband(id.xy, replaced);
    outUV[id.xy] = replaced ? saturate(v.xy) : src.Load(int3(id.xy, 0)).xy;
}
)HLSL";

struct DebandPreset { uint32_t iterations; float thresholdCodes, radius, grainCodes; const char* name; };
// Low ~ libplacebo's defaults (1 iteration, threshold ~1 code value, radius 16, grain ~1.5 code values: here grain is
// applied only where a pixel was smoothed); Medium and High add iterations and a wider threshold for the coarse bands
// of low-bitrate web video.
// Anime (round 5, Auto on 8-bit animation): a wider radius for large flat fills, a slightly higher threshold, less grain.
inline constexpr DebandPreset kDebandPresets[4] = {
    { 1, 1.0f, 16.0f, 1.0f, "low" },
    { 2, 1.6f, 16.0f, 1.0f, "medium" },
    { 4, 2.4f, 20.0f, 1.25f, "high" },
    { 2, 2.0f, 24.0f, 0.5f, "anime" },
};

class Deband {
public:
    // The pass's bytecode, compiled once per process (thread-safe); precompile() starts it early
    struct Compiled { Microsoft::WRL::ComPtr<ID3DBlob> y, uv, seed; std::string error; };
    static const Compiled& compiled()
    {
        static const Compiled c = [] {
            Compiled r; Microsoft::WRL::ComPtr<ID3DBlob> err;
            const UINT flags = D3DCOMPILE_OPTIMIZATION_LEVEL3;
            if (FAILED(D3DCompile(kDebandHlsl, std::strlen(kDebandHlsl), "PushMpcDeband", nullptr, nullptr, "CS_DebandY", "cs_5_0", flags, 0, &r.y, &err)))
                { r.error = std::string("compile CS_DebandY: ") + (err ? static_cast<const char*>(err->GetBufferPointer()) : "?"); r.y.Reset(); return r; }
            err.Reset();
            if (FAILED(D3DCompile(kDebandHlsl, std::strlen(kDebandHlsl), "PushMpcDeband", nullptr, nullptr, "CS_DebandUV", "cs_5_0", flags, 0, &r.uv, &err)))
                { r.error = std::string("compile CS_DebandUV: ") + (err ? static_cast<const char*>(err->GetBufferPointer()) : "?"); r.uv.Reset(); return r; }
            err.Reset();
            if (FAILED(D3DCompile(kDebandHlsl, std::strlen(kDebandHlsl), "PushMpcDeband", nullptr, nullptr, "CS_Seed", "cs_5_0", flags, 0, &r.seed, &err)))
                { r.error = std::string("compile CS_Seed: ") + (err ? static_cast<const char*>(err->GetBufferPointer()) : "?"); r.seed.Reset(); }
            return r;
        }();
        return c;
    }
    static void precompile() { (void)compiled(); }
    // Compiles the shaders and checks NV12 plane UAV support. False = the pass is not available on this device (logged
    // by the caller with why()).
    bool init(ID3D11Device* device)
    {
        using Microsoft::WRL::ComPtr;
        dev_ = device;
        if (FAILED(dev_.As(&dev3_))) return failWith("no ID3D11Device3 (plane views)");
        // NV12 plane UAVs (R8 / R8G8 typed stores) are tried when the textures are made (ensure): that is the real test;
        // CheckFeatureSupport's answer for planar formats differs between drivers.
        const Compiled& c = compiled();   // once per process (pushcore_prewarm compiles it during the player's connect)
        if (!c.y || !c.uv || !c.seed) return failWith(c.error);
        ComPtr<ID3DBlob> y = c.y, uv = c.uv, sd0 = c.seed;
        if (FAILED(dev_->CreateComputeShader(y->GetBufferPointer(), y->GetBufferSize(), nullptr, &csY_)) ||
            FAILED(dev_->CreateComputeShader(uv->GetBufferPointer(), uv->GetBufferSize(), nullptr, &csUV_)) ||
            FAILED(dev_->CreateComputeShader(sd0->GetBufferPointer(), sd0->GetBufferSize(), nullptr, &csSeed_)))
            return failWith("CreateComputeShader");
        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(dev_->CreateSamplerState(&sd, &sampler_))) return failWith("CreateSamplerState");
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = 32; bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(dev_->CreateBuffer(&bd, nullptr, &cbY_)) || FAILED(dev_->CreateBuffer(&bd, nullptr, &cbUV_)) || FAILED(dev_->CreateBuffer(&bd, nullptr, &cbSeed_))) return failWith("CreateBuffer");
        if (FAILED(dev_->CreateDeferredContext(0, &deferred_))) return failWith("CreateDeferredContext");
        for (auto& q : queries_) {
            D3D11_QUERY_DESC qd{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
            if (FAILED(dev_->CreateQuery(&qd, &q.disjoint))) return failWith("CreateQuery");
            qd.Query = D3D11_QUERY_TIMESTAMP;
            if (FAILED(dev_->CreateQuery(&qd, &q.begin)) || FAILED(dev_->CreateQuery(&qd, &q.end))) return failWith("CreateQuery");
        }
        ready_ = true;
        return true;
    }
    bool ready() const { return ready_; }
    const std::string& why() const { return why_; }

    // Records "src[slice] -> deband -> out()" on `imm` (immediate context). out() is valid until the next call.
    bool run(ID3D11DeviceContext* imm, ID3D11Texture2D* src, UINT subresource, UINT width, UINT height, uint32_t strength, int64_t pts = INT64_MIN)
    {
        if (!ready_ || !ensure(width, height)) return false;
        readTimings(imm);
        Query* q = nullptr;
        for (auto& c : queries_) if (!c.pending) { q = &c; break; }
        if (q) { imm->Begin(q->disjoint.Get()); imm->End(q->begin.Get()); }
        imm->CopySubresourceRegion(in_.Get(), 0, 0, 0, 0, src, subresource, nullptr);
        const DebandPreset& p = kDebandPresets[std::min<uint32_t>(strength, 3)];
        ++frame_;
        // P18: the seed is the frame's stream position (pts, 100 ns), not the pass count: the same frame gets the same grain on every
        // run and after a reload. No pts (INT64_MIN): the pass count. The first frame's blocks take a fixed seed.
        const uint32_t pos = pts == INT64_MIN ? frame_ : uint32_t(uint64_t(pts)) ^ uint32_t(uint64_t(pts) >> 32);
        struct Params { uint32_t w, h; float threshold, radius, grain; uint32_t iterations, seed, plane; };
        const Params py{ w_, h_, p.thresholdCodes / 255.0f, p.radius, p.grainCodes / 255.0f, p.iterations, pos, 0 };
        const Params pc{ w_ / 2, h_ / 2, p.thresholdCodes / 255.0f, p.radius * 0.5f, p.grainCodes / 255.0f, p.iterations, pos, 1 };
        const Params ps{ bw_, bh_, 0, 0, 0, 0, primed_ ? pos : 0x9E3779B9u, primed_ ? 0u : 1u };   // 1: the first frame, every block takes its seed
        imm->UpdateSubresource(cbY_.Get(), 0, nullptr, &py, 0, 0);
        imm->UpdateSubresource(cbUV_.Get(), 0, nullptr, &pc, 0, 0);
        imm->UpdateSubresource(cbSeed_.Get(), 0, nullptr, &ps, 0, 0);
        ID3D11SamplerState* samplers[] = { sampler_.Get() };
        deferred_->CSSetSamplers(0, 1, samplers);
        // the block seeds (per drawing): this frame against the one before
        {
            ID3D11ShaderResourceView* s3[] = { inY_.Get(), nullptr, prevY_.Get() };
            ID3D11UnorderedAccessView* u3[] = { nullptr, nullptr, seedUav_.Get() };
            ID3D11Buffer* cs[] = { cbSeed_.Get() };
            deferred_->CSSetShaderResources(0, 3, s3);
            deferred_->CSSetUnorderedAccessViews(0, 3, u3, nullptr);
            deferred_->CSSetConstantBuffers(0, 1, cs);
            deferred_->CSSetShader(csSeed_.Get(), nullptr, 0);
            deferred_->Dispatch((bw_ + 7) / 8, (bh_ + 7) / 8, 1);
            ID3D11UnorderedAccessView* none[3] = {};
            deferred_->CSSetUnorderedAccessViews(0, 3, none, nullptr);
        }
        primed_ = true;
        // luma
        ID3D11ShaderResourceView* srv[] = { inY_.Get(), seedSrv_.Get() };
        ID3D11UnorderedAccessView* uav[] = { outY_.Get(), outUV_.Get() };
        deferred_->CSSetUnorderedAccessViews(0, 2, uav, nullptr);
        ID3D11Buffer* cb[] = { cbY_.Get() };
        deferred_->CSSetConstantBuffers(0, 1, cb);
        deferred_->CSSetShaderResources(0, 2, srv);
        deferred_->CSSetShader(csY_.Get(), nullptr, 0);
        deferred_->Dispatch((w_ + 7) / 8, (h_ + 7) / 8, 1);
        // chroma (half size)
        srv[0] = inUV_.Get(); cb[0] = cbUV_.Get();
        deferred_->CSSetConstantBuffers(0, 1, cb);
        deferred_->CSSetShaderResources(0, 2, srv);
        deferred_->CSSetShader(csUV_.Get(), nullptr, 0);
        deferred_->Dispatch((w_ / 2 + 7) / 8, (h_ / 2 + 7) / 8, 1);
        {
            ID3D11ShaderResourceView* none[3] = {};
            deferred_->CSSetShaderResources(0, 3, none);
        }
        // this source's luma plane is the next frame's "before"
        deferred_->CopySubresourceRegion(prev_.Get(), 0, 0, 0, 0, in_.Get(), 0, nullptr);
        Microsoft::WRL::ComPtr<ID3D11CommandList> list;
        if (FAILED(deferred_->FinishCommandList(FALSE, &list))) return false;
        imm->ExecuteCommandList(list.Get(), TRUE);
        if (q) { imm->End(q->end.Get()); imm->End(q->disjoint.Get()); q->pending = true; }
        return true;
    }
    ID3D11Texture2D* out() const { return out_.Get(); }
    // median of the last 64 measured passes (copy + both dispatches), < 0 = none yet
    double medianMs() const
    {
        if (ms_.empty()) return -1;
        std::vector<double> v(ms_.begin(), ms_.end());
        std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
        return v[v.size() / 2];
    }
    // the q quantile of the same passes (nearest rank), < 0 = none yet; and how many (the stage cost line)
    double pctMs(double q) const
    {
        if (ms_.empty()) return -1;
        std::vector<double> v(ms_.begin(), ms_.end());
        const size_t k = std::min(v.size() - 1, size_t(std::max(1.0, std::ceil(q * double(v.size())))) - 1);
        std::nth_element(v.begin(), v.begin() + std::ptrdiff_t(k), v.end());
        return v[k];
    }
    uint32_t samples() const { return uint32_t(ms_.size()); }
    void resetTimings() { ms_.clear(); }

private:
    struct Query { Microsoft::WRL::ComPtr<ID3D11Query> disjoint, begin, end; bool pending = false; };
    bool failWith(std::string w) { why_ = std::move(w); ready_ = false; return false; }
    bool ensure(UINT w, UINT h)
    {
        w &= ~1u; h &= ~1u;
        if (out_ && w == w_ && h == h_) return true;
        in_.Reset(); out_.Reset(); inY_.Reset(); inUV_.Reset(); outY_.Reset(); outUV_.Reset();
        prev_.Reset(); prevY_.Reset(); seed_.Reset(); seedSrv_.Reset(); seedUav_.Reset(); primed_ = false;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_NV12;
        td.SampleDesc = {1, 0}; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(dev_->CreateTexture2D(&td, nullptr, &in_))) return failWith("deband input texture");
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        if (FAILED(dev_->CreateTexture2D(&td, nullptr, &out_))) return failWith("deband output texture");
        for (UINT plane = 0; plane < 2; ++plane) {
            D3D11_SHADER_RESOURCE_VIEW_DESC1 sv{};
            sv.Format = plane ? DXGI_FORMAT_R8G8_UNORM : DXGI_FORMAT_R8_UNORM;
            sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            sv.Texture2D.MipLevels = 1; sv.Texture2D.PlaneSlice = plane;
            Microsoft::WRL::ComPtr<ID3D11ShaderResourceView1> s;
            if (FAILED(dev3_->CreateShaderResourceView1(in_.Get(), &sv, &s))) return failWith("deband plane SRV");
            (plane ? inUV_ : inY_) = s;
            D3D11_UNORDERED_ACCESS_VIEW_DESC1 ud{};
            ud.Format = sv.Format;
            ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
            ud.Texture2D.PlaneSlice = plane;
            Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView1> u;
            if (FAILED(dev3_->CreateUnorderedAccessView1(out_.Get(), &ud, &u))) return failWith("deband plane UAV");
            (plane ? outUV_ : outY_) = u;
        }
        // the frame before (luma as R8: the NV12 luma plane copies into it) and the block seeds
        bw_ = (w + 15) / 16; bh_ = (h + 15) / 16;
        D3D11_TEXTURE2D_DESC pd{};
        pd.Width = w; pd.Height = h; pd.MipLevels = 1; pd.ArraySize = 1; pd.Format = DXGI_FORMAT_R8_UNORM;
        pd.SampleDesc = {1, 0}; pd.Usage = D3D11_USAGE_DEFAULT; pd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(dev_->CreateTexture2D(&pd, nullptr, &prev_)) || FAILED(dev_->CreateShaderResourceView(prev_.Get(), nullptr, &prevY_))) return failWith("deband previous-frame texture");
        pd.Width = bw_; pd.Height = bh_; pd.Format = DXGI_FORMAT_R32_UINT; pd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        if (FAILED(dev_->CreateTexture2D(&pd, nullptr, &seed_)) || FAILED(dev_->CreateShaderResourceView(seed_.Get(), nullptr, &seedSrv_)) ||
            FAILED(dev_->CreateUnorderedAccessView(seed_.Get(), nullptr, &seedUav_))) return failWith("deband seed texture");
        w_ = w; h_ = h;
        return true;
    }
    void readTimings(ID3D11DeviceContext* imm)
    {
        for (auto& q : queries_) {
            if (!q.pending) continue;
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
            UINT64 a = 0, b = 0;
            if (imm->GetData(q.disjoint.Get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
            if (imm->GetData(q.begin.Get(), &a, sizeof(a), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
                imm->GetData(q.end.Get(), &b, sizeof(b), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
            q.pending = false;
            if (dj.Disjoint || !dj.Frequency || b < a) continue;
            ms_.push_back(double(b - a) * 1000.0 / double(dj.Frequency));
            if (ms_.size() > 64) ms_.pop_front();
        }
    }

    Microsoft::WRL::ComPtr<ID3D11Device> dev_;
    Microsoft::WRL::ComPtr<ID3D11Device3> dev3_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> deferred_;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> csY_, csUV_, csSeed_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> cbY_, cbUV_, cbSeed_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> in_, out_, prev_, seed_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> prevY_, seedSrv_;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> seedUav_;
    UINT bw_ = 0, bh_ = 0;
    bool primed_ = false;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> inY_, inUV_;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> outY_, outUV_;
    std::array<Query, 4> queries_{};
    std::deque<double> ms_;
    UINT w_ = 0, h_ = 0;
    uint32_t frame_ = 0;
    bool ready_ = false;
    std::string why_;
};

}  // namespace pushmpc
