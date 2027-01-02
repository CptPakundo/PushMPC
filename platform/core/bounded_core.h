// platform/core/bounded_core.h - the core's table for a host whose film does not wait for a call that never comes back (a driver that stands): the same functions, but every graph has a
// thread of its own that calls the core, and who calls waits for it as long as the host says (base/bounded_calls.h). From a call that was left on, every call of that graph answers
// PUSHCORE_ERROR at once, its lastError says which one stands, and no graph opens in this process until it is back: it would wait for the same thing. Only the core's own work is on that
// thread: what the host is told (callbacks, pictures, its state) stays on the caller's.
//   A reload is an open: it has the time of one beside a playing graph (kOpenBoundMs) and that of a start's first call. What makes a graph build something (Starts) begins its start again,
// which ends with what was given to it after that (patience.h Started). An open runs on its caller's thread and has no bound here: a film that plays opens beside itself (change_over.h).
// An end is left to itself after its time and nobody hears of it: what is opened next waits its turn in the core, for as long as the graph that closes moves on (engine/src/graph_turn.h).
//   A driver's fault in a call of a graph (bounded_calls.h): nothing of the core is called any more in this process, no graph, no question and no end, so its own notes of what was running stay as
// a crash leaves them, and the next start reads them so. One in a graph's end is said too (the host's left, on the engine's thread), but that graph is gone, and the next one opens.
//   What a call was lent (the picture it copies, the context, the graph that takes over) is held until it is back. Windows, as the core. Test: the stub core's PUSHCORE_STUB_STANDS, in the bridge's and Kodi's suites.
#pragma once
#ifdef _WIN32
#include <array>
#include <atomic>
#include <cstring>
#include <d3d11_4.h>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>
#include <wrl/client.h>
#include "../../base/bounded_calls.h"
#include "../os/exit_first.h"   // the end asks for it
#include "../os/caught.h"
#include "../os/runs_as.h"
#include "graph_open.h"   // kOpenBoundMs, SehCloseGraph
#include "../../logic/auto/step/patience.h"

