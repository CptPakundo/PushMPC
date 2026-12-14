// PushMpcPresentProbe.h (OSD-T3): the renderer's present timing, measured inside its own IDXGISwapChain::Present (slot 8) and
// Present1 (slot 22), patched once per process. Formulas proven in the OSD-T1 / OSD-T2 throwaway proofs: QPC around the
// original Present; frame statistics read at hook ENTRY and after Present (the entry read names frames at video pace); offsets
// dated from MEASURED vblanks only (SyncRefreshCount -> SyncQPCTime); GPU draw time = timestamp span ts0 (after the previous
// Present) -> ts1 (this entry) on the chain's own device, 8-set ring, DONOTFLUSH reads, never waits. Only the chain presenting into
// the video window (the renderer's owner window or a child of it) is measured; every other call passes straight through.
// Safety: the DLL is pinned once patched (the hook stays valid forever; "off" = pass-through); no reference on any chain; device
// refs only while a chain is matched; restore only where the slot still holds our hook; no wait, heap or log inside the hook.
#pragma once
#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <algorithm>
#include <atomic>
#include <format>
#include <string>

namespace pm {

// ---- pure part (contract: tests/contract/osd.cpp) ----
struct ProbeDraw { float ms, callOpenMs, callCloseMs; bool early; };   // early: ts0 already done at entry (idle may leak into the span)
// draw time can be the renderer's work only when not submitted early and neither Present around it blocked more than half a
// refresh (back-pressure: the span then reads one refresh with zero load, OSD-T2 A0/A1); refresh unknown -> hidden
inline bool ProbeDrawShown(const ProbeDraw& d, double refreshMs)
{
    return !d.early && refreshMs > 0 && d.callOpenMs <= refreshMs / 2 && d.callCloseMs <= refreshMs / 2;
}
// measured vblanks (SyncRefreshCount -> SyncQPCTime); a frame's scan-out time only from its own measured refresh, never extrapolated
struct ProbeVblanks {
    UINT src[32] = {}; long long qpc[32] = {}; int n = 0;
    void Note(UINT s, long long q) { if (!q || At(s)) return; src[n % 32] = s; qpc[n % 32] = q; ++n; }
    long long At(UINT s) const { for (int i = 0; i < std::min(n, 32); ++i) if (src[i] == s) return qpc[i]; return 0; }
};
struct ProbeMinMax { float mn = 0, sum = 0, mx = 0; int n = 0; void Add(float v) { mn = n ? std::min(mn, v) : v; mx = n ? std::max(mx, v) : v; sum += v; ++n; } float Mean() const { return n ? sum / n : 0; } };
struct ProbeStats {   // one status window
    ProbeMinMax interval, call, draw, offset;   // ms; offset: Present call -> the frame's measured scan-out
    int frames = 0, named = 0, undated = 0, draws = 0, early = 0, blocked = 0;   // named: frames the statistics named (the offset sample)
    double periodMs = 0, displayMs = 0;         // refresh period from the measured vblanks (0 = none: bitblt windowed, all-zero statistics); the display rate's
    void* window = nullptr;                     // the matched chain's window (the owner or a child of it; last adopted)
};
// S37: the probe is held only while the Stats view is on (the settings in play, read at each renderer poll): taken once the video window is
// found, given back when Stats goes off (a failed window lookup gives nothing back)
enum class ProbeStep : uint8_t { None, Hold, Release };
inline ProbeStep ProbeFollow(bool stats, bool window, bool held) { return stats && window && !held ? ProbeStep::Hold : !stats && held ? ProbeStep::Release : ProbeStep::None; }
// OSD-M7g: per-run sums of the status windows (one run = stream start -> stop); the filter logs ProbeSummary when the run ends
struct ProbeTotals {
    long long frames = 0, draws = 0, shown = 0, early = 0, blocked = 0, dated = 0, named = 0; double periodMs = 0, displayMs = 0; void* window = nullptr;
    void Add(const ProbeStats& p)
    {
        frames += p.frames; draws += p.draws; shown += p.draw.n; early += p.early; blocked += p.blocked; dated += p.offset.n; named += p.named;
        if (p.periodMs > 0) periodMs = p.periodMs; if (p.displayMs > 0) displayMs = p.displayMs; if (p.window) window = p.window;
    }
};
inline std::string ProbeSummary(const ProbeTotals& t)
{
    return std::format("present probe, this run: window 0x{:X}, refresh {:.3f} ms measured ({:.3f} ms display rate); frames {}; GPU draw spans {}: "
                       "shown {}, hidden {} submitted early, {} behind a blocked present; on screen dated {} of {} named",
                       uintptr_t(t.window), t.periodMs, t.displayMs, t.frames, t.draws, t.shown, t.early, t.blocked, t.dated, t.named);
}
inline ProbeStats ProbeReduce(const float* intervals, const float* calls, int nf, const ProbeDraw* d, int nd, const float* offs, int no,
                              int undated, double periodMs, double displayRefreshMs)
{
    ProbeStats s; s.frames = nf; s.named = no + undated; s.undated = undated; s.draws = nd; s.periodMs = periodMs; s.displayMs = displayRefreshMs;
    for (int i = 0; i < nf; ++i) { if (intervals[i] > 0) s.interval.Add(intervals[i]); s.call.Add(calls[i]); }
    for (int i = 0; i < no; ++i) s.offset.Add(offs[i]);
    const double refresh = periodMs > 0 ? periodMs : displayRefreshMs;
    for (int i = 0; i < nd; ++i) {
        if (ProbeDrawShown(d[i], refresh)) s.draw.Add(d[i].ms);
        else if (d[i].early) ++s.early; else ++s.blocked;
    }
    return s;
}

// ---- the hook (process-wide; one filter instance or many) ----
class PresentProbe {
public:
    // one Hold per filter instance that wants the probe (the first in the process patches, on a pool thread); Release when it goes
    static void Hold() { if (s.users.fetch_add(1) == 0) Install(); }
    // once a second from the renderer poll (deliverer thread; never waits): the video window, the display refresh; the reduced
    // status window into Last() and returned (empty when the probe was busy: its samples stay for the next poll)
    static ProbeStats Poll(HWND owner, double displayHz)
    {
        s.target.store(owner, std::memory_order_relaxed);
        s.displayMs = displayHz > 0 ? 1000.0 / displayHz : 0;
        if (!TryAcquireSRWLockExclusive(&s.lock)) return {};
        LARGE_INTEGER now; QueryPerformanceCounter(&now);
        if (s.chain && (now.QuadPart - s.lastPresent) > 2 * s.qpf) Drop();   // the chain stopped presenting: no device ref kept
        float iv[kRing], cl[kRing], of[kRing]; ProbeDraw dr[kRing];
        const int nf = std::min(s.nf, kRing), nd = std::min(s.nd, kRing), no = std::min(s.no, kRing), und = s.undated;
        std::copy_n(s.iv, nf, iv); std::copy_n(s.cl, nf, cl); std::copy_n(s.dr, nd, dr); std::copy_n(s.of, no, of);
        const double per = s.vbLastS != s.vbFirstS ? double(s.vbLastQ - s.vbFirstQ) / (s.vbLastS - s.vbFirstS) * 1000.0 / s.qpf : 0;
        s.nf = s.nd = s.no = s.undated = 0; s.vbFirstS = s.vbLastS; s.vbFirstQ = s.vbLastQ;
        void* const win = s.win;
        ReleaseSRWLockExclusive(&s.lock);
        ProbeStats r = ProbeReduce(iv, cl, nf, dr, nd, of, no, und, per, s.displayMs); r.window = win;
        AcquireSRWLockExclusive(&s.lastLock); s.last = r; ReleaseSRWLockExclusive(&s.lastLock);
        return r;
    }
    // the last status window's values (frames == 0 when nothing matched); any thread
    static ProbeStats Last() { AcquireSRWLockShared(&s.lastLock); const ProbeStats r = s.last; ReleaseSRWLockShared(&s.lastLock); return r; }
    static void Release()   // the filter instance is going away; the last one drops the chain and restores the slots it still owns
    {
        if (s.users.fetch_sub(1) != 1) return;
        s.target = nullptr;
        AcquireSRWLockExclusive(&s.lock); Drop(); ReleaseSRWLockExclusive(&s.lock);
        Restore();
    }
    static bool Patched() { return s.patched; }

private:
    static constexpr int kRing = 512;
    using P8 = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
    using P22 = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
    struct QSet { ID3D11Query *dj = nullptr, *a = nullptr, *b = nullptr; int st = 0; float callOpen = 0, callClose = -1; bool early = false; };
    struct State {
        SRWLOCK lock = SRWLOCK_INIT; std::atomic<int> users{ 0 }; std::atomic<HWND> target{ nullptr }; std::atomic<void**> vt{ nullptr };
        void* orig8 = nullptr; void* orig22 = nullptr; std::atomic<bool> patched{ false }, installing{ false }; double qpf = 0, displayMs = 0;
        IDXGISwapChain* chain = nullptr; void* win = nullptr; UINT w = 0, h = 0; ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr;   // chain: compared only, no ref
        QSet q[8]; int cur = 0, closed = -1; long long lastPresent = 0, prevT0 = 0; float prevCall = 0; UINT lastNamed = 0;
        struct { UINT pc; long long t0; } calls[64] = {}; ProbeVblanks vb; UINT vbFirstS = 0, vbLastS = 0; long long vbFirstQ = 0, vbLastQ = 0;
        float iv[kRing] = {}, cl[kRing] = {}, of[kRing] = {}; ProbeDraw dr[kRing] = {}; int nf = 0, nd = 0, no = 0, undated = 0;
        SRWLOCK lastLock = SRWLOCK_INIT; ProbeStats last;
    };
    static inline State s;
    static inline thread_local bool s_in = false;   // Present1 may call Present through a wrapper: measured once
    static void Restore() { if (void** vt = s.vt.load()) { Swap(&vt[8], (void*)&HookPresent, s.orig8); Swap(&vt[22], (void*)&HookPresent1, s.orig22); s.patched = false; } }

