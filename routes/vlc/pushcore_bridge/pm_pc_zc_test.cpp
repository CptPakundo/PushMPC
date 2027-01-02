// pm_pc_zc_test: pm_pushcore.dll's zero-copy path (pm_pc_open_d3d11 / push_d3d11 / poll_d3d11 / copy_d3d11) on a WARP
// device with the stub pushcore (x k: generated frame j blends the two source frames at j/k). Two flat NV12 frames (luma
// 60 and 180) go in as slices of a texture array, the way VLC's decoder hands them over.
//   x2: the generated frame comes back into a slice of a texture array (VLC's pool) with luma ~120, neutral chroma;
//   x8: the 7 generated frames come back into single textures made like the VLC module's own ring (one texture each,
//       with the luma / chroma shader views VLC's output draws from), with luma 60 + 120 j/8, in order;
//   the GPU copy (the fallback for a late frame) carries a frame over intact;
//   the player's lock: another thread of the player's gets it whatever call into the core stands behind its copies, while a graph opens, and after a driver's fault
//   inside an open or a close.
//   Colour vision assist: a picture that stands in for one of the core's has it when the core's have it, by the core's own word, and nothing of it is made before.
//   pm_pc_zc_test <pm_pushcore.dll> <folder with the stub pushcore.dll> [older]   (older: the row of a core that does not know the assist, in a process of its own)
#include <windows.h>
#include <d3d11_4.h>
#include <wrl/client.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <atomic>
#include <functional>
#include <string>
#include <thread>
#include <vector>
#include "pm_pushcore.h"
#include "../../../platform/store/system_store.h"   // UpdateSettings: the one settings writer (this run's registry root)
#include "../../../platform/os/live_show.h"   // the record of what plays
#include "../../../platform/store/own_root.h"   // this run's own root, never the real settings
#include "../../../logic/picture/out_yuv.h"
#include "../display/tests/seen_apart.h"

using Microsoft::WRL::ComPtr;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL: " __VA_ARGS__); std::printf("\n"); fails++; } } while (0)

static const uint32_t W = 1280, H = 720;
static pm_pc_open_d3d11_fn open_; static pm_pc_push_d3d11_fn push_; static pm_pc_poll_d3d11_fn poll_;
static pm_pc_flush_fn flush_; static uint32_t (*standing_)(void);
static pm_pc_copy_d3d11_fn copy_; static pm_pc_close_fn close_; static pm_pc_describe_fn describe_;

struct Dest { std::vector<ID3D11Texture2D*> tex; std::vector<unsigned> slice; std::vector<int64_t> pts; int next = 0, done = 0; pm_pc_tex t{}; };
static const pm_pc_tex* DestFn(void* user, int64_t pts)
{
    auto* d = static_cast<Dest*>(user);
    if (d->next >= int(d->tex.size())) return nullptr;
    d->t = { d->tex[d->next], d->slice[d->next] };
    d->pts.push_back(pts);
    d->next++;
    return &d->t;
}
static void DoneFn(void* user, int64_t) { static_cast<Dest*>(user)->done++; }

