// pushmpc.Enhance: the end of a stream whose source does not know its length.
// mpv's vapoursynth filter gives its source INT_MAX / 16 = 134217727 frames (the length is not known) and fails a request
// past the last frame. VapourSynth then fails the output that requested it (arError). The portable and ml backends request
// lookahead frames (Dedup, the held-drawing repair), so the last outputs were lost, and mpv ends at the first failed output
// (vsplugin-gpu 46000778180: 113 of 120 frames with Dedup, 119 without; Homebrew: 593 of 600, ml 589).
// The guard sits between such a source and those backends. It fetches each frame itself (a synchronous getFrame, which
// R82 runs as an external request that reserves a thread: vsplugin-gpu 46005098758's probe, 1 and 2 threads), and in
// place of a failed one hands on a frame flagged PushMPCEnd. The backends take the first flagged frame as the end
// of a known length (ScanEnd, then Pipeline::SetEnd and their End). Outputs at or past that end still fail, so mpv
// finishes as before. A source with a real length is not wrapped.
// The same node also carries the interlace measurement of an unknown-length stream (vs_interlace.h): watch sees each
// source frame as it passes. Without a backend behind it (the pass-through of an interlaced stream, the rife preset)
// substitute is off: a failed frame stays a failure, as from the source itself.
// And it declares the stream's rate (pushmpc.Rate): mpv's source has none, only a distance to the next one on every frame. std.AssumeFPS would write
// its one rate over those distances, and a file that switches between 24p and 30p then plays its pictures at the wrong times.
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <mutex>
#include <map>
#include <string>
#include "VapourSynth4.h"
#include "eof_text.h"
#include "vslog.h"

