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
#include <mutex>
#include <tuple>
#include <string>
#include <vector>
#include "hud_planes.h"   // HUD Lock (first: it sets how the rule compiles)
#include "VapourSynth4.h"
#include "backend.h"
#include "platform.h"
#include "../../../platform/store/engine_costs.h"   // PlayerPreset
#include "portable_backend.h"
#include "schedule.h"
#include "vs_content.h"
#include "mp_out.h"   // the output's _MP_IMAGE colour (CI test hook only here)
#include <atomic>
#include "vslog.h"
#include "vs_pace.h"   // what every host shares, and the count of each pair
#ifdef PMVS_GPU
#include "gpu_backend.h"
#endif

namespace pmvs {

namespace {

struct PInst {
    pmvs::Shown live;
    VSNode* node = nullptr;
    VSVideoInfo vi{}, inVi{};
    int k = 1;
    std::mutex lock;
    Pipeline<void*> pipe;
    VsPace pace;
    portable::PortableBackend<void*> be;
    std::map<int64_t, SrcMeta> meta;
    uint64_t produced = 0, lastLogged = 0, srcErrors = 0;
    // per getFrame call (under lock)
    VSCore* core = nullptr;
    const VSAPI* api = nullptr;
    VSFrameContext* fc = nullptr;
    const VSFrame* curSrc = nullptr;           // the source frame being submitted (the outputs copy its props)
    const VSFrame* lastSrc = nullptr;   // the newest source frame (a reference): props for the outputs an end settles (eof_guard.h)
    std::vector<const VSFrame*> held;
    pmvs::VsContent content;
};

// an output's properties: the hosts' own (vs_host.h), then which engine made it
void SetPropsOf(const VSAPI* a, VSFrame* f, int64_t n, const Grid& grid, const std::map<int64_t, SrcMeta>& meta, const VSVideoInfo& inVi, int kind, const char* engine)
{
    VSMap* p = a->getFramePropertiesRW(f);
    SetTiming(a, p, n, grid, meta, inVi, kind);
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
void SetProps(PInst* d, const VSAPI* a, VSFrame* f, int64_t n, int kind) { SetPropsOf(a, f, n, d->pipe.GridOf(), d->meta, d->inVi, kind, "cpu"); }

void Bind(PInst* d)
{
    d->be.source = [d](int64_t s, portable::YuvView& v) -> bool {
        const VSFrame* f = d->api->getFrameFilter(int(s), d->node, d->fc);
        if (!f) return false;
        d->held.push_back(f);
        d->content.Push(d->api, f, s);
        d->curSrc = f;
        if (d->lastSrc) d->api->freeFrame(d->lastSrc);
        d->lastSrc = d->api->addFrameRef(f);
        KeepMeta(d->meta, s, f, d->api);
        ReadPlanes(f, d->api, v);
        return true;
    };
    d->be.alloc = [d](portable::YuvOut& o, void*& h) -> bool {
        VSFrame* f = d->api->newVideoFrame(&d->vi.format, d->vi.width, d->vi.height, d->curSrc, d->core);
        if (!f) return false;
        WritePlanes(f, d->api, o);
        h = f;
        return true;
    };
    d->be.release = [d](void* f) { d->api->freeFrame(static_cast<const VSFrame*>(f)); };
    d->be.tag = [d](int64_t pts, bool generated, void* f) { SetProps(d, d->api, static_cast<VSFrame*>(f), d->pipe.GridOf().Index(pts), generated ? 1 : 0); };
}

const VSFrame* VS_CC PGetFrame(int n, int reason, void* inst, void** frameData, VSFrameContext* fc, VSCore* core, const VSAPI* a)
{
    auto* d = static_cast<PInst*>(inst);
    if (reason == arInitial) { RequestFrames(d, d->lock, n, frameData, fc, a); return nullptr; }
    if (reason == arError) { SourceFailed(d, d->lock, "portable (CPU)", n, frameData[0]); return nullptr; }
    if (reason != arAllFramesReady) return nullptr;
    std::lock_guard<std::mutex> lk(d->lock);
    int64_t requestedFrom, requestedTo;
    if (!d->pace.Ready(d, n, frameData, fc, a, requestedFrom, requestedTo)) return nullptr;
    d->core = core; d->api = a; d->fc = fc;
    // the end of an unknown-length stream, found while playing (eof_guard.h): from here a clip of that many frames
    if (const int64_t end = ScanEnd(a, d->node, fc, requestedFrom, requestedTo); end >= 0 && end < d->pipe.SrcFrames()) {
        d->pipe.SetEnd(end);
        std::string e;
        d->curSrc = d->lastSrc;   // the outputs it settles take the last frame's props (mpv reads _MP_IMAGE from every one)
        const bool ended = d->be.End(end, e);
        d->curSrc = nullptr;
        if (!ended) Log(std::format("portable (CPU): the stream's end at source frame {}: {}", end, e));
        else Log(std::format("portable (CPU): the stream ends after source frame {} ({} outputs)", end - 1, d->pipe.End()));
    }
    if (n >= d->pipe.End()) {   // past it: fails, as the source's request did (mpv ends there)
        FreeHeld(d->held, a); d->fc = nullptr; d->curSrc = nullptr;
        a->setFilterError(PastEnd(n).c_str(), fc);
        return nullptr;
    }
    auto r = d->pipe.Produce(n, requestedFrom, d->be, 10000);
    FreeHeld(d->held, a);
    d->fc = nullptr; d->curSrc = nullptr;
    if (r.ok) d->pace.Handed(d, n, r.pace);
    const VSFrame* const out = Answer(r, n, "portable", "portable", fc, core, a, [&](VSFrame* c) { SetProps(d, a, c, n, 2); });
    if (!r.ok) return nullptr;
    if (++d->produced - d->lastLogged >= 2400) {
        d->lastLogged = d->produced;
        const auto& c = d->pipe.Count();
        const auto& st = d->be.engine.Stat();
        const auto h = d->be.engine.Hud();
        Log(std::format("portable: {} frames out: {} submitted, {} generated, {} repeated, {} resets; {} scene cuts; motion {:.1f} ms, generated frame {:.1f} ms; "
            "HUD Lock {} state {} (locked {} max {}, moving {}; {} composed; {:.2f} ms a real frame)",
            d->produced, c.submitted, c.generated, c.repeats, c.discontinuities, st.cuts, st.meMs, st.genMs,
            hudlock::ModeName(h.mode), h.state, h.locked, h.maxLocked, h.moving, h.composed, h.updateMs));
    }
    return out;
}

void VS_CC PFree(void* inst, VSCore*, const VSAPI* a)
{
    auto* d = static_cast<PInst*>(inst);
    {
        std::lock_guard<std::mutex> lk(d->lock);
        d->pipe.ClearWith([a](void* f) { a->freeFrame(static_cast<const VSFrame*>(f)); });
        if (d->lastSrc) { a->freeFrame(d->lastSrc); d->lastSrc = nullptr; }
        Log(std::format("portable: instance closed after {} frames ({} scene cuts, {} held repeats)", d->produced, d->be.engine.Stat().cuts, d->be.repeats) + "; " + pm::PacingText(d->pipe.Count().pacing));
    }
    a->freeNode(d->node);
    delete d;
}

#ifdef PMVS_GPU
// ------------------------------------------------------------------------------------------------ the GPU engine
struct GInst {
    pmvs::Shown live;
    VSNode* node = nullptr;
    VSVideoInfo vi{}, inVi{};
    int k = 1;
    std::mutex lock;
    Pipeline<void*> pipe;
    VsPace pace;
    pmvs::VsContent content;
    gpu::GpuBackend<void*> be;
    std::map<int64_t, SrcMeta> meta;
    uint64_t produced = 0, lastLogged = 0, srcErrors = 0;
    VSCore* core = nullptr;
    const VSAPI* api = nullptr;
    VSFrameContext* fc = nullptr;
};

void BindGpu(GInst* d)
{
    d->be.source = [d](int64_t s, gpu::YuvView& v, void*& keep) -> bool {
        const VSFrame* f = d->api->getFrameFilter(int(s), d->node, d->fc);
        if (!f) return false;
        keep = const_cast<VSFrame*>(f);
        d->content.Push(d->api, f, s);
        KeepMeta(d->meta, s, f, d->api);
        ReadPlanes(f, d->api, v);
        return true;
    };
    d->be.unkeep = [d](void* k) { d->api->freeFrame(static_cast<const VSFrame*>(k)); };
    d->be.alloc = [d](gpu::YuvOut& o, void*& h, void* propSrc) -> bool {
        VSFrame* f = d->api->newVideoFrame(&d->vi.format, d->vi.width, d->vi.height, static_cast<const VSFrame*>(propSrc), d->core);
        if (!f) return false;
        WritePlanes(f, d->api, o);
        h = f;
        return true;
    };
    d->be.release = [d](void* f) { d->api->freeFrame(static_cast<const VSFrame*>(f)); };
    d->be.tag = [d](int64_t pts, int kind, void* f) { SetPropsOf(d->api, static_cast<VSFrame*>(f), d->pipe.GridOf().Index(pts), d->pipe.GridOf(), d->meta, d->inVi, kind, "gpu"); };
}

const VSFrame* VS_CC GGetFrame(int n, int reason, void* inst, void** frameData, VSFrameContext* fc, VSCore* core, const VSAPI* a)
{
    auto* d = static_cast<GInst*>(inst);
    if (reason == arInitial) { RequestFrames(d, d->lock, n, frameData, fc, a); return nullptr; }
    if (reason == arError) { SourceFailed(d, d->lock, "portable (GPU)", n, frameData[0]); return nullptr; }
    if (reason != arAllFramesReady) return nullptr;
    std::lock_guard<std::mutex> lk(d->lock);
    int64_t requestedFrom, requestedTo;
    if (!d->pace.Ready(d, n, frameData, fc, a, requestedFrom, requestedTo)) return nullptr;
    d->core = core; d->api = a; d->fc = fc;
    // the end of an unknown-length stream, found while playing (eof_guard.h): from here a clip of that many frames
    if (const int64_t end = ScanEnd(a, d->node, fc, requestedFrom, requestedTo); end >= 0 && end < d->pipe.SrcFrames()) {
        d->pipe.SetEnd(end);
        std::string e;
        const bool ended = d->be.End(end, e);
        if (!ended) Log(std::format("portable (GPU): the stream's end at source frame {}: {}", end, e));
        else Log(std::format("portable (GPU): the stream ends after source frame {} ({} outputs)", end - 1, d->pipe.End()));
    }
    if (n >= d->pipe.End()) {   // past it: fails, as the source's request did (mpv ends there)
        d->fc = nullptr;
        a->setFilterError(PastEnd(n).c_str(), fc);
        return nullptr;
    }
    auto r = d->pipe.Produce(n, requestedFrom, d->be, 10000);
    d->fc = nullptr;
    if (r.ok) d->pace.Handed(d, n, r.pace);
    const VSFrame* const out = Answer(r, n, "portable (GPU)", "portable, GPU", fc, core, a, [&](VSFrame* c) { SetPropsOf(a, c, n, d->pipe.GridOf(), d->meta, d->inVi, 2, "gpu"); });
    if (!r.ok) return nullptr;
    if (++d->produced - d->lastLogged >= 2400) {
        d->lastLogged = d->produced;
        const auto& c = d->pipe.Count();
        const auto& st = d->be.stats;
        Log(std::format("portable (GPU): {} frames out: {} submitted ({} duplicates), {} generated, {} repeated, {} resets; {} pairs, {} cuts ({} by the guard), "
                        "{} pairs with subtitles held; motion {:.1f} ms a pair",
            d->produced, c.submitted, st.duplicates, st.generated, c.repeats, c.discontinuities, st.pairs, st.cuts, st.guardCuts, st.heldPairs,
            st.pairs ? st.meMs / double(st.pairs) : 0.0));
    }
    return out;
}

void VS_CC GFree(void* inst, VSCore*, const VSAPI* a)
{
    auto* d = static_cast<GInst*>(inst);
    {
        std::lock_guard<std::mutex> lk(d->lock);
        d->api = a;
        d->pipe.ClearWith([a](void* f) { a->freeFrame(static_cast<const VSFrame*>(f)); });
        std::string err;
        d->be.Flush(err);
        const auto& st = d->be.stats;
        Log(std::format("portable (GPU): instance closed after {} frames ({} duplicates, {} cuts, {} by the guard)", d->produced, st.duplicates, st.cuts, st.guardCuts) + "; " + pm::PacingText(d->pipe.Count().pacing));
    }
    a->freeNode(d->node);
    delete d;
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
    auto* d = new GInst();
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
    const double srcFps = vi->fpsNum > 0 && vi->fpsDen > 0 ? double(vi->fpsNum) / double(vi->fpsDen) : 23.976;
    c.grain = { s.grainRemoval, s.grainStrength, Log, Log, {}, srcFps, s.preset };
    if (!d->be.engine.Configure(c, req, why)) { delete d; return false; }
    const double displayHz = ArgF(in, a, "display_fps", 0);
    const int fs = int(ArgI(in, a, "display_fs", -1));   // pushmpc-display.lua
    d->pace.Begin(in, a, *vi, "portable (GPU)");
    pm::PlayerPreset::Is(s.preset);
    d->k = d->pace.plan.Open({ pm::PortableFactsFor(s.enable, s.smoother, srcFps, displayHz, h, fs, true, fs == 1 ? 0.0 : -1.0, CostsOr(in, a, gpu::PlanCosts(d->be.engine)), VrrActive), s.preset, pm::kRouteVsPortable });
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
    if (const std::string how = d->be.engine.UpscaleLine(); !how.empty()) Log("portable: " + how);
    d->k = d->pace.Play(d->k, "portable (GPU)");
    Log("portable: " + d->pace.plan.plan.why);
    const bool alone = d->k <= 1 && d->be.engine.Cfg().upscaler == gpu::Upscaler::None;   // nothing added, nothing enlarged
    Log(d->be.engine.GrainLine());
    if (alone && !d->be.engine.Later()) {
        Log("portable: x1: the clip passes through");
        delete d;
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
    d->api = a;
    BindGpu(d);
    Log(d->be.engine.HudLine());
    Log(std::format("portable: output YUV 4:2:0 {}-bit {}x{} at {}/{} fps (x{}); Dedup {} (lookahead {}), Subtitle Hold {}, cut guard on",
        bits, d->vi.width, d->vi.height, outFps.num, outFps.den, d->k, d->be.dedup ? "on" : "off", d->be.Lookahead(),
        d->be.subtitleHold ? "on" : "off"));
    Publish(d, "portable-vulkan", out, GGetFrame, GFree, core, a);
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
    PortableSettings s = PortableSettingsWith([&](const char* n) { return ArgS(in, a, n); }, pm::kRouteCount, &overrides);
    Log("backend: " + why);   // Enable: EnhanceCreate's gate (off never reaches a backend)
    const int w = vi->width, h = vi->height, bits = vi->format.bitsPerSample;
#ifdef PMVS_GPU
    if (LowerAscii(s.device) != "cpu") {
        std::string gwhy;
        if (GpuCreate(in, out, core, a, node, s, overrides, gwhy)) return;
        Log("portable: no GPU engine (" + gwhy + "): the CPU engine runs");
    } else Log("portable: the CPU engine (PortableDevice = cpu)");
#else
    Log("portable: this build has no GPU engine: the CPU engine runs");
#endif
    if (const std::string no = pm::grain::Missing(s.grainRemoval, "CPU"); !no.empty()) Log(no);
    const int cpuQuality = pm::wire::CpuLevel(s.quality);
    const double srcFps = vi->fpsNum > 0 && vi->fpsDen > 0 ? double(vi->fpsNum) / double(vi->fpsDen) : 23.976;
    const double displayHz = ArgF(in, a, "display_fps", 0);
    auto* d = new PInst();
    d->pace.Begin(in, a, *vi, "portable (CPU)");
    pm::PlayerPreset::Is(s.preset);
    d->k = d->pace.plan.Open({ pm::PortableFactsFor(s.enable, s.smoother, srcFps, displayHz, h, int(ArgI(in, a, "display_fs", -1)), false, -1, CostsOr(in, a, portable::PlanCosts(w, h, bits, s.threads, cpuQuality, s.hudLock != 0)()), VrrActive), s.preset, pm::kRouteVsPortable });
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
    if (d->k <= 1) {
        Log("portable: x1: the clip passes through");
        delete d;
        a->mapConsumeNode(out, "clip", node, maReplace);
        return;
    }
    d->node = node = GuardUnknownLength(node, core, a);   // mpv's unknown-length source (eof_guard.h); not on the pass-through paths above
    d->inVi = *vi;
    d->content.Init(cdKey, *vi, cdMemo.cls, cdMemo.cg);
    d->vi = *vi;
    const Rational outFps = SetRate(d->vi, *vi, d->k, d->pace.Most(d->k));
    std::string err;
    portable::Config c; c.width = w; c.height = h; c.bits = bits; c.threads = s.threads; c.quality = cpuQuality;
    c.hudLock = hudlock::FromTri(s.hudLock);
    c.areas = s.areas;
    c.fullRange = ArgI(in, a, "range", 1) == 0;   // the arguments' range (pushmpc.vpy passes mpv's): 0 full, 1 limited
    if (!d->be.engine.Configure(c, err)) { a->freeNode(node); delete d; return fail(err); }
    d->pipe.Init(d->k, vi->numFrames, SrcDur100ns(vi->fpsNum, vi->fpsDen));
    d->be.dedup = s.dedup != 0;          // held frames: lookahead 3 (twos, threes, fours), as the GPU route
    d->be.srcFrames = vi->numFrames;
    d->pipe.SetLookahead(d->be.Lookahead());
    d->pipe.Reset();
    d->be.grid = &d->pipe.GridOf();
    d->pace.Start(d);
    Bind(d);
    Log(hudlock::Line(c.hudLock, c.areas));
    Log(std::format("portable: output YUV 4:2:0 {}-bit {}x{} at {}/{} fps (x{}), CPU engine; Dedup {} (lookahead {})", bits, w, h, outFps.num, outFps.den, d->k,
        d->be.dedup ? "on" : "off", d->be.Lookahead()));
    Publish(d, "portable-cpu", out, PGetFrame, PFree, core, a);
}

} // namespace pmvs
