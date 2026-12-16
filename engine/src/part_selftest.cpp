// part_selftest.cpp: the one self-test of every method of every part (PUSHCORE_SELFTEST_METHODS): it opens, is given two pictures, its picture is looked at (there,
// and not black), it closes. The steps are method_abi.h's, so a new method needs a row of part_methods.h and no test. PUSHMPC_SELFTEST_PART names one part alone: the
// updater's trial of a new one, in a process of its own. Each method gets one of logic/update/trial.h's three words, with the reason.
#include "PushCoreSelfTest.h"
#include "PushCoreXess.h"
#include "base/env.h"
#include "engine/src/part_methods.h"
#include "logic/update/trial.h"
#include "pushmpc/pushcore_abi.h"
#include "veyra/RuntimePaths.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <functional>

using Microsoft::WRL::ComPtr;
namespace pushmpc::selftest {
namespace {
using pm::update::kNone; using pm::update::kPass; using pm::update::kRefused;
constexpr uint32_t kWidth = 1280, kHeight = 720;         // of the result; an upscaler is given half of it
constexpr uint32_t kPictures = 2, kWarmUp = 16;          // two pictures; a method that says it is warming up gets more
constexpr uint32_t kSlots = kWarmUp + 2;                 // its lists wait in the queue's order, so no allocator is used twice
constexpr DWORD kStepMs = 60000, kPrepareMs = 120000;    // until the queue answers; until a worker is ready (its kernels may be built now; half of a trial's time, components.json)
constexpr float kPlainDepth = 0.5f;
constexpr double kStepPixels = 8.0, kBarEvery = 96.0, kBarWide = 12.0, kMiddle = 0.45, kWave = 0.25, kBar = 0.2, kAcross = 0.05, kDown = 0.04;   // the scene
constexpr double kDarkest = 0.05, kFlattest = 0.02;      // the scene's own mean is near 0.47 and its spread near 0.17: below these it is no picture of it
constexpr uint16_t kMinusEight = 0xC800, kMinusFour = 0xC400;   // as halves
constexpr float kFull = 255.0f;

struct Picture { ComPtr<ID3D12Resource> res; D3D12_RESOURCE_STATES at = D3D12_RESOURCE_STATE_COMMON; DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN; uint32_t w = 0, h = 0; };

// the little host around a method: a queue, one list at a time, pictures by the processor
struct Bench {
    ComPtr<ID3D12Device> device; ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> alloc; ComPtr<ID3D12GraphicsCommandList> list; ComPtr<ID3D12Fence> fence;
    std::vector<ComPtr<ID3D12Resource>> uploads;         // alive until the end: the lists that read them
    uint64_t value = 0;
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    ~Bench() { if (event) CloseHandle(event); }