static void Measure(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* tex, unsigned slice, double& y, double& u, double& v)
{
    D3D11_TEXTURE2D_DESC d = {};
    tex->GetDesc(&d);
    const UINT mips = d.MipLevels;
    d.ArraySize = 1; d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> st;
    dev->CreateTexture2D(&d, nullptr, &st);
    ctx->CopySubresourceRegion(st.Get(), 0, 0, 0, 0, tex, D3D11CalcSubresource(0, slice, mips), nullptr);
    D3D11_MAPPED_SUBRESOURCE m = {};
    y = u = v = -1;
    if (FAILED(ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) return;
    const uint8_t* p = static_cast<const uint8_t*>(m.pData);
    double sy = 0, su = 0, sv = 0;
    for (uint32_t r = 0; r < H; ++r) for (uint32_t c = 0; c < W; ++c) sy += p[size_t(r) * m.RowPitch + c];
    const uint8_t* uv = p + size_t(m.RowPitch) * d.Height;
    for (uint32_t r = 0; r < H / 2; ++r) for (uint32_t c = 0; c < W / 2; ++c) { su += uv[size_t(r) * m.RowPitch + 2 * c]; sv += uv[size_t(r) * m.RowPitch + 2 * c + 1]; }
    ctx->Unmap(st.Get(), 0);
    y = sy / (double(W) * H); u = su / (double(W / 2) * (H / 2)); v = sv / (double(W / 2) * (H / 2));
}

static pm_pc_cfg Cfg(const wchar_t* stub, int want)
{
    pm_pc_cfg cfg = {};
    cfg.abi = PM_PC_ABI; cfg.struct_size = sizeof(cfg); cfg.anime_model = PM_PC_ANIME_NONE;   // ABI 3, the source size (as ABI 2)
    cfg.width = W; cfg.height = H; cfg.bits = 8; cfg.fps_num = 24; cfg.fps_den = 1;
    cfg.matrix = 1; cfg.transfer = 1; cfg.primaries = 1; cfg.range = 1; cfg.smoother = want; cfg.warp = 1; cfg.core_dir = stub;
    cfg.display_hz = 240;   // a high-refresh display: x8 of 24 fps fits
    return cfg;
}
static void Run(ID3D11Device* dev, ID3D11DeviceContext* ctx, HANDLE mutex, ID3D11Texture2D* src, const wchar_t* stub, int want, bool ring)
{
    std::printf("== x%d into %s\n", want, ring ? "single textures (the module's ring)" : "a texture array (VLC's pool)");
    const pm_pc_cfg cfg = Cfg(stub, want);
    int k = 0; char err[512] = "";
    pm_pc* pc = open_(&cfg, dev, mutex, &k, err, sizeof(err));
    if (!pc) { std::printf("FAIL: pm_pc_open_d3d11: %s\n", err); fails++; return; }
    std::printf("open: x%d, %s\n", k, describe_(pc));
    CHECK(k == want, "multiplier %d (want %d)", k, want);
    std::vector<ComPtr<ID3D11Texture2D>> keep;
    std::vector<ComPtr<ID3D11ShaderResourceView>> views;
    Dest d;
    D3D11_TEXTURE2D_DESC td = {};
    src->GetDesc(&td);
    if (!ring) {
        ComPtr<ID3D11Texture2D> arr;
        CHECK(SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &arr)), "destination array");
        keep.push_back(arr); d.tex.push_back(arr.Get()); d.slice.push_back(0);
    } else {
        td.ArraySize = 1;   // as the VLC module's RingNew
        for (int j = 1; j < k; ++j) {
            ComPtr<ID3D11Texture2D> t;
            CHECK(SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &t)), "ring texture %d", j);
            for (DXGI_FORMAT vf : { DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8G8_UNORM }) {
                D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
                sd.Format = vf; sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; sd.Texture2D.MipLevels = 1;
                ComPtr<ID3D11ShaderResourceView> s;
                CHECK(SUCCEEDED(dev->CreateShaderResourceView(t.Get(), &sd, &s)), "ring texture view (format %d)", int(vf));
                views.push_back(s);
            }
            keep.push_back(t); d.tex.push_back(t.Get()); d.slice.push_back(0);
        }
    }
    CHECK(push_(pc, src, 0, 0, 1, err, sizeof(err)) == 0, "push slice 0: %s", err);
    CHECK(push_(pc, src, 1, 417083, 0, err, sizeof(err)) == 0, "push slice 1: %s", err);
    int polled = 0;
    for (int i = 0; i < 40 && d.done < int(d.tex.size()); ++i) {
        const int n = poll_(pc, 100, DestFn, DoneFn, &d, err, sizeof(err));
        CHECK(n >= 0, "poll: %s", err);
        if (n < 0) break;
        polled += n;
    }
    std::printf("polled %d frames, %d generated into the destinations\n", polled, d.done);
    CHECK(d.done == int(d.tex.size()), "%d of %d generated frames arrived", d.done, int(d.tex.size()));
    double prevY = 0;
    for (int j = 0; j < d.done; ++j) {
        double y, u, v;
        Measure(dev, ctx, d.tex[j], d.slice[j], y, u, v);
        const double wantY = 60.0 + 120.0 * double(j + 1) / double(k);
        std::printf("generated %d/%d at %lld: Y %.2f (want %.2f), U %.2f, V %.2f\n", j + 1, k, (long long)d.pts[j], y, wantY, u, v);
        CHECK(std::fabs(y - wantY) < 3.0, "generated frame %d: luma %.2f, want %.2f", j + 1, y, wantY);
        CHECK(u > 126 && u < 130 && v > 126 && v < 130, "generated frame %d: chroma %.2f %.2f", j + 1, u, v);
        CHECK(y > prevY, "generated frames out of order");
        prevY = y;
    }
    if (!ring) {
        CHECK(copy_(pc, src, 1, d.tex[0], 0) == 0, "copy_d3d11");
        double y, u, v;
        Measure(dev, ctx, d.tex[0], 0, y, u, v);
        std::printf("copied frame: Y %.2f, U %.2f, V %.2f (want 180, 128, 128)\n", y, u, v);
        CHECK(y > 179.5 && y < 180.5 && u > 127.5 && u < 128.5, "copied frame %.2f %.2f", y, u);
    }
    close_(pc);
}