    static void Swap(void** slot, void* from, void* to)
    {
        DWORD old = 0; if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) return;
        InterlockedCompareExchangePointer(slot, to, from); VirtualProtect(slot, sizeof(void*), old, &old);
    }
    static void Install()
    {
        LARGE_INTEGER f; QueryPerformanceFrequency(&f); s.qpf = double(f.QuadPart);
        if (void** vt = s.vt.load()) { Swap(&vt[8], s.orig8, (void*)&HookPresent); Swap(&vt[22], s.orig22, (void*)&HookPresent1); s.patched = true; return; }
        HMODULE self = nullptr;   // pinned: the hook code stays valid even if another hooker keeps our pointer after a restore
        if (s.installing.exchange(true) || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, (LPCWSTR)&HookPresent, &self)) return;
        QueueUserWorkItem([](void*) -> DWORD { FindAndPatch(); return 0; }, nullptr, WT_EXECUTEDEFAULT);   // device + chain creation off the delivery path
    }
    static void FindAndPatch()   // a hidden (never shown) window's flip chain supplies dxgi's shared swap-chain vtable (OSD-T1: "vtable shared: yes")
    {
        WNDCLASSW wc{}; wc.lpfnWndProc = DefWindowProcW; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"PushMpcPresentProbe"; RegisterClassW(&wc);
        HWND hw = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, L"", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr, wc.hInstance, nullptr);
        ID3D11Device* dev = nullptr; IDXGIDevice* xd = nullptr; IDXGIAdapter* ad = nullptr; IDXGIFactory2* fa = nullptr; IDXGISwapChain1* sc = nullptr;
        if (hw && SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, nullptr)) &&
            SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&xd))) && SUCCEEDED(xd->GetAdapter(&ad)) && SUCCEEDED(ad->GetParent(IID_PPV_ARGS(&fa)))) {
            DXGI_SWAP_CHAIN_DESC1 d{}; d.Width = d.Height = 64; d.Format = DXGI_FORMAT_B8G8R8A8_UNORM; d.SampleDesc.Count = 1;
            d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; d.BufferCount = 2; d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            if (SUCCEEDED(fa->CreateSwapChainForHwnd(dev, hw, &d, nullptr, nullptr, &sc))) {
                void** vt = *reinterpret_cast<void***>(sc);
                s.orig8 = vt[8]; s.orig22 = vt[22];   // kept forever (never cleared)
                Swap(&vt[8], s.orig8, (void*)&HookPresent); Swap(&vt[22], s.orig22, (void*)&HookPresent1);
                s.vt = vt; s.patched = vt[8] == (void*)&HookPresent;
                if (!s.users) Restore();   // the last user left while we were patching
            }
        }
        for (IUnknown* u : { (IUnknown*)sc, (IUnknown*)fa, (IUnknown*)ad, (IUnknown*)xd, (IUnknown*)dev }) if (u) u->Release();
        if (hw) DestroyWindow(hw);
    }
    static void DropGpu()
    {
        for (QSet& q : s.q) { for (ID3D11Query** p : { &q.dj, &q.a, &q.b }) if (*p) { (*p)->Release(); *p = nullptr; } q.st = 0; }
        if (s.ctx) s.ctx->Release(); if (s.dev) s.dev->Release();
        s.ctx = nullptr; s.dev = nullptr;
    }
    static void Drop()   // under the lock: no device or query ref outlives the matched chain; OSD-F1: nor its window (a run that never matches logs 0x0)
    {
        DropGpu(); s.chain = nullptr; s.win = nullptr; s.closed = -1; s.prevT0 = 0; s.vb = {}; s.lastNamed = 0; s.vbFirstS = s.vbLastS = 0;
    }
    static bool Adopt(IDXGISwapChain* sc, const DXGI_SWAP_CHAIN_DESC& dd)
    {
        Drop(); s.chain = sc; s.win = dd.OutputWindow; s.w = dd.BufferDesc.Width; s.h = dd.BufferDesc.Height;
        ID3D11Multithread* mt = nullptr;   // GPU spans only where the context is protected (another thread may use it: LAV, MPC-VR)
        if (FAILED(sc->GetDevice(IID_PPV_ARGS(&s.dev)))) return true;   // not D3D11: interval + call time only
        s.dev->GetImmediateContext(&s.ctx);
        const bool prot = SUCCEEDED(s.ctx->QueryInterface(IID_PPV_ARGS(&mt))) && mt->GetMultithreadProtected(); if (mt) mt->Release();
        D3D11_QUERY_DESC d{};
        for (QSet& q : s.q) { if (!prot) break; d.Query = D3D11_QUERY_TIMESTAMP_DISJOINT; s.dev->CreateQuery(&d, &q.dj); d.Query = D3D11_QUERY_TIMESTAMP; s.dev->CreateQuery(&d, &q.a); s.dev->CreateQuery(&d, &q.b); }
        if (!prot || !s.q[7].b) DropGpu();
        return true;
    }
    static void ReadStats(IDXGISwapChain* sc)   // every read: note the measured vblank; a newly named frame gets its offset from ITS OWN refresh
    {
        DXGI_FRAME_STATISTICS st{}; const HRESULT hr = sc->GetFrameStatistics(&st);
        if (hr == DXGI_ERROR_FRAME_STATISTICS_DISJOINT) { s.vb = {}; s.vbFirstS = s.vbLastS = 0; return; }
        if (hr != S_OK || !st.SyncQPCTime.QuadPart) return;
        s.vb.Note(st.SyncRefreshCount, st.SyncQPCTime.QuadPart);
        if (!s.vbFirstS) { s.vbFirstS = st.SyncRefreshCount; s.vbFirstQ = st.SyncQPCTime.QuadPart; }
        s.vbLastS = st.SyncRefreshCount; s.vbLastQ = st.SyncQPCTime.QuadPart;
        if (!st.PresentCount || st.PresentCount == s.lastNamed) return;
        s.lastNamed = st.PresentCount;
        const auto& c = s.calls[st.PresentCount % 64]; const long long v = s.vb.At(st.PresentRefreshCount);
        if (c.pc != st.PresentCount || !c.t0) return;
        if (v) s.of[s.no++ % kRing] = float((v - c.t0) * 1000.0 / s.qpf); else ++s.undated;
    }
    static void ReadClosed()
    {
        for (QSet& q : s.q) if (q.st == 2 && q.callClose >= 0) {
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj; UINT64 a, b;
            if (s.ctx->GetData(q.dj, &dj, sizeof dj, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK || s.ctx->GetData(q.a, &a, sizeof a, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
                s.ctx->GetData(q.b, &b, sizeof b, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
            if (!dj.Disjoint && dj.Frequency) s.dr[s.nd++ % kRing] = { float((b - a) * 1000.0 / dj.Frequency), q.callOpen, q.callClose, q.early };
            q.st = 0;
        }
    }
    static bool Enter(IDXGISwapChain* sc)   // before the original Present; true = this is the video chain
    {
        const HWND t = s.target.load(std::memory_order_relaxed);
        if (!t || !TryAcquireSRWLockExclusive(&s.lock)) return false;
        DXGI_SWAP_CHAIN_DESC dd{}; bool mine = SUCCEEDED(sc->GetDesc(&dd)) && (dd.OutputWindow == t || IsChild(t, dd.OutputWindow));
        if (mine && (sc != s.chain || dd.BufferDesc.Width != s.w || dd.BufferDesc.Height != s.h)) mine = Adopt(sc, dd);   // new chain, resize, device change
        else if (!mine && sc == s.chain) Drop();   // our chain now presents elsewhere (or the address was reused)
        if (mine) {
            ReadStats(sc);
            if (QSet& q = s.q[s.cur]; s.ctx && q.st == 1) {
                UINT64 t0; q.early = s.ctx->GetData(q.a, &t0, sizeof t0, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
                s.ctx->End(q.b); s.ctx->End(q.dj); q.st = 2; q.callClose = -1; s.closed = s.cur; s.cur = (s.cur + 1) % 8;
            }
        }
        ReleaseSRWLockExclusive(&s.lock);
        return mine;
    }
    static void After(IDXGISwapChain* sc, HRESULT hr, long long t0, long long t1)
    {
        if (!TryAcquireSRWLockExclusive(&s.lock)) return;
        if (sc == s.chain && hr == S_OK) {
            const float call = float((t1 - t0) * 1000.0 / s.qpf);
            UINT pc = 0; if (SUCCEEDED(sc->GetLastPresentCount(&pc))) s.calls[pc % 64] = { pc, t0 };
            s.iv[s.nf % kRing] = s.prevT0 ? float((t0 - s.prevT0) * 1000.0 / s.qpf) : 0; s.cl[s.nf++ % kRing] = call;
            s.prevT0 = t0; s.lastPresent = t1;
            ReadStats(sc);
            if (s.ctx) {
                if (s.closed >= 0) { s.q[s.closed].callClose = call; s.closed = -1; }
                ReadClosed();
                if (QSet& q = s.q[s.cur]; q.st == 0) { s.ctx->Begin(q.dj); s.ctx->End(q.a); q.st = 1; q.callOpen = call; }
            }
        } else if (sc == s.chain) { for (QSet& q : s.q) if (q.st == 1) q.st = 0; s.prevT0 = 0; }   // failed / occluded: no span across it
        ReleaseSRWLockExclusive(&s.lock);
    }
    template <class F> static HRESULT Run(IDXGISwapChain* sc, UINT flags, F call)
    {
        if (s_in || (flags & DXGI_PRESENT_TEST) || !s.target.load(std::memory_order_relaxed)) return call();
        s_in = true;
        const bool mine = Enter(sc);
        LARGE_INTEGER a, b; QueryPerformanceCounter(&a); const HRESULT hr = call(); QueryPerformanceCounter(&b);
        if (mine) After(sc, hr, a.QuadPart, b.QuadPart);
        s_in = false;
        return hr;
    }
    static HRESULT STDMETHODCALLTYPE HookPresent(IDXGISwapChain* sc, UINT sync, UINT flags)
    {
        return Run(sc, flags, [&] { return reinterpret_cast<P8>(s.orig8)(sc, sync, flags); });
    }
    static HRESULT STDMETHODCALLTYPE HookPresent1(IDXGISwapChain1* sc, UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* p)
    {
        return Run(sc, flags, [&] { return reinterpret_cast<P22>(s.orig22)(sc, sync, flags, p); });
    }
};

}   // namespace pm
