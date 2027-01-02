// vs_film.h: a film of pushmpc.Enhance as VapourSynth holds it, for every host with an engine of our own (portable_vs.cpp: two, ml_vs.cpp, nvidia_linux_vs.cpp, apple_vs.cpp), and the one getFrame
// they share. A host's instance (Host) lies behind the engine's bound (engines/bounded_engine.h): what is not ready yet is made in one call on the engine's thread, at most one for each output,
// and what the pipeline has already is handed out without it. Where the player plays (playback=1) a call has the time a film can wait; an encode, which may be slow and right, that of a long open more.
//   A call that was left keeps the instance with the source and output frames it had, until it is back. The clip's node and the frame context are VapourSynth's again at once: the instance
// asks for frames through its door alone. From then on the film's own pictures go out in the size, number and time the clip was declared with, until the filter is made anew; and as long as
// the call stands no filter opens that engine (Away).
// Test: tests/e2e/vs_stands_test.py
#pragma once
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include "../../../engines/bounded_engine.h"
#include "vs_content.h"   // Shown
#include "vs_host.h"
#include "vs_pace.h"
#include "vs_resize.h"

namespace pmvs {

// what every host's instance has. A host adds: kName (the engine's), kWho (its name in the log), kSays and kTells (in the log and the player beside a failed output), Front() (what the pipeline
// feeds), End, Props, Counts, Closes; and where it differs: Before, Make, Late, Step
struct Host {
    using Result = Pipeline<void*>::Result;
    static constexpr bool kPaces = true;   // the count of each pair is decided here, not by the engine
    static constexpr double kOpenMs = pm::kOpenMs;   // how long its open may take
    VSNode* node = nullptr;
    VSVideoInfo vi{}, inVi{};
    int k = 1;
    Pipeline<void*> pipe;
    VsPace pace;
    std::map<int64_t, SrcMeta> meta;
    SourceFrames held;
    pm::vision::Film seen;                 // Colour vision assist as it runs over this film, whoever lays it; off: nobody does
    const VSFrame* curSrc = nullptr;       // the source frame being submitted (the outputs copy its props)
    VSCore* core = nullptr;                // of the getFrame that runs, with the context
    const VSAPI* api = nullptr;
    VSFrameContext* fc = nullptr;
    pm::Door door;
    ~Host() { if (!api) return; pipe.ClearWith([this](void* f) { api->freeFrame(static_cast<const VSFrame*>(f)); }); FreeHeld(held, api); }
    // the player's: null where the call that asks was left
    const VSFrame* Source(int64_t s) { const VSFrame* f = nullptr; door.Through([&] { f = api->getFrameFilter(int(s), node, fc); }); return f; }
    VSFrame* NewFrame(const VSFrame* props) { VSFrame* f = nullptr; door.Through([&] { f = api->newVideoFrame(&vi.format, vi.width, vi.height, props, core); }); return f; }
    void Before(int64_t /*from*/) {}
    int64_t Oldest() const { return INT64_MAX; }   // the first source frame that is still needed
    template <class D> static Result Make(D& d, int64_t n, int64_t from)
    {
        constexpr uint32_t kWaitMs = 10000;
        d.Before(from);
        const Result r = d.pipe.Produce(n, from, d.Front(), kWaitMs);
        FreeHeld(d.held, d.api, d.Oldest());
        return r;
    }
    // output n is on its way: does the film keep up? true: the engine has something to change for it (Step)
    template <class D> static bool Late(D& d, int64_t n, const pm_pacing& p) { d.pace.Handed(&d, n, p); return false; }
    void Step() {}
};

template <class D> class FilmOf {
public:
    struct Kept { bool ok = false; std::string err; Host::Result made; };
    using Calls = pm::BoundedEngine<D, Kept>;
    FilmOf(double srcFps, bool plays) : m_plays(plays)
    {
        auto own = std::make_unique<D>(); d = own.get();
        m_calls = std::make_unique<Calls>(std::vector<std::string>{ D::kName }, srcFps, [this](const std::string& why, bool ends) { Left(why, ends); }, std::move(own));
    }
    D* d;   // the instance, while no call of it runs; null once one was left
    pmvs::Shown live;
    // the engine's open, or a step of it: false: it failed, or it stands (err)
    bool Open(std::string& err, std::function<bool(D& d, std::string& err)> open)
    {
        return m_calls->Open(err, [open = std::move(open)](D& x, Kept& kept) { kept.err.clear(); kept.ok = open(x, kept.err); }, D::kOpenMs) && Took(err);
    }
    // the clip "Enhance"; VapourSynth owns the film from here
    static void Publish(std::unique_ptr<FilmOf> f, const char* route, VSMap* out, VSCore* core, const VSAPI* a)
    {
        D& d = *f->d; f->m_node = d.node; f->m_vi = d.vi; f->m_inVi = d.inVi; f->Numbers(); f->m_published = true; d.api = a;
        VSFilterDependency deps[] = { { d.node, rpGeneral } };
        f->live.As(route, d.inVi, d.vi, d.k);
        FilmOf* const its = f.release();
        a->createVideoFilter(out, "Enhance", &its->m_vi, GetFrame, Free, fmUnordered, deps, 1, its, core);
    }

private:
    static const VSFrame* VS_CC GetFrame(int n, int reason, void* inst, void** frameData, VSFrameContext* fc, VSCore* core, const VSAPI* a)
    {
        auto* f = static_cast<FilmOf*>(inst);
        if (reason == arInitial) { f->Request(n, frameData, fc, a); return nullptr; }
        if (reason == arError) { SourceFailed(f, f->m_lock, D::kWho, n, frameData[0]); return nullptr; }
        return reason == arAllFramesReady ? f->Give(n, frameData, fc, core, a) : nullptr;
    }
    static void VS_CC Free(void* inst, VSCore*, const VSAPI* a)
    {
        const std::unique_ptr<FilmOf> f(static_cast<FilmOf*>(inst));
        { const std::lock_guard<std::mutex> lk(f->m_lock); Log(std::string(D::kWho) + ": instance closed after " + std::to_string(f->m_produced) + " frames (" + (f->d ? f->d->Closes() + "); " + pm::PacingText(f->d->pipe.Count().pacing) : m_standing + std::string(")"))); }
        f->m_calls.reset();   // its frames go first
        a->freeNode(f->m_node);
    }
    static constexpr const char* m_standing = "a call of the engine still stands";

    void Request(int n, void** frameData, VSFrameContext* fc, const VSAPI* a)
    {
        int64_t from, to, ends;
        { const std::lock_guard<std::mutex> lk(m_lock); if (d) d->pipe.Requests(n, from, to), ends = d->pipe.End(); else from = to = m_grid.Map(n).src, ends = End(); }
        AskFor(n, from, to, ends, m_node, frameData, fc, a);
    }
    const VSFrame* Give(int n, void** frameData, VSFrameContext* fc, VSCore* core, const VSAPI* a)
    {
        const std::lock_guard<std::mutex> lk(m_lock);
        int64_t from, to; UnpackRange(frameData[0], from, to);
        if (!d) return Own(n, from, to, fc, core, a);
        if constexpr (D::kPaces) if (!d->pace.Ready(d, n, frameData, fc, a, from, to)) return nullptr;
        d->core = core; d->api = a; d->fc = fc;
        // the end of an unknown-length stream (mpv), found while playing (eof_guard.h): from here a clip of that many frames, so the pipeline clamps to its last frame (the flagged end frame
        // never reaches the engine) and its K - 1 generated slots repeat it: K x N outputs, as for a known length
        if (const int64_t end = ScanEnd(a, m_node, fc, from, to); end >= 0 && end < d->pipe.SrcFrames()) {
            d->pipe.SetEnd(end); std::string e;
            const bool ended = Do("the stream's end", e, [end](D& x, Kept& kept) { kept.err.clear(); kept.ok = x.End(end, kept.err); }) && Took(e);
            if (!ended) Log(std::string(D::kWho) + ": the stream's end at source frame " + std::to_string(end) + ": " + e);
            if (!d) { m_frames = end; return Own(n, from, to, fc, core, a); }
            if (ended) Log(std::string(D::kWho) + ": the stream ends after source frame " + std::to_string(end - 1) + " (" + std::to_string(d->pipe.End()) + " outputs)");
        }
        if (n >= d->pipe.End()) { d->fc = nullptr; a->setFilterError(PastEnd(n).c_str(), fc); return nullptr; }   // past it: fails, as the source's request did (mpv ends there)
        Host::Result r; std::string stands;
        if (d->pipe.Has(n)) r = Host::Make(*d, n, from);   // nothing to make
        else if (Do("make pictures", stands, [n, from](D& x, Kept& kept) { kept.made = D::Make(x, n, from); })) r = std::move(m_calls->Has().made);
        else return Own(n, from, to, fc, core, a);
        d->fc = nullptr; d->curSrc = nullptr; Numbers();
        const VSFrame* const out = Answer(r, n, D::kSays, D::kTells, fc, core, a, [&](VSFrame* c) { d->Props(c, n, 2); });
        if (!r.ok) return nullptr;
        m_calls->Gave(!r.repeated && m_grid.Map(n).sub);
        if (D::Late(*d, n, r.pace) && !Do("another step", stands, [](D& x, Kept&) { x.Step(); })) return out;
        constexpr uint64_t kTellEvery = 2400;
        if (++m_produced - m_told >= kTellEvery) { m_told = m_produced; Log(std::string(D::kSays) + ": " + std::to_string(m_produced) + " frames out: " + d->Counts()); }
        return out;
    }
    template <class Call> bool Do(const char* what, std::string& err, Call call) { return m_calls->Do(what, err, std::move(call), m_plays ? 0 : pm::kModelsOpenMs); }
    bool Took(std::string& err) { const Kept& k = m_calls->Has(); if (!k.ok) err = k.err; return k.ok; }
    void Numbers() { m_grid = d->pipe.GridOf(); m_frames = d->pipe.SrcFrames(); }
    int64_t End() const { return m_frames >= kUnknownLengthFrames ? INT64_MAX : m_grid.First(m_frames); }
    void Left(const std::string& why, bool ends)
    {
        d->door.Shut(); d = nullptr;
        if (ends) return Log(std::string(D::kWho) + ": the engine's end is left to itself (" + why + ")");
        if (!m_published) return;
        Log(std::string(D::kWho) + ": the engine does not answer (" + why + "): the film goes on with its own pictures");
        pm::live::Facts off; off.off = pm::live::kLeft; live.now->Say(off);
    }
    // the film's own picture as output n, where the engine does not answer
    const VSFrame* Own(int n, int64_t from, int64_t to, VSFrameContext* fc, VSCore* core, const VSAPI* a)
    {
        const Pos at = m_grid.Map(n); const int64_t s = std::clamp(at.src, from, to);
        const VSFrame* const src = n < End() ? a->getFrameFilter(int(s), m_node, fc) : nullptr;
        if (src && IsEnd(src, a)) m_frames = s;
        VSFrame* const out = n < End() && src ? AsLarge(src, m_vi, core, a) : nullptr;
        if (out) { std::map<int64_t, SrcMeta> meta; KeepMeta(meta, at.src, src, a); SetTiming(a, a->getFramePropertiesRW(out), n, m_grid, meta, m_inVi, at.sub ? 2 : 0); }
        else a->setFilterError(PastEnd(n).c_str(), fc);
        if (src) a->freeFrame(src);
        return out;
    }

    std::mutex m_lock; const bool m_plays; bool m_published = false;
    VSNode* m_node = nullptr; VSVideoInfo m_vi{}, m_inVi{}; Grid m_grid; int64_t m_frames = 0;   // the clip as it was declared, and its numbers as the last call left them
    uint64_t m_produced = 0, m_told = 0;
    std::unique_ptr<Calls> m_calls;
public:
    uint64_t srcErrors = 0;
};

// the engine is not opened, since a call of a film before stands in it: true: the clip goes on as it is, and the app hears why
template <class D> bool PassedAway(VSMap* out, const VSAPI* a, VSNode* node, std::string why = {})
{
    if (why.empty() && !FilmOf<D>::Calls::Away(D::kName, why)) return false;
    Log(std::string(D::kWho) + ": " + why + ": the clip passes through"); pmvs::Shown live; pm::live::Held::Lacks(pm::live::EngineAway()); live.Passes(pm::live::EngineAway(), *a->getVideoInfo(node));
    { const std::lock_guard<std::mutex> lk(GuardLock()); if (const auto g = Guards().find(node); g != Guards().end()) g->second->substitute.store(false); }   // nobody behind it reads a flagged end: the player ends at the source's own
    a->mapConsumeNode(out, "clip", node, maReplace);
    return true;
}

} // namespace pmvs
