// platform/core/change_over.h - a second graph beside the running one and its take-over at a source picture, so the picture never stops: the fast
// start's full graph after the quick one, and a change during play that needs a new graph. Windows, as the core.
//   Beside      one pushcore_open on a thread of its own; its graph is given over once, or closed by that thread when nobody wants it any more
//   ChangeOver  at a source picture the new graph gets the same picture as its first one; the running graph hands out everything up to that
//               picture (what the new one makes of it is dropped), then it retires and gives its native upscaler on
// The host holds its own core lock around every call of ChangeOver and keeps what is its own: its log, what it tells its player, when an idle
// graph closes. Contract: routes/dshow/tools/reload_test.cpp; with the stub core: tests/e2e/mpv_engine_test.cpp.
#pragma once
namespace pm {

// What a change of the settings does while pictures play: the one rule of every route and every player. On the running graph where that takes it; else
// by a second graph that takes over at a picture; else a change of the USER's does not wait ("Apply at once", 12-17): the running graph plays out, closes
// and the new one opens, by the host itself where the player keeps the pictures' shape, by the player (the film or its filter opened again) where it does
// not. What Auto changes by itself then waits for a seek.
enum class Way { Live, Beside, Reopen, Wait };
struct Asked { bool user = false, live = false, shape = true, room = true; };   // live: the running graph took it; shape: size, count and signal stay what the player was told
constexpr Way WayOf(const Asked& a) { return a.live ? Way::Live : a.shape && a.room ? Way::Beside : a.user ? Way::Reopen : Way::Wait; }

}  // namespace pm
#ifdef _WIN32
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include "../../engine/include/pushmpc/pushcore_abi.h"
#include "../../logic/components/stuck.h"

