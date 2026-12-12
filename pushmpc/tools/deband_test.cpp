// P18: the deband pass is deterministic per stream position. Needs a D3D11 GPU (NV12 plane UAVs). Exit 0 = pass.
//  1. the same frames twice through fresh passes: byte-identical output;
//  2. the same frame after a different history (an extra warm-up frame first, so the pass count differs): byte-identical
//     where the frame changed everywhere (every block's seed is then the frame's position).
#define NOMINMAX
#include "../src/PushCoreDeband.h"
#include <cstdio>
#include <iterator>

using Microsoft::WRL::ComPtr;
static constexpr UINT W = 256, H = 128;

static ComPtr<ID3D11Texture2D> makeSource(ID3D11Device* d, int shift, int seedMix)
{
    std::vector<uint8_t> px(W * H * 3 / 2);
    for (UINT y = 0; y < H; ++y) for (UINT x = 0; x < W; ++x)   // a shallow ramp: 4 codes across the width = wide bands
        px[y * W + x] = uint8_t(100 + ((x + shift * 37 + seedMix * 11) * 4) / W + (((x / 32) + (y / 16) + shift) & 1) * 8 * (shift > 0));
    for (UINT i = 0; i < W * H / 2; ++i) px[W * H + i] = uint8_t(128 + (i % 5 == 0 ? shift : 0));
    D3D11_TEXTURE2D_DESC td{}; td.Width = W; td.Height = H; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_NV12;
    td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sr{ px.data(), W, 0 };
    ComPtr<ID3D11Texture2D> t;
    if (FAILED(d->CreateTexture2D(&td, &sr, &t))) return nullptr;
    return t;
}

static bool readBack(ID3D11Device* d, ID3D11DeviceContext* c, ID3D11Texture2D* t, std::vector<uint8_t>& out)
{
    D3D11_TEXTURE2D_DESC td{}; t->GetDesc(&td);
    td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ; td.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> st;
    if (FAILED(d->CreateTexture2D(&td, nullptr, &st))) return false;
    c->CopyResource(st.Get(), t);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(c->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    out.clear();
    for (UINT y = 0; y < H * 3 / 2; ++y) out.insert(out.end(), (uint8_t*)m.pData + y * m.RowPitch, (uint8_t*)m.pData + y * m.RowPitch + W);
    c->Unmap(st.Get(), 0);
    return true;
}

int main()
{
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx))) { std::puts("SKIP no D3D11 device"); return 0; }
    // frames: (shift, pts). A and B are the same sequence; C has a warm-up frame first.
    const struct { int shift; int64_t pts; } seq[] = { { 0, 1000000 }, { 1, 1417000 }, { 2, 1834000 } };
    auto play = [&](bool warm, std::vector<uint8_t>& last, std::vector<uint8_t>& all) -> bool {
        pushmpc::Deband db;
        if (!db.init(dev.Get())) { std::printf("FAIL init: %s\n", db.why().c_str()); return false; }
        if (warm) { auto s = makeSource(dev.Get(), 5, 3); if (!s || !db.run(ctx.Get(), s.Get(), 0, W, H, 3, 0, 7)) return false; }
        all.clear();
        for (uint64_t i = 0; i < std::size(seq); ++i) {
            const auto& f = seq[i];
            auto s = makeSource(dev.Get(), f.shift, 0);
            if (!s || !db.run(ctx.Get(), s.Get(), 0, W, H, 3, i + warm, f.pts) || !readBack(dev.Get(), ctx.Get(), db.out(), last)) return false;
            all.insert(all.end(), last.begin(), last.end());
        }
        return true;
    };
    std::vector<uint8_t> a, aAll, b, bAll, c, cAll;
    if (!play(false, a, aAll) || !play(false, b, bAll) || !play(true, c, cAll)) { std::puts("FAIL run"); return 1; }
    int fails = 0;
    const bool same = aAll == bAll;
    std::printf("[%s] same frames, fresh pass twice: %zu bytes identical=%d\n", same ? "PASS" : "FAIL", aAll.size(), int(same)); fails += !same;
    const bool pos = a == c;   // the last frame changes everywhere from the one before (shift 2 vs 1: whole-picture pattern change)
    size_t diff = 0; for (size_t i = 0; i < a.size(); ++i) diff += a[i] != c[i];
    std::printf("[%s] same frame after a different history (extra warm-up frame): %zu of %zu bytes differ\n", pos ? "PASS" : "FAIL", diff, a.size()); fails += !pos;
    std::printf("%d failed\n", fails);
    return fails ? 1 : 0;
}
