// part_selftest.cpp: the one self-test of every method (PUSHCORE_SELFTEST_METHODS): it opens, is given the pictures of a little film, its answer is judged
// (scene_judge.h), it closes. A part's method is driven by the steps of method_abi.h, one of the core's own graph by the interface a player uses, so a new method
// needs a row of part_methods.h and no test. PUSHMPC_SELFTEST_PART names some alone, "<part>" or "<part>/<method>", "|"-separated:
// the updater's trial of new files, in a process of its own.
// Each method gets one of logic/update/trial.h's words, with the reason.
#include "PushCoreSelfTest.h"
#include "PushCoreXess.h"
#include "base/env.h"
#include "engine/src/core.h"   // the graph itself says which of the core's own methods it runs
#include "engine/src/part_methods.h"
#include "engine/src/scene_judge.h"
#include "logic/update/trial.h"
#include "pushmpc/pushcore_abi.h"
#include "veyra/RuntimePaths.h"
#include <d3d11_4.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <functional>
#include <optional>

using Microsoft::WRL::ComPtr;
namespace pushmpc::selftest {
namespace {
using pm::update::kDeviceLost; using pm::update::kNone; using pm::update::kPass; using pm::update::kRefused;
constexpr uint32_t kPictures = 2, kWarmUp = 16;          // two pictures; a method that says it is warming up gets more
constexpr uint32_t kSlots = kWarmUp + 2;                 // its lists wait in the queue's order, so no allocator is used twice
constexpr DWORD kStepMs = 60000, kPrepareMs = 120000;    // until the queue answers; until a worker is ready (its kernels may be built now; half of a trial's time, components.json)
constexpr float kPlainDepth = 0.5f;
constexpr uint16_t kMinusEight = 0xC800, kMinusFour = 0xC400;   // as halves
constexpr float kFull = 255.0f, kFull10 = 1023.0f;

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
double valueOf(const uint8_t* at, DXGI_FORMAT f) {        // the first colour: the film is grey
    if (f == DXGI_FORMAT_R10G10B10A2_UNORM) { uint32_t all; std::memcpy(&all, at, sizeof all); return (all & 0x3FF) / double(kFull10); }
    if (f != parts::kHalves) return at[0] / double(kFull);
    uint16_t h; std::memcpy(&h, at, sizeof h);
    return std::ldexp(h >> 10 & 0x1F ? 1024.0 + (h & 0x3FF) : h & 0x3FF, std::max(h >> 10 & 0x1F, 1) - kHalfUnit) * (h & 0x8000 ? -1 : 1);
}
std::vector<float> lightOf(const uint8_t* from, size_t pitch, uint32_t w, uint32_t h, DXGI_FORMAT f) {
    std::vector<float> v; v.reserve(size_t(w) * h);
    for (uint32_t y = 0; y < h; ++y) for (uint32_t x = 0; x < w; ++x) v.push_back(float(valueOf(from + y * pitch + size_t(x) * (f == parts::kHalves ? 8 : 4), f)));
    return v;
}
Look looksAt(Bench& b, Picture& out, double moment) {
    uint64_t size = 0;
    const auto f = b.print(out, size);
    ComPtr<ID3D12Resource> back; uint8_t* m = nullptr;
    if (!b.buffer(size, true, back) || !b.record([&] { b.copy(out, back.Get(), f, true); return true; }) || FAILED(back->Map(0, nullptr, reinterpret_cast<void**>(&m)))) return {"its picture cannot be read"};
    const std::vector<float> light = lightOf(m + f.Offset, f.Footprint.RowPitch, out.w, out.h, out.format);
    const D3D12_RANGE none{0, 0}; back->Unmap(0, &none);
    return judge(light, out.w, out.h, moment);
}

std::string said(const char* word, const std::string& why) { return std::string(word) + "; " + why; }
std::string said(const Look& look, const std::string& what) { return look.wrong.empty() ? said(kPass, std::format("{} (likeness {:.3f}, {:+.1f} pixels)", what, look.likeness, look.off)) : said(kRefused, look.wrong); }
std::string tryMethod(const Context& ctx, const parts::Part& part, const parts::Known& k, Bench& b) {
    using namespace parts;
    const std::filesystem::path folder = folderOf(k.files, veyra::runtime::localRuntimeDirectory());
    const On on = pushmpc::installed::OnOf(ctx.luid); const Method m = find(part, k.id, &on);
    if (const std::string why = parts::whyNot(m, folder); !why.empty()) return said(kNone, why);
    if (!runsOn(k, ctx.adapter.VendorId, pm::FamilyOf(ctx.adapter.VendorId, ctx.adapter.Description))) return said(kNone, "it is not meant for this card");
    std::string why;
    if (!probeDevice(ctx, b.device, b.queue, why) || !b.start()) return said(kRefused, "no device: " + why);
    const bool upscales = k.makes == Makes::Upscale, oneList = !m.call.recordIn;
    const uint32_t w = upscales ? kWidth / 2 : kWidth, h = upscales ? kHeight / 2 : kHeight;
    PmOpen o = openOf(b.device.Get(), b.queue.Get());
    const std::wstring dir = folder.wstring();
    o.runtimeDir = dir.c_str(); o.vendorId = ctx.adapter.VendorId; o.deviceId = ctx.adapter.DeviceId;
    o.width = w; o.height = h; o.outWidth = kWidth; o.outHeight = kHeight; o.format = k.format; o.quality = gScore.method == &k ? gScore.level : k.quality; o.multiplier = 2; o.flowMedium = o.flowHigh = k.flow;
    Open open(part, k.id);                               // the bench is the caller's: this closes first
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
    uint32_t last = 0;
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
        last = i;
    }
    const Look look = looksAt(b, out, k.makes == Makes::Frame ? last - 0.5 : last);
    open.close();
    if (!b.idle()) return said(kRefused, "the graphics device was lost when it closed");
    return said(look, version.empty() ? part.version : version);
}

// ---- a method of the core's own graph, asked for through the interface a player uses: the film goes in as decoded pictures, the last picture of its kind is judged
constexpr uint32_t kFilm = 16;                           // pictures: a temporal method has settled, and XeSS FG hands out some pictures late
constexpr uint32_t kPerSecond = 30; constexpr int64_t kBegin100ns = 10000000, kPicture100ns = kBegin100ns / kPerSecond;
constexpr uint32_t kPollMs = 5, kPolled = 16;
struct Player {                                          // a player's side of the core: its device, and the core while it is open
    const PushCoreApi& api; PushCore* core = nullptr;
    ComPtr<ID3D11Device> device; ComPtr<ID3D11DeviceContext> context; ComPtr<ID3D11DeviceContext4> waits;
    ~Player() { if (core) api.close(core); }
    bool gone() const { return (core && core->checkDeviceLost()) || (device && FAILED(device->GetDeviceRemovedReason())); }
    bool start(const LUID& luid) {
        ComPtr<IDXGIFactory4> f; ComPtr<IDXGIAdapter> a; ComPtr<ID3D10Multithread> many; const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_1;
        if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&f))) || FAILED(f->EnumAdapterByLuid(luid, IID_PPV_ARGS(&a))) ||
            FAILED(D3D11CreateDevice(a.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, &level, 1, D3D11_SDK_VERSION, &device, nullptr, &context)) ||
            FAILED(context.As(&waits)) || FAILED(device.As(&many))) return false;
        many->SetMultithreadProtected(TRUE);
        return true;
    }
    ComPtr<ID3D11Texture2D> texture(uint32_t w, uint32_t h, DXGI_FORMAT format, const void* from, uint32_t pitch) {   // from: a decoded picture; none: to be read by the processor
        D3D11_TEXTURE2D_DESC d{}; d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1; d.Format = format; d.SampleDesc = {1, 0};
        d.Usage = from ? D3D11_USAGE_DEFAULT : D3D11_USAGE_STAGING; d.BindFlags = from ? D3D11_BIND_SHADER_RESOURCE : 0; d.CPUAccessFlags = from ? 0 : D3D11_CPU_ACCESS_READ;
        const D3D11_SUBRESOURCE_DATA data{from, pitch, 0};
        ComPtr<ID3D11Texture2D> t; device->CreateTexture2D(&d, from ? &data : nullptr, &t);
        return t;
    }
    ComPtr<ID3D11Texture2D> picture(uint32_t i) {        // NV12, BT.709 limited range, grey
        constexpr double kBlack = 16, kRange = 219; constexpr uint8_t kGrey = 128;
        std::vector<uint8_t> p(size_t(kWidth) * (kHeight + kHeight / 2), kGrey);
        for (uint32_t y = 0; y < kHeight; ++y) for (uint32_t x = 0; x < kWidth; ++x) p[size_t(y) * kWidth + x] = uint8_t(kBlack + kRange * scene(x, y, i) + 0.5);
        return texture(kWidth, kHeight, DXGI_FORMAT_NV12, p.data(), kWidth);
    }
};
std::string tryGraph(const Context& ctx, const parts::Known& k, std::optional<PushCoreCaps>& caps, Player& p) {
    const parts::Ask& ask = k.ask;
    if (ctx.warp) return said(kNone, "the core's graph is not run on the software adapter");
    if (!caps) { caps = pmSized<PushCoreCaps>(); p.api.capabilities(ctx.luid, ctx.root.c_str(), &*caps); }
    if (const uint32_t able = k.opens[0].cap; !(caps->available >> able & 1)) return said(kNone, caps->reason[able]);
    if (!p.start(ctx.adapter.AdapterLuid)) return said(kRefused, "no D3D11 device");

    const bool makes = ask.fg != PUSHCORE_FG_NONE, upscales = ask.sr != PUSHCORE_SR_METHOD_NONE;
    auto s = pmSized<PushCoreSettings>(); auto c = pmSized<PushCoreConfig>(); auto film = pmSized<PushCoreStreamInfo>();
    s.sr = upscales; s.srMethod = upscales ? ask.sr : PUSHCORE_SR_METHOD_RTX; s.srQuality = ask.quality; s.srTarget = PUSHCORE_SR_TARGET_1440P; s.animeSrModel = ask.model;
    s.fgBackend = makes ? ask.fg : PUSHCORE_FG_VFG; s.multiplier = makes ? 2 : 1; s.vfgQuality = s.fgTier = 1; s.fgLite = ask.lite; s.cutGuard = 1;
    s.nr = ask.nr; s.nrTone = s.nrStructure = 1.0f; s.videoHdr = ask.hdr;
    c.callerNow = PUSHCORE_NOW; c.pushfpsDir = ctx.root.c_str(); c.dataDir = L""; c.sr = c.fg = c.multiplier = c.vfgQuality = -1; c.settings = &s;
    film.width = kWidth; film.height = kHeight; film.format = PUSHCORE_INPUT_NV12; film.fpsNum = kPerSecond; film.fpsDen = 1;
    film.range = film.matrix = film.primaries = film.transfer = 1;   // BT.709, limited (FFmpeg's numbers)
    film.displayHdr = ask.hdr;
    char why[512]{};
    if (!(p.core = p.api.open(&c, &film, p.device.Get(), why, sizeof why))) return said(kRefused, why);

    ComPtr<ID3D11Texture2D> last, given; double moment = -1;
    const auto begun = std::chrono::steady_clock::now();
    for (uint32_t i = 0; moment < kFilm - 2;) {
        if (std::chrono::steady_clock::now() - begun > std::chrono::milliseconds(kStepMs)) return said(kRefused, std::format("its pictures do not come ({} given, the last one is of {:.1f})", i, moment));
        if (i < kFilm && p.api.canSubmit(p.core)) {
            if (!given) given = p.picture(i);
            const int r = given ? p.api.submit(p.core, given.Get(), 0, kBegin100ns + i * kPicture100ns, i ? 0 : PUSHCORE_SUBMIT_DISCONTINUITY, nullptr) : PUSHCORE_ERROR;
            if (r == PUSHCORE_OK) { ++i; given.Reset(); } else if (r != PUSHCORE_BUSY) return said(kRefused, std::format("it does not take picture {}: {}", i, p.api.lastError(p.core)));
        }
        PushCoreFrame out[kPolled]{}; uint32_t n = 0;
        if (p.api.poll(p.core, out, sizeof out[0], kPolled, &n, kPollMs) != PUSHCORE_OK) return said(kRefused, p.api.lastError(p.core));
        for (uint32_t j = 0; j < n; ++j) {
            p.waits->Wait(out[j].readyFence, out[j].readyValue);
            if ((out[j].kind == PUSHCORE_FRAME_GENERATED) == makes) {
                D3D11_TEXTURE2D_DESC d{}; out[j].texture->GetDesc(&d);
                if (!last) last = p.texture(d.Width, d.Height, d.Format, nullptr, 0);
                if (last) p.context->CopyResource(last.Get(), out[j].texture);
                moment = double(out[j].pts100ns - kBegin100ns) / kPicture100ns;
            }
            p.api.presented(p.core, out[j].lease, p.context.Get());
        }
        p.context->Flush();
    }
    // the method that was asked for is the one that ran, on its maker's file
    auto st = pmSized<PushCoreStats>(); auto shown = pmSized<PushCoreOutputInfo>(); p.api.stats(p.core, &st); p.api.outputInfo(p.core, &shown);
    std::array<PushCoreGpuTiming, kFilm> t{}; uint32_t n = 0; p.api.takeGpuTimings(p.core, t.data(), sizeof t[0], kFilm, &n);
    const bool rendered = std::any_of(t.begin(), t.begin() + n, [](const PushCoreGpuTiming& x) { return x.nrMs > 0; }), lit = std::any_of(t.begin(), t.begin() + n, [](const PushCoreGpuTiming& x) { return x.videoHdrMs > 0; });
    if ((makes && (st.fgBackend != ask.fg || st.fgFallback)) || (upscales && st.srMethod != ask.sr) || (ask.nr && !rendered) || (ask.hdr && !(lit && shown.hdrOutput)))
        return said(kRefused, std::format("the core did not run it ({})", *st.fgNote ? st.fgNote : shown.description));
    if (!p.core->own.asks(k.id)) return said(kNone, "the core runs another one here: " + p.core->own.names());
    const std::optional<std::string> by = parts::madeBy(k);
    if (!by) return said(kNone, std::format("it ran on another {} than an installed part's", k.opens[0].file));
    D3D11_TEXTURE2D_DESC d{}; D3D11_MAPPED_SUBRESOURCE m{};
    if (!last || (last->GetDesc(&d), FAILED(p.context->Map(last.Get(), 0, D3D11_MAP_READ, 0, &m)))) return said(kRefused, "its picture cannot be read");
    const std::vector<float> light = lightOf(static_cast<const uint8_t*>(m.pData), m.RowPitch, d.Width, d.Height, d.Format);
    p.context->Unmap(last.Get(), 0);
    if (upscales && d.Width <= kWidth) return said(kRefused, std::format("its picture is not larger ({}x{})", d.Width, d.Height));
    return said(judge(light, d.Width, d.Height, moment), by->empty() ? "ran in the core's graph" : *by);
}