// a made picture stands between the player's own and is told as they are, so it has the source's matrix and range: a coloured picture comes back with its
// own codes (BT.601 written with BT.709's numbers: Y off by about 8, U / V by about 10; full range written as limited: Y 30 becomes 42)
struct Colour { const char* name; int matrix, range; uint8_t y, u, v; };
static void RunColour(ID3D11Device* dev, ID3D11DeviceContext* ctx, HANDLE mutex, const wchar_t* stub, const Colour& c)
{
    std::printf("== %s source, x2: colours kept\n", c.name);
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = W; td.Height = H; td.MipLevels = 1; td.ArraySize = 2; td.Format = DXGI_FORMAT_NV12; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    std::vector<uint8_t> f(size_t(W) * H * 3 / 2);
    memset(f.data(), c.y, size_t(W) * H);
    for (size_t i = size_t(W) * H; i < f.size(); i += 2) { f[i] = c.u; f[i + 1] = c.v; }
    D3D11_SUBRESOURCE_DATA init[2] = { { f.data(), W, 0 }, { f.data(), W, 0 } };
    ComPtr<ID3D11Texture2D> src;
    if (FAILED(dev->CreateTexture2D(&td, init, &src))) { std::printf("FAIL: %s: source texture\n", c.name); fails++; return; }
    pm_pc_cfg cfg = {};
    cfg.abi = PM_PC_ABI; cfg.struct_size = sizeof(cfg); cfg.anime_model = PM_PC_ANIME_NONE;
    cfg.width = W; cfg.height = H; cfg.bits = 8; cfg.fps_num = 24; cfg.fps_den = 1;
    cfg.matrix = cfg.primaries = c.matrix; cfg.transfer = 1; cfg.range = c.range; cfg.smoother = 2; cfg.warp = 1; cfg.core_dir = stub;
    cfg.display_hz = 240;
    int k = 0; char err[512] = "";
    pm_pc* pc = open_(&cfg, dev, mutex, &k, err, sizeof(err));
    CHECK(pc != nullptr, "%s: pushcore opens: %s", c.name, err);
    if (!pc) return;
    Dest d;
    ComPtr<ID3D11Texture2D> arr;
    CHECK(SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &arr)), "%s: destination array", c.name);
    d.tex.push_back(arr.Get()); d.slice.push_back(0);
    CHECK(push_(pc, src.Get(), 0, 0, 1, err, sizeof(err)) == 0, "%s: push 0: %s", c.name, err);
    CHECK(push_(pc, src.Get(), 1, 417083, 0, err, sizeof(err)) == 0, "%s: push 1: %s", c.name, err);
    for (int i = 0; i < 40 && d.done < 1; ++i) { if (poll_(pc, 100, DestFn, DoneFn, &d, err, sizeof(err)) < 0) break; }
    CHECK(d.done >= 1, "%s: no generated frame arrived: %s", c.name, err);
    if (d.done >= 1) {
        double y, u, v;
        Measure(dev, ctx, d.tex[0], d.slice[0], y, u, v);
        std::printf("generated: Y %.2f U %.2f V %.2f\n", y, u, v);
        CHECK(std::fabs(y - c.y) < 2 && std::fabs(u - c.u) < 2 && std::fabs(v - c.v) < 2, "%s: Y %.2f U %.2f V %.2f, want %d %d %d", c.name, y, u, v, c.y, c.u, c.v);
    }
    close_(pc);
}