namespace pmvs {

inline constexpr const char* kEndProp = "PushMPCEnd";

struct EofGuard {
    VSNode* up = nullptr;
    VSVideoInfo vi{};
    std::atomic<bool> logged{ false };
    std::atomic<bool> substitute{ true };                          // a failed frame at the end becomes a flagged one
    std::function<void(const VSAPI*, const VSFrame*, int)> watch;  // each frame passed on (thread-safe itself)
    VSNode* self = nullptr;
};
// the guards alive: pushmpc.Enhance wraps mpv's source in a measuring guard (WatchUnknownLength) before it picks a
// backend, without substitution: a pass-through (Enable = 0, x1, a fallback) hands it to mpv as it is, and mpv ends at
// the source's own failure. A backend's GuardUnknownLength finds that guard and turns substitution on instead of
// wrapping it again (the backends call it only after their pass-through paths returned).
inline std::mutex& GuardLock() { static std::mutex m; return m; }
inline std::map<const VSNode*, EofGuard*>& Guards() { static std::map<const VSNode*, EofGuard*> s; return s; }

inline const VSFrame* VS_CC EofGuardGetFrame(int n, int reason, void* inst, void**, VSFrameContext* fc, VSCore* core, const VSAPI* a)
{
    auto* g = static_cast<EofGuard*>(inst);
    if (reason != arInitial) return nullptr;
    char err[512] = "";
    if (const VSFrame* f = a->getFrame(n, g->up, err, sizeof(err))) {
        if (g->watch) g->watch(a, f, n);
        if (int e = 0; g->vi.fpsNum <= 0 || (a->mapGetInt(a->getFramePropertiesRO(f), "_DurationNum", 0, &e) > 0 && !e)) return f;
        VSFrame* own = a->copyFrame(f, core);   // a frame that says no distance: the declared rate's
        a->freeFrame(f);
        VSMap* p = a->getFramePropertiesRW(own);
        a->mapSetInt(p, "_DurationNum", g->vi.fpsDen, maReplace); a->mapSetInt(p, "_DurationDen", g->vi.fpsNum, maReplace);
        return own;
    }
    // only mpv's end ("EOF or filter EOF/reinit", vf_vapoursynth.c: no frame will come) is an end. Any other failure (a
    // frame mpv no longer holds, a decoder error, mpv tearing the filter down: "EOF or filter reset/uninit", eof_text.h)
    // stays an error, as without the guard: it must not cut the stream short or claim an end that did not come
    if (GuardOnFailure(g->substitute.load(), n, err) != GuardFail::EndFrame) {
        a->setFilterError(("pushmpc.Enhance: source frame " + std::to_string(n) + " failed: " + std::string(err)).c_str(), fc);
        return nullptr;
    }
    if (!g->logged.exchange(true)) Log("source: frame " + std::to_string(n) + " failed (" + std::string(err) + "): the end of the stream");
    VSFrame* e = a->newVideoFrame(&g->vi.format, g->vi.width, g->vi.height, nullptr, core);
    if (!e) { a->setFilterError("pushmpc.Enhance: out of memory at the stream's end", fc); return nullptr; }
    for (int p = 0; p < g->vi.format.numPlanes; ++p)
        std::memset(a->getWritePtr(e, p), 0, size_t(a->getStride(e, p)) * size_t(a->getFrameHeight(e, p)));
    a->mapSetInt(a->getFramePropertiesRW(e), kEndProp, 1, maReplace);
    return e;
}
inline void VS_CC EofGuardFree(void* inst, VSCore*, const VSAPI* a)
{
    auto* g = static_cast<EofGuard*>(inst);
    { std::lock_guard<std::mutex> lk(GuardLock()); Guards().erase(g->self); }
    a->freeNode(g->up);
    delete g;
}

// a guard around node (the reference to node passes to it); fpsNum > 0: the rate it declares
inline VSNode* WrapGuard(VSNode* node, VSCore* core, const VSAPI* a, std::function<void(const VSAPI*, const VSFrame*, int)> watch, bool substitute, int64_t fpsNum = 0, int64_t fpsDen = 1)
{
    auto* g = new EofGuard();
    g->up = node; g->vi = *a->getVideoInfo(node); g->watch = std::move(watch); g->substitute.store(substitute);
    if (fpsNum > 0) { g->vi.fpsNum = fpsNum; g->vi.fpsDen = fpsDen; }
    VSFilterDependency deps[] = { { node, rpGeneral } };
    VSNode* out = a->createVideoFilter2("PushMPCEndGuard", &g->vi, EofGuardGetFrame, EofGuardFree, fmParallel, deps, 1, g, core);
    if (!out) { delete g; return node; }
    std::lock_guard<std::mutex> lk(GuardLock());
    g->self = out; Guards()[out] = g;
    return out;
}
// the guard on an unknown-length node, else node itself. substitute: a PushMPC backend reads it (its flagged end frame). A guard already there
// (pushmpc.Rate's, the interlace measurement's) takes the watch and the substitution
inline VSNode* MakeGuard(VSNode* node, VSCore* core, const VSAPI* a, std::function<void(const VSAPI*, const VSFrame*, int)> watch, bool substitute)
{
    if (a->getVideoInfo(node)->numFrames < kUnknownLengthFrames) return node;
    {
        std::lock_guard<std::mutex> lk(GuardLock());
        if (auto it = Guards().find(node); it != Guards().end()) {
            if (watch) it->second->watch = std::move(watch);   // while the script loads: no frame passes yet
            if (substitute) it->second->substitute.store(true);
            return node;
        }
    }
    return WrapGuard(node, core, a, std::move(watch), substitute);
}
// a backend's input: mpv's source gets its end guard (or the measuring guard already on it hands on the end frame)
inline VSNode* GuardUnknownLength(VSNode* node, VSCore* core, const VSAPI* a) { return MakeGuard(node, core, a, {}, true); }
// the interlace measurement on mpv's source (vs_interlace.h): no substitution until a backend takes it
inline VSNode* WatchUnknownLength(VSNode* node, VSCore* core, const VSAPI* a, std::function<void(const VSAPI*, const VSFrame*, int)> watch)
{
    return MakeGuard(node, core, a, std::move(watch), false);
}

// arInitial's request range kept in frameData[0] (from, and the count after it: both well under 2^31)
static_assert(sizeof(void*) == 8, "PackRange keeps two numbers in a pointer");
inline void* PackRange(int64_t from, int64_t to) { return reinterpret_cast<void*>(uintptr_t(from) | (uintptr_t(to - from) << 32)); }
inline void UnpackRange(void* p, int64_t& from, int64_t& to)
{
    const uintptr_t v = reinterpret_cast<uintptr_t>(p);
    from = int64_t(v & 0xffffffffu); to = from + int64_t(v >> 32);
}
// the error of an output at or past the end found while playing (VapourSynth needs one with every output not returned)
inline std::string PastEnd(int n) { return "pushmpc.Enhance: the stream ended before output " + std::to_string(n); }
inline bool IsEnd(const VSFrame* f, const VSAPI* a) { int e = 0; return a->mapGetInt(a->getFramePropertiesRO(f), kEndProp, 0, &e) == 1 && !e; }
// the first flagged frame among those requested (-1: none)
inline int64_t ScanEnd(const VSAPI* a, VSNode* node, VSFrameContext* fc, int64_t from, int64_t to)
{
    for (int64_t i = from; i <= to; ++i) {
        const VSFrame* f = a->getFrameFilter(int(i), node, fc);
        if (!f) continue;
        const bool end = IsEnd(f, a);
        a->freeFrame(f);
        if (end) return i;
    }
    return -1;
}

} // namespace pmvs
