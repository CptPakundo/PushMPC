// ContentDetect's D3D11 GPU tap (routes/mpv/engine/d3d11_content.h) on WARP: the packed cells and thumbnail the compute
// pass reads back equal the CPU reference (content_detect.h PackedCellsRef / PackedClipRef) on NV12 and P010 decoder-style
// textures, with and without shader access (the GPU copy), and the read-back frames reach the detector in order. And what
// stands under the player's lock: the context's calls alone. One module (content_gpu) of the one test runner (tests/contract/logic_test.h).
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <future>
#include <random>
#include <string>
#include <vector>
#include "d3d11_content.h"
#include "../contract/logic_test.h"

static std::function<void()> logged;   // what a line in the log meets
namespace pme { void Log(const std::string&) { if (logged) logged(); } }
using Microsoft::WRL::ComPtr;

template <class T>
static void Case(logic_test::Counts& lt_counts_, ID3D11Device* dev, ID3D11DeviceContext* ctx, int w, int h, bool p010, bool srv, const char* name)
{
    std::mt19937 rng(w * 7 + h + (p010 ? 1 : 0));
    const int bits = p010 ? 16 : 8;
    const int ys = w, cs = w;   // NV12 / P010: the chroma plane is w samples (Cb Cr pairs) by h / 2
    std::vector<T> y(size_t(w) * h), uv(size_t(w) * h / 2);
    auto code = [&](int lo, int hi) { int v = lo + int(rng() % unsigned(hi - lo)); return p010 ? T(v << 8 | (v & 0xC0)) : T(v); };
    for (int j = 0; j < h; ++j) for (int i = 0; i < w; ++i) y[size_t(j) * w + i] = code(16 + (i * 3 + j) % 40, 200 + (i + j) % 30);
    for (auto& v : uv) v = code(40, 220);
    if (p010) for (auto& v : y) v = T(v & 0xFFC0); if (p010) for (auto& v : uv) v = T(v & 0xFFC0);
    D3D11_TEXTURE2D_DESC td{};
    td.Width = UINT(w); td.Height = UINT(h); td.MipLevels = 1; td.ArraySize = 2; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
    td.Format = p010 ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
    td.BindFlags = srv ? D3D11_BIND_SHADER_RESOURCE : 0;
    std::vector<T> init(size_t(w) * h * 3 / 2);
    std::copy(y.begin(), y.end(), init.begin()); std::copy(uv.begin(), uv.end(), init.begin() + ptrdiff_t(y.size()));
    D3D11_SUBRESOURCE_DATA sd[2] = { { init.data(), UINT(w * sizeof(T)), 0 }, { init.data(), UINT(w * sizeof(T)), 0 } };
    // older WARP builds (windows-2022's) have no P010 textures: ask first and skip the case with a clear line there
    UINT fs = 0;
    const UINT need = D3D11_FORMAT_SUPPORT_TEXTURE2D | (srv ? D3D11_FORMAT_SUPPORT_SHADER_LOAD : 0);
    if (FAILED(dev->CheckFormatSupport(td.Format, &fs)) || (fs & need) != need) {
        std::printf("SKIP  %s  -- this adapter has no %s textures%s (format support 0x%x): not covered here\n", name,
                    p010 ? "P010" : "NV12", srv ? " with shader access" : "", fs);
        return;
    }
    ComPtr<ID3D11Texture2D> tex;
    UINT slice = 1;
    HRESULT hr = dev->CreateTexture2D(&td, sd, &tex);
    if (FAILED(hr)) {
        // some WARP builds create a planar texture but no planar array: test the same picture as a single texture (the
        // array-slice path is covered by the NV12 1080p case)
        std::printf("NOTE  %s: the 2-slice array failed (hr 0x%08lx); testing a single-slice texture\n", name, (unsigned long)hr);
        td.ArraySize = 1; slice = 0;
        hr = dev->CreateTexture2D(&td, sd, &tex);
    }
    if (FAILED(hr)) {
        CHECK_MSG(false, "%s: CreateTexture2D failed (hr 0x%08lx, format support 0x%x)", name, (unsigned long)hr, fs); return;
    }
    pme::D3D11ContentTap tap; std::string why;
    if (!tap.Init(dev, UINT(w), UINT(h), p010, true, why)) { CHECK_MSG(false, "%s: %s", name, why.c_str()); return; }
    const auto refC = pushmpc::content::PackedCellsRef(y.data(), ys, uv.data(), static_cast<const T*>(nullptr), cs, w, h, bits);
    const auto refT = pushmpc::content::PackedClipRef(y.data(), ys, uv.data(), static_cast<const T*>(nullptr), cs, w, h, bits);
    int frames = 0, clips = 0, worstY = 0, worstC = 0, worstT = 0;
    tap.onWords = [&](const uint32_t* wds, size_t cells, bool clip) {
        ++frames;
        for (size_t i = 0; i < cells && i < refC.size(); ++i) {
            worstY = std::max(worstY, std::abs(int(wds[i] & 0xffff) - int(refC[i] & 0xffff)));
            worstC = std::max(worstC, std::max(std::abs(int((wds[i] >> 16) & 0xff) - int((refC[i] >> 16) & 0xff)), std::abs(int(wds[i] >> 24) - int(refC[i] >> 24))));
        }
        if (clip) {
            ++clips;
            for (size_t i = 0; i < refT.size(); ++i) {
                worstT = std::max(worstT, std::abs(int(wds[cells + i] & 0xffff) - int(refT[i] & 0xffff)));
                worstC = std::max(worstC, std::abs(int((wds[cells + i] >> 16) & 0xff) - int((refT[i] >> 16) & 0xff)));
            }
        }
    };
    pme::ContentTap ct; ct.clipAsked = [] { return true; };
    const auto nobody = [] { return 0; };   // no player beside us
    for (int f = 0; f < 6; ++f) tap.Record(ctx, nobody, tex.Get(), slice, f / 24.0, f == 0, ct);
    tap.Drain(ctx, nobody, ct);
    // luma: the cell mean in 1/256 code (the shader sums in integers as the CPU; float division and the 10-bit codes'
    // rounding leave at most a unit or two); chroma: the same 8-bit code; thumbnail: bilinear in float
    CHECK_MSG(frames == 6 && worstY <= 2 && worstC <= 1 && worstT <= 64 && (srv || tap.Copied() == 6),
              "%s: %dx%d %s%s: %d frames read back (%d with the thumbnail), luma worst %d/256 code, chroma %d, thumbnail luma %d/256; GPU copies %llu",
              name, w, h, p010 ? "P010" : "NV12", srv ? "" : " (no shader access)", frames, clips, worstY, worstC, worstT, (unsigned long long)tap.Copied());
}

