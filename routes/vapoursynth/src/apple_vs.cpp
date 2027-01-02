// pushmpc.Enhance, backend "apple" (macOS on Apple silicon): VideoToolbox frame interpolation and super resolution
// (engines/apple) behind the same Pipeline as the other backends (schedule.h). Output: the source's format (YUV 4:2:0,
// same bits, same colour) at k x the rate, at 2x (or 4x) the size with super resolution. Real frames without super
// resolution are copied unchanged. When this Mac cannot run the configuration, the portable backend takes over.
// Settings: platform.h (~/.config/pushmpc/settings.ini: Smoother, AppleSuperResolution = auto|off|2|4|editing|artcnn|
// artcnn32|artcnn16|lowlatency, AppleInterpolation, Content = live|anime (Auto's upscaler order), AppleSrModelDownload =
// auto|never, AppleTenBit = auto|off, NoiseFilter = off|on with NoiseFilterStrength = subtle|balanced|strong|0..1: VideoToolbox's
// temporal noise filter), then the plugin arguments (smoother, apple_sr, apple_fi, noise_filter, noise_filter_strength).
#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include "hud_planes.h"   // HUD Lock's setting names (first path to the rule)
#include "VapourSynth4.h"
#include "apple_engine.h"
#include "backend.h"
#include "platform.h"
#include "schedule.h"
#include "vs_content.h"   // Shown
#include "vslog.h"
#include "vs_film.h"   // what every host shares, its getFrame and its bound

namespace pmvs {

namespace {

// the backend for the Pipeline: Submit runs the engine for one source frame and queues its outputs in order
struct AppleBackendImpl : Backend<void*> {
    apple::Engine engine;
    const Grid* grid = nullptr;   // the pipeline's numbers (Pipeline::GridOf())
    std::function<const VSFrame*(int64_t s, apple::PlanarView& v)> source;   // its planes in v
    std::function<void*(int64_t s)> alloc;                 // an output frame (VSFrame*), props copied from source s
    std::function<apple::PlanarOut(void* f)> planes;
    std::function<void(void* f)> release;
    std::function<void(int64_t pts, bool generated, void* f)> tag;
    const VSAPI* api = nullptr;
    // the stream's colour from the arguments (pushmpc.lua's user-data, or pushmpc.MpvColour's frame-0 read): mpv's
    // frames carry no _Transfer / _Primaries / _Matrix, so a frame's own properties only refine it
    apple::Colour base;
    int64_t last = -1000000;
    std::vector<Out<void*>> queue;

