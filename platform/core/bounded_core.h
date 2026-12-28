// platform/core/bounded_core.h - the core's table for a host whose film does not wait for a call that never comes back (a driver that stands): the same functions, but every graph has a
// thread of its own that calls the core, and who calls waits for it as long as the host says (base/bounded_calls.h). From a call that was left on, every call of that graph answers
// PUSHCORE_ERROR at once, its lastError says which one stands, and no graph opens in this process until it is back: it would wait for the same thing. Only the core's own work is on that
// thread: what the host is told (callbacks, pictures, its state) stays on the caller's.
//   A reload is an open: it has the time of one beside a playing graph (kOpenBoundMs) and that of a start's first call. What makes a graph build something (Starts) begins its start again,
// which ends with what was given to it after that (patience.h Started). An open runs on its caller's thread and has no bound here: a film that plays opens beside itself (change_over.h).
// An end is left to itself after its time and nobody hears of it.
//   What a call was lent (the picture it copies, the context) is held until it is back. Windows, as the core. Test: the stub core's PUSHCORE_STUB_STANDS, in the bridge's and Kodi's suites.
#pragma once
#ifdef _WIN32
#include <array>
#include <cstring>
#include <d3d11_4.h>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include <wrl/client.h>
#include "../../base/bounded_calls.h"
#include "../os/exit_first.h"   // the end asks for it
#include "graph_open.h"   // kOpenBoundMs, SehCloseGraph

namespace pm {

class BoundedCore {
public:
    static constexpr const char* kName = "pushcore";                                    // for EnginesAway
    // how long, for a film of this stream; gave: a picture came of it; starts: from here it is starting again; left: a call of this graph has not come back, on the caller's thread
    struct Bound { BoundedHost host; std::function<void(bool made)> gave; std::function<void()> starts; std::function<void(PushCore*)> left; };
    using For = std::function<Bound(const PushCoreStreamInfo&)>;
    // real: the loaded core's, for as long as the process; one core a process, as everywhere
    static const PushCoreApi* Over(const PushCoreApi& real, PlayerLock& player, For bound)
    {
        State& s = S(); s.real = real; s.player = &player; s.bound = std::move(bound); s.table = real;
        PushCoreApi& t = s.table;
        t.open = Open; t.close = Close; t.lastError = LastError; t.debugPhase = real.debugPhase ? DebugPhase : nullptr;
        t.canSubmit = [](PushCore* c) { const int r = Do(c, "canSubmit", [](PushCore* x, Has&) { return S().real.canSubmit(x); }); return r < 0 ? 1 : r; };   // submit says why
        t.submit = Submit; t.poll = Poll; t.presented = Presented; t.outputInfo = Out<&PushCoreApi::outputInfo>; t.stats = Out<&PushCoreApi::stats>;
        t.flush = Plain<&PushCoreApi::flush>; t.applySettings = Plain<&PushCoreApi::applySettings>; t.reload = Plain<&PushCoreApi::reload>;
        t.setSettings = [](PushCore* c, const PushCoreSettings* p) { Starts(c); return Do(c, "setSettings", [p = p ? std::optional(*p) : std::nullopt](PushCore* x, Has&) { return S().real.setSettings(x, p ? &*p : nullptr); }); };
        t.stageSpans = [](PushCore* c, PushCoreStageSpan* to, uint32_t size, uint32_t most, uint32_t* n) { return List(c, "stageSpans", to, size, most, n, S().real.stageSpans); };
        t.takeGpuTimings = [](PushCore* c, PushCoreGpuTiming* to, uint32_t size, uint32_t most, uint32_t* n) { return List(c, "takeGpuTimings", to, size, most, n, S().real.takeGpuTimings); };
        if (real.drain) t.drain = [](PushCore* c, uint32_t on) { return Do(c, "drain", [on](PushCore* x, Has&) { return S().real.drain(x, on); }); };
        if (real.routeReset) t.routeReset = Plain<&PushCoreApi::routeReset>;
        if (real.releaseVideoSr) t.releaseVideoSr = Upscaler<&PushCoreApi::releaseVideoSr>;
        if (real.upgradeVideoSr) t.upgradeVideoSr = Upscaler<&PushCoreApi::upgradeVideoSr>;
        if (real.routeHandover) t.routeHandover = [](PushCore* quick, PushCore* full) { PushCore* const f = full ? Of(full).core : nullptr; return Do(quick, "routeHandover", [f](PushCore* x, Has&) { return S().real.routeHandover(x, f); }); };
        if (real.routeState) t.routeState = RouteState;
        if (real.routeAdopt) t.routeAdopt = [](PushCore* c, const void* b, uint32_t n) { return Do(c, "routeAdopt", [v = Bytes(b, n)](PushCore* x, Has&) { return S().real.routeAdopt(x, v.data(), uint32_t(v.size())); }); };
        if (real.account) t.account = Account;
        if (real.accountNote) t.accountNote = [](PushCore* c, const PushCoreAccountNote* notes, uint32_t size, uint32_t n) {
            return Do(c, "accountNote", [v = Bytes(notes, size_t(size) * n), size, n](PushCore* x, Has&) { return S().real.accountNote(x, reinterpret_cast<const PushCoreAccountNote*>(v.data()), size, n); }); };
        return &t;
    }
    // of a graph of this table: a call of it was left, and it answers nothing any more; for how long now
    static bool Stands(PushCore* c) { return c && Of(c).calls.Away(); }
    static double StandsMs(PushCore* c) { return c ? Of(c).calls.AwayMs() : 0; }

private:
    struct Real { PushCore* core; ~Real() { SehCloseGraph(&S().real, core, S().player); } };
    struct Has { int r = PUSHCORE_ERROR; std::string error; };
    struct Graph { PushCore* core; std::function<void(bool)> gave; std::function<void()> starts; BoundedCalls<Real, Has> calls; std::string said; std::optional<int64_t> from = {}; };   // from: the first picture given to it since it starts
    struct State { PushCoreApi real{}, table{}; PlayerLock* player = nullptr; For bound; };
    static State& S() { static State* s = new State(); return *s; }   // never destroyed: a call may come back after the statics
    static Graph& Of(PushCore* c) { return *reinterpret_cast<Graph*>(c); }
    static std::vector<char> Bytes(const void* p, size_t n) { const auto* b = static_cast<const char*>(p); return b ? std::vector<char>(b, b + n) : std::vector<char>(); }