// a decoder beside a call that does not come back (the stub's PUSHCORE_STUB_STANDS): how often it got the lock of so many times it asked, each for a moment
static void RunStands(ID3D11Device* dev, HANDLE mutex, ID3D11Texture2D* src, const wchar_t* stub)
{
    constexpr int kTimes = 20; constexpr DWORD kMomentMs = 100, kThereMs = 10000; constexpr int64_t kStep = 417083;
    const pm_pc_cfg cfg = Cfg(stub, 2);
    pm_pc* pc = nullptr; int k = 0; char err[512] = ""; int64_t n = 0;
    ComPtr<ID3D11Texture2D> arr; D3D11_TEXTURE2D_DESC td = {}; src->GetDesc(&td); dev->CreateTexture2D(&td, nullptr, &arr);
    const auto decoder = [&] { int got = 0; for (int i = 0; i < kTimes; ++i) if (WaitForSingleObject(mutex, kMomentMs) == WAIT_OBJECT_0) { ++got; ReleaseMutex(mutex); } return got; };
    const auto poll = [&] { Dest d; d.tex = { arr.Get(), arr.Get() }; d.slice = { 0, 1 }; (void)poll_(pc, 0, DestFn, DoneFn, &d, err, sizeof(err)); };
    const auto push = [&] { (void)push_(pc, src, unsigned(n & 1), n * kStep, n == 0, err, sizeof(err)); ++n; };
    const auto open = [&](uint32_t part) { pm_pc_cfg c = cfg; c.width = W / part; c.height = H / part; pc = open_(&c, dev, mutex, &k, err, sizeof(err)); };
    const auto row = [&](const char* what, bool there, int got) {
        std::printf("%s: the decoder got its lock %d of %d times\n", what, got, kTimes);
        CHECK(there && got == kTimes, "%s (there: %d): the decoder got its lock %d of %d times", what, int(there), got, kTimes);
        CHECK(pc != nullptr, "%s: %s", what, err); if (pc) close_(pc);
    };
    struct { const char* name; std::function<void()> before, call; } const stages[] = {
        { "submit", push, push }, { "poll", [&] { push(); push(); }, poll }, { "presented", [&] { push(); push(); }, poll }, { "flush", push, [&] { flush_(pc); } },
        { "close", [&] { push(); close_(pc); }, [&] { open(2); } } };
    for (const auto& s : stages) {
        n = 0; open(1); CHECK(pc != nullptr, "%s: open: %s", s.name, err); if (!pc) return;
        s.before();
        SetEnvironmentVariableA("PUSHCORE_STUB_STANDS", s.name); std::thread calls(s.call);
        for (const ULONGLONG t = GetTickCount64(); !standing_() && GetTickCount64() - t < kThereMs;) Sleep(1);
        const bool there = standing_() != 0; const int got = decoder();
        SetEnvironmentVariableA("PUSHCORE_STUB_STANDS", nullptr); calls.join();
        row(("a " + std::string(s.name) + " that stands").c_str(), there, got);
    }
    SetEnvironmentVariableA("PUSHCORE_STUB_OPEN_MS", "3000"); std::thread opens([&] { open(4); });
    Sleep(500); const int got = decoder(); opens.join(); SetEnvironmentVariableA("PUSHCORE_STUB_OPEN_MS", nullptr);
    row("a graph that opens", true, got);
    // a fault a driver raises inside the core's own work at the open, and at the close of the graph before: the host goes on, and the lock is free again. The thread that called lives on: it would have it still
    const uint32_t parts[] = { 5, 8, 10, 2 }; const uint32_t* part = parts;   // each open a stream of its own, of even sides: the graph before is closed
    for (const char* stage : { "open", "close" }) {
        pc = nullptr; if (*stage == 'c') { open(*part++); CHECK(pc != nullptr, "%s: open: %s", stage, err); if (pc) close_(pc); }
        SetEnvironmentVariableA("PUSHCORE_STUB_RAISES", stage); std::atomic<bool> called{ false }, seen{ false };
        std::thread calls([&] { open(*part++); called = true; while (!seen) Sleep(1); }); while (!called) Sleep(1);
        const int after = decoder(); SetEnvironmentVariableA("PUSHCORE_STUB_RAISES", nullptr); seen = true; calls.join();
        if (after != kTimes) { CHECK(false, "after a fault in %s: the decoder got its lock %d of %d times", stage, after, kTimes); return; }   // the next open would stand for it too
        if (*stage == 'o') { CHECK(!pc && std::strstr(err, "raised"), "the open that raised gave a graph, or no word of it: %s", err); open(*part++); }
        row((std::string("after a fault in ") + stage).c_str(), true, after);
    }
}

