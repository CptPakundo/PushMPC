// pushcore.dll (stub): pushcore's table with no NVIDIA stack, for the VapourSynth plugin's tests and CI (no GPU
// needed: it runs on WARP). It converts each NV12/P010 source frame to RGB on the CPU and hands it out as a real frame;
// with multiplier k > 1 it first hands out k - 1 generated frames that blend the previous and the current source frame
// (pts on the k-th grid), in pushcore's presentation order. The output size equals the source size (PUSHCORE_STUB_SR: see below).
// With grain removal a source frame's pictures come one submit later, as pushcore's do (pushcore_abi.h grainRemoval); the pictures themselves keep their grain.
// It never speaks its caller's own number: it is a core one step newer (a longer table, longer structs), or with
//   PUSHCORE_STUB_NO_VISION=1   : Colour vision assist's pass cannot be made: the output info says that the pictures leave without
//   PUSHCORE_STUB_OLDER=1       : (read at the load) an older one: the last number without Colour vision assist, and without the functions of step 2
//   PUSHCORE_STUB_SKIP_EVERY=N  : no generated frames for every N-th pair (as pushcore's skippedGenerated)
//   PUSHCORE_STUB_OPEN_MS=N     : pushcore_open sleeps N ms (a cold open)
//   PUSHCORE_STUB_RELOAD_MS=N   : pushcore_reload sleeps N ms (a reload past the hosts' bound: their late take-over)
//   PUSHCORE_STUB_NO_FENCE=1    : hand out frames without a fence
//   PUSHCORE_STUB_FULL_HOLD=1   : an open with PUSHCORE_FLAG_WARMUP_GPU_ONLY (the hosts' full graph) ends only after the variable is gone (5 minutes at most): the quick graph stays the core as long as a test needs it; pushcore_stub_held() = how many such opens wait there now
//   PUSHCORE_STUB_SR=1          : PushCoreSettings.sr is honoured: the output is the source fitted into the srTarget box
//                                 (nearest pixel; the settings are logged: "settings sr .. method .. model .. held .. nr ..")
//   PUSHCORE_STUB_FAIL=1, 2 or 3: (read at each call) 1: pushcore_open and pushcore_reload fail for settings with sr 1;
//                                 2: they always fail (the hosts' failure paths after a release); 3: pushcore_reload alone always fails
//   PUSHCORE_STUB_ROUTE="test repair repairShare compose composeShare": pushcore_stats reports the held-frame route
//                                 armed with these medians (ms) and shares (read at each call; unset or empty: not armed)
//   PUSHCORE_STUB_COST="fg,sr,rest" : the GPU ms of each source picture that pushcore_takeGpuTimings hands out (read at each call; unset or empty: none)
//   PUSHCORE_STUB_APART=1       : a source frame's first picture is ready before the others, as a card makes them: one poll finds nothing in between (read at each submit)
//   PUSHCORE_STUB_READY_MS=N    : a picture is there N ms after its submit, as on a card that is behind (read at each submit)
//   PUSHCORE_STUB_ROOM=N        : it takes a source frame only while the pictures of fewer than N are inside, as pushcore on a card (unset: of four; read at each ask)
//   PUSHCORE_STUB_REFUSE_AT=N   : the N-th picture is answered busy though canSubmit said yes, until the next poll: as pushcore does where it lets go of a picture grain removal held back (read at each submit)
//   PUSHCORE_STUB_GROUP_MS=<ms> : pushcore_stats reports a full group's graphics time as measured (read at each call; unset or empty: not measured)
//   PUSHCORE_STUB_DEVICE_GONE=N : once per process: the D3D11 device that took N submits answers "removed" to GetDeviceRemovedReason
//                                 from then on, and no graph opens or submits on it (a lost device, without losing one)
//   PUSHCORE_STUB_STANDS=<call>[:N] : the N-th such call from then on (submit, poll, presented, flush, stats, apply, reload, close; handover: a quick graph's last word to the full one; first: a graph's first submit; old: a poll of a graph that another one has taken over from) does not come back while the variable is so
//                                 (5 minutes at most), as one does that stands in a driver: behind its own work on the device, so without the player's lock. Then it goes on as ever.
//                                 pushcore_stub_standing: how many stand now
//   PUSHCORE_STUB_RAISES=<call> : that call (open, close, submit, poll, apply, reload) raises what a driver's fault raises, inside the core's own work on the device: with the player's lock
// It takes the player's lock as pushcore does, round its own work on the device alone (an older one, PUSHCORE_STUB_OLDER, does not know of it).
// Every call is logged to PUSHCORE_STUB_LOG when set (the tests count opens, flushes and submits there).
#define PUSHCORE_BUILD
#include "../../../base/env.h"   // the one environment reader
#include <windows.h>
#include <d3d11_4.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>
#include "pushmpc/pushcore_abi.h"
#include "../../../logic/auto/methods.h"   // the capability of an upscaler

using Microsoft::WRL::ComPtr;