    static void Starts(PushCore* c) { if (!c) return; Graph& g = Of(c); g.from.reset(); if (g.starts) g.starts(); }
    template <class Call> static int Do(PushCore* c, const char* what, Call call, uint32_t asked = 0, std::shared_ptr<void> its = {})
    {
        if (!c) return PUSHCORE_ERROR;
        Graph& g = Of(c);
        const bool back = g.calls.Do(what, [call = std::move(call)](Real& e, Has& h) { h.r = PUSHCORE_ERROR; h.r = call(e.core, h); h.error = h.r < 0 ? S().real.lastError(e.core) : ""; }, asked, std::move(its));
        g.said = back ? g.calls.Has().error : "it stands (" + g.calls.Why() + ")";
        return back ? g.calls.Has().r : PUSHCORE_ERROR;
    }
    template <auto Member> static int Plain(PushCore* c)
    {
        constexpr bool opens = Member == &PushCoreApi::reload;
        if constexpr (opens || Member == &PushCoreApi::flush || Member == &PushCoreApi::applySettings) Starts(c);
        return Do(c, opens ? "reload" : "a word to it", [](PushCore* x, Has&) { return (S().real.*Member)(x); }, opens ? uint32_t(kOpenBoundMs) : 0);
    }
    template <auto Member> static int Upscaler(PushCore* c) { Starts(c); return Do(c, "a word to its upscaler", [](PushCore* x, Has&) { return SehUpscaler(S().real.*Member, x); }); }
    template <auto Member, class T> static int Out(PushCore* c, T* to)
    {
        if (!to) return PUSHCORE_ERROR;
        const auto own = std::make_shared<T>(*to);
        const int r = Do(c, "a question", [own](PushCore* x, Has&) { return (S().real.*Member)(x, own.get()); });
        if (r == PUSHCORE_OK) *to = *own;
        return r;
    }
    template <class T, class Fn> static int List(PushCore* c, const char* what, T* to, uint32_t size, uint32_t most, uint32_t* n, Fn fn)
    {
        struct Own { std::vector<char> rows; uint32_t n = 0; }; const auto own = std::make_shared<Own>(); own->rows.resize(size_t(size) * most);
        const int r = Do(c, what, [own, size, most, fn](PushCore* x, Has&) { return fn(x, reinterpret_cast<T*>(own->rows.data()), size, most, &own->n); });
        if (n) *n = r == PUSHCORE_OK ? own->n : 0;
        if (r == PUSHCORE_OK && to) std::memcpy(to, own->rows.data(), size_t(size) * own->n);
        return r;
    }
    static PushCore* Open(const PushCoreConfig* cfg, const PushCoreStreamInfo* si, ID3D11Device* d, char* err, uint32_t n)
    {
        if (EnginesAway::Is(kName)) { if (err && n) strncpy_s(err, n, "a call of it has not come back yet", _TRUNCATE); return nullptr; }
        PushCore* const core = S().real.open(cfg, si, d, err, n); if (!core) return nullptr;
        Bound b = S().bound(*si);
        const auto at = std::make_shared<PushCore*>();   // who it is, once it is there
        if (b.left) b.host.left = [at, left = std::move(b.left)] { left(*at); };
        *at = reinterpret_cast<PushCore*>(new Graph{ core, std::move(b.gave), std::move(b.starts), { std::make_unique<Real>(core), std::move(b.host) }, {} });
        return *at;
    }
    static void Close(PushCore* c) { if (c) delete &Of(c); }
    static const char* LastError(PushCore* c) { return c ? Of(c).said.c_str() : S().real.lastError(nullptr); }
    static int DebugPhase(PushCore* c, char* buffer, uint32_t size)
    {
        if (!c || !Of(c).calls.Away()) return S().real.debugPhase(c ? Of(c).core : nullptr, buffer, size);   // any thread, while it runs
        if (!buffer || !size) return PUSHCORE_ERROR;
        strncpy_s(buffer, size, Of(c).calls.Why().c_str(), _TRUNCATE); return PUSHCORE_OK;
    }
    static int Submit(PushCore* c, ID3D11Texture2D* t, uint32_t slice, int64_t pts, uint32_t flags, const PushCoreSubmitTiming* timing)
    {
        const auto its = std::make_shared<Microsoft::WRL::ComPtr<ID3D11Texture2D>>(t);
        const int r = Do(c, "submit", [t, slice, pts, flags, tm = timing ? std::optional(*timing) : std::nullopt](PushCore* x, Has&) { return S().real.submit(x, t, slice, pts, flags, tm ? &*tm : nullptr); }, 0, its);
        if (Graph& g = Of(c); r == PUSHCORE_OK && !g.from) g.from = pts;
        return r;
    }
    static int Poll(PushCore* c, PushCoreFrame* to, uint32_t size, uint32_t most, uint32_t* n, uint32_t waitMs)
    {
        struct Own { std::array<PushCoreFrame, 32> f; uint32_t n = 0; }; const auto own = std::make_shared<Own>();
        const uint32_t can = std::min<uint32_t>(most, uint32_t(own->f.size()));
        const int r = Do(c, "poll", [own, can, waitMs](PushCore* x, Has&) { return S().real.poll(x, own->f.data(), sizeof(PushCoreFrame), can, &own->n, waitMs); }, waitMs);
        *n = r == PUSHCORE_OK ? own->n : 0;
        for (uint32_t i = 0; i < *n; ++i) pmGiveAt(to, size, i, &own->f[i], sizeof(PushCoreFrame));
        if (Graph& g = Of(c); g.gave && g.from) for (uint32_t i = 0; i < *n; ++i) if (own->f[i].pts100ns >= *g.from) g.gave(own->f[i].kind == PUSHCORE_FRAME_GENERATED);
        return r;
    }
    static int Presented(PushCore* c, uint64_t lease, ID3D11DeviceContext* x)
    {
        const auto its = std::make_shared<Microsoft::WRL::ComPtr<ID3D11DeviceContext>>(x);
        return Do(c, "presented", [lease, x](PushCore* p, Has&) { return S().real.presented(p, lease, x); }, 0, its);
    }
    static int RouteState(PushCore* c, void* to, uint32_t most, uint32_t* n)
    {
        struct Own { std::vector<char> b; uint32_t n = 0; }; const auto own = std::make_shared<Own>(); own->b.resize(to ? most : 0);
        const int r = Do(c, "routeState", [own](PushCore* x, Has&) { return S().real.routeState(x, own->b.empty() ? nullptr : own->b.data(), uint32_t(own->b.size()), &own->n); });
        if (n) *n = own->n;
        if (r == PUSHCORE_OK) std::memcpy(to, own->b.data(), own->n);
        return r;
    }
    static int Account(PushCore* c, uint32_t windowMs, PushCoreAccountSum* sum, PushCoreElementCost* rows, uint32_t size, uint32_t most, uint32_t* n)
    {
        const auto own = std::make_shared<PushCoreAccountSum>(*sum);
        const int r = List(c, "account", rows, size, most, n, [own, windowMs](PushCore* x, PushCoreElementCost* to, uint32_t each, uint32_t room, uint32_t* got) { return S().real.account(x, windowMs, own.get(), to, each, room, got); });
        if (r == PUSHCORE_OK) *sum = *own;
        return r;
    }
};

}  // namespace pm
#endif