    bool start() {
        return event && SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc))) &&
               SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&list))) && SUCCEEDED(list->Close()) &&
               SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    }
    bool idle() {
        if (FAILED(queue->Signal(fence.Get(), ++value)) || FAILED(fence->SetEventOnCompletion(value, event))) return false;
        return WaitForSingleObject(event, kStepMs) == WAIT_OBJECT_0 && SUCCEEDED(device->GetDeviceRemovedReason());
    }
    bool record(const std::function<bool()>& body) {     // body records; then the list runs to its end
        if (FAILED(alloc->Reset()) || FAILED(list->Reset(alloc.Get(), nullptr))) return false;
        const bool ok = body();
        if (FAILED(list->Close()) || !ok) return false;
        ID3D12CommandList* lists[] = {list.Get()};
        queue->ExecuteCommandLists(1, lists);
        return idle();
    }
    void to(Picture& p, D3D12_RESOURCE_STATES s) {
        if (p.at == s) return;
        D3D12_RESOURCE_BARRIER b{}; b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition = {p.res.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, p.at, s};
        list->ResourceBarrier(1, &b);
        p.at = s;
    }
    bool make(Picture& p, uint32_t w, uint32_t h, DXGI_FORMAT format) {
        D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
        D3D12_RESOURCE_DESC d{}; d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = w; d.Height = h; d.DepthOrArraySize = 1; d.MipLevels = 1; d.Format = format; d.SampleDesc = {1, 0};
        d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        p.format = format; p.w = w; p.h = h;
        return SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, p.at, nullptr, IID_PPV_ARGS(&p.res)));
    }
    bool buffer(uint64_t size, bool back, ComPtr<ID3D12Resource>& b) {
        D3D12_HEAP_PROPERTIES heap{back ? D3D12_HEAP_TYPE_READBACK : D3D12_HEAP_TYPE_UPLOAD};
        D3D12_RESOURCE_DESC d{}; d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; d.Width = size; d.Height = 1; d.DepthOrArraySize = 1; d.MipLevels = 1; d.SampleDesc = {1, 0}; d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        return SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, back ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&b)));
    }
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT print(const Picture& p, uint64_t& size) {
        const D3D12_RESOURCE_DESC d = p.res->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT f{};
        device->GetCopyableFootprints(&d, 0, 1, 0, &f, nullptr, nullptr, &size);
        return f;
    }
    void copy(Picture& p, ID3D12Resource* b, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& f, bool back) {
        D3D12_TEXTURE_COPY_LOCATION texture{p.res.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX}, bytes{b, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
        bytes.PlacedFootprint = f;
        to(p, back ? D3D12_RESOURCE_STATE_COPY_SOURCE : D3D12_RESOURCE_STATE_COPY_DEST);
        back ? list->CopyTextureRegion(&bytes, 0, 0, 0, &texture, nullptr) : list->CopyTextureRegion(&texture, 0, 0, 0, &bytes, nullptr);
    }
    // recorded: the picture filled by the processor, pixel (x, y) written by `put` into its bytes
    bool fill(Picture& p, uint32_t bytesPerPixel, const std::function<void(uint32_t, uint32_t, uint8_t*)>& put) {
        uint64_t size = 0;
        const auto f = print(p, size);
        ComPtr<ID3D12Resource> b; uint8_t* m = nullptr;
        if (!buffer(size, false, b) || FAILED(b->Map(0, nullptr, reinterpret_cast<void**>(&m)))) return false;
        for (uint32_t y = 0; y < p.h; ++y) for (uint32_t x = 0; x < p.w; ++x) put(x, y, m + f.Offset + size_t(y) * f.Footprint.RowPitch + size_t(x) * bytesPerPixel);
        b->Unmap(0, nullptr);
        copy(p, b.Get(), f, false);
        uploads.push_back(std::move(b));
        return true;
    }
};
uint16_t halfOf(float v) {   // 0..1 only
    uint32_t u; std::memcpy(&u, &v, sizeof u);
    const int e = int(u >> 23 & 0xFF) - 127 + 15;
    return e <= 0 ? uint16_t(0) : uint16_t(e << 10 | (u >> 13 & 0x3FF));
}
constexpr int kHalfUnit = 25;   // a half is its 10 bits (and the leading one) times 2^(exponent - 25)
double valueOf(const uint8_t* at, DXGI_FORMAT f) {
    if (f != parts::kHalves) return at[0] / double(kFull);
    uint16_t h; std::memcpy(&h, at, sizeof h);
    return std::ldexp(h >> 10 & 0x1F ? 1024.0 + (h & 0x3FF) : h & 0x3FF, std::max(h >> 10 & 0x1F, 1) - kHalfUnit) * (h & 0x8000 ? -1 : 1);
}
// the scene: soft waves and a hard bar, moving to the right
double scene(double x, double y, uint32_t picture) {
    const double at = x - kStepPixels * picture;
    return kMiddle + kWave * std::sin(at * kAcross) * std::cos(y * kDown) + (std::fmod(std::abs(at), kBarEvery) < kBarWide ? kBar : 0.0);
}
std::string looksAt(Bench& b, Picture& out) {            // "" = a picture
    uint64_t size = 0;
    const auto f = b.print(out, size);
    ComPtr<ID3D12Resource> back; uint8_t* m = nullptr;
    if (!b.buffer(size, true, back) || !b.record([&] { b.copy(out, back.Get(), f, true); return true; }) || FAILED(back->Map(0, nullptr, reinterpret_cast<void**>(&m)))) return "its picture cannot be read";
    const uint32_t bytes = out.format == parts::kHalves ? 8 : 4;
    double sum = 0, squares = 0;
    for (uint32_t y = 0; y < out.h; ++y) for (uint32_t x = 0; x < out.w; ++x) { const double v = valueOf(m + f.Offset + size_t(y) * f.Footprint.RowPitch + size_t(x) * bytes, out.format); sum += v; squares += v * v; }
    const D3D12_RANGE none{0, 0}; back->Unmap(0, &none);
    const double n = double(out.w) * out.h, mean = sum / n, spread = std::sqrt(std::max(0.0, squares / n - mean * mean));
    if (!(mean > kDarkest)) return std::format("its picture is black (mean {:.3f})", mean);
    if (!(spread > kFlattest)) return std::format("its picture is one colour (mean {:.3f}, spread {:.3f})", mean, spread);
    return {};
}