namespace {
void StubLog(const char* fmt, ...)
{
    char path[MAX_PATH] = {};
    if (!pm_env_a("PUSHCORE_STUB_LOG", path, MAX_PATH)) return;
    static std::mutex m; std::lock_guard<std::mutex> lk(m);
    FILE* f = nullptr; if (fopen_s(&f, path, "ab") || !f) return;
    va_list ap; va_start(ap, fmt); vfprintf(f, fmt, ap); va_end(ap);
    fputs("\r\n", f); fclose(f);
}
std::atomic<uint32_t> g_opens{0};
// round 8: opens with PUSHCORE_FLAG_QUICK_GRAPH, handovers into a full graph before its
// first submit, quick graphs that stay, and calls out of order (an unflagged quick graph, a full graph that already took
// a frame, quick == full); read by the hosts' tests through pushcore_stub_quick
std::atomic<uint32_t> g_quickOpens{0}, g_carries{0}, g_stays{0}, g_badHandovers{0};
std::atomic<uint32_t> g_routeStates{0}, g_routeAdopts{0}, g_routeResets{0}, g_routeBad{0};   // round 8b
// PUSHCORE_STUB_DEVICE_GONE: the one device's answer, through the runtime's method table (slot 39 of ID3D11Device); the stub stays loaded and
// keeps a reference, so no later device can take the address
std::atomic<ID3D11Device*> g_gone{nullptr};
HRESULT (STDMETHODCALLTYPE* g_removedReason)(ID3D11Device*) = nullptr;
HRESULT STDMETHODCALLTYPE RemovedReason(ID3D11Device* d) { return d == g_gone ? DXGI_ERROR_DEVICE_REMOVED : g_removedReason(d); }
void PlantGone(ID3D11Device* d)
{
    static std::once_flag once;
    std::call_once(once, [d] {
        constexpr int kSlot = 39;
        HMODULE self = nullptr; DWORD was = 0;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, reinterpret_cast<LPCWSTR>(&RemovedReason), &self);
        void** slot = *reinterpret_cast<void***>(d) + kSlot;
        if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &was)) return;
        g_removedReason = reinterpret_cast<decltype(g_removedReason)>(*slot); d->AddRef(); g_gone = d;
        *slot = reinterpret_cast<void*>(&RemovedReason);
        VirtualProtect(slot, sizeof(void*), was, &was);
        StubLog("device removed (PUSHCORE_STUB_DEVICE_GONE): reason 0x%08lX", d->GetDeviceRemovedReason());
    });
}
std::atomic<uint32_t> g_standing{0};
std::mutex g_openLock; std::set<const void*> g_open;   // the instances that are not closed
bool IsOpen(const void* c) { const std::lock_guard<std::mutex> lk(g_openLock); return g_open.count(c) != 0; }
std::atomic<PushCore*> g_fed{nullptr};   // the graph that got its first picture last
void Stands(const char* call)
{
    static std::mutex m; static std::string asked; static int left = 0;
    const auto now = [] { char b[64] = {}; return pm_env_a("PUSHCORE_STUB_STANDS", b, sizeof b) ? std::string(b) : std::string(); };
    const std::string word = now(); const size_t colon = word.find(':');
    if (word.empty()) { std::lock_guard<std::mutex> lk(m); asked.clear(); return; }   // the same word again is a new wish
    if (word.substr(0, colon) != call) return;
    { std::lock_guard<std::mutex> lk(m); if (word != asked) { asked = word; left = colon == std::string::npos ? 1 : atoi(word.c_str() + colon + 1); } if (--left != 0) return; }
    constexpr ULONGLONG kLimitMs = 300000;
    StubLog("%s stands", call); ++g_standing;
    for (const ULONGLONG t = GetTickCount64(); now() == word && GetTickCount64() - t < kLimitMs;) Sleep(1);
    --g_standing; StubLog("%s goes on", call);
}
void Raises(const char* call) { char b[16] = {}; if (pm_env_a("PUSHCORE_STUB_RAISES", b, sizeof b) && !strcmp(b, call)) { StubLog("%s raises", call); RaiseException(EXCEPTION_ACCESS_VIOLATION, EXCEPTION_NONCONTINUABLE, 0, nullptr); } }
// what a newer core has behind each struct this caller knows: pmGive must leave it out
template <class T> struct Newer { T known; uint8_t more[24]; };
template <class T> void Give(void* to, const T& t, uint32_t elementSize = 0, uint32_t i = 0)
{
    Newer<T> n; memset(&n, 0xAB, sizeof n); n.known = t;
    if (elementSize) pmGiveAt(to, elementSize, i, &n, sizeof n); else pmGive(to, &n, sizeof n);
}
} // namespace

struct PushCore {
    bool quickFlag = false;
    uint32_t openNo = 0;   // round 8b: this core's open number (g_opens)
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx; ComPtr<ID3D11DeviceContext4> ctx4;
    ComPtr<ID3D11Fence> fence; uint64_t fenceValue = 0;
    PushCoreStreamInfo si{}; PushCoreSettings ps{}; PushCoreOutputInfo oi{}; PushCoreStats st{};
    bool hdrOut = false; uint32_t k = 1;
    uint32_t builtK = 1; PushCoreSettings builtPs{};   // round 15a: what the graph was built with (open / reload)
    bool draining = false;   // round 15a: pushcore_drain(1) until a reload, a live apply, a flush or drain(0) (as pushcore)
    ComPtr<ID3D11Texture2D> inStage; DXGI_FORMAT inFmt = DXGI_FORMAT_NV12;
    std::vector<uint32_t> prev, cur; bool havePrev = false; uint64_t pairs = 0; int64_t prevPts = 0;
    struct Item { ComPtr<ID3D11Texture2D> tex; PushCoreFrame fr{}; bool late = false; ULONGLONG ready = 0; };
    enum class Refuses { No, Now, Did } refuses = Refuses::No;
    std::deque<Item> queue; std::vector<Item> leased, waits; ULONGLONG waitsFrom = 0;   // waits: for the next source frame (grain removal)
    std::vector<ComPtr<ID3D11Texture2D>> pool;
    uint64_t nextLease = 1, sourceIndex = 0, timed = 0, graphFrames = 0;   // graphFrames: submitted since the last build
    std::string err;
    void (*lock)(void*) = nullptr; void (*unlock)(void*) = nullptr; void* its = nullptr;   // the player's
    struct Held { const PushCore& c; explicit Held(const PushCore* p) : c(*p) { if (c.lock) c.lock(c.its); } ~Held() { if (c.lock) c.unlock(c.its); } Held(const Held&) = delete; };
};