    bool CanSubmit() override { return true; }
    bool Submit(int64_t s, int64_t pts, bool discontinuity, std::string& err) override
    {
        apple::PlanarView v;
        const VSFrame* f = source(s, v);
        if (!f) { err = "apple: source frame " + std::to_string(s) + " is not available"; return false; }
        apple::Colour c = base;
        const FrameCodes own = CodesOf(f, api);
        if (own.matrix >= 0) c.matrix = own.matrix;
        if (own.full >= 0) c.fullRange = own.full == 1;
        const VSMap* p = api->getFramePropertiesRO(f);
        if (const int64_t x = ArgI(p, api, "_Transfer", kUnspecified); x != kUnspecified) c.transfer = int(x);
        if (const int64_t x = ArgI(p, api, "_Primaries", kUnspecified); x != kUnspecified) c.primaries = int(x);
        const bool contiguous = !discontinuity && last == s - 1;
        const int k = s > 0 ? grid->K(s - 1) : 1;   // the count of the pair ending here
        std::vector<void*> genFrames;
        std::vector<apple::PlanarOut> gen;
        for (int j = 1; j < k; ++j) { void* g = alloc(s); if (!g) { for (void* q : genFrames) release(q); err = "apple: could not allocate an output frame"; return false; } genFrames.push_back(g); gen.push_back(planes(g)); }
        void* curF = alloc(s);
        if (!curF) { for (void* q : genFrames) release(q); err = "apple: could not allocate an output frame"; return false; }
        bool havePair = false;
        if (!engine.Process(v, c, pts, contiguous, gen, planes(curF), havePair, err)) {
            for (void* q : genFrames) release(q);
            release(curF);
            err = "apple: " + err;
            return false;
        }
        last = s;
        if (havePair)
            for (int j = 1; j < k; ++j) {
                const int64_t gp = grid->Pts(s - 1, j);
                tag(gp, true, genFrames[size_t(j - 1)]);
                queue.push_back({ gp, true, genFrames[size_t(j - 1)] });
            }
        else for (void* q : genFrames) release(q);
        tag(pts, false, curF);
        queue.push_back({ pts, false, curF });
        return true;
    }
    bool Poll(uint32_t, std::vector<Out<void*>>& out, std::string&) override { for (auto& q : queue) out.push_back(q); queue.clear(); return true; }
    bool Flush(std::string&) override { for (auto& q : queue) Release(q.frame); queue.clear(); engine.Forget(); last = -1000000; return true; }
    void Release(void* f) override { if (release) release(f); }
};

struct AInst : Host {
    static constexpr const char *kName = pm::kAppleName, *kWho = kName, *kSays = kName, *kTells = kName;
    static constexpr bool kPaces = false;   // whether the film keeps up is seen here; the count of the clip's numbers stays the engine's own
    AppleBackendImpl be;
    Cleaned<void*, apple::PlanarView> clean;   // around it: film grain removal, Colour vision assist
    ~AInst() { std::string e; if (api) clean.Flush(e); }
    Backend<void*>& Front() { return clean; }
    int64_t Oldest() const { return clean.Oldest(); }
    void Before(int64_t) { be.engine.Limit(pace.plan.film->Most(k)); }   // a late film: fewer different pictures, the rest repeat
    // the engine works pair by pair in Submit and holds nothing back; what waits in front of it for its grain to go is told
    bool End(int64_t end, std::string& e) { return clean.End(end, e); }
    void Props(VSFrame* f, int64_t n, int kind) { VSMap* const p = api->getFramePropertiesRW(f); TellSeen(api, p, seen); SetTiming(api, p, n, pipe.GridOf(), meta, inVi, kind); }
    std::string Counts() const
    {
        const auto& c = pipe.Count(); const auto& st = be.engine.Stat();
        return std::format("{} submitted, {} generated, {} repeated, {} resets; {} pairs, {} scene cuts, {} VideoToolbox calls ({} failed); pair {:.1f} ms; {}",
            c.submitted, c.generated, c.repeats, c.discontinuities, st.pairs, st.cuts, st.vtCalls, st.vtErrors, st.pairMs, be.engine.Describe());
    }
    std::string Closes() const
    {
        const auto& st = be.engine.Stat();
        return std::format("{} pairs, {} scene cuts, {} VideoToolbox calls, {} failed; denoised {}, not denoised {} (no reference) + {} (failed); {}", st.pairs, st.cuts, st.vtCalls, st.vtErrors, st.tnfFrames, st.tnfPassed, st.tnfErrors, be.engine.Describe());
    }
};

void ABind(AInst* d)
{
    d->clean.source = [d](int64_t s, apple::PlanarView& v) -> bool {
        const VSFrame* f = Hold(d->held, s, d->Source(s), d->api);
        if (!f) return false;
        KeepMeta(d->meta, s, f, d->api);
        ReadPlanes(f, d->api, v);
        return true;
    };
    d->be.source = [d](int64_t s, apple::PlanarView& v) -> const VSFrame* { return d->clean.Picture(s, v) ? d->held.at(s) : nullptr; };
    d->be.alloc = [d](int64_t s) -> void* {
        auto it = d->held.find(s);
        // props (mpv's _MP_IMAGE and the colour) come from the source frame; the size is the output's
        return d->NewFrame(it != d->held.end() ? it->second : nullptr);
    };
    d->be.planes = [d](void* h) {
        apple::PlanarOut o;
        WritePlanes(static_cast<VSFrame*>(h), d->api, o);
        return o;
    };
    d->be.release = [d](void* f) { d->api->freeFrame(static_cast<const VSFrame*>(f)); };
    d->be.tag = [d](int64_t pts, bool generated, void* f) { d->Props(static_cast<VSFrame*>(f), d->pipe.GridOf().Index(pts), generated ? 1 : 0); };
}

} // namespace

// what Auto needs: does this Mac offer a VideoToolbox interpolator (once per process; the log line says what exists)
bool AppleAvailable(std::string& why)
{
    const apple::Caps& c = apple::Probe();
    static std::once_flag once;
    std::call_once(once, [&] { Log("apple probe: " + c.detail); });
    why = c.AnyInterpolation() ? (c.lowLatencyFI ? "VideoToolbox low-latency frame interpolation" : "VideoToolbox frame-rate conversion") : c.detail;
    return c.AnyInterpolation();
}

// node: the validated YUV 4:2:0 clip (owned from here on); why: how the backend was chosen
void AppleCreate(const VSMap* in, VSMap* out, VSCore* core, const VSAPI* a, VSNode* node, const std::string& why)
{
    if (PassedAway<AInst>(out, a, node)) return;
    const VSVideoInfo* vi = a->getVideoInfo(node);
    std::string overrides;
    const PortableSettings s = SettingsOf(in, a, pm::kRouteCount, &overrides);
    std::string sr = ReadSetting("AppleSuperResolution"), fi = ReadSetting("AppleInterpolation");
    if (const std::string v = ArgS(in, a, "apple_sr"); !v.empty()) { sr = v; overrides += " apple_sr=" + v; }
    if (const std::string v = ArgS(in, a, "apple_fi"); !v.empty()) { fi = v; overrides += " apple_fi=" + v; }
    if (sr.empty()) sr = "auto";
    if (fi.empty()) fi = "auto";
    Log("backend: " + why);   // Enable: EnhanceCreate's gate (off never reaches a backend)
    int err0 = 0;
    const double displayHz = a->mapGetFloat(in, "display_fps", 0, &err0);
    const double srcFps = vi->fpsNum > 0 && vi->fpsDen > 0 ? double(vi->fpsNum) / double(vi->fpsDen) : 23.976;
    const apple::AppleK ak = apple::DecideAppleK(s.smoother, srcFps, err0 ? 0.0 : displayHz);
    Log(std::format("apple: {}x{} {}-bit, {}/{} fps, {} frames; display {:.3f} Hz; {}; super resolution {}, interpolator {}{}", vi->width, vi->height, vi->format.bitsPerSample,
        vi->fpsNum, vi->fpsDen, vi->numFrames, err0 ? 0.0 : displayHz, ak.why, sr, fi, overrides.empty() ? std::string() : "; overridden:" + overrides));

    auto film = std::make_unique<FilmOf<AInst>>(srcFps, ArgI(in, a, "playback", 0) != 0); AInst* const d = film->d;
    d->node = node;
    d->inVi = *vi;
    const pm::vision::Film seen = SeenOf(in, a, *vi, s);
    apple::Config c;
    c.width = vi->width; c.height = vi->height; c.bits = vi->format.bitsPerSample; c.k = ak.k; c.sr = sr; c.fi = fi; c.srcFps = srcFps; c.preset = s.preset; c.beside = [wish = WishOf(s, srcFps), film = gpu::Size{ c.width, c.height }, s, seen, srcFps, k = c.k](int w, int h) { return gpu::AroundFilm(wish, film, gpu::SeeingOf(s, seen, w, h, srcFps)).Of(k); };
    c.colour.fullRange = false;
    c.hudLock = hudlock::FromTri(s.hudLock);
    c.areas = s.areas;
    const Colour guess = GuessColour(uint32_t(vi->width), uint32_t(vi->height), vi->format.bitsPerSample);
    apple::Colour base{ .matrix = guess.matrix, .transfer = guess.transfer, .primaries = guess.primaries };   // the arguments (pushmpc.vpy passes mpv's colour) go first, and the frames say otherwise
    {
        const int64_t am = ArgI(in, a, "matrix", -1), at = ArgI(in, a, "transfer", -1), ap = ArgI(in, a, "primaries", -1), ar = ArgI(in, a, "range", -1);
        if (am >= 0 && am != 2) base.matrix = int(am);
        if (at >= 0 && at != 2) base.transfer = int(at);
        if (ap >= 0 && ap != 2) base.primaries = int(ap);
        if (ar >= 0) base.fullRange = ar == 0;   // the arguments' range: 0 full, 1 limited
        c.colour = base;
        Log(std::format("apple: colour matrix {} transfer {} primaries {} {} range ({})", base.matrix, base.transfer, base.primaries, base.fullRange ? "full" : "limited",
                        at >= 0 ? "from the arguments" : "no transfer argument: BT.1886 until a frame says otherwise"));
    }
    {
        std::string content = ReadSetting("Content");
        for (auto& ch : content) ch = char(std::tolower(static_cast<unsigned char>(ch)));
        c.anime = content == "anime";
        if (const std::string md = ReadSetting("AppleSrModelDownload"); !md.empty()) c.modelDownload = md;
        if (const std::string tb = ReadSetting("AppleTenBit"); !tb.empty()) c.tenBit = tb;
        c.denoise = s.noiseFilter; c.denoiseStrength = s.noiseStrength;   // the temporal noise filter
    }
    d->be.engine.log = [](const std::string& m) { Log(m); };
    std::string err;
    const auto about = std::make_shared<std::string>();
    if (!film->Open(err, [c, about](AInst& i, std::string& no) { return i.be.engine.Configure(c, no, *about); })) {
        if (!film->d) { (void)PassedAway<AInst>(out, a, node, err); return; }
        Log("apple: " + err);
        if (ak.k <= 1) return PassOn(s, "apple", in, out, core, a, node);
        return PortableCreate(in, out, core, a, node, why + "; the apple backend cannot run this (" + err + "): portable");
    }
    Log("apple: " + *about);
    Log(hudlock::Line(c.hudLock, c.areas));
    d->node = node = GuardUnknownLength(node, core, a);   // mpv's unknown-length source (eof_guard.h); not on the fallbacks above
    d->k = std::max(1, ak.k);
    d->pace.Begin(in, a, *vi, "apple");
    d->pace.Play(d->k, s.preset, srcFps, err0 ? 0.0 : displayHz, false, s.smoother == PM_SMOOTHER_AUTO, "apple", true);
    d->vi = *vi;
    d->vi.width = d->be.engine.OutWidth(); d->vi.height = d->be.engine.OutHeight();
    const Rational outFps = SetRate(d->vi, *vi, d->k, d->k);
    d->pipe.Init(d->k, vi->numFrames, SrcDur100ns(vi->fpsNum, vi->fpsDen));
    d->pipe.Reset();
    d->be.grid = &d->pipe.GridOf();   // one count: the engine's phases are set up for it, so a file that changes its rate changes the on-screen rate too
    d->be.api = a;
    d->be.base = base;
    ABind(d);
    const portable::Seeing seeing = gpu::SeeingOf(s, seen, d->vi.width, d->vi.height, srcFps); const gpu::Around around = seen.On() ? gpu::AroundFilm(WishOf(s, srcFps), { vi->width, vi->height }, seeing) : gpu::Around{};
    if (!film->Open(err, [s, v = *vi, a, around, seeing](AInst& i, std::string&) { OpenCleaned(&i, s, v, AInst::kWho, a, around, seeing); return true; })) { (void)PassedAway<AInst>(out, a, node, err); return; }
    Log(std::format("apple: output YUV 4:2:0 {}-bit {}x{} at {}/{} fps (x{})", vi->format.bitsPerSample, d->vi.width, d->vi.height, outFps.num, outFps.den, d->k));
    FilmOf<AInst>::Publish(std::move(film), AInst::kName, out, core, a);
}

} // namespace pmvs
