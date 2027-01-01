// What every VapourSynth host of pushmpc.Enhance shares (portable_vs.cpp, ml_vs.cpp, nvidia_linux_vs.cpp, apple_vs.cpp): arguments, the source
// frame's facts, an output's properties, and a getFrame's request, error, end and repeat. The getFrame itself is one for all of them: vs_film.h. d: the host's
// instance there (Host).
#pragma once
#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>
#include "VapourSynth4.h"
#include "../../../engines/gpu/film_around.h"   // grain removal and Colour vision assist around an engine
#include "../../../logic/auto/portable_costs.h"
#include "../../../logic/picture/vision_film.h"
#include "../../../platform/os/status_file.h"   // the record of what plays
#include "../../../base/env.h"
#include "cleaned.h"
#include "eof_guard.h"   // PackRange, PastEnd: mpv's unknown-length source
#include "mp_out.h"   // what an output tells mpv of its light
#include "platform.h"
#include "player_file.h"
#include "schedule.h"
#include "vslog.h"

namespace pmvs {

void PortableCreate(const VSMap* in, VSMap* out, VSCore* core, const VSAPI* a, VSNode* node, const std::string& why);   // portable_vs.cpp

// ---- arguments and frame properties; def where there is none
inline std::string ArgS(const VSMap* in, const VSAPI* a, const char* key) { int e = 0; const char* v = a->mapGetData(in, key, 0, &e); return e || !v ? std::string() : std::string(v); }
inline double ArgF(const VSMap* in, const VSAPI* a, const char* key, double def) { int e = 0; const double v = a->mapGetFloat(in, key, 0, &e); return e ? def : v; }
inline int64_t ArgI(const VSMap* in, const VSAPI* a, const char* key, int64_t def) { int e = 0; const int64_t v = a->mapGetInt(in, key, 0, &e); return e ? def : v; }
// the player's file number: the file argument (data: an older pushmpc.vpy that passes a user-data value on reaches it as a string; a number, anything
// else = not given), else the side file PushMPC's mpv scripts write before each file's filters start (player_file.h; pushmpc.vpy passes nothing).
// -1: not given. from: where it came from
inline int64_t FileArg(const VSMap* in, const VSAPI* a, const char** from = nullptr)
{
    bool aside; const long long n = PlayerFile(ArgS(in, a, "file"), &aside); if (from) *from = aside ? "the scripts' side file" : "the file argument"; return n;
}
// the user's settings, this clip's arguments over them, and the film's name for what keeps to one film
inline PortableSettings SettingsOf(const VSMap* in, const VSAPI* a, pm::RouteId route = pm::kRouteCount, std::string* given = nullptr)
{
    PortableSettings s = PortableSettingsWith([&](const char* n) { return ArgS(in, a, n); }, route, given); s.grain.film = FilmName(ArgS(in, a, "file")); return s;
}
// a route's measured costs, or the test's in their place (test_pair_ms, test_picture_ms, as PushMPC's own mpv engine: a busy PC moves what is measured)
inline pm::PortableCosts CostsOr(const VSMap* in, const VSAPI* a, const pm::PortableCosts& measured)
{
    const pm::PortableCosts given{ ArgF(in, a, "test_pair_ms", 0), ArgF(in, a, "test_picture_ms", 0) };
    return given.pairMs > 0 ? given : measured;
}

// ---- Colour vision assist, for every host: who shows the film, and what its codes stand for
inline bool Plays(const VSMap* in, const VSAPI* a) { return ArgI(in, a, "playback", 0) != 0; }   // a player shows it (mpv's script says so); else a script of its own, which may be writing it
// mpv knows the film's colours and they are of no matrix there is: Dolby Vision's own, which mpv makes colours of behind this filter
inline bool Foreign(const VSMap* in, const VSAPI* a) { const int64_t m = ArgI(in, a, "matrix", -1); return Plays(in, a) && ArgI(in, a, "transfer", -1) >= 0 && (m < 0 || m == pm::FilmColour::kUnnamed); }
// the film's colours as the arguments say them (range: 0 full, 1 limited), and for the rest what mpv takes
inline pm::FilmColour ColourOf(const VSMap* in, const VSAPI* a, const VSVideoInfo& vi)
{
    const auto said = [&](const char* key) { const int64_t v = ArgI(in, a, key, -1); return v < 0 ? pm::FilmColour::kUnnamed : int(v); }; const int64_t range = ArgI(in, a, "range", -1);
    return pm::Expected({ said("matrix"), said("primaries"), said("transfer"), range < 0 ? 0 : range == 0 ? pm::YuvColour::kFull : pm::YuvColour::kLimited }, pm::kMpvTakes, vi.width, vi.height, vi.format.bitsPerSample);
}
inline constexpr const char* kSeenRow = pm::settings::kTable[pm::settings::kRow_colourVision].key;
inline void SaySeen(const std::string& words, pm::live::Lack lack = {}) { Log("Colour vision assist: " + words); lack.row = kSeenRow; pm::live::Held::Lacks(lack); }
// the assist over this clip; off where nobody watches it (its route's line in the log says why: settings.json, unless plays) and where its codes are no colours
inline pm::vision::Film SeenOf(const VSMap* in, const VSAPI* a, const VSVideoInfo& vi, const PortableSettings& s)
{
    if (!s.vision.On() || !Plays(in, a)) return {};
    const pm::vision::Film f = pm::vision::FilmOf(s.vision, ColourOf(in, a, vi), Foreign(in, a)); if (f.foreign) SaySeen(pm::vision::kForeign, { "", "dolby" });
    return f;
}
// an output whose colours the assist moved: what the film says of the light of each picture does not fit it any more (logic/hdr/side_trace.h OutputSideRule). p: as at TagMpOutput
inline void TellSeen(const VSAPI* a, VSMap* p, const pm::vision::Film& f)
{
    if (!f.On() || f.light == pm::Light::Sdr) return;
    std::string why; bool absent = false; static std::atomic<bool> said{ false };
    if (!TagMpOutput(a, p, -1, -1, f.codes.matrix, f.codes.range == pm::YuvColour::kFull ? 0 : 1, nullptr, &why, &absent, -1, false) && !absent && !said.exchange(true)) Log("Colour vision assist: mpv keeps what the film says of each picture's light (" + why + ")");
}

// ---- a source frame
inline constexpr int kPlanes = 3;   // YUV 4:2:0, the only clips a host takes
struct SrcMeta { int64_t durNum = 0, durDen = 0; };
inline constexpr size_t kKeptSources = 64;   // more than any lookahead and span together
// its distance to the next one (num 0: it says none)
inline Rational DistanceOf(const VSFrame* f, const VSAPI* a)
{
    const VSMap* p = a->getFramePropertiesRO(f);
    return ExactDuration(ArgI(p, a, "_DurationNum", 0), ArgI(p, a, "_DurationDen", 0));
}
// its duration, kept for the outputs made from it; m: what else the host keeps of it
template <class M> void KeepMeta(std::map<int64_t, M>& meta, int64_t s, const VSFrame* f, const VSAPI* a, M m = {})
{
    const Rational own = DistanceOf(f, a);
    m.durNum = own.num; m.durDen = own.den;
    meta[s] = std::move(m);
    while (meta.size() > kKeptSources) meta.erase(meta.begin());
}
template <class V> void ReadPlanes(const VSFrame* f, const VSAPI* a, V& v)
{
    for (int i = 0; i < kPlanes; ++i) { v.data[i] = a->getReadPtr(f, i); v.stride[i] = a->getStride(f, i); }
    v.width = a->getFrameWidth(f, 0); v.height = a->getFrameHeight(f, 0);
    v.bits = a->getVideoFrameFormat(f)->bitsPerSample;
}
// the colour codes a frame carries (-1: it says none). mpv's vf_vapoursynth sets _ColorSpace (AVColorSpace = H.273), not _Matrix;
// the range is _Range from API 4.2 (R82) on (1 full), before it _ColorRange (0 full)
struct FrameCodes { int matrix = -1, full = -1; };
inline constexpr int kUnspecified = 2;   // H.273: the stream does not say
inline FrameCodes CodesOf(const VSFrame* f, const VSAPI* a)
{
    const VSMap* p = a->getFramePropertiesRO(f);
    FrameCodes c;
    const int64_t m = ArgI(p, a, "_Matrix", ArgI(p, a, "_ColorSpace", kUnspecified)); if (m != kUnspecified) c.matrix = int(m);
    if (a->mapNumElements(p, "_Range") > 0) c.full = ArgI(p, a, "_Range", 0) == 1;
    else if (a->mapNumElements(p, "_ColorRange") > 0) c.full = ArgI(p, a, "_ColorRange", 1) == 0;
    return c;
}

// ---- an output frame
template <class O> void WritePlanes(VSFrame* f, const VSAPI* a, O& o) { for (int i = 0; i < kPlanes; ++i) { o.data[i] = a->getWritePtr(f, i); o.stride[i] = a->getStride(f, i); } }
// the properties output n gets: duration (the source's / its count), kind (0 real, 1 generated, 2 repeated), source index
template <class M> void SetTiming(const VSAPI* a, VSMap* p, int64_t n, const Grid& grid, const std::map<int64_t, M>& meta, const VSVideoInfo& inVi, int kind)
{
    const int64_t s = grid.Map(n).src;
    const int k = grid.K(s);
    const auto it = meta.find(s);
    const bool own = it != meta.end() && it->second.durNum > 0;
    const Rational dur = OutputDuration(own ? it->second.durNum : inVi.fpsDen, own ? it->second.durDen : inVi.fpsNum, k);
    if (dur.num > 0) { a->mapSetInt(p, "_DurationNum", dur.num, maReplace); a->mapSetInt(p, "_DurationDen", dur.den, maReplace); }
    a->mapSetInt(p, "PushMPCFrameKind", kind, maReplace);
    a->mapSetInt(p, "PushMPCSource", s, maReplace);
}
// the output clip's rate at x k and its length (most: the most outputs a source picture may get, vs_pace.h)
inline Rational SetRate(VSVideoInfo& vi, const VSVideoInfo& in, int k, int most)
{
    const Rational r = OutputRate(in.fpsNum, in.fpsDen, k);
    vi.fpsNum = r.num; vi.fpsDen = r.den; vi.numFrames = int(OutputFrames(in.numFrames, most));
    return r;
}

// ---- getFrame. arInitial: the source frames output n needs. Past the end found while playing (eof_guard.h) there is nothing to request, so the
// output fails here: a getFrame that returns nothing without an error and without requests is fatal to VapourSynth (vsplugin-gpu 46008569437)
inline void AskFor(int n, int64_t from, int64_t to, int64_t ends, VSNode* node, void** frameData, VSFrameContext* fc, const VSAPI* a)
{
    if (n >= ends || from > to) { a->setFilterError(PastEnd(n).c_str(), fc); return; }
    frameData[0] = PackRange(from, to);
    for (int64_t i = from; i <= to; ++i) a->requestFrameFilter(int(i), node, fc);
}
template <class D> void RequestFrames(D* d, std::mutex& lock, int n, void** frameData, VSFrameContext* fc, const VSAPI* a)
{
    int64_t from, to, ends = 0;
    { std::lock_guard<std::mutex> lk(lock); d->pipe.Requests(n, from, to); ends = d->pipe.End(); }
    AskFor(n, from, to, ends, d->node, frameData, fc, a);
}
// arError: a source frame failed
template <class D> void SourceFailed(D* d, std::mutex& lock, const char* who, int n, void* range)
{
    std::lock_guard<std::mutex> lk(lock);
    int64_t from, to; UnpackRange(range, from, to); LogSourceError(who, n, from, d->srcErrors);
}
// what output n is once the pipeline answered: its frame, the one before it again (tag: that copy's properties), or the error (who in the log, whoErr in the player)
template <class R, class Tag> const VSFrame* Answer(const R& r, int n, const char* who, const char* whoErr, VSFrameContext* fc, VSCore* core, const VSAPI* a, Tag&& tag)
{
    if (!r.ok) {
        Log(std::string(who) + ": frame " + std::to_string(n) + ": " + r.err);
        a->setFilterError(("pushmpc.Enhance (" + std::string(whoErr) + "): " + r.err).c_str(), fc);
        return nullptr;
    }
    const auto* f = static_cast<const VSFrame*>(r.frame);
    if (!r.repeated) return a->addFrameRef(f);
    VSFrame* c = a->copyFrame(f, core); tag(c);
    return c;
}
inline void FreeHeld(std::vector<const VSFrame*>& held, const VSAPI* a) { for (const VSFrame* f : held) a->freeFrame(f); held.clear(); }
// ---- a host behind cleaned.h keeps its source frames by number: a picture that waits for the next one is needed in the next call too
using SourceFrames = std::map<int64_t, const VSFrame*>;
inline const VSFrame* Hold(SourceFrames& held, int64_t s, const VSFrame* f, const VSAPI* a)   // f: the host's own reference (null: there is none)
{
    if (f) if (const VSFrame*& at = held[s]; const VSFrame* old = std::exchange(at, f)) a->freeFrame(old);
    return f;
}
inline void FreeHeld(SourceFrames& held, const VSAPI* a, int64_t from = INT64_MAX) { while (!held.empty() && held.begin()->first < from) { a->freeFrame(held.begin()->second); held.erase(held.begin()); } }
// ... and hands its engine what cleaned.h lets through, for an engine that takes planes and gives them (PortableBackend, MlBackend: View, Out_). d: with clean, be, held, content, meta, curSrc;
// then(d, s, v, f): what the host does with source picture s before its engine has it (false: that failed)
template <class View, class Out_, class D, class Then> void BindCleaned(D* d, Then then)
{
    d->clean.source = [d](int64_t s, View& v) -> bool {
        const VSFrame* f = Hold(d->held, s, d->Source(s), d->api);
        if (!f) return false;
        d->content.Push(d->api, f, s);
        KeepMeta(d->meta, s, f, d->api);
        ReadPlanes(f, d->api, v);
        return true;
    };
    d->be.source = [d, then](int64_t s, View& v) -> bool { return d->clean.Picture(s, v) && then(d, s, v, d->curSrc = d->held.at(s)); };
    d->be.alloc = [d](Out_& o, void*& h) -> bool {
        VSFrame* f = d->NewFrame(d->curSrc);
        if (!f) return false;
        WritePlanes(f, d->api, o);
        h = f;
        return true;
    };
    d->be.release = [d](void* f) { d->api->freeFrame(static_cast<const VSFrame*>(f)); };
}
inline pm::grain::Wish WishOf(const PortableSettings& s, double fps) { pm::grain::Wish w = WishOf(s, fps, Log); w.lacks = pm::live::Held::Lacks; return w; }
// grain removal in front of the host's engine, as its settings ask; the pipeline then asks for the pictures that wait too. d: with clean, be, pipe, vi (what comes out); light: wish.h
template <class D> void OpenCleaned(D* d, const PortableSettings& s, const VSVideoInfo& vi, const char* who, const VSAPI* a, pm::grain::ShownAs light)
{
    d->clean.engine = &d->be; std::string none;
    gpu::OpenGrainStage(d->clean.stage, uint32_t(vi.width), uint32_t(vi.height), pm::grain::StorageOf(uint32_t(vi.format.bitsPerSample)), { d->vi.width, d->vi.height, light },
                        WishOf(s, vi.fpsNum > 0 && vi.fpsDen > 0 ? double(vi.fpsNum) / double(vi.fpsDen) : 0));
    d->clean.finished = [d, a](void* frame) { auto* const f = static_cast<VSFrame*>(frame); return typename decltype(d->clean)::Finished{ { a->getWritePtr(f, 0), size_t(a->getStride(f, 0)) }, uint32_t(d->vi.width), uint32_t(d->vi.height), pm::grain::StorageOf(uint32_t(d->vi.format.bitsPerSample)),
                                                                                                                                                 { a->getWritePtr(f, 0), ptrdiff_t(a->getStride(f, 0)), a->getWritePtr(f, 1), a->getWritePtr(f, 2), ptrdiff_t(a->getStride(f, 1)) } }; };
    d->pipe.SetLookahead(d->clean.stage.later()); d->clean.End(vi.numFrames, none);
    Log(std::string(who) + ": " + d->clean.stage.front.line());
}
// ... and Colour vision assist behind it, where the clip's engine does not lay it itself. as: over the finished pictures; around: what each of the two takes, and whether it may
template <class D> void OpenCleaned(D* d, const PortableSettings& s, const VSVideoInfo& vi, const char* who, const VSAPI* a, const gpu::Around& around, const portable::Seeing& as)
{
    OpenCleaned(d, s, vi, who, a, around.Light()); if (!as.film.On()) return;
    d->seen = as.film; d->clean.seen = std::make_unique<portable::SeenLayer>(as, d->vi.format.bitsPerSample); SaySeen(around.seen.Words(), around.seen.lack);
}
// the engine has nothing to add to this clip: it goes on as it is, or to the portable engine where something is to be done with the film's own pictures, which does that alone
inline void PassOn(const PortableSettings& s, const char* who, const VSMap* in, VSMap* out, VSCore* core, const VSAPI* a, VSNode* node)
{
    const bool seen = s.vision.On() && Plays(in, a) && !Foreign(in, a); const std::string alone = s.grain.on && seen ? "grain removal and Colour vision assist alone" : s.grain.on ? "grain removal alone" : "Colour vision assist alone";
    Log(std::string(who) + (s.grain.on || seen ? ": nothing to add: " + alone + ", on the portable engine" : ": nothing to add: the clip passes through"));
    if (s.grain.on || seen) PortableCreate(in, out, core, a, node, alone); else a->mapConsumeNode(out, "clip", node, maReplace);
}
} // namespace pmvs