namespace pm {

class BoundedCore {
public:
    static constexpr const char* kName = "pushcore";                                    // for EnginesAway
    static constexpr const char* kAway = "a call of it has not come back yet";          // why an open was refused: it can be had once that call is back
    // how long, for a film of this stream; gave: a picture came of it; starts: from here it is starting again. graph: which one it is for, once it is there (the host's word of a call that has
    // not come back needs it)
    struct Bound { BoundedHost host; std::function<void(bool made)> gave; std::function<void()> starts; };
    using Graphs = std::shared_ptr<PushCore* const>;
    using For = std::function<Bound(const PushCoreStreamInfo&, Graphs graph)>;
    // ... a film's own patience (logic/auto/step/patience.h). An end that is left is nobody's business: what is opened next waits its turn
    static Bound ForFilm(const PushCoreStreamInfo& si, BoundedHost::Left left)
    {
        const auto time = std::make_shared<step::CallTime>(si.fpsNum > 0 && si.fpsDen > 0 ? double(si.fpsNum) / si.fpsDen : 0.0);
        BoundedHost host = step::BoundBy({ kName }, time, std::move(left)); host.endTold = false;
        return { std::move(host), [time](bool made) { time->Gave(made); }, [time] { time->Starts(); } };
    }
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
        if (real.routeHandover) t.routeHandover = [](PushCore* quick, PushCore* full) { const std::shared_ptr<Real> f = full ? Of(full).real.lock() : nullptr; return Do(quick, "routeHandover", [to = f ? f->core : nullptr](PushCore* x, Has&) { return S().real.routeHandover(x, to); }, 0, f); };
        if (real.routeState) t.routeState = RouteState;
        if (real.routeAdopt) t.routeAdopt = [](PushCore* c, const void* b, uint32_t n) { return Do(c, "routeAdopt", [v = Bytes(b, n)](PushCore* x, Has&) { return S().real.routeAdopt(x, v.data(), uint32_t(v.size())); }); };
        if (real.account) t.account = Account;
        if (real.takeGuardPairs) t.takeGuardPairs = [](PushCore* c, PushCoreGuardPair* to, uint32_t size, uint32_t most, uint32_t* n) { return List(c, "takeGuardPairs", to, size, most, n, S().real.takeGuardPairs); };
        if (real.accountNote) t.accountNote = [](PushCore* c, const PushCoreAccountNote* notes, uint32_t size, uint32_t n) {
            return Do(c, "accountNote", [v = Bytes(notes, size_t(size) * n), size, n](PushCore* x, Has&) { return S().real.accountNote(x, reinterpret_cast<const PushCoreAccountNote*>(v.data()), size, n); }); };
        IfSound<&PushCoreApi::capabilities, &PushCoreApi::importChainSession, &PushCoreApi::hdrCurvePresets, &PushCoreApi::selfTest, &PushCoreApi::prewarm, &PushCoreApi::prewarmRelease, &PushCoreApi::shareVideoSr,
                &PushCoreApi::swapOpen, &PushCoreApi::testOptions>();
        return &t;
    }
    // of a graph of this table: a call of it was left, and it answers nothing any more; for how long now
    static bool Stands(PushCore* c) { return c && Of(c).calls.Away(); }
    static uint64_t Calls() { return S().calls; }   // that went over a graph's thread in this process so far
    static double StandsMs(PushCore* c) { return c ? Of(c).calls.AwayMs() : 0; }

private:
    struct Real { PushCore* core; const BoundedHost::Left left; ~Real() { if (const std::string fault = SehCloseGraph(&S().real, core, S().player); !fault.empty()) left("close raised " + fault, true); } };
    struct Has { int r = PUSHCORE_ERROR; std::string error; };
    struct Graph { PushCore* core; std::function<void(bool)> gave; std::function<void()> starts; BoundedCalls<std::shared_ptr<Real>, Has> calls; std::string said; std::weak_ptr<Real> real; std::optional<int64_t> from = {}; };   // real: closed by the last who has it, its own thread or another graph's call that was lent it; from: the first picture given to it since it starts
    struct State { PushCoreApi real{}, table{}; PlayerLock* player = nullptr; For bound; std::atomic<uint64_t> calls{ 0 }; };
    static State& S() { static State* s = new State(); return *s; }   // never destroyed: a call may come back after the statics
    static Graph& Of(PushCore* c) { return *reinterpret_cast<Graph*>(c); }
    template <auto Member, class Fn = std::remove_reference_t<decltype(std::declval<PushCoreApi&>().*Member)>> struct Sound;
    template <auto Member, class R, class... A> struct Sound<Member, R (*)(A...)> { static R Call(A... a) { return EnginesAway::Fell(kName) ? R(std::is_signed_v<R> ? PUSHCORE_ERROR : 0) : (S().real.*Member)(a...); } };
    template <auto... Member> static void IfSound() { State& s = S(); ((s.real.*Member ? void(s.table.*Member = Sound<Member>::Call) : void()), ...); }
    static std::vector<char> Bytes(const void* p, size_t n) { const auto* b = static_cast<const char*>(p); return b ? std::vector<char>(b, b + n) : std::vector<char>(); }

    static void Starts(PushCore* c) { if (!c) return; Graph& g = Of(c); g.from.reset(); if (g.starts) g.starts(); }
    template <class Call> static int Do(PushCore* c, const char* what, Call call, uint32_t asked = 0, std::shared_ptr<void> its = {})
    {
        if (!c) return PUSHCORE_ERROR;
        Graph& g = Of(c); ++S().calls;
        const bool back = g.calls.Do(what, [call = std::move(call)](std::shared_ptr<Real>& e, Has& h) { h.r = PUSHCORE_ERROR; h.r = call(e->core, h); h.error = h.r < 0 ? S().real.lastError(e->core) : ""; }, asked, std::move(its));
        if (!back && EnginesAway::Fell(kName)) TheExits().last = nullptr;   // its last step at the program's end is a call of it too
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
        if (EnginesAway::Is(kName)) { if (err && n) strncpy_s(err, n, kAway, _TRUNCATE); return nullptr; }
        PushCore* const core = S().real.open(cfg, si, d, err, n); if (!core) return nullptr;
        const auto at = std::make_shared<PushCore*>(); Bound b = S().bound(*si, at); const std::shared_ptr<Real> real(new Real{ core, b.host.left });
        *at = reinterpret_cast<PushCore*>(new Graph{ core, std::move(b.gave), std::move(b.starts), { std::make_unique<std::shared_ptr<Real>>(real), std::move(b.host) }, {}, real });
        return *at;
    }
    static void Close(PushCore* c) { if (c) delete &Of(c); }
    static const char* LastError(PushCore* c) { return c ? Of(c).said.c_str() : S().real.lastError(nullptr); }
    static int DebugPhase(PushCore* c, char* buffer, uint32_t size)
    {
        if (EnginesAway::Fell(kName)) { strncpy_s(buffer, size, "nothing is asked of it any more", _TRUNCATE); return PUSHCORE_OK; }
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