std::string said(const char* word, const std::string& why) { return std::string(word) + "; " + why; }
std::string tryMethod(const Context& ctx, const parts::Part& part, const parts::Known& k) {
    using namespace parts;
    const std::filesystem::path folder = folderOf(k.files, veyra::runtime::localRuntimeDirectory());
    const Method m = find(part, k.id);
    if (const std::string why = parts::whyNot(m, folder); !why.empty()) return said(kNone, why);
    Bench b; std::string why;
    if (!probeDevice(ctx, b.device, b.queue, why) || !b.start()) return said(kRefused, "no device: " + why);
    const bool upscales = k.makes == Makes::Upscale, oneList = !m.call.recordIn;
    const uint32_t w = upscales ? kWidth / 2 : kWidth, h = upscales ? kHeight / 2 : kHeight;
    PmOpen o = openOf(b.device.Get(), b.queue.Get());
    const std::wstring dir = folder.wstring();
    o.runtimeDir = dir.c_str(); o.vendorId = ctx.adapter.VendorId; o.deviceId = ctx.adapter.DeviceId;
    o.width = w; o.height = h; o.outWidth = kWidth; o.outHeight = kHeight; o.format = k.format; o.quality = k.quality; o.multiplier = 2; o.flowMedium = o.flowHigh = k.flow;
    Open open(part, k.id);                               // after the bench: it closes first
    int32_t r = open.open(o);
    if (r == PM_FAILED) return said(k.tellsCard && !(parts::probed(m, o).flags & PM_PROBE_RUNS) ? kNone : kRefused, open.why());
    for (DWORD waited = 0; r == PM_PENDING && waited < kPrepareMs; waited += 100) r = open.poll(100);
    if (r != PM_DONE) return said(kRefused, std::string("it is not ready: ") + open.state().why);
    const std::string version = open.state().version;
    if (ctx.warp) return said(kPass, "opens (its work is not run on the software adapter, which AMD's crashes)");

    Picture seen[2], out, motion, depth;
    if (!b.make(seen[0], w, h, k.format) || !b.make(seen[1], w, h, k.format) || !b.make(out, kWidth, kHeight, k.format) || !b.make(motion, w, h, DXGI_FORMAT_R16G16_FLOAT) || !b.make(depth, w, h, DXGI_FORMAT_R32_FLOAT))
        return said(kRefused, "no memory for the test pictures");
    const auto failed = [&](const char* step, uint32_t i) {
        const std::string why = open.state().why;
        return said(kRefused, std::format("{} at picture {}{}{}", step, i, why.empty() ? "" : ": ", why));
    };
    const uint32_t scale = kWidth / w;
    for (uint32_t i = 0; i < (open.state().flags & PM_STATE_WARMING_UP ? kWarmUp : std::max(kPictures, i)); ++i) {
        Picture &now = seen[i & 1], &before = seen[1 - (i & 1)];
        PmStep s = stepOf(b.list.Get());
        s.in[PM_IN_CURRENT] = now.res.Get(); s.in[PM_IN_PREVIOUS] = i && k.takesFrom ? before.res.Get() : nullptr;
        if (oneList) { s.in[PM_IN_MOTION] = motion.res.Get(); s.in[PM_IN_DEPTH] = depth.res.Get(); }
        s.inWidth = w; s.inHeight = h; s.outWidth = kWidth; s.outHeight = kHeight; s.motionWidth = w; s.motionHeight = h;
        s.t = 0.5f; s.parity = s.slot = i & 1; s.sub = 1; s.multiplier = 2; s.strength = k.makes == Makes::Picture ? 1.0f : 0.0f;
        s.id[0] = i; s.id[1] = i + 1; s.frameMs = kProbeFrameMs; s.intervalSeconds = kProbeFrameMs / 1000.0; s.pts100ns = int64_t(i * double(kProbeFrameMs) * 10000.0);
        s.flags = i ? 0 : PM_STEP_RESET;
        const bool given = b.record([&] {
            const bool put = b.fill(now, k.format == kHalves ? 8 : 4, [&](uint32_t x, uint32_t y, uint8_t* at) {
                const float v = float(scene(double(x) * scale, double(y) * scale, i));
                if (k.format == kHalves) { const uint16_t p[4] = {halfOf(v), halfOf(v), halfOf(v), halfOf(1.0f)}; std::memcpy(at, p, sizeof p); }
                else { at[0] = at[1] = at[2] = uint8_t(v * kFull); at[3] = uint8_t(kFull); }
            });
            if (!put) return false;
            if (!i) {                                    // previous = current + motion: the scene moves 8 result pixels to the right
                const uint16_t back = scale == 1 ? kMinusEight : kMinusFour;
                const bool flat = b.fill(motion, 4, [&](uint32_t, uint32_t, uint8_t* at) { const uint16_t p[2] = {back, 0}; std::memcpy(at, p, sizeof p); }) &&
                                  b.fill(depth, 4, [&](uint32_t, uint32_t, uint8_t* at) { std::memcpy(at, &kPlainDepth, sizeof kPlainDepth); });
                if (!flat) return false;
                b.to(motion, m.call.inState); b.to(depth, m.call.inState);
            }
            b.to(now, m.call.inState);
            return oneList || i < k.takesFrom || open.recordIn(s) == PM_DONE;
        });
        if (!given) return failed("it does not take the picture", i);
        if (i < k.runsFrom) continue;
        if (m.call.run && open.run(s) != PM_DONE) return failed("it does not run", i);
        if (!b.record([&] { b.to(now, m.call.inState); b.to(before, m.call.inState); b.to(out, m.call.outState); s.out = out.res.Get(); return open.recordOut(s) == PM_DONE; })) return failed("it gives no picture", i);
        if (m.call.submitted) open.submitted();
    }
    const std::string look = looksAt(b, out);
    open.close();
    if (!b.idle()) return said(kRefused, "the graphics device was lost when it closed");
    return look.empty() ? said(kPass, version.empty() ? part.version : version) : said(kRefused, look);
}

Result testMethods(const Context& ctx) {
    Result r;
    const std::string only = narrow(pm_env_wstr(L"PUSHMPC_SELFTEST_PART"));
    uint32_t passed = 0, refused = 0;
    for (const parts::Known& k : parts::kKnown) {
        if (!only.empty() && only != k.part) continue;
        const parts::Part& part = std::string_view(k.part) == xess::srPart().id ? xess::srPart() : parts::part(k.part);
        std::string v;
        try { v = tryMethod(ctx, part, k); } catch (const std::exception& e) { v = said(kRefused, std::string("exception: ") + e.what()); }
        passed += v.starts_with(kPass); refused += v.starts_with(kRefused);
        r.fields.push_back({std::string(k.part) + "/" + k.id, std::move(v)});
    }
    r.pass = passed > 0;   // a word for the whole says little: who compares, compares the methods
    r.verdict = said(passed ? kPass : refused ? kRefused : kNone, std::format("{} of {} methods pass, {} refused, the others have no files here or are not for this card", passed, r.fields.size(), refused));
    return r;
}
const Registrar kMethods({PUSHCORE_SELFTEST_METHODS, "methods", &testMethods});
}  // namespace
}  // namespace pushmpc::selftest