namespace pm {

using SpawnFn = std::function<void(std::function<void()>)>;   // runs a function on a thread nobody joins
using CloseGraphFn = std::function<void(PushCore*)>;

inline constexpr double kOpenBoundMs = double(components::kStuckMs);   // the ONE bound of an open beside a playing graph: one that takes longer is given up

// The video memory of a graph, measured: what the process uses after its open less before it, for its size; the largest seen in this process
// counts. What another graph needs is that, for its own size. Nothing measured yet, or no reading: no refusal, since an open that fails leaves
// the running graph as it is. (RTX 5090, output 3840x2160: the first graph of a process takes 3.15 GB at x2 and 4.44 GB at x8, the same one beside
// it 2.06 GB at x2, and up to 0.6 GB come while it plays: the first one's number covers both. The figure counts CUDA memory too)
struct GraphRoom {
    bool known = false, fits = true, freeIdle = false;       // freeIdle: it fits once the host closed its idle graphs
    double freeBytes = 0, needBytes = 0;
    std::string Line() const { return known ? std::format("{:.1f} GB free, {:.1f} GB needed, as measured at the opens before", freeBytes / kGb, needBytes / kGb) : std::string("video memory not measured yet"); }
    static constexpr double kGb = 1073741824.0;
};
class GraphMemory {
public:
    using Read = std::function<bool(uint64_t& budget, uint64_t& usage)>;
    // for the ratio between two graphs only: pictures pooled at the output size (so many, and more for each made one) and what does not grow
    // with them. Fitted to first graphs on an RTX 5090, 3840x2160 at x2, x4, x8 and 1280x720 at x2: use / size = 1.00 to 1.07
    static double Size(uint32_t w, uint32_t h, uint32_t multiplier)
    {
        constexpr double kPools = 74, kPerOutput = 7, kFixed = 450.0 * 1048576.0, kPixelBytes = 4;
        constexpr uint32_t kMinW = 640, kMinH = 360;
        return (w > kMinW ? w : kMinW) * kPixelBytes * (h > kMinH ? h : kMinH) * (kPools + kPerOutput * (multiplier ? multiplier : 1)) + kFixed;
    }
    static double SizeOf(const PushCoreApi& api, PushCore* c)
    {
        auto i = pmSized<PushCoreOutputInfo>();
        return c && api.outputInfo(c, &i) == PUSHCORE_OK ? Size(i.width, i.height, i.multiplier) : 0;
    }
    template <class Open, class Said> PushCore* Opened(const PushCoreApi& api, const Read& read, Open&& open, Said&& said)
    {
        uint64_t budget = 0, before = 0, after = 0;
        const bool was = read(budget, before);
        PushCore* const c = open();
        const double size = SizeOf(api, c);
        if (!was || size <= 0 || !read(budget, after) || after <= before) return c;
        { std::lock_guard<std::mutex> lk(m_lock); m_perSize = std::max(m_perSize, double(after - before) / size); }
        said(std::format("video memory: this graph took {:.2f} GB at its open ({:.2f} -> {:.2f} GB of {:.2f} GB)", double(after - before) / GraphRoom::kGb, double(before) / GraphRoom::kGb,
                         double(after) / GraphRoom::kGb, double(budget) / GraphRoom::kGb));
        return c;
    }
    // idle: the size of the graphs the host could close for it
    GraphRoom For(const Read& read, double size, double idle = 0) const
    {
        GraphRoom r; uint64_t budget = 0, usage = 0; double per;
        { std::lock_guard<std::mutex> lk(m_lock); per = m_perSize; }
        if (per <= 0 || !read(budget, usage)) return r;
        r.known = true; r.freeBytes = budget > usage ? double(budget - usage) : 0; r.needBytes = per * size;
        r.freeIdle = r.freeBytes < r.needBytes && idle > 0 && r.freeBytes + per * idle >= r.needBytes;
        r.fits = r.freeIdle || r.freeBytes >= r.needBytes;
        return r;
    }
private:
    mutable std::mutex m_lock;
    double m_perSize = 0;
};
inline GraphMemory& GraphsMemory() { static GraphMemory m; return m; }   // of this process

struct Beside {
    std::mutex lock;
    bool abandoned = false, done = false;   // abandoned: nobody wants the graph any more; done: the open ended
    PushCore* core = nullptr;
    std::string err;
    double ms = 0;
    bool GivenUp() { std::lock_guard<std::mutex> lk(lock); return abandoned; }
    bool Done() { std::lock_guard<std::mutex> lk(lock); return done; }
    // the opening thread, at the end: false = given up meanwhile, the graph stays the caller's to close
    bool Put(PushCore* c, const std::string& why, double took)
    {
        std::lock_guard<std::mutex> lk(lock);
        if (!abandoned) { core = c; err = why; ms = took; }
        done = true;
        return !abandoned;
    }
    // nobody wants it any more: a graph that is there is the caller's to close, one that still opens is closed by its thread
    PushCore* GiveUp() { std::lock_guard<std::mutex> lk(lock); abandoned = !done; return std::exchange(core, nullptr); }
};
struct BesideEnd { bool tried = false, opened = false, kept = false; double ms = 0; std::string err; };   // what its thread says at the end
// playing: the open runs beside a playing graph of the same player: a light warm-up, and the native upscaler comes from that graph at its end
inline void OpenBeside(const std::shared_ptr<Beside>& b, const SpawnFn& spawn, const PushCoreApi* api, bool playing,
                       std::function<PushCore*(Beside&, std::string&)> open, CloseGraphFn close, std::function<void(const BesideEnd&)> said)
{
    spawn([b, api, playing, open = std::move(open), close = std::move(close), said = std::move(said)] {
        const auto t = std::chrono::steady_clock::now();
        BesideEnd e; PushCore* core = nullptr;
        if ((e.tried = !b->GivenUp())) {
            const auto share = playing && api->releaseVideoSr && api->upgradeVideoSr ? api->shareVideoSr : nullptr, light = playing ? api->swapOpen : nullptr;
            if (share) share(1);   // both hold for this thread's open only
            if (light) light(1);
            core = open(*b, e.err);
            if (light) light(0);
            if (share) share(0);
        }
        e.opened = core != nullptr;
        e.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
        e.kept = b->Put(core, e.err, e.ms);
        if (core && !e.kept) close(core);
        said(e);
    });
}

// a call into the vendor's upscaler; an exception counts as an error
inline int SehUpscaler(int (*fn)(PushCore*), PushCore* c)
{
    constexpr int kRaised = -1000;
    __try { return fn(c); } __except (1) { return kRaised; }
}

class ChangeOver {
public:
    // FastStart: the running graph is the quick one, its route gate goes to the full graph. Change: other settings on the same stream; the new
    // graph must have the running one's output format, and the old one sends on what its held-picture route still queues. Return: the running graph is out of reach (a call of
    // it did not come back, bounded_core.h), so nothing more comes of it: what runs from here is the same graph opened again
    enum class Kind { FastStart, Change, Return };
    struct Same { bool size = false, count = false; };                          // of a change: what the host cannot take another of
    void Expect(Kind k, std::shared_ptr<Beside> b, Same same = {}) { m_kind = k; m_next = std::move(b); m_same = same; m_busy = true; }
    bool Busy() const { return m_busy; }                                        // any thread: a graph is expected, or the old one still plays
    bool Expects(Kind k) const { return m_next && m_kind == k; }
    bool Expects() const { return m_next != nullptr; }
    bool Opening() const { return m_next && !m_next->Done(); }
    PushCore* Old() const { return m_old; }
    bool OldIs(Kind k) const { return m_old && m_kind == k; }