// PUSHCORE_STUB_SR: the output size for the settings (as pushcore: the source fitted into the target box; at most 5 %
// larger stays the source size)
static void OutSize(PushCore* c)
{
    c->oi.width = c->si.width; c->oi.height = c->si.height;
    if (!pm_env_int_a("PUSHCORE_STUB_SR", 0) || !c->ps.sr) return;
    const uint32_t tw = c->ps.srTarget == PUSHCORE_SR_TARGET_1440P ? 2560u : c->ps.srTarget == PUSHCORE_SR_TARGET_5K ? 5120u : 3840u;
    const uint32_t th = c->ps.srTarget == PUSHCORE_SR_TARGET_1440P ? 1440u : c->ps.srTarget == PUSHCORE_SR_TARGET_5K ? 2880u : 2160u;
    const double sc = std::min(double(tw) / c->si.width, double(th) / c->si.height);
    if (sc <= 1.05) return;
    c->oi.width = uint32_t(c->si.width * sc + 0.5) & ~1u; c->oi.height = uint32_t(c->si.height * sc + 0.5) & ~1u;
}
static void LogSettings(const PushCore* c, const char* when)
{
    StubLog("settings %s sr %u target %u method %u model %u held %d anim %d hold %u deband %u/%u k %u out %ux%u nr %u grain %d areas %d", when, c->ps.sr, c->ps.srTarget,
            c->ps.srMethod, c->ps.animeSrModel, c->ps.heldFrames, c->ps.animationMode, c->ps.holdFlags, c->ps.deband, c->ps.debandStrength,
            c->ps.multiplier, c->oi.width, c->oi.height, c->ps.nr, c->ps.grainRemoval, int((c->ps.extMask & PUSHCORE_EXT_AREAS) != 0));
}
// HDR10 or SDR out, at every graph build (open, reload) as pushcore: an HDR source, RTX Video HDR or PushMPC's curve, on an HDR display
static void OutSignal(PushCore* c)
{
    const bool in = c->si.transfer == 16 || c->si.transfer == 18, was = c->hdrOut;
    c->hdrOut = (in || c->ps.videoHdr || (c->ps.extMask & PUSHCORE_EXT_SDR_CURVE)) && c->si.displayHdr;
    c->oi.dxgiFormat = c->hdrOut ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
    c->oi.hdrInput = in ? 1 : 0; c->oi.hdrOutput = c->hdrOut ? 1 : 0;
    if (c->hdrOut != was) c->pool.clear();   // textures of the other format
}
// the one publish (pushcore_abi.h generation, as pushcore's hdrout::State::Publish): the multiplier and, on an HDR output with
// PUSHCORE_STUB_HDR_META=peak,min,cll,fall (the cloud's rewritten case), the rewritten HDR10 block; +1 when nothing was published
// yet or what a host must re-read (multiplier, hdrMetaRewritten, hdr10Metadata, recoloured) changed
static void Publish(PushCore* c)
{
    PushCoreOutputInfo n = c->oi; n.multiplier = c->k;
    char b[96] = {}; unsigned peak = 0, mn = 0, cll = 0, fall = 0;
    if (c->hdrOut && c->oi.hdrInput && pm_env_a("PUSHCORE_STUB_HDR_META", b, sizeof(b)) && sscanf_s(b, "%u,%u,%u,%u", &peak, &mn, &cll, &fall) == 4) {
        n.hdrMetaRewritten = 1;
        n.hdr10Metadata.maxMasteringLuminance = peak; n.hdr10Metadata.minMasteringLuminance = mn;
        n.hdr10Metadata.maxContentLightLevel = uint16_t(cll); n.hdr10Metadata.maxFrameAverageLightLevel = uint16_t(fall);
    }
    n.recoloured = (c->ps.extMask & PUSHCORE_EXT_COLOUR_VISION) && !pm_env_int_a("PUSHCORE_STUB_NO_VISION", 0) && !pm_env_int_a("PUSHCORE_STUB_OLDER", 0);   // (an older core knows neither)
    const bool same = c->oi.generation && n.recoloured == c->oi.recoloured && n.multiplier == c->oi.multiplier && n.hdrMetaRewritten == c->oi.hdrMetaRewritten &&
                      std::memcmp(&n.hdr10Metadata, &c->oi.hdr10Metadata, sizeof(n.hdr10Metadata)) == 0;
    if (!same) ++n.generation;
    c->oi = n;
}
static bool ToRgb(PushCore* c, ID3D11Texture2D* src, uint32_t slice)
{
    const uint32_t w = c->si.width, h = c->si.height;
    if (!c->inStage) {
        D3D11_TEXTURE2D_DESC d = {}; src->GetDesc(&d);
        if (d.Width < w || d.Height < h) { c->err = "stub: the picture handed in is smaller than the opened size"; StubLog("submit refused: picture %ux%u, opened for %ux%u", d.Width, d.Height, w, h); return false; }
        D3D11_TEXTURE2D_DESC s = d; s.ArraySize = 1; s.MipLevels = 1; s.Usage = D3D11_USAGE_STAGING; s.BindFlags = 0; s.CPUAccessFlags = D3D11_CPU_ACCESS_READ; s.MiscFlags = 0;
        if (FAILED(c->dev->CreateTexture2D(&s, nullptr, &c->inStage))) { c->err = "stub: staging texture"; return false; }
        c->inFmt = d.Format;
    }
    D3D11_MAPPED_SUBRESOURCE m = {};
    { const PushCore::Held held(c); c->ctx->CopySubresourceRegion(c->inStage.Get(), 0, 0, 0, 0, src, slice, nullptr); c->ctx->Flush(); }
    if (const PushCore::Held held(c); FAILED(c->ctx->Map(c->inStage.Get(), 0, D3D11_MAP_READ, 0, &m))) { c->err = "stub: Map"; return false; }
    D3D11_TEXTURE2D_DESC d = {}; c->inStage->GetDesc(&d);
    const uint8_t* base = static_cast<const uint8_t*>(m.pData);
    const uint8_t* uvBase = base + size_t(m.RowPitch) * d.Height;
    const bool p010 = c->inFmt == DXGI_FORMAT_P010;
    const bool bt2020 = c->si.matrix == 9, bt601 = c->si.matrix == 5 || c->si.matrix == 6;   // as pushcore's YUV pass
    const float kr = bt2020 ? 0.2627f : bt601 ? 0.299f : 0.2126f, kb = bt2020 ? 0.0593f : bt601 ? 0.114f : 0.0722f, kg = 1 - kr - kb;
    const bool full = c->si.range == 2;   // as pushcore's ingress (PushCoreGpu.cpp describeColor)
    const float black = full ? 0.0f : 16.0f, luma = full ? 255.0f : 219.0f, chroma = full ? 255.0f : 224.0f;
    c->cur.resize(size_t(w) * h);
    for (uint32_t y = 0; y < h; ++y) for (uint32_t x = 0; x < w; ++x) {
        float Y, U, V;
        if (p010) {
            Y = (reinterpret_cast<const uint16_t*>(base + size_t(y) * m.RowPitch)[x] >> 6) / 1023.0f;
            const uint16_t* uv = reinterpret_cast<const uint16_t*>(uvBase + size_t(y / 2) * m.RowPitch);
            U = (uv[(x / 2) * 2] >> 6) / 1023.0f; V = (uv[(x / 2) * 2 + 1] >> 6) / 1023.0f;
        } else {
            Y = base[size_t(y) * m.RowPitch + x] / 255.0f;
            const uint8_t* uv = uvBase + size_t(y / 2) * m.RowPitch;
            U = uv[(x / 2) * 2] / 255.0f; V = uv[(x / 2) * 2 + 1] / 255.0f;
        }
        const float yl = (Y - black / 255) * 255 / luma, cb = (U - 0.5f) * 255 / chroma, cr = (V - 0.5f) * 255 / chroma;
        const float r = yl + 2 * (1 - kr) * cr, b = yl + 2 * (1 - kb) * cb, g = (yl - kr * r - kb * b) / kg;
        auto q = [&](float v, float mx) { return uint32_t(std::clamp(v, 0.0f, 1.0f) * mx + 0.5f); };
        c->cur[size_t(y) * w + x] = c->hdrOut ? (q(r, 1023) | (q(g, 1023) << 10) | (q(b, 1023) << 20) | (3u << 30)) : (q(r, 255) | (q(g, 255) << 8) | (q(b, 255) << 16) | (255u << 24));
    }
    { const PushCore::Held held(c); c->ctx->Unmap(c->inStage.Get(), 0); }
    if (c->oi.width != w || c->oi.height != h) {   // the stub's "upscaler": nearest pixel
        std::vector<uint32_t> big(size_t(c->oi.width) * c->oi.height);
        for (uint32_t y = 0; y < c->oi.height; ++y) {
            const uint32_t sy = std::min(h - 1, uint32_t(uint64_t(y) * h / c->oi.height));
            for (uint32_t x = 0; x < c->oi.width; ++x) big[size_t(y) * c->oi.width + x] = c->cur[size_t(sy) * w + std::min(w - 1, uint32_t(uint64_t(x) * w / c->oi.width))];
        }
        c->cur.swap(big);
    }
    return true;
}
static uint32_t Blend(uint32_t a, uint32_t b, float t, bool ten)
{
    uint32_t o = 0;
    const int bits = ten ? 10 : 8, n = ten ? 3 : 4; const uint32_t mask = (1u << bits) - 1;
    for (int i = 0; i < n; ++i) { const float x = float((a >> (i * bits)) & mask), y = float((b >> (i * bits)) & mask); o |= uint32_t(x + (y - x) * t + 0.5f) << (i * bits); }
    return ten ? (o | (3u << 30)) : o;
}
static bool Emit(PushCore* c, const std::vector<uint32_t>& px, int64_t pts, uint32_t kind, uint32_t sub, uint64_t srcIdx)
{
    ComPtr<ID3D11Texture2D> t;
    if (!c->pool.empty()) { t = c->pool.back(); c->pool.pop_back(); }
    else {
        D3D11_TEXTURE2D_DESC d = {};
        d.Width = c->oi.width; d.Height = c->oi.height; d.MipLevels = 1; d.ArraySize = 1; d.SampleDesc.Count = 1;
        d.Format = c->hdrOut ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
        d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        if (FAILED(c->dev->CreateTexture2D(&d, nullptr, &t))) { c->err = "stub: output texture"; return false; }
    }
    const PushCore::Held held(c);
    c->ctx->UpdateSubresource(t.Get(), 0, nullptr, px.data(), c->oi.width * 4, 0);
    PushCore::Item it; it.tex = t;
    it.fr.texture = t.Get(); it.fr.pts100ns = pts; it.fr.sourceIndex = srcIdx; it.fr.kind = kind; it.fr.subframe = sub;
    it.fr.width = c->oi.width; it.fr.height = c->oi.height;
    if (c->fence && c->ctx4) { c->ctx4->Signal(c->fence.Get(), ++c->fenceValue); it.fr.readyFence = c->fence.Get(); it.fr.readyValue = c->fenceValue; }
    c->queue.push_back(it);
    c->st.outputs++; (kind == PUSHCORE_FRAME_REAL ? c->st.real : c->st.generated)++;
    return true;
}