// a driver's fault in a picture's own call, with the lock taken: the film's thread goes on at once, the lock is free, and nothing of the core is opened any more. The last row: this process has no core from here on
static void RunFault(ID3D11Device* dev, HANDLE mutex, ID3D11Texture2D* src, const wchar_t* stub)
{
    constexpr int kTimes = 20; constexpr DWORD kMomentMs = 100, kQuickMs = 2000; constexpr int64_t kStep = 417083; const pm_pc_cfg cfg = Cfg(stub, 2); int k = 0; char err[512] = "", next[512] = "";
    pm_pc* const pc = open_(&cfg, dev, mutex, &k, err, sizeof(err)); CHECK(pc != nullptr, "a fault in a submit: open: %s", err); if (!pc) return;
    for (int n = 0; n < 2; ++n) (void)push_(pc, src, unsigned(n & 1), n * kStep, n == 0, err, sizeof(err));
    SetEnvironmentVariableA("PUSHCORE_STUB_RAISES", "submit"); const ULONGLONG t = GetTickCount64(); const int took = push_(pc, src, 0, 2 * kStep, 0, err, sizeof(err)); const ULONGLONG held = GetTickCount64() - t; SetEnvironmentVariableA("PUSHCORE_STUB_RAISES", nullptr);
    std::atomic<int> got{ 0 }; std::thread([&] { for (int i = 0; i < kTimes; ++i) if (WaitForSingleObject(mutex, kMomentMs) == WAIT_OBJECT_0) { ++got; ReleaseMutex(mutex); } }).join();
    close_(pc); int k2 = 0; pm_pc* const again = open_(&cfg, dev, mutex, &k2, next, sizeof(next));
    std::printf("a fault in a submit: %llu ms, %d (%s); the decoder got its lock %d of %d times; the next film: %s\n", held, took, err, int(got), kTimes, again ? "opened" : next);
    CHECK(took && held < kQuickMs && std::strstr(err, "raised 0xC0000005 at ") && got == kTimes && !again, "a fault in a submit: held %llu ms, %d (%s), its lock %d of %d times, the next film opened %d", held, took, err, int(got), kTimes, int(again != nullptr)); if (again) close_(again);
}

// ONNX Runtime comes with the first picture that is measured and with nothing before it: not with the bridge, nor with a film that opens and closes unmeasured
static bool OnnxRuntimeIn() { return GetModuleHandleW(L"onnxruntime.dll") != nullptr; }
static void RunMeasured(ID3D11Device* dev, HANDLE mutex, ID3D11Texture2D* src, const wchar_t* stub, HMODULE bridge)
{
    const auto open = reinterpret_cast<pm_pc_measure_open_fn>(GetProcAddress(bridge, "pm_pc_measure_open")); const auto push = reinterpret_cast<pm_pc_measure_push_fn>(GetProcAddress(bridge, "pm_pc_measure_push"));
    CHECK(open && push, "the measuring exports are missing"); if (!open || !push) return;
    wchar_t rt[MAX_PATH] = L""; GetEnvironmentVariableW(L"PMML_RUNTIME", rt, MAX_PATH);
    if (GetFileAttributesW((std::wstring(rt) + L"\\content-model\\vision_model_fp16.onnx").c_str()) == INVALID_FILE_ATTRIBUTES) { std::printf("the image model on card textures: NOT EXERCISED (PMML_RUNTIME names no runtime with it)\n"); return; }
    constexpr DWORD kFrameMs = 40, kThereMs = 30000; char err[512] = "";
    const pm_pc_cfg cfg = Cfg(stub, 1); pm_pc* pc = open(&cfg, dev, mutex, err, sizeof(err));
    CHECK(pc != nullptr, "measuring alone: %s", err); if (!pc) return;
    CHECK(!OnnxRuntimeIn(), "ONNX Runtime is there before the first picture");
    const ULONGLONG t0 = GetTickCount64(); int n = 0;
    for (; !OnnxRuntimeIn() && GetTickCount64() - t0 < kThereMs; ++n) { CHECK(push(pc, src, unsigned(n & 1), int64_t(n) * kFrameMs * 10000, n == 0, err, sizeof(err)) == 0, "push: %s", err); Sleep(kFrameMs); }
    std::printf("the image model on card textures: ONNX Runtime %s after %d pictures\n", OnnxRuntimeIn() ? "loaded" : "not loaded", n);
    CHECK(OnnxRuntimeIn(), "the pictures are measured without the image model");
    close_(pc);
}