    enum class Step { Nothing, Over, Stays };                                   // Stays: the new graph is not taken (why), the running one plays on
    struct Taken { Step step = Step::Nothing; bool shape = true; std::string why; double openMs = 0; int gate = PUSHCORE_ERROR; PushCoreOutputInfo before{}; };
    // how a change's graph differs in what the host was promised, "" = it does not
    static std::string Unlike(const PushCoreOutputInfo& runs, const PushCoreOutputInfo& out, Same same)
    {
        if (out.dxgiFormat != runs.dxgiFormat || out.hdrOutput != runs.hdrOutput)
            return std::format("has another output format: {} HDR {} (running {} HDR {})", out.dxgiFormat, out.hdrOutput, runs.dxgiFormat, runs.hdrOutput);
        if ((same.size && (out.width != runs.width || out.height != runs.height)) || (same.count && out.multiplier != runs.multiplier))
            return std::format("has another shape: {}x{} x{} (running {}x{} x{})", out.width, out.height, out.multiplier, runs.width, runs.height, runs.multiplier);
        return {};
    }
    // right after a source picture went into `running`, or where that one is gone (out of reach) in its place. Over: running, info = the new graph's. first(timing) may set how it starts
    template <class First>
    Taken AtSubmit(const PushCoreApi& api, PushCore*& running, PushCoreOutputInfo& info, ID3D11Texture2D* picture, uint32_t slice, int64_t pts,
                   PushCoreSubmitTiming timing, First&& first, const CloseGraphFn& close, bool gone = false)
    {
        Taken t;
        if (!m_next || m_old) return t;
        PushCore* next = nullptr; std::string err;
        {
            std::lock_guard<std::mutex> lk(m_next->lock);
            if (!m_next->done) return t;
            next = std::exchange(m_next->core, nullptr); err = m_next->err; t.openMs = m_next->ms;
        }
        const bool change = m_kind != Kind::FastStart;
        t.step = Step::Stays;
        auto out = pmSized<PushCoreOutputInfo>();
        if (!next) t.why = "did not open" + (err.empty() ? std::string() : ": " + err);
        else if (change && api.outputInfo(next, &out) != PUSHCORE_OK) t.why = "gave no output info";
        else if (change && !(t.why = Unlike(info, out, m_same)).empty()) t.shape = false;
        else {
            if (!change && api.routeHandover) m_old = running, t.gate = api.routeHandover(running, next), m_old = nullptr;   // before its first picture: it re-times from there. The quick one is the old one from that word on
            first(timing);
            if (const int r = api.submit(next, picture, slice, pts, PUSHCORE_SUBMIT_DISCONTINUITY, &timing); r != PUSHCORE_OK)
                t.why = std::format("refused its first picture: {} {}", r, api.lastError(next));
            else t.step = Step::Over;
        }
        if (t.step == Step::Stays) {
            if (next) close(next);
            if (!change && api.routeHandover) api.routeHandover(running, nullptr);   // the quick graph is the graph from here
            m_next.reset(); m_busy = false;
            return t;
        }
        if (!change) api.outputInfo(next, &out);
        if (gone) {   // its pictures begin with this one, whole
            if (PushCore* const was = std::exchange(running, next)) close(was);
            m_next.reset(); m_busy = false; ForgetDrop(); t.before = std::exchange(info, out);
            return t;
        }
        m_old = std::exchange(running, next); m_next.reset();
        m_dropOld = m_dropUpTo; m_at = m_dropUpTo = pts;
        t.before = std::exchange(info, out);
        if (change) Drain(api);
        return t;
    }
    // whose pictures go out now; a picture of `from` that the graph before it shows (what it makes of the one it was given first, also when the next
    // change retires it before that came out), asked for each one in order; the old graph's last one
    PushCore* Source(PushCore* running) const { return m_old ? m_old : running; }
    bool Drops(const PushCore* running, const PushCore* from, int64_t pts)
    {
        int64_t& upTo = from == running ? m_dropUpTo : m_dropOld;
        if (pts <= upTo) return true;
        upTo = INT64_MIN; return false;
    }
    bool Last(const PushCore* from, const PushCoreFrame& f) const { return m_old && from == m_old && f.kind == PUSHCORE_FRAME_REAL && f.pts100ns >= m_at; }
    // the old graph after a change: what its route queues goes to its graph now (asked again until it retired); its error, "" = none
    std::string Drain(const PushCoreApi& api) const
    {
        if (!m_old || m_kind != Kind::Change || !api.drain) return {};
        const int r = api.drain(m_old, 1);
        return r == PUSHCORE_OK || r == PUSHCORE_BUSY ? std::string() : std::format("{} {}", r, api.lastError(m_old));
    }
    // the old graph's last picture is out, or a seek: gone(old) makes it the host's, idle. After a change its native upscaler then goes to the
    // running graph (one that has none to give: that graph makes its own); said(line)
    template <class Gone, class Said> void Retire(const PushCoreApi& api, PushCore* running, Gone&& gone, Said&& said)
    {
        if (!m_old) return;
        PushCore* const old = std::exchange(m_old, nullptr);
        gone(old);
        m_busy = false;   // after it: who waits for the take-over finds everything told
        if (m_kind != Kind::Change) return;
        const bool can = api.releaseVideoSr && api.upgradeVideoSr && running;
        const auto t = std::chrono::steady_clock::now();
        const int r = can ? SehUpscaler(api.releaseVideoSr, old) : 0, u = can ? SehUpscaler(api.upgradeVideoSr, running) : 0;
        said(can ? std::format("native upscaler handed over to the new graph (release {}, upgrade {}) in {:.1f} ms{}", r, u,
                               std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count(), u < 0 ? "; the new graph stays on the stand-in upscaler" : "")
                 : std::string("native upscaler not handed over (this core has no hand-over)"));
    }
    void StartsAt(int64_t pts) { m_dropUpTo = pts; }                            // a graph opened in the running one's place got its last picture again
    void ForgetDrop() { m_dropUpTo = m_dropOld = INT64_MIN; }                               // a seek: the next picture may be earlier
    PushCore* TakeOld() { m_busy = m_next != nullptr; return std::exchange(m_old, nullptr); }   // an end without a last picture: the caller closes it
    // no take-over: what was opened is closed, one that still opens by its thread. An old graph still plays to its end
    void GiveUp(const CloseGraphFn& close) { if (m_next) { if (PushCore* c = m_next->GiveUp()) close(c); } Forget(); }
    void Forget() { m_next.reset(); m_busy = m_old != nullptr; }                // the host has the opened graph elsewhere

private:
    Kind m_kind = Kind::FastStart;
    Same m_same;
    std::shared_ptr<Beside> m_next;         // expected: opening, or open and waiting for the next source picture
    PushCore* m_old = nullptr;              // after the take-over, until its last picture
    int64_t m_at = 0, m_dropUpTo = INT64_MIN, m_dropOld = INT64_MIN;   // the take-over's picture, 100 ns; what is dropped of the running and of the old graph
    std::atomic<bool> m_busy = false;
};

}  // namespace pm
#endif