extern "C" {
static int Capabilities(uint64_t, const wchar_t*, PushCoreCaps* to)
{
    if (!to) return PUSHCORE_ERROR;
    if (pm_env_int_a("PUSHCORE_STUB_CAPS_FAIL", 0)) return PUSHCORE_ERROR;   // tests: a core that cannot answer
    PushCoreCaps c = {};
    c.family = PUSHCORE_FAMILY_RTX50; c.vendorId = 0x10DE;
    c.available = c.hardware = (1u << PUSHCORE_CAP_COUNT) - 1;
    strcpy_s(c.adapter, "PushCore stub (RTX 5090 class)");
    Give(to, c);
    return PUSHCORE_OK;
}
static std::atomic<uint32_t> g_held{ 0 };
PUSHCORE_API uint32_t pushcore_stub_held() { return g_held; }
static PushCore* Open(const PushCoreConfig* config, const PushCoreStreamInfo* si, ID3D11Device* dev, char* eb, uint32_t ebn)
{
    PushCoreConfig taken; pmTake(&taken, sizeof taken, config); const PushCoreConfig* const cfg = &taken;
    if (!config || !si || !dev) { if (eb && ebn) strcpy_s(eb, ebn, "stub: bad arguments"); return nullptr; }
    if (const int ms = pm_env_int_a("PUSHCORE_STUB_OPEN_MS", 0)) Sleep(DWORD(ms));
    if (cfg->flags & PUSHCORE_FLAG_WARMUP_GPU_ONLY) { constexpr ULONGLONG kLimitMs = 300000; ++g_held; for (const ULONGLONG t = GetTickCount64(); pm_env_int_a("PUSHCORE_STUB_FULL_HOLD", 0) && GetTickCount64() - t < kLimitMs;) Sleep(10); --g_held; }
    if ((cfg->flags & PUSHCORE_FLAG_WARMUP_GPU_ONLY) && pm_env_int_a("PUSHCORE_STUB_FULL_FAIL", 0)) { if (eb && ebn) strcpy_s(eb, ebn, "stub: the full graph fails (PUSHCORE_STUB_FULL_FAIL)"); return nullptr; }
    if (const int fm = pm_env_int_a("PUSHCORE_STUB_FAIL", 0); fm == 2 || (fm == 1 && cfg->settings && cfg->settings->sr)) {
        StubLog("open fails (PUSHCORE_STUB_FAIL %d)", fm);
        if (eb && ebn) strcpy_s(eb, ebn, "stub: open fails (PUSHCORE_STUB_FAIL)");
        return nullptr;
    }
    if (dev == g_gone) { StubLog("open on the removed device"); if (eb && ebn) strcpy_s(eb, ebn, "stub: the device was removed"); return nullptr; }
    auto* c = new PushCore();
    c->quickFlag = (cfg->flags & PUSHCORE_FLAG_QUICK_GRAPH) != 0;
    if (c->quickFlag) ++g_quickOpens;
    c->dev = dev; dev->GetImmediateContext(&c->ctx); c->ctx.As(&c->ctx4);
    if (!pm_env_int_a("PUSHCORE_STUB_OLDER", 0) && cfg->lockPlayer && cfg->unlockPlayer) c->lock = cfg->lockPlayer, c->unlock = cfg->unlockPlayer, c->its = cfg->playerLock;
    { const PushCore::Held held(c); Raises("open"); }
    pmTake(&c->si, sizeof c->si, si); si = &c->si;
    if (cfg->settings) pmTake(&c->ps, sizeof c->ps, cfg->settings);
    else c->ps.multiplier = cfg->multiplier > 0 ? uint32_t(cfg->multiplier) : 1u;
    c->k = std::clamp<uint32_t>(c->ps.multiplier, 1, 8);
    ComPtr<ID3D11Device5> d5;
    if (!pm_env_int_a("PUSHCORE_STUB_NO_FENCE", 0) && SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&d5)))) d5->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&c->fence));
    OutSize(c);
    c->builtK = c->k; c->builtPs = c->ps;
    OutSignal(c);
    Publish(c);
    snprintf(c->oi.description, sizeof(c->oi.description), "stub: source %ux%u %s -> output %ux%u; FG blend %uX%s", si->width, si->height, si->format ? "P010" : "NV12",
             c->oi.width, c->oi.height, c->k, c->hdrOut ? "; HDR10" : "");
    const uint32_t n = ++g_opens; { const std::lock_guard<std::mutex> lk(g_openLock); g_open.insert(c); }
    c->openNo = n;
    StubLog("open %u %ux%u fmt %u k %u transfer %d displayHdr %u fence %d flags %u meta %g/%g/%g", n, si->width, si->height, si->format, c->k, si->transfer, si->displayHdr, c->fence ? 1 : 0, cfg->flags,
            si->masteringPeakNits, si->maxCllNits, si->maxFallNits);
    LogSettings(c, "open");
    return c;
}
// what waited for the next source frame goes on
static void GoOn(PushCore* c) { c->queue.insert(c->queue.end(), c->waits.begin(), c->waits.end()); c->waits.clear(); }
static int CanSubmit(PushCore* c) { const int room = pm_env_int_a("PUSHCORE_STUB_ROOM", 0); return c && !c->draining && c->leased.size() + c->queue.size() < (room > 0 ? size_t(room) * c->k : 4u * c->k + 4u); }
static int Submit(PushCore* c, ID3D11Texture2D* tex, uint32_t slice, int64_t pts, uint32_t flags, const PushCoreSubmitTiming* given)
{
    PushCoreSubmitTiming timing; pmTake(&timing, sizeof timing, given);
    if (!c || !tex) return PUSHCORE_ERROR;
    if (c->refuses == PushCore::Refuses::No && int(c->st.submitted) + 1 == pm_env_int_a("PUSHCORE_STUB_REFUSE_AT", 0)) c->refuses = PushCore::Refuses::Now;
    if (!CanSubmit(c) || c->refuses == PushCore::Refuses::Now) { c->st.busy++; return PUSHCORE_BUSY; }
    if (const int n = pm_env_int_a("PUSHCORE_STUB_DEVICE_GONE", 0); n > 0 && c->st.submitted >= uint64_t(n)) PlantGone(c->dev.Get());
    if (c->dev.Get() == g_gone) { c->err = "stub: the device was removed"; return PUSHCORE_DEVICE_LOST; }
    if (!ToRgb(c, tex, slice)) return PUSHCORE_ERROR;
    { const PushCore::Held held(c); Raises("submit"); } Stands("submit"); if (!c->graphFrames) Stands("first"), g_fed = c;
    const bool disc = (flags & PUSHCORE_SUBMIT_DISCONTINUITY) != 0;
    StubLog("submit pts %lld disc %d film %lld ahead %u", (long long)pts, disc ? 1 : 0, (long long)timing.filmTime100ns, timing.ahead);
    ++c->graphFrames;
    if (disc) c->havePrev = false;
    GoOn(c); const size_t before = c->queue.size();
    // as pushcore: the pair ending here at its own count, no higher than the graph's (CAD-4a)
    if (const uint32_t pk = timing.pairMultiplier; pk >= 2 && pk <= c->builtK && pk != c->k) { c->k = pk; StubLog("pair k %u (built %u)", pk, c->builtK); Publish(c); }
    if (c->havePrev && c->k > 1) {
        const int skipEvery = pm_env_int_a("PUSHCORE_STUB_SKIP_EVERY", 0);
        ++c->pairs;
        if (skipEvery > 0 && c->pairs % uint64_t(skipEvery) == 0) c->st.skippedGenerated += c->k - 1;
        else {
            std::vector<uint32_t> g(c->cur.size());
            for (uint32_t i = 1; i < c->k; ++i) {
                const float t = float(i) / float(c->k);
                for (size_t p = 0; p < g.size(); ++p) g[p] = Blend(c->prev[p], c->cur[p], t, c->hdrOut);
                const int64_t gp = c->prevPts + int64_t(std::llround(double(pts - c->prevPts) * i / c->k));
                if (!Emit(c, g, gp, PUSHCORE_FRAME_GENERATED, i, c->sourceIndex - 1)) return PUSHCORE_ERROR;
            }
        }
    }
    if (!Emit(c, c->cur, pts, PUSHCORE_FRAME_REAL, 0, c->sourceIndex)) return PUSHCORE_ERROR;
    if (const int ms = pm_env_int_a("PUSHCORE_STUB_READY_MS", 0)) for (size_t i = before; i < c->queue.size(); ++i) c->queue[i].ready = GetTickCount64() + ULONGLONG(ms);
    if (c->queue.size() > before + 1) c->queue[before + 1].late = pm_env_int_a("PUSHCORE_STUB_APART", 0) != 0;
    if (c->ps.grainRemoval) { c->waits.assign(c->queue.begin() + ptrdiff_t(before), c->queue.end()); c->queue.resize(before); c->waitsFrom = GetTickCount64(); }
    c->prev.swap(c->cur); c->havePrev = true; c->prevPts = pts;
    c->sourceIndex++; c->st.submitted++;
    return PUSHCORE_OK;
}
static int Poll(PushCore* c, PushCoreFrame* frames, uint32_t frameSize, uint32_t cap, uint32_t* count, uint32_t)
{
    if (!c || !count) return PUSHCORE_ERROR;
    *count = 0; if (c->refuses == PushCore::Refuses::Now) c->refuses = PushCore::Refuses::Did;
    { const PushCore::Held held(c); Raises("poll"); } Stands("poll"); if (c != g_fed) Stands("old");
    constexpr ULONGLONG kNoNextMs = 250;   // as pushcore: then the frame goes on as it is
    if (!c->waits.empty() && GetTickCount64() - c->waitsFrom > kNoNextMs) GoOn(c);
    while (*count < cap && !c->queue.empty()) {
        if (std::exchange(c->queue.front().late, false) || c->queue.front().ready > GetTickCount64()) break;
        PushCore::Item it = c->queue.front(); c->queue.pop_front();
        it.fr.lease = c->nextLease++;
        Give(frames, it.fr, frameSize, (*count)++);
        c->leased.push_back(it);
    }
    return PUSHCORE_OK;
}
static int Presented(PushCore* c, uint64_t lease, ID3D11DeviceContext*)
{
    if (!c) return PUSHCORE_ERROR;
    Stands("presented");
    for (size_t i = 0; i < c->leased.size(); ++i) if (c->leased[i].fr.lease == lease) { c->pool.push_back(c->leased[i].tex); c->leased.erase(c->leased.begin() + ptrdiff_t(i)); return PUSHCORE_OK; }
    return PUSHCORE_ERROR;
}
// round 15a: as pushcore's drain: no new submit until a reload, a live apply, a flush or drain(0)
static int Drain(PushCore* c, uint32_t on)
{
    if (!c) return PUSHCORE_ERROR;
    if (c->draining != (on != 0)) StubLog("drain %u", on);
    c->draining = on != 0;
    if (on) GoOn(c);   // as pushcore: no next source frame comes here
    return c->queue.empty() && c->leased.empty() ? PUSHCORE_OK : PUSHCORE_BUSY;
}
static int Flush(PushCore* c)
{
    if (!c) return PUSHCORE_ERROR;
    Stands("flush");
    c->draining = false;
    if (!c->leased.empty()) return PUSHCORE_BUSY;
    GoOn(c);
    for (auto& it : c->queue) c->pool.push_back(it.tex);
    c->queue.clear(); c->havePrev = false;
    StubLog("flush");
    return PUSHCORE_OK;
}
static int Reload(PushCore* c)
{
    if (!c) return PUSHCORE_ERROR;
    if (!c->leased.empty()) return PUSHCORE_BUSY;
    { const PushCore::Held held(c); Raises("reload"); } Stands("reload");
    if (const int ms = pm_env_int_a("PUSHCORE_STUB_RELOAD_MS", 0)) Sleep(DWORD(ms));
    if (const int fm = pm_env_int_a("PUSHCORE_STUB_FAIL", 0); fm >= 2 || (fm == 1 && c->ps.sr)) { StubLog("reload fails (PUSHCORE_STUB_FAIL %d)", fm); return PUSHCORE_ERROR; }
    c->k = std::clamp<uint32_t>(c->ps.multiplier, 1, 8);
    c->builtK = c->k; c->builtPs = c->ps; c->draining = false; c->graphFrames = 0;
    c->queue.clear(); c->waits.clear(); c->havePrev = false;
    if (pm_env_int_a("PUSHCORE_STUB_SR", 0)) { OutSize(c); c->pool.clear(); }   // the output size follows the settings
    OutSignal(c);
    Publish(c);
    StubLog("reload k %u", c->k);
    LogSettings(c, "reload");
    return PUSHCORE_OK;
}
// round 15a: as pushcore's live path, a frame generation multiplier no higher than the one the graph was built with,
// with nothing else changed, applies on the running graph (the outputs per source frame from the next frame); anything
// else needs a reload
static int ApplySettings(PushCore* c)
{
    if (!c) return PUSHCORE_ERROR;
    { const PushCore::Held held(c); Raises("apply"); } Stands("apply");
    PushCoreSettings a = c->ps, b = c->builtPs; a.multiplier = b.multiplier = 0;
    a.colourVision = b.colourVision = 0; a.extMask &= ~PUSHCORE_EXT_COLOUR_VISION; b.extMask &= ~PUSHCORE_EXT_COLOUR_VISION;   // live, as pushcore takes it
    const uint32_t k = c->ps.multiplier;
    if (std::memcmp(&a, &b, sizeof(a)) != 0 || k < 2 || k > c->builtK || c->builtK < 2) return PUSHCORE_NEEDS_REBUILD;
    if (k != c->k) { c->k = k; StubLog("applySettings live k %u (built %u)", k, c->builtK); }
    Publish(c);
    c->draining = false;   // no reload follows: the drain ends here (as pushcore's live path)
    return PUSHCORE_OK;
}
static int SetSettings(PushCore* c, const PushCoreSettings* s)
{
    if (!c) return PUSHCORE_ERROR;
    if (s) pmTake(&c->ps, sizeof c->ps, s);
    StubLog("setSettings k %u", c->ps.multiplier);
    return PUSHCORE_OK;
}
static int ImportChainSession(const wchar_t*, PushCoreSettings*, char* eb, uint32_t n) { if (eb && n) strcpy_s(eb, n, "stub: no chain session"); return PUSHCORE_ERROR; }
static int OutputInfo(PushCore* c, PushCoreOutputInfo* i) { if (!c || !i) return PUSHCORE_ERROR; Give(i, c->oi); return PUSHCORE_OK; }
static int Stats(PushCore* c, PushCoreStats* s)
{
    if (!c || !s) return PUSHCORE_ERROR;
    Stands("stats");
    c->st.liveMultiplierMax = c->builtK >= 2 ? c->builtK : 0;
    c->st.leasesOut = c->leased.size(); c->st.pendingFrames = c->queue.size() + c->waits.size();   // as pushcore: with what it holds for the next source frame
    // the upscaler that runs (the hosts report it from here): the stub runs what it was asked for
    c->st.srMethod = c->ps.sr ? c->ps.srMethod : PUSHCORE_SR_METHOD_NONE;
    c->st.animeSrModel = c->st.srMethod == PUSHCORE_SR_METHOD_PMML ? c->ps.animeSrModel : ~0u;
    // PUSHCORE_STUB_SR_LOST=<method>: a graph with that upscaler loses it after its first frame (the hosts' replacement)
    const bool lost = c->builtPs.sr && c->graphFrames && int(c->builtPs.srMethod) == pm_env_int_a("PUSHCORE_STUB_SR_LOST", -1);
    c->st.srLost = lost ? 1u << pm::UpRowOf(pm::UpscalerOfCore(c->builtPs.srMethod)).cap : 0u;
    if (lost) c->st.srMethod = PUSHCORE_SR_METHOD_PLAIN;
    // PUSHCORE_STUB_GROUP_MS=<ms>: a full group's measured graphics time (the hosts' late film)
    const int group = pm_env_int_a("PUSHCORE_STUB_GROUP_MS", 0);
    c->st.fullCostRecentMs = group; c->st.fullCostRecentN = group > 0 ? 8 : 0;
    {
        // PUSHCORE_STUB_ROUTE: the held-frame route armed with the given measured work (the hosts' route re-decide tests)
        char b[128] = {}; double t = 0, r = 0, rs = 0, cm = 0, cs = 0;
        const bool armed = pm_env_a("PUSHCORE_STUB_ROUTE", b, sizeof(b)) && sscanf_s(b, "%lf %lf %lf %lf %lf", &t, &r, &rs, &cm, &cs) == 5;
        c->st.routeArmed = armed ? 1u : 0u;
        c->st.testMsP50 = armed ? t : 0; c->st.repairMsP50 = armed ? r : 0; c->st.composeMsP50 = armed ? cm : 0;
        c->st.repairShare = armed ? float(rs) : 0.f; c->st.composeShare = armed ? float(cs) : 0.f;
    }
    Give(s, c->st);
    return PUSHCORE_OK;
}
static int StageSpans(PushCore*, PushCoreStageSpan*, uint32_t, uint32_t, uint32_t* n) { if (n) *n = 0; return PUSHCORE_OK; }
static int TakeGpuTimings(PushCore* c, PushCoreGpuTiming* to, uint32_t size, uint32_t capacity, uint32_t* n)
{
    *n = 0; double fg = 0, sr = 0, rest = 0; constexpr int kAll = 3;
    if (swscanf_s(pm_env_wstr(L"PUSHCORE_STUB_COST").c_str(), L"%lf,%lf,%lf", &fg, &sr, &rest) != kAll) return PUSHCORE_OK;   // the process' own block: the tests set it while they run
    for (; *n < capacity && c->timed < c->sourceIndex; ++*n) {
        auto t = pmSized<PushCoreGpuTiming>(); t.sourceFrameId = ++c->timed; t.pairMultiplier = c->k; t.nrMs = t.videoHdrMs = -1;
        t.fgBatchMs = c->k > 1 ? fg : -1; t.srMs = c->ps.sr ? sr : -1; t.busyMs = t.graphBusyMs = std::max(0.0, t.fgBatchMs) + std::max(0.0, t.srMs) + rest;
        pmGiveAt(to, size, *n, &t, sizeof t);
    }
    return PUSHCORE_OK;
}
static uint32_t HdrCurvePresets(char* out, uint32_t size) { if (out && size) *out = 0; return 1; }
static int SelfTest(uint64_t, const wchar_t*, uint32_t, uint32_t, char* report, uint32_t n) { if (report && n) strcpy_s(report, n, "{}"); return PUSHCORE_OK; }
static const char* LastError(PushCore* c) { return c ? c->err.c_str() : "stub: no instance"; }
static void Close(PushCore* c) { Stands("close"); { const PushCore::Held held(c); Raises("close"); } StubLog("close"); { const std::lock_guard<std::mutex> lk(g_openLock); g_open.erase(c); } delete c; }
PUSHCORE_API uint32_t pushcore_stub_standing(void) { return g_standing; }
PUSHCORE_API uint32_t pushcore_stub_opens(void) { return g_opens; }
// round 8: the route's handover (PushCoreApi.routeHandover); the stub checks the hosts' order of calls
static int RouteHandover(PushCore* quick, PushCore* full)
{
    if (!quick || quick == full || !quick->quickFlag || (full && (full->sourceIndex != 0 || full->quickFlag))) {
        ++g_badHandovers; StubLog("routeHandover REFUSED"); return PUSHCORE_ERROR;
    }
    if (full) Stands("handover");
    if (full && !IsOpen(full)) { ++g_badHandovers; StubLog("routeHandover into a graph that was closed"); return PUSHCORE_ERROR; }
    if (full) { ++g_carries; StubLog("routeHandover carry"); }
    else { ++g_stays; quick->quickFlag = false; StubLog("routeHandover stays"); }
    return PUSHCORE_OK;
}
// tests: out[0] opens with PUSHCORE_FLAG_QUICK_GRAPH, [1] handovers into a full graph, [2] quick graphs that stay, [3] refused
PUSHCORE_API void pushcore_stub_quick(uint32_t out[4]) { out[0] = g_quickOpens; out[1] = g_carries; out[2] = g_stays; out[3] = g_badHandovers; }
// round 8b: the gate's state out of a core (a blob naming that core's open number), into
// a core before its first submit (anything else is refused), and a new file's reset; read through pushcore_stub_route
static int RouteState(PushCore* c, void* buf, uint32_t cap, uint32_t* size)
{
    if (!c || !size) return PUSHCORE_ERROR;
    *size = 8;
    if (!buf || cap < 8) return PUSHCORE_ERROR;
    const uint32_t blob[2] = { 0x42555453u /* 'STUB' */, c->openNo };
    memcpy(buf, blob, 8); ++g_routeStates; StubLog("routeState of open %u", c->openNo);
    return PUSHCORE_OK;
}
static int RouteAdopt(PushCore* c, const void* buf, uint32_t size)
{
    uint32_t blob[2] = {};
    if (c && buf && size == 8) memcpy(blob, buf, 8);
    if (!c || blob[0] != 0x42555453u || c->sourceIndex != 0) { ++g_routeBad; StubLog("routeAdopt REFUSED"); return PUSHCORE_ERROR; }
    ++g_routeAdopts; StubLog("routeAdopt into open %u from open %u", c->openNo, blob[1]);
    return PUSHCORE_OK;
}
static int RouteReset(PushCore* c)
{
    if (!c) return PUSHCORE_ERROR;
    ++g_routeResets; StubLog("routeReset open %u", c->openNo);
    return PUSHCORE_OK;
}
// tests: out[0] states exported, [1] adopted, [2] new-file resets, [3] adopts refused
PUSHCORE_API void pushcore_stub_route(uint32_t out[4]) { out[0] = g_routeStates; out[1] = g_routeAdopts; out[2] = g_routeResets; out[3] = g_routeBad; }
PUSHCORE_API const PushCoreApi* pushcore_getApi(uint32_t)
{
    static const Newer<PushCoreApi> table = [] {
        Newer<PushCoreApi> t; memset(&t, 0xAB, sizeof t);
        PushCoreApi& a = t.known = {};
        const bool older = pm_env_int_a("PUSHCORE_STUB_OLDER", 0) != 0;
        a.structSize = older ? uint32_t(offsetof(PushCoreApi, prewarm)) : uint32_t(sizeof t);
        a.now = uint16_t(older ? PUSHCORE_RECOLOURS - 1 : PUSHCORE_NOW + 1); a.oldest = PUSHCORE_OLDEST;
        a.open = Open; a.close = Close; a.lastError = LastError; a.canSubmit = CanSubmit; a.submit = Submit; a.poll = Poll; a.presented = Presented; a.flush = Flush;
        a.setSettings = SetSettings; a.applySettings = ApplySettings; a.reload = Reload; a.outputInfo = OutputInfo; a.stats = Stats; a.stageSpans = StageSpans;
        a.takeGpuTimings = TakeGpuTimings; a.capabilities = Capabilities; a.importChainSession = ImportChainSession;
        a.hdrCurvePresets = HdrCurvePresets; a.selfTest = SelfTest;
        a.drain = Drain; a.routeHandover = RouteHandover; a.routeState = RouteState; a.routeAdopt = RouteAdopt; a.routeReset = RouteReset;
        return t;
    }();
    return &table.known;
}
}