Result testMethods(const Context& ctx) {
    Result r; const pushmpc::installed::SelfTest again;
    const std::string only = narrow(pm_env_wstr(L"PUSHMPC_SELFTEST_PART"));
    const auto asked = [&](const std::string& name) { return only.empty() || ("|" + only + "|").find("|" + name + "|") != std::string::npos; };
    uint32_t passed = 0, refused = 0;
    std::optional<PushCoreCaps> caps;                    // asked once, and only for a method of the core's own graph
    for (const parts::Known& k : parts::kKnown) {
        const std::string name = std::string(k.part) + "/" + k.id;
        if (!asked(k.part) && !asked(name)) continue;
        std::string v; Bench b; Player p{*pushcore_getApi(PUSHCORE_NOW)};
        try { v = k.files == parts::Files::Core ? tryGraph(ctx, k, caps, p) : tryMethod(ctx, std::string_view(k.part) == xess::srPart().id ? xess::srPart() : parts::part(k.part), k, b); } catch (const std::exception& e) { v = said(kRefused, std::string("exception: ") + e.what()); }
        if (v.starts_with(kRefused) && (parts::gone(b.device.Get()) || p.gone())) v.replace(0, std::strlen(kRefused), kDeviceLost);   // no method's fault
        passed += v.starts_with(kPass); refused += v.starts_with(kRefused);
        r.fields.push_back({name, std::move(v)});
    }
    r.pass = passed > 0;   // a word for the whole says little: who compares, compares the methods
    r.verdict = said(passed ? kPass : refused ? kRefused : kNone, std::format("{} of {} methods pass, {} refused, the others have no files here or are not for this card", passed, r.fields.size(), refused));
    return r;
}
const Registrar kMethods({PUSHCORE_SELFTEST_METHODS, "methods", &testMethods});
}  // namespace
}  // namespace pushmpc::selftest
