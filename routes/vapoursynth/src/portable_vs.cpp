// pushmpc.Enhance, backend "portable" (Windows with any GPU, Linux, macOS): PushFPS's portable frame generation behind
// the same Pipeline as the nvidia backend (schedule.h), on one of two engines:
//   GPU  engines/gpu: Vulkan 1.2 compute (MoltenVK on macOS) on the best Vulkan device: GPU motion estimation (PushFPS's
//        block matcher; NVIDIA's optical-flow hardware through VK_NV_optical_flow on request), interpolation, the
//        cut guard, Dedup (anime on twos / threes), Subtitle Hold, NIS / FSR1 upscaling to the screen;
//   CPU  engines/portable: PushFPS's portable core on the CPU, when there is no usable Vulkan device (the log says why)
//        or PortableDevice = cpu.
// The output keeps the source's format and colour (YUV 4:2:0, same bits), at the upscaled size when the GPU engine
// upscales; real frames are copied unchanged when it does not. Settings: platform.h (registry on Windows,
// ~/.config/pushmpc/settings.ini elsewhere), then the plugin arguments. Auto picks k from the display rate (mpv's
// display_fps) within the budget this machine measures (portable_k.h DecidePortable). Frame property PushMPCEngine says
// which engine made the frame ("gpu" or "cpu").
// Each instance has its own engine; the Vulkan device is shared by the process (vk_context.h).
#include "../../../base/env.h"   // the one environment reader
#include <algorithm>
#include <format>
#include <cstdlib>
#include <map>
#include <memory>
#include <tuple>
#include <string>
#include <vector>
#include "hud_planes.h"   // HUD Lock (first: it sets how the rule compiles)
#include "VapourSynth4.h"
#include "backend.h"
#include "platform.h"
#include "../../../platform/store/engine_costs.h"   // PlayerPreset
#include "cleaned.h"
#include "portable_backend.h"
#include "schedule.h"
#include "vs_content.h"
#include "mp_out.h"   // the output's _MP_IMAGE colour (CI test hook only here)
#include <atomic>
#include "vslog.h"
#include "vs_film.h"   // what every host shares, its getFrame and its bound
#ifdef PMVS_GPU
#include "gpu_backend.h"
#endif