// how often the bridge's log says it
static int Said(const char* what)
{
    int n = 0; std::error_code none;
    for (const auto& f : std::filesystem::recursive_directory_iterator(pm_env_wstr(L"PUSHMPC_DATA_DIR"), none)) if (f.is_regular_file(none)) {
        std::ifstream in(f.path(), std::ios::binary); const std::string t{ std::istreambuf_iterator<char>(in), {} };
        for (size_t at = t.find(what); at != t.npos; at = t.find(what, at + 1)) ++n; }
    return n;
}
// Kodi, the film's pictures out of the core. mode: a core that has the assist; one that cannot make its pass; one too old to know it
enum class CoreIs { Whole, NoPass, Older };
static void RunAssist(ID3D11Device* dev, ID3D11DeviceContext* ctx, HANDLE mutex, const wchar_t* stub, HMODULE bridge, CoreIs core)
{
    const auto stand = reinterpret_cast<pm_pc_stand_d3d11_fn>(GetProcAddress(bridge, "pm_pc_stand_d3d11")); const auto output = reinterpret_cast<pm_pc_output_fn>(GetProcAddress(bridge, "pm_pc_output"));
    CHECK(stand && output, "the stand-in's exports are missing"); if (!stand || !output) return;
    constexpr const char* kMade = "a picture that stands in gets Colour vision assist too"; constexpr int kY = 120, kU = 90, kV = 170; const char* const name = core == CoreIs::Whole ? "a core that has it" : core == CoreIs::NoPass ? "its pass cannot be made" : "a core of number 7";
    std::printf("== Colour vision assist, %s\n", name);
    const auto user = [&](bool on) { const pm::StoreSave s_ = pm::UpdateSettings([&](pm::Settings& s) { s.colourVision = on ? int(pm::vision::Kind::Green) : 0; s.colourVisionStrength = 100; }); CHECK(s_ == pm::StoreSave::Ok || s_ == pm::StoreSave::Unchanged, "the setting is not stored: %d", int(s_)); };
    std::vector<uint8_t> f(size_t(W) * H * 3 / 2, uint8_t(kY)); for (size_t i = size_t(W) * H; i < f.size(); i += 2) { f[i] = uint8_t(kU); f[i + 1] = uint8_t(kV); }
    D3D11_TEXTURE2D_DESC td = {}; td.Width = W; td.Height = H; td.MipLevels = 1; td.ArraySize = 2; td.Format = DXGI_FORMAT_NV12; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA init[2] = { { f.data(), W, 0 }, { f.data(), W, 0 } }; ComPtr<ID3D11Texture2D> src, arr;
    if (FAILED(dev->CreateTexture2D(&td, init, &src)) || FAILED(dev->CreateTexture2D(&td, nullptr, &arr))) { CHECK(false, "the assist's pictures"); return; }
    double seen[3];   // the truth: the film's colour as that eye is helped to see it, in the film's own codes
    {   const pm::YuvCodes c = pm::CodesOf(pm::YuvColour::kLimited, 8); const pm::LumaShare k = pm::LumaShareOf(pm::YuvColour::kBt709); const double y = (kY - c.black) / c.luma, r = y + 2 * (1 - k.r) * (kV - c.mid) / c.chroma, b = y + 2 * (1 - k.b) * (kU - c.mid) / c.chroma;
        const pm::test::Rgb v = pm::test::SeenApart({ r, (y - k.r * r - k.b * b) / (1 - k.r - k.b), b }, { pm::vision::Kind::Green, 100 }, pm::Light::Sdr); const double l = k.r * v[0] + (1 - k.r - k.b) * v[1] + k.b * v[2];
        seen[0] = c.black + c.luma * l; seen[1] = c.mid + c.chroma * (v[2] - l) / (2 * (1 - k.b)); seen[2] = c.mid + c.chroma * (v[0] - l) / (2 * (1 - k.r)); }
    user(core != CoreIs::Whole);
    SetEnvironmentVariableW(L"PUSHCORE_STUB_NO_VISION", core == CoreIs::NoPass ? L"1" : nullptr);
    pm_pc_cfg cfg = Cfg(stub, 2); cfg.player = PM_PC_PLAYER_KODI; cfg.real_out = 1; int k = 0, n = 0; char err[512] = "";
    pm_pc* const pc = open_(&cfg, dev, mutex, &k, err, sizeof(err)); CHECK(pc != nullptr, "%s: open: %s", name, err); if (!pc) return;
    const auto info = [&] { pm_pc_info i{}; i.struct_size = sizeof(i); output(pc, &i); return i; };
    const auto play = [&](auto&& until) {
        for (const ULONGLONG t0 = GetTickCount64(); !until() && GetTickCount64() - t0 < 15000; Sleep(20)) {
            CHECK(push_(pc, src.Get(), unsigned(n & 1), n * 417083ll, n == 0, err, sizeof(err)) == 0, "%s: push %d: %s", name, n, err); ++n;
            for (int g = 0; g < 8; ++g) { Dest d; d.tex.assign(4, arr.Get()); d.slice.assign(4, 1); if (poll_(pc, 5, DestFn, DoneFn, &d, err, sizeof(err)) <= 0) break; } } };
    const auto row = [&](const char* what, bool on) {   // the core's word, and a picture that stands in twice: both as the core's are
        for (int twice = 0; twice < 2; ++twice) CHECK(stand(pc, src.Get(), 0, arr.Get(), 0, err, sizeof(err)) == 0, "%s, %s: no stand-in: %s", name, what, err);
        double y, u, v; Measure(dev, ctx, arr.Get(), 0, y, u, v); const double off = std::max({ std::fabs(y - (on ? seen[0] : kY)), std::fabs(u - (on ? seen[1] : kU)), std::fabs(v - (on ? seen[2] : kV)) });
        std::printf("%s: the core's pictures have it %d, the stand-in Y %.1f U %.1f V %.1f, %.2f off; made %d times\n", what, info().recoloured, y, u, v, off, Said(kMade));
        CHECK(info().recoloured == int(on) && off < 1.5, "%s, %s: the core says %d, the stand-in is %.2f codes off", name, what, info().recoloured, off); };
    play([&] { return n > 4; });
    if (core != CoreIs::Whole) row("asked for", false);
    else {
        row("off", false); CHECK(Said(kMade) == 0, "the assist is off, and a stand-in's part of it is made");
        for (const bool on : { true, false, true }) { user(on); play([&] { return info().recoloured == int(on); }); row(on ? "switched on in the film" : "switched off in the film", on); }
        CHECK(Said(kMade) == 1, "a stand-in's part of the assist is made %d times", Said(kMade));
    }
    {   // and the app hears why, by what this host tells of its own core
        std::string told; for (const auto& x : pm::live::List()) if (const auto r = pm::live::Read(x.text); r && r->player == pm::live::Program()) for (const auto& l : r->lacks) told += l.row + " " + l.why + "|";
        const char* const want = core == CoreIs::Whole ? "" : core == CoreIs::NoPass ? "ColourVision failed|" : "ColourVision oldCore|"; CHECK(told == want, "%s: the app hears '%s', not '%s'", name, told.c_str(), want); }
    if (core == CoreIs::Older) CHECK(Said("does not have it: update PushMPC") == 1, "the log says %d times why the assist does nothing", Said("does not have it: update PushMPC"));
    close_(pc); user(false); SetEnvironmentVariableW(L"PUSHCORE_STUB_NO_VISION", nullptr);
}
// the same with a core of number 7: the test core reads which it is when it loads, so in a process of its own
static void RunOlder(wchar_t** argv)
{
    wchar_t self[MAX_PATH] = L""; GetModuleFileNameW(nullptr, self, MAX_PATH); constexpr DWORD kThereMs = 120000; DWORD code = 99;
    std::wstring line = std::wstring(L"\"") + self + L"\" \"" + argv[1] + L"\" \"" + argv[2] + L"\" older"; STARTUPINFOW si = { sizeof(si) }; PROCESS_INFORMATION pi = {};
    SetEnvironmentVariableW(L"PUSHCORE_STUB_OLDER", L"1"); std::fflush(stdout); const bool there = CreateProcessW(self, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi); SetEnvironmentVariableW(L"PUSHCORE_STUB_OLDER", nullptr);
    if (there) { if (WaitForSingleObject(pi.hProcess, kThereMs) == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &code); else TerminateProcess(pi.hProcess, code); CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
    CHECK(there && code == 0, "the row with a core of number 7: exit %lu", code);
}

int wmain(int argc, wchar_t** argv)
{
    if (argc < 3) { std::printf("usage: pm_pc_zc_test <pm_pushcore.dll> <stub core folder>\n"); return 2; }
    const bool older = argc > 3 && !wcscmp(argv[3], L"older"); const wchar_t* const who = older ? L"zc7" : L"zc";
    pm::test::OwnRoot own(who);   // before the bridge loads, so it reads these roots too; the guard before anything loads or writes
    if (!pm::test::OwnRoot::Holds(who)) { std::printf("FAIL: stored Enable 0: not under this run's own registry root and data folder (%ls, %ls): nothing written\nFAILED (1)\n", pm::Root().c_str(), pm_env_wstr(L"PUSHMPC_DATA_DIR").c_str()); return 1; }
    const bool d3d12 = GetModuleHandleW(L"d3d12.dll") != nullptr;
    HMODULE b = LoadLibraryW(argv[1]);
    if (!b) { std::printf("cannot load %ls\n", argv[1]); return 1; }
    CHECK(!OnnxRuntimeIn() && d3d12 == (GetModuleHandleW(L"d3d12.dll") != nullptr), "the bridge brings ONNX Runtime or d3d12.dll with it");
    open_ = (pm_pc_open_d3d11_fn)GetProcAddress(b, "pm_pc_open_d3d11");
    push_ = (pm_pc_push_d3d11_fn)GetProcAddress(b, "pm_pc_push_d3d11");
    poll_ = (pm_pc_poll_d3d11_fn)GetProcAddress(b, "pm_pc_poll_d3d11");
    copy_ = (pm_pc_copy_d3d11_fn)GetProcAddress(b, "pm_pc_copy_d3d11");
    close_ = (pm_pc_close_fn)GetProcAddress(b, "pm_pc_close");
    flush_ = (pm_pc_flush_fn)GetProcAddress(b, "pm_pc_flush");
    describe_ = (pm_pc_describe_fn)GetProcAddress(b, "pm_pc_describe");
    if (!open_ || !push_ || !poll_ || !copy_ || !close_ || !describe_ || !flush_) { std::printf("FAIL: zero-copy exports missing\n"); return 1; }

    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
    const D3D_FEATURE_LEVEL fl[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, fl, 2, D3D11_SDK_VERSION, &dev, nullptr, &ctx))) {
        std::printf("no WARP device\n"); return 1;
    }
    HANDLE mutex = CreateMutexExW(nullptr, nullptr, 0, SYNCHRONIZE);   // stands in for VLC's context lock

    if (older) { pm::UpdateSettings([](pm::Settings& s) { s.enable = true; }); RunAssist(dev.Get(), ctx.Get(), mutex, argv[2], b, CoreIs::Older); CloseHandle(mutex); return fails ? 1 : 0; }
    // the "decoder" texture array: slice 0 luma 60, slice 1 luma 180, chroma 128
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = W; td.Height = H; td.MipLevels = 1; td.ArraySize = 2; td.Format = DXGI_FORMAT_NV12; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    std::vector<uint8_t> f0(size_t(W) * H * 3 / 2, 128), f1(f0.size(), 128);
    memset(f0.data(), 60, size_t(W) * H); memset(f1.data(), 180, size_t(W) * H);
    D3D11_SUBRESOURCE_DATA init[2] = { { f0.data(), W, 0 }, { f1.data(), W, 0 } };
    ComPtr<ID3D11Texture2D> src;
    CHECK(SUCCEEDED(dev->CreateTexture2D(&td, init, &src)), "source texture array");
    if (fails) return 1;

    {   // the one Enable gate (stored.h Enabled): stored Enable 0 under this run's own root -> the open loads and opens nothing
        CHECK(pm::UpdateSettings([](pm::Settings& s) { s.enable = false; }) == pm::StoreSave::Ok, "stored Enable 0: written");
        const pm_pc_cfg cfg = Cfg(argv[2], 2);
        int k = 0; char err[512] = "";
        pm_pc* pc = open_(&cfg, dev.Get(), mutex, &k, err, sizeof(err));
        CHECK(!pc && std::strstr(err, "PushMPC is off"), "stored Enable 0: nothing opens (%s)", pc ? describe_(pc) : err);
        if (pc) close_(pc);
        pm::UpdateSettings([](pm::Settings& s) { s.enable = true; });
    }
    Run(dev.Get(), ctx.Get(), mutex, src.Get(), argv[2], 2, false);
    Run(dev.Get(), ctx.Get(), mutex, src.Get(), argv[2], 8, true);
    for (const Colour& c : { Colour{ "BT.601", 6, 1, 120, 90, 170 }, Colour{ "BT.709 full range", 1, 2, 30, 120, 136 }, Colour{ "BT.2020 SDR", 9, 1, 120, 90, 170 } })
        RunColour(dev.Get(), ctx.Get(), mutex, argv[2], c);
    RunAssist(dev.Get(), ctx.Get(), mutex, argv[2], b, CoreIs::NoPass); RunAssist(dev.Get(), ctx.Get(), mutex, argv[2], b, CoreIs::Whole); RunOlder(argv);   // in this order: the core that stays warm for the next film opens with other settings
    standing_ = reinterpret_cast<uint32_t (*)(void)>(GetProcAddress(GetModuleHandleW(L"pushcore.dll"), "pushcore_stub_standing"));
    CHECK(standing_, "the stub says nothing of a call that stands"); if (standing_) RunStands(dev.Get(), mutex, src.Get(), argv[2]);
    CHECK(!OnnxRuntimeIn(), "ONNX Runtime was loaded for films that nobody measured");
    RunMeasured(dev.Get(), mutex, src.Get(), argv[2], b);
    RunFault(dev.Get(), mutex, src.Get(), argv[2]);
    CloseHandle(mutex);
    std::printf(fails ? "FAILED (%d)\n" : "OK\n", fails);
    return fails ? 1 : 0;
}