// The player's lock is the last of all (player_lock.h): the question for a thumbnail, what was read back and the log line find it free, and
// the decoder thread goes on while a log line stands (a full disk, a scanner).
static void UnderTheLock(logic_test::Counts& lt_counts_, ID3D11Device* dev, ID3D11DeviceContext* ctx)
{
    constexpr int W = 480, H = 270, kMost = 480, kMore = 6;   // 20 s of film; kMore: fewer than the tap's queue holds
    D3D11_TEXTURE2D_DESC td{};
    td.Width = W; td.Height = H; td.MipLevels = 1; td.ArraySize = 1; td.SampleDesc.Count = 1; td.Format = DXGI_FORMAT_NV12; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    std::mt19937 rng(1); std::vector<uint8_t> px(size_t(W) * H * 3 / 2, 128);
    const auto paint = [&](double t) {   // moves everywhere, otherwise in each line: filmed, by the detector's own test (content_test.cpp)
        for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {
            const double ph = t * 14 * (1 + 0.6 * std::sin(y * 0.026)), ph2 = t * 9 * (1 + 0.5 * std::cos(x * 0.022));
            px[size_t(y) * W + x] = uint8_t(120 + 50 * std::sin(x * 0.062 + ph) * std::cos(y * 0.054 - ph2) + 25 * std::sin((x + y) * 0.22 + 2 * ph) + double(rng() % 7));
        }
    };
    ComPtr<ID3D11Texture2D> tex; pme::D3D11ContentTap tap; std::string why;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &tex)) || !tap.Init(dev, W, H, false, true, why)) { CHECK_MSG(false, "under the player's lock: no texture or pass %s", why.c_str()); return; }
    std::atomic<bool> held{ false }; std::atomic<int> asked{ 0 }, read{ 0 }, lines{ 0 }, bad{ 0 };
    struct Player { std::atomic<bool>& h; explicit Player(std::atomic<bool>& x) : h(x) { h = true; } ~Player() { h = false; } };
    const auto lock = [&] { return Player(held); };
    std::promise<void> stands, go; const std::shared_future<void> goes = go.get_future().share(); auto standing = stands.get_future();
    logged = [&] { if (!lines++) { stands.set_value(); goes.wait(); } };
    tap.onWords = [&](const uint32_t*, size_t, bool) { ++read; bad += held; };
    int f = 0;
    {
        pme::ContentTap ct; ct.clipAsked = [&] { ++asked; bad += held; return true; };
        const auto frame = [&] { paint(f / 24.0); ctx->UpdateSubresource(tex.Get(), 0, nullptr, px.data(), W, 0); tap.Record(ctx, lock, tex.Get(), 0, f / 24.0, f == 0, ct); ++f; };
        while (f < kMost && standing.wait_for(std::chrono::milliseconds(1)) != std::future_status::ready) frame();
        CHECK_MSG(lines == 1, "under the player's lock: no log line in %d frames", f);
        auto more = std::async(std::launch::async, [&] { for (int i = 0; i < kMore; ++i) frame(); });
        const bool on = more.wait_for(std::chrono::seconds(20)) == std::future_status::ready;
        const bool stuck = held; go.set_value(); more.wait(); tap.Drain(ctx, lock, ct);
        CHECK_MSG(on, "the decoder thread waits for a log line that stands%s", stuck ? ", the player's lock in its hand" : "");
        CHECK_MSG(asked == f && read == f && bad == 0, "under the player's lock: %d frames, %d questions, %d read back, %d of them with the lock held", f, asked.load(), read.load(), bad.load());
    }
    logged = nullptr;
}

LOGIC_MODULE(content_gpu)
{
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx))) {
        logic_test::Skip(lt_counts_, "no WARP device"); return;
    }
    Case<uint8_t>(lt_counts_, dev.Get(), ctx.Get(), 1920, 1080, false, true, "GPU tap = CPU reference (NV12 1080p, array slice 1)");
    Case<uint8_t>(lt_counts_, dev.Get(), ctx.Get(), 720, 480, false, false, "GPU tap = CPU reference (NV12 SD, decoder-only texture: GPU copy)");
    Case<uint8_t>(lt_counts_, dev.Get(), ctx.Get(), 128, 72, false, true, "GPU tap = CPU reference (NV12, fewer samples than cells)");
    Case<uint16_t>(lt_counts_, dev.Get(), ctx.Get(), 1280, 720, true, true, "GPU tap = CPU reference (P010 720p)");
    UnderTheLock(lt_counts_, dev.Get(), ctx.Get());
}