namespace pmvs {

namespace {

struct PInst : Host {
    static constexpr const char *kName = pm::kCpuName, *kWho = "portable (CPU)", *kSays = "portable", *kTells = "portable";
    portable::PortableBackend<void*> be;
    Cleaned<void*, portable::YuvView> clean;   // around it: film grain removal, Colour vision assist
    const VSFrame* lastSrc = nullptr;   // the newest source frame (a reference): props for the outputs an end settles (eof_guard.h)
    pmvs::VsContent content;
    ~PInst() { std::string e; if (api) clean.Flush(e); if (lastSrc) api->freeFrame(lastSrc); }
    Backend<void*>& Front() { return clean; }
    int64_t Oldest() const { return clean.Oldest(); }
    bool End(int64_t end, std::string& e)
    {
        curSrc = lastSrc;   // the outputs it settles take the last frame's props (mpv reads _MP_IMAGE from every one)
        const bool ended = clean.End(end, e) && be.End(end, e);
        curSrc = nullptr; return ended;
    }
    void Props(VSFrame* f, int64_t n, int kind);
    std::string Counts();
    std::string Closes() const { return std::format("{} scene cuts, {} held repeats", be.engine.Stat().cuts, be.repeats); }
};

// an output's properties: the hosts' own (vs_host.h), then which engine made it
void SetPropsOf(const Host& h, VSFrame* f, int64_t n, int kind, const char* engine)
{
    const VSAPI* const a = h.api; VSMap* p = a->getFramePropertiesRW(f);
    TellSeen(a, p, h.seen); SetTiming(a, p, n, h.pipe.GridOf(), h.meta, h.inVi, kind);
    a->mapSetData(p, "PushMPCEngine", engine, -1, dtUtf8, maReplace);
    // portable keeps the source's colour; CI's PUSHMPC_TEST_OUT_COLOUR tags the output otherwise (mp_out.h)
    if (const MpTestOutColour& tc = TestOutColour(); tc.on) {
        static std::atomic<int> logged{ 0 };
        std::string why;
        const bool ok = TagMpOutput(a, p, tc.transfer, tc.primaries, tc.matrix, tc.range, nullptr, &why, nullptr, tc.chroma);
        if (logged.fetch_add(1) == 0)
            Log(ok ? std::format("portable: output colour tagged for mpv (test): transfer {} primaries {} matrix {} range {} chroma location {}", tc.transfer, tc.primaries, tc.matrix, tc.range, tc.chroma)
                   : "portable: output colour not tagged for mpv (test): " + why);
    }
}
void PInst::Props(VSFrame* f, int64_t n, int kind) { SetPropsOf(*this, f, n, kind, "cpu"); }
std::string PInst::Counts()
{
    const auto& c = pipe.Count(); const auto& st = be.engine.Stat(); const auto h = be.engine.Hud();
    return std::format("{} submitted, {} generated, {} repeated, {} resets; {} scene cuts; motion {:.1f} ms, generated frame {:.1f} ms; "
        "HUD Lock {} state {} (locked {} max {}, moving {}; {} composed; {:.2f} ms a real frame)",
        c.submitted, c.generated, c.repeats, c.discontinuities, st.cuts, st.meMs, st.genMs, hudlock::ModeName(h.mode), h.state, h.locked, h.maxLocked, h.moving, h.composed, h.updateMs);
}

void Bind(PInst* d)
{
    BindCleaned<portable::YuvView, portable::YuvOut>(d, [](PInst* i, int64_t, portable::YuvView&, const VSFrame* f) {
        if (i->lastSrc) i->api->freeFrame(i->lastSrc);
        i->lastSrc = i->api->addFrameRef(f);
        return true;
    });
    d->be.tag = [d](int64_t pts, bool generated, void* f) { d->Props(static_cast<VSFrame*>(f), d->pipe.GridOf().Index(pts), generated ? 1 : 0); };
}

#ifdef PMVS_GPU
// ------------------------------------------------------------------------------------------------ the GPU engine
struct GInst : Host {
    static constexpr const char *kName = pm::kVulkanName, *kWho = "portable (GPU)", *kSays = kWho, *kTells = "portable, GPU";
    pmvs::VsContent content;
    gpu::GpuBackend<void*> be;
    ~GInst() { std::string e; if (api) be.Flush(e); }
    Backend<void*>& Front() { return be; }
    bool End(int64_t end, std::string& e) { return be.End(end, e); }
    void Props(VSFrame* f, int64_t n, int kind) { SetPropsOf(*this, f, n, kind, "gpu"); }
    std::string Counts() const
    {
        const auto& c = pipe.Count(); const auto& st = be.stats;
        return std::format("{} submitted ({} duplicates), {} generated, {} repeated, {} resets; {} pairs, {} cuts ({} by the guard), {} pairs with subtitles held; motion {:.1f} ms a pair",
            c.submitted, st.duplicates, st.generated, c.repeats, c.discontinuities, st.pairs, st.cuts, st.guardCuts, st.heldPairs, st.pairs ? st.meMs / double(st.pairs) : 0.0);
    }
    std::string Closes() const { return std::format("{} duplicates, {} cuts, {} by the guard", be.stats.duplicates, be.stats.cuts, be.stats.guardCuts); }
};

void BindGpu(GInst* d)
{
    d->be.source = [d](int64_t s, gpu::YuvView& v, void*& keep) -> bool {
        const VSFrame* f = d->Source(s);
        if (!f) return false;
        keep = const_cast<VSFrame*>(f);
        d->content.Push(d->api, f, s);
        KeepMeta(d->meta, s, f, d->api);
        ReadPlanes(f, d->api, v);
        return true;
    };
    d->be.unkeep = [d](void* k) { d->api->freeFrame(static_cast<const VSFrame*>(k)); };
    d->be.alloc = [d](gpu::YuvOut& o, void*& h, void* propSrc) -> bool {
        VSFrame* f = d->NewFrame(static_cast<const VSFrame*>(propSrc));
        if (!f) return false;
        WritePlanes(f, d->api, o);
        h = f;
        return true;
    };
    d->be.release = [d](void* f) { d->api->freeFrame(static_cast<const VSFrame*>(f)); };
    d->be.tag = [d](int64_t pts, int kind, void* f) { d->Props(static_cast<VSFrame*>(f), d->pipe.GridOf().Index(pts), kind); };
}

// the GPU path, or false (with the reason) when there is no usable Vulkan device: the caller then runs the CPU engine
bool GpuCreate(const VSMap* in, VSMap* out, VSCore* core, const VSAPI* a, VSNode* node, const PortableSettings& s, const std::string& overrides, std::string& why)
{
    // the declared rate is replaced by the one measured on this stream by an earlier instance (vs_content.h)
    VSVideoInfo viM = *a->getVideoInfo(node);
    std::string rateNote; const std::string cdKey = pmvs::ApplyMeasuredRate(viM, &rateNote);
    if (!rateNote.empty()) Log(rateNote);
    const pmvs::StreamMemo cdMemo = pmvs::Recall(cdKey);
    const VSVideoInfo* vi = &viM;
    const int w = vi->width, h = vi->height, bits = vi->format.bitsPerSample;
    gpu::DeviceRequest req;
    req.device = s.device;
    if (const char* e = pm_env("PUSHMPC_VK_ALLOW_CPU")) req.allowCpu = e[0] == '1';
    const int dispW = int(ArgI(in, a, "display_w", 0)), dispH = int(ArgI(in, a, "display_h", 0));
    const UpscaleChoice up = DecideUpscale(s.upscaler, s.target, dispW, dispH, w, h);
    if (FilmOf<GInst>::Calls::Away(GInst::kName, why)) { pm::live::Held::Lacks(pm::live::EngineAway()); return false; }
    gpu::Config c;
    c.width = w; c.height = h; c.bits = bits;
    c.upscaler = up.kind == GpuUpscaler::Nis ? gpu::Upscaler::Nis : up.kind == GpuUpscaler::Fsr ? gpu::Upscaler::Fsr : gpu::Upscaler::None;
    c.outWidth = up.w; c.outHeight = up.h; c.twoSteps = s.twoSteps;
    c.sharpness = float(std::clamp(ArgF(in, a, "sharpness", up.kind == GpuUpscaler::Nis ? kDefaultSharpnessNis : kDefaultSharpnessFsr), 0.0, 1.0));
    c.sourceSlots = 8; c.outSlots = 10;
    // motion: Auto = hybrid where the device has NVIDIA optical flow (VK_NV_optical_flow, RTX): the flow is one more
    // block-matcher candidate and the block matcher's SAD picks. The release test matrix (RTX 5090, 11 clips, held-out
    // frames): hybrid 34.44 / 31.55 dB PSNR-Y at distance 2 / 4 against the block matcher's 34.42 / 31.50, and faster at
    // 1080p x4 (477 vs 426 outputs/s); the flow alone was worse (34.06 dB, 4 dB under on zooms). Without the flow hardware
    // the engine runs the block matcher. motion=blocks / nvof / hybrid (PortableMotion the same) choose by hand.
    gpu::ApplySettings(c, s.quality, s.motion, s.hudLock, s.areas);   // quality, motion and HUD Lock, as every GPU route
    const double srcFps = vi->fpsNum > 0 && vi->fpsDen > 0 ? double(vi->fpsNum) / double(vi->fpsDen) : pm::kFilmFps;
    c.grain = WishOf(s, srcFps);
    if (const pm::vision::Film seen = SeenOf(in, a, *vi, s); seen.On()) c.seen.emplace(seen.wish, seen.codes, seen.light);
    const double displayHz = ArgF(in, a, "display_fps", 0);
    const int fs = int(ArgI(in, a, "display_fs", -1));   // pushmpc-display.lua
    c.byAuto = up.byAuto;
    c.film = { pm::PortableFactsFor(s.enable, s.smoother, srcFps, displayHz, h, fs, true, fs == 1 ? 0.0 : -1.0, CostsOr(in, a, {}), VrrActive), s.preset, pm::kRouteVsPortable };
    auto film = std::make_unique<FilmOf<GInst>>(srcFps, ArgI(in, a, "playback", 0) != 0);
    if (!film->Open(why, [c, req](GInst& i, std::string& no) { return i.be.engine.Configure(c, req, no); })) { if (!film->d) pm::live::Held::Lacks(pm::live::EngineAway()); return false; }
    GInst* const d = film->d;
    d->pace.Begin(in, a, *vi, "portable (GPU)");
    pm::PlayerPreset::Is(s.preset);
    d->k = d->pace.plan.Open(gpu::AskOf(d->be.engine));
    Log(std::format("portable: GPU engine on {}; motion from {}; {}x{} {}-bit, {}/{} fps, {} frames; display {:.3f} Hz{}; quality {}; settings from {}{}",
        d->be.engine.Device().Describe(), !d->be.engine.OpticalFlowActive() ? "PushFPS's block matcher on the GPU" : c.nvofHybrid ? "PushFPS's block matcher with NVIDIA optical flow as a candidate (hybrid)" : "NVIDIA optical flow (VK_NV_optical_flow)",
        w, h, bits, vi->fpsNum, vi->fpsDen, vi->numFrames, displayHz, displayHz > 1 ? " (mpv's display_fps)" : " (unknown)",
        c.quality == 0 ? "quarter-size vectors" : c.quality == 1 ? "half-size vectors" : "full-size vectors",
#ifdef _WIN32
        "HKCU\\" + std::string(pm::Root().begin(), pm::Root().end()),
#else
        ResolveSettingsIni(pm_env_str("XDG_CONFIG_HOME"), pm_env_str("HOME")),
#endif
        overrides.empty() ? std::string() : ", overridden:" + overrides));
    Log("portable: " + up.why);
    if (const std::string& how = d->be.engine.Larger().words; !how.empty()) Log("portable: " + how);
    pm::live::Held::Lacks(d->be.engine.Larger().lack);
    d->k = d->pace.Play(d->k, "portable (GPU)");
    Log("portable: " + d->pace.plan.plan.why);
    const bool alone = d->k <= 1 && d->be.engine.Cfg().upscaler == gpu::Upscaler::None;   // nothing added, nothing enlarged
    Log(d->be.engine.GrainLine());
    if (const auto& seen = d->be.engine.Cfg().seen) { d->seen = { seen->wish, seen->film, seen->light }; SaySeen(d->be.engine.Seen().words.empty() ? pm::vision::Words(d->seen) : d->be.engine.Seen().words, d->be.engine.Seen().lack); }
    else if (c.seen) SaySeen(d->be.engine.Seen().words, d->be.engine.Seen().lack);
    if (alone && !d->be.engine.Later() && !d->seen.On()) {
        Log("portable: x1: the clip passes through"); film->live.Passes(d->be.engine.GrainLack().why.empty() ? d->be.engine.Seen().lack : d->be.engine.GrainLack(), *vi);
        a->mapConsumeNode(out, "clip", node, maReplace);
        return true;
    }
    d->node = node = GuardUnknownLength(node, core, a);   // mpv's unknown-length source (eof_guard.h); not on the pass-through paths above
    d->inVi = *vi;
    d->content.Init(cdKey, *vi, cdMemo.cls, cdMemo.cg);
    d->vi = *vi;
    d->vi.width = d->be.engine.OutWidth(); d->vi.height = d->be.engine.OutHeight();
    const Rational outFps = SetRate(d->vi, *vi, d->k, d->pace.Most(d->k));
    d->be.dedup = s.dedup != 0 && d->k > 1;   // as every route: there are no repeats to spread over where nothing is added
    d->be.subtitleHold = s.subtitleHold != 0 && !alone;
    d->be.transitions.holdFlashes = s.holdTransients == 1;   // Flash protection: off unless On (P51)
    d->be.cadence.Configure(d->k, d->be.dedup ? 3 : 0, vi->numFrames);   // lookahead 3: twos, threes and fours (TV anime holds slow motion for four)
    d->pipe.Init(d->k, vi->numFrames, SrcDur100ns(vi->fpsNum, vi->fpsDen));
    d->pipe.SetLookahead(d->be.Lookahead());
    d->pipe.Reset();
    d->be.grid = &d->pipe.GridOf();
    d->pace.Start(d);
    BindGpu(d);
    Log(d->be.engine.HudLine());
    Log(std::format("portable: output YUV 4:2:0 {}-bit {}x{} at {}/{} fps (x{}); Dedup {} (lookahead {}), Subtitle Hold {}, cut guard on",
        bits, d->vi.width, d->vi.height, outFps.num, outFps.den, d->k, d->be.dedup ? "on" : "off", d->be.Lookahead(),
        d->be.subtitleHold ? "on" : "off"));
    FilmOf<GInst>::Publish(std::move(film), GInst::kName, out, core, a);
    return true;
}
#endif

} // namespace

// node: the validated YUV 4:2:0 clip (owned from here on); why: how the backend was chosen
void PortableCreate(const VSMap* in, VSMap* out, VSCore* core, const VSAPI* a, VSNode* node, const std::string& why)
{
    auto fail = [&](const std::string& m) { Log("portable: create failed: " + m); a->mapSetError(out, ("pushmpc.Enhance (portable): " + m).c_str()); };
    // the declared rate is replaced by the one measured on this stream by an earlier instance (vs_content.h)
    VSVideoInfo viM = *a->getVideoInfo(node);
    std::string rateNote; const std::string cdKey = pmvs::ApplyMeasuredRate(viM, &rateNote);
    if (!rateNote.empty()) Log(rateNote);
    const pmvs::StreamMemo cdMemo = pmvs::Recall(cdKey);
    const VSVideoInfo* vi = &viM;
    std::string overrides;
    PortableSettings s = SettingsOf(in, a, pm::kRouteCount, &overrides);
    Log("backend: " + why);   // Enable: EnhanceCreate's gate (off never reaches a backend)
    const int w = vi->width, h = vi->height, bits = vi->format.bitsPerSample;
#ifdef PMVS_GPU
    if (!NamesProcessor(s)) {
        std::string gwhy;
        if (GpuCreate(in, out, core, a, node, s, overrides, gwhy)) return;
        Log("portable: no GPU engine (" + gwhy + "): the CPU engine runs");
    } else Log("portable: the CPU engine (PortableDevice = cpu)");
#else
    Log("portable: this build has no GPU engine: the CPU engine runs");
#endif
    const int cpuQuality = pm::wire::CpuLevel(s.quality);
    const double srcFps = vi->fpsNum > 0 && vi->fpsDen > 0 ? double(vi->fpsNum) / double(vi->fpsDen) : pm::kFilmFps;
    const double displayHz = ArgF(in, a, "display_fps", 0);
    const portable::Seeing seeing = gpu::SeeingOf(s, SeenOf(in, a, *vi, s), w, h, srcFps); const gpu::Around around = gpu::AroundFilm(WishOf(s, srcFps), { w, h }, seeing);
    if (PassedAway<PInst>(out, a, node)) return;
    auto film = std::make_unique<FilmOf<PInst>>(srcFps, ArgI(in, a, "playback", 0) != 0); PInst* const d = film->d; std::string err;
    d->pace.Begin(in, a, *vi, "portable (CPU)");
    pm::PlayerPreset::Is(s.preset);
    d->k = d->pace.plan.Open({ pm::PortableFactsFor(s.enable, s.smoother, srcFps, displayHz, h, int(ArgI(in, a, "display_fs", -1)), false, -1, CostsOr(in, a, portable::PlanCosts(w, h, bits, s.threads, cpuQuality, s.hudLock != 0, around.grain, around.seen.takes)()), VrrActive), s.preset, pm::kRouteVsPortable });
    Log(std::format("portable: {}x{} {}-bit, {}/{} fps, {} frames; display {:.3f} Hz{}; {} threads, quality {}; settings from {}{}", w, h, bits, vi->fpsNum, vi->fpsDen,
        vi->numFrames, displayHz, displayHz > 1 ? " (mpv's display_fps)" : " (unknown)", portable::ThreadsOf(s.threads), cpuQuality ? "balanced" : "fast",
#ifdef _WIN32
        "HKCU\\" + std::string(pm::Root().begin(), pm::Root().end()),
#else
        ResolveSettingsIni(pm_env_str("XDG_CONFIG_HOME"), pm_env_str("HOME")),
#endif
        overrides.empty() ? std::string() : ", overridden:" + overrides));
    d->k = d->pace.Play(d->k, "portable (CPU)");
    Log("portable: " + d->pace.plan.plan.why);
    d->vi = *vi;   // what comes out has the clip's size: grain removal and the assist ask for it
    if ((s.grain.on || seeing.film.On()) && !film->Open(err, [s, v = *vi, a, around, seeing](PInst& i, std::string&) { OpenCleaned(&i, s, v, PInst::kWho, a, around, seeing); return true; })) { (void)PassedAway<PInst>(out, a, node, err); return; }
    if (d->k <= 1 && !d->clean.stage.later() && !d->seen.On()) {   // nothing added, no grain taken out, no colour moved
        Log("portable: x1: the clip passes through"); film->live.Passes(d->clean.stage.front.lack().why.empty() ? around.seen.lack : d->clean.stage.front.lack(), *vi);
        a->mapConsumeNode(out, "clip", node, maReplace);
        return;
    }
    d->inVi = *vi;
    d->content.Init(cdKey, *vi, cdMemo.cls, cdMemo.cg);
    const Rational outFps = SetRate(d->vi, *vi, d->k, d->pace.Most(d->k));
    portable::Config c; c.width = w; c.height = h; c.bits = bits; c.threads = s.threads; c.quality = cpuQuality;
    c.hudLock = hudlock::FromTri(s.hudLock);
    c.areas = s.areas;
    c.fullRange = ArgI(in, a, "range", 1) == 0;   // the arguments' range (pushmpc.vpy passes mpv's): 0 full, 1 limited
    if (!film->Open(err, [c](PInst& i, std::string& no) { return i.be.engine.Configure(c, no); })) { if (!film->d) { (void)PassedAway<PInst>(out, a, node, err); return; } a->freeNode(node); return fail(err); }
    d->node = node = GuardUnknownLength(node, core, a);   // mpv's unknown-length source (eof_guard.h); not on the pass-through paths above
    d->pipe.Init(d->k, vi->numFrames, SrcDur100ns(vi->fpsNum, vi->fpsDen));
    d->clean.engine = &d->be;
    d->be.adds = d->k > 1;
    d->be.dedup = s.dedup != 0 && d->be.adds;   // held frames: lookahead 3 (twos, threes, fours), as the GPU route
    d->be.srcFrames = vi->numFrames;
    d->pipe.SetLookahead(d->be.Lookahead() + d->clean.stage.later());
    d->pipe.Reset();
    d->be.grid = &d->pipe.GridOf();
    d->pace.Start(d);
    Bind(d);
    Log(hudlock::Line(c.hudLock, c.areas));
    Log(std::format("portable: output YUV 4:2:0 {}-bit {}x{} at {}/{} fps (x{}), CPU engine; Dedup {} (lookahead {})", bits, w, h, outFps.num, outFps.den, d->k,
        d->be.dedup ? "on" : "off", d->be.Lookahead()));
    FilmOf<PInst>::Publish(std::move(film), PInst::kName, out, core, a);
}

} // namespace pmvs
