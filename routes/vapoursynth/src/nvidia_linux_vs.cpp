// pushmpc.Enhance, backend "nvidia" on Linux (engines/nvidia-linux): RTX VSR, RTX Video HDR and NVIDIA VFG from the
// Video Effects runtime (the pinned `nvidia-vfx` wheel, fetched at install by scripts/nvidia-vfx-fetch.sh) through
// CUDA on the NVIDIA proprietary driver, with PushMPC's cut guard, behind the same Pipeline (schedule.h) as the
// other backends.
//
// The output is YUV 4:2:0 limited range: 8-bit BT.709 for an SDR pipeline, 10-bit (BT.709, or BT.2020 PQ for HDR)
// when the source is deeper than 8 bits without VSR, the source is HDR, or RTX Video HDR runs; at k x the source rate
// with _DurationNum/_DurationDen = source duration / k, the source frame's properties copied.
// mpv reloads the script on every seek: the engine (effects loaded, models warm) stays in the process and the next
// instance with the same configuration reuses it.
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <format>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "VapourSynth4.h"
#include "backend.h"
#include "nvl_backend.h"
#include "nvl_engine.h"
#include "nvl_host.h"
#include "nvl_selftest.h"
#include "nvl_settings.h"
#include "platform.h"
#include "schedule.h"
#include "vs_content.h"   // Shown
#include "vslog.h"
#include "mp_out.h"   // the output's colour in mpv's _MP_IMAGE
#include "vs_pace.h"   // what every host shares, and the count of each pair

namespace pmvs {

using namespace pmvs::nvl;

namespace {

struct Warm {
    std::mutex lock;
    std::shared_ptr<Engine> engine;
    uint64_t owner = 0, next = 0;
};
Warm& W() { static Warm w; return w; }

struct NMeta : SrcMeta { std::shared_ptr<VSMap> props; };

struct NInst {
    pmvs::Shown live;
    VSNode* node = nullptr;
    VSVideoInfo vi{}, inVi{};
    int k = 1;
    uint64_t token = 0;
    std::shared_ptr<Engine> engine;
    Pipeline<void*> pipe;
    VsPace pace;
    NvlBackend<void*> be;
    Cleaned<void*, SrcView> clean;   // in front of it: film grain removal
    std::map<int64_t, NMeta> meta;
    InFormat colour;             // fallback when a frame carries no colour properties
    bool outHdr = false; int outBits = 8;
    bool srcHdr = false; float hdrPeak = 0; int srcTransfer = 1;   // the source's HDR-ness and RTX Video HDR's peak: the output's _MP_IMAGE colour
    int mpTagLog = 0;
    uint64_t produced = 0, lastLogged = 0, srcErrors = 0;
    VSCore* core = nullptr;
    const VSAPI* api = nullptr;
    VSFrameContext* fc = nullptr;
    SourceFrames held;
};

// what this PC measured (HereCosts) and the probe with the RTX 30 VFG
// gate: nvl_host.h (shared with capture mode)

// once per process: the GPU, the runtime, the RTX 30 self-test (a child process, cached per GPU / driver): nvl_host.h
const GpuInfo& Probe(const VSMap* in, const VSAPI* a)
{
    return ProbeGated(int(ArgI(in, a, "cuda_device", -1)), ArgS(in, a, "runtime_dir"), [](const std::string& m) { Log(m); });
}

void SetProps(NInst* d, const VSAPI* a, VSFrame* f, int64_t n, int kind)
{
    VSMap* p = a->getFramePropertiesRW(f);
    const auto it = d->meta.find(d->pipe.GridOf().Map(n).src);
    if (it != d->meta.end() && it->second.props) a->copyMap(it->second.props.get(), p);
    // mpv reads the output's colour only from _MP_IMAGE (the source's, just copied), so the blob says what comes out
    // (mp_out.h): always the output's matrix (BT.2020 for an HDR output, else BT.709: nvl_engine MatrixCoeffs) and
    // limited range; the transfer and primaries only for RTX Video HDR (SDR in, PQ BT.2020 out, with its peak): an HDR
    // source stays in its own transfer (nvl_engine.h srcHdr). Validated before the _ColorRange below
    {
        const bool rtxHdr = d->outHdr && !d->srcHdr;
        std::string why; bool absent = false; MpHdr10 peak; peak.maxLuma = d->hdrPeak;
        const bool ok = TagMpOutput(a, p, rtxHdr ? 16 : -1, rtxHdr ? 9 : -1, d->outHdr ? 9 : 1, 1, rtxHdr ? &peak : nullptr, &why, &absent, 1);   // centre-sited, as _ChromaLocation below
        if (!absent && d->mpTagLog++ == 0)
            Log(ok ? std::string("nvidia: output colour for mpv: matrix ") + (d->outHdr ? "BT.2020" : "BT.709") + ", limited" + (rtxHdr ? ", PQ BT.2020 (RTX Video HDR)" : ", the source's transfer")
                   : "nvidia: output colour for mpv not set (" + why + "): mpv keeps the source's colour for this output");
    }
    a->mapSetInt(p, "_Matrix", d->outHdr ? 9 : 1, maReplace);
    a->mapSetInt(p, "_Transfer", d->outHdr ? (d->srcHdr ? d->srcTransfer : 16) : 1, maReplace);   // an HDR source keeps its own (HLG stays HLG)
    a->mapSetInt(p, "_Primaries", d->outHdr ? 9 : 1, maReplace);
    a->mapSetInt(p, "_ColorRange", 1, maReplace);   // older VapourSynth: 1 limited
    a->mapSetInt(p, "_Range", 0, maReplace);        // API 4.2+: 0 limited
    a->mapSetInt(p, "_ChromaLocation", 1, maReplace);   // the 2x2 average: centre
    SetTiming(a, p, n, d->pipe.GridOf(), d->meta, d->inVi, kind);
}

void Bind(NInst* d)
{
    d->be.source = [d](int64_t s, SrcView& v) { return d->clean.Picture(s, v); };
    d->clean.source = [d](int64_t s, SrcView& v) -> bool {
        const VSFrame* f = Hold(d->held, s, d->api->getFrameFilter(int(s), d->node, d->fc), d->api);
        if (!f) return false;
        const VSAPI* const api = d->api;
        NMeta m; m.props = std::shared_ptr<VSMap>(api->createMap(), [api](VSMap* x) { api->freeMap(x); });
        api->copyMap(api->getFramePropertiesRO(f), m.props.get());
        KeepMeta(d->meta, s, f, api, std::move(m));
        ReadPlanes(f, api, v);
        v.fmt = d->colour; v.fmt.bits = v.bits;
        const FrameCodes own = CodesOf(f, api);
        if (own.matrix >= 0) v.fmt.matrix = own.matrix;
        if (own.full >= 0) v.fmt.full = own.full == 1;
        return true;
    };
    d->be.alloc = [d](const OutView& o, void*& h) -> bool {
        VSFrame* f = d->api->newVideoFrame(&d->vi.format, d->vi.width, d->vi.height, nullptr, d->core);
        if (!f) return false;
        const int bps = o.bits > 8 ? 2 : 1;
        for (int i = 0; i < 3; ++i) {
            uint8_t* dst = d->api->getWritePtr(f, i);
            const ptrdiff_t ds = d->api->getStride(f, i);
            const int rows = d->api->getFrameHeight(f, i), row = d->api->getFrameWidth(f, i) * bps;
            for (int y = 0; y < rows; ++y) std::memcpy(dst + ds * y, o.data[i] + o.pitch[i] * size_t(y), size_t(row));
        }
        h = f;
        return true;
    };
    d->be.release = [d](void* f) { d->api->freeFrame(static_cast<const VSFrame*>(f)); };
    d->be.tag = [d](int64_t pts, bool generated, void* f) { SetProps(d, d->api, static_cast<VSFrame*>(f), d->pipe.GridOf().Index(pts), generated ? 1 : 0); };
}

const VSFrame* VS_CC NGetFrame(int n, int reason, void* inst, void** frameData, VSFrameContext* fc, VSCore* core, const VSAPI* a)
{
    auto* d = static_cast<NInst*>(inst);
    Warm& w = W();
    if (reason == arInitial) { RequestFrames(d, w.lock, n, frameData, fc, a); return nullptr; }
    if (reason == arError) { SourceFailed(d, w.lock, "nvidia", n, frameData[0]); return nullptr; }
    if (reason != arAllFramesReady) return nullptr;
    std::lock_guard<std::mutex> lk(w.lock);
    if (w.owner != d->token) { a->setFilterError("pushmpc.Enhance (nvidia): a newer script instance took over the engine (only one Enhance per process)", fc); return nullptr; }
    int64_t requestedFrom, requestedTo;
    if (!d->pace.Ready(d, n, frameData, fc, a, requestedFrom, requestedTo)) return nullptr;
    d->core = core; d->api = a; d->fc = fc;
    // the end of an unknown-length stream (mpv), found while playing (eof_guard.h): a clip of that many frames from
    // here, so the Pipeline clamps to its last frame (the flagged end frame never reaches the engine) and its K - 1
    // generated slots repeat it: K x N outputs, as for a known length
    if (const int64_t end = ScanEnd(a, d->node, fc, requestedFrom, requestedTo); end >= 0 && end < d->pipe.SrcFrames()) {
        d->pipe.SetEnd(end);
        if (std::string e; !d->clean.End(end, e)) Log("nvidia: " + e);
        Log(std::format("nvidia: the stream ends after source frame {} ({} outputs)", end - 1, d->pipe.End()));
    }
    if (n >= d->pipe.End()) {   // past it: fails, as the source's request did (mpv ends there)
        d->fc = nullptr;
        a->setFilterError(PastEnd(n).c_str(), fc);
        return nullptr;
    }
    auto r = d->pipe.Produce(n, requestedFrom, d->clean, 10000);
    FreeHeld(d->held, a, d->clean.Oldest());
    d->fc = nullptr;
    if (r.ok) d->pace.Handed(d, n, r.pace);
    const VSFrame* const out = Answer(r, n, "nvidia", "nvidia", fc, core, a, [&](VSFrame* c) { SetProps(d, a, c, n, 2); });
    if (!r.ok) return nullptr;
    if (++d->produced - d->lastLogged >= 2400) {
        d->lastLogged = d->produced;
        const auto& c = d->pipe.Count();
        const std::string hud = d->engine->HudStatsLine();
        Log(std::format("nvidia: {} frames out: {} submitted, {} generated by VFG, {} repeated, {} resets; cut guard held {} of {} pairs",
            d->produced, c.submitted, d->be.generated, c.repeats, c.discontinuities, d->be.heldCuts, d->be.guard.Pairs()) + (hud.empty() ? std::string() : "; " + hud));
    }
    return out;
}

void VS_CC NFree(void* inst, VSCore*, const VSAPI* a)
{
    auto* d = static_cast<NInst*>(inst);
    {
        Warm& w = W();
        std::lock_guard<std::mutex> lk(w.lock);
        d->pipe.ClearWith([a](void* f) { a->freeFrame(static_cast<const VSFrame*>(f)); });
        FreeHeld(d->held, a);
        if (w.owner == d->token) {   // the engine stays warm in W()
            std::string e; d->engine->Drain(e); w.owner = 0;
            d->engine->EndFilm();
        }
        Log(std::format("nvidia: instance closed after {} frames ({} cuts held); the engine stays warm", d->produced, d->be.heldCuts) + "; " + pm::PacingText(d->pipe.Count().pacing));
    }
    a->freeNode(d->node);
    delete d;
}

} // namespace

// the backend probe for SelectBackend (Linux)
void NvLinuxProbe(const VSMap* in, const VSAPI* a, BackendProbe& p)
{
    const GpuInfo& g = Probe(in, a);
    p.nvidiaBuilt = true;
    p.pushcoreLoaded = g.driver && g.runtime && (g.caps.vsr || g.caps.vfg);
    p.gpuFamily = g.arch.family;
    p.gpuName = g.name;
    p.nvidiaNoFg = p.pushcoreLoaded && !g.caps.vfg;
    p.nvidiaNvof = p.pushcoreLoaded && g.caps.nvof;
}

// what a clip is planned with: the host's arguments over the stored settings (the hosts' one option list) and the display as
// pushmpc-display.lua passes it. The one read for NvLinuxCreate and SelectBackend's estimate; overrides: the arguments given, as text
struct Asked { Settings s; Display d; };
static Asked ReadAsked(const VSMap* in, const VSAPI* a, std::string* overrides = nullptr)
{
    Asked r; r.s = ToNvl(SettingsWith([&](const std::string& k) { return ArgS(in, a, k.c_str()); }, pm::kRouteCount, overrides));
    r.d.refreshHz = ArgF(in, a, "display_fps", 0); r.d.ReadHdr(int(ArgI(in, a, "display_hdr", -1)));
    r.d.fullscreen = ArgI(in, a, "display_fs", 0) != 0;   // mpv's fullscreen property
    r.d.vrr = pm::VrrWhenOn(r.s.enable, r.d.fullscreen ? 1 : 0, VrrActive) == 1;   // DRM VRR_ENABLED / NV-CONTROL (vrr_probe.h); unknown: a fixed refresh
    const int dispH = int(ArgI(in, a, "display_h", 0));   // the display's size (UpscaleTarget Screen)
    if (r.s.targetScreen && dispH > 0) r.s.targetH = TargetForDisplay(dispH);
    return r;
}

// the multiplier the optical-flow tier reaches for a clip (Auto, as NvLinuxCreate would decide it): SelectBackend's
// comparison with pmml on GPUs without VFG
int NvLinuxNvofMultiplier(const VSMap* in, const VSAPI* a, int width, int height, double fps)
{
    const GpuInfo& g = Probe(in, a);
    if (!g.driver || !g.caps.nvof) return 0;
    auto [s, d] = ReadAsked(in, a);
    if (s.smoother == PM_SMOOTHER_OFF) return 0;
    s.fgMethod = 1;
    Source src; src.w = width; src.h = height; src.fps = fps;
    const Costs c = HereCosts(g, width, height, s.targetH);
    Caps caps = g.caps; caps.vfg = false;
    const nvl::Plan pl = Decide(s, src, d, caps, c);
    return pl.nvof ? pl.k : 0;
}

// node: the validated YUV 4:2:0 clip (owned from here on)
void NvLinuxCreate(const VSMap* in, VSMap* out, VSCore* core, const VSAPI* a, VSNode* node, const std::string& why)
{
    auto fail = [&](const std::string& m) { Log("nvidia: create failed: " + m); a->mapSetError(out, ("pushmpc.Enhance (nvidia): " + m).c_str()); };
    const VSVideoInfo* vi = a->getVideoInfo(node);
    Log("backend: " + why);
    const GpuInfo& g = Probe(in, a);
    if (!g.driver || !g.runtime) { a->freeNode(node); return fail(!g.driver ? g.why : g.runtimeWhy); }
    std::string overrides;
    auto [s, disp] = ReadAsked(in, a, &overrides);

    // the colour to start from: the arguments, else a guess from the format (each frame's properties then win)
    const int bits = vi->format.bitsPerSample;
    const Colour guess = GuessColour(uint32_t(vi->width), uint32_t(vi->height), bits);
    const int64_t am = ArgI(in, a, "matrix", -1), at = ArgI(in, a, "transfer", -1), ar = ArgI(in, a, "range", -1);
    InFormat fmt; fmt.bits = bits; fmt.matrix = am >= 0 ? int(am) : guess.matrix; fmt.full = ar == 0;   // VapourSynth range codes: 0 full
    const int transfer = at >= 0 ? int(at) : guess.transfer;

    Source src; src.w = vi->width; src.h = vi->height;
    src.fps = vi->fpsNum > 0 && vi->fpsDen > 0 ? double(vi->fpsNum) / double(vi->fpsDen) : 23.976;
    src.hdr = IsHdrTransfer(transfer); src.tenBit = bits > 8;
    const double dispPeak = ArgF(in, a, "display_peak", 0);   // pushmpc-display.lua: the display's peak (RTX Video HDR)
    if (!s.hdrPeakSet && dispPeak >= 400) s.hdrPeak = std::min(dispPeak, 2000.0);
    const Costs costs = HereCosts(g, src.w, src.h, s.targetH);
    const PortableSettings grain = SettingsOf(in, a, pm::kRouteNvl);
    const pm::Extent shown = FinishedSize(s, src, g.caps); const auto hdrMs = HdrMs(s, src, disp, g.caps, costs); s.grain = gpu::GrainBeside(WishOf(grain, src.fps), { src.w, src.h }, { int(shown.w), int(shown.h), pm::grain::ShownAs::Of(hdrMs) });
    const nvl::Plan plan = Decide(s, src, disp, g.caps, costs);
    Log(std::format("nvidia: {}x{} {}-bit, {}/{} fps, {} frames; {}; display {:.3f} Hz{}, HDR {}; settings from {}{}", src.w, src.h, bits, vi->fpsNum, vi->fpsDen, vi->numFrames,
        src.hdr ? "HDR (PQ/HLG)" : "SDR", disp.refreshHz, disp.refreshHz > 1 ? " (mpv's display_fps)" : " (unknown: planned as 60 Hz)", disp.hdr ? "on" : disp.hdrRead ? "off" : "not known",
        ResolveSettingsIni(pm_env_str("XDG_CONFIG_HOME"), pm_env_str("HOME")), overrides.empty() ? std::string() : ", overridden:" + overrides));
    Log("nvidia: Auto: " + plan.why);
    if (plan.k <= 1 && !plan.vsr && !plan.hdr) return PassOn(grain, "nvidia", in, out, core, a, node);

    EngineConfig cfg;
    cfg.srcW = src.w; cfg.srcH = src.h; cfg.bits = bits; cfg.srcHdr = src.hdr; cfg.plan = plan; cfg.hdrPeak = float(s.hdrPeak); cfg.targetH = s.targetH;
    cfg.ampere = plan.k >= 2 && !plan.nvof && g.arch.vfg == pm::gpu::kVfgPort;
    Warm& w = W();
    std::unique_lock<std::mutex> lk(w.lock);
    std::string err;
    if (!w.engine || !(w.engine->Config() == cfg)) {
        w.owner = 0;
        w.engine.reset();   // one engine at a time (GPU memory)
        auto e = std::make_shared<Engine>();
        if (!e->Open(g, cfg, err)) {
            // a frame-generation failure falls back to upscaling only, as pushcore's fallback chain does
            if (cfg.plan.k >= 2) {
                Log(std::string("nvidia: ") + (cfg.plan.nvof ? "the optical-flow tier" : "VFG") + " could not start (" + err + "): upscaling only");
                cfg.plan.k = 1; cfg.plan.nvof = false; cfg.ampere = false;
                e = std::make_shared<Engine>();
                if (!(cfg.plan.vsr || cfg.plan.hdr) || !e->Open(g, cfg, err)) { lk.unlock(); a->freeNode(node); return fail(err); }
            } else { lk.unlock(); a->freeNode(node); return fail(err); }
        }
        w.engine = e;
        Log("nvidia: engine open: " + w.engine->Describe());
    } else {
        if (!w.engine->Drain(err)) { lk.unlock(); a->freeNode(node); return fail(err); }
        Log("nvidia: engine reused (warm): " + w.engine->Describe());
    }
    Log("nvidia: " + w.engine->HudLogLine());
    auto* d = new NInst();
    d->node = node = GuardUnknownLength(node, core, a);   // mpv's unknown-length source (eof_guard.h); the pass-throughs above are not wrapped
    d->inVi = *vi;
    d->engine = w.engine;
    d->token = ++w.next;
    w.owner = d->token;
    d->k = std::max(1, w.engine->Config().plan.k);
    d->pace.Begin(in, a, *vi, "nvidia");
    if (d->pace.on) d->pace.Within(d->k, src.fps, s.smoother == PM_SMOOTHER_AUTO);
    d->k = d->pace.Play(d->k, s.preset, src.fps, disp.refreshHz, false, s.smoother == PM_SMOOTHER_AUTO, "nvidia");
    d->colour = fmt;
    d->outHdr = w.engine->OutHdr();
    d->srcHdr = src.hdr; d->hdrPeak = float(s.hdrPeak); d->srcTransfer = transfer;
    d->outBits = w.engine->OutTenBit() ? 10 : 8;
    d->vi = *vi;
    if (!a->queryVideoFormat(&d->vi.format, cfYUV, stInteger, d->outBits, 1, 1, core)) { w.owner = 0; lk.unlock(); a->freeNode(node); delete d; return fail("queryVideoFormat failed"); }
    const nvl::Plan& ep = w.engine->Config().plan;
    d->vi.width = ep.vsr ? ep.outW : vi->width;
    d->vi.height = ep.vsr ? ep.outH : vi->height;
    const Rational outFps = SetRate(d->vi, *vi, d->k, d->pace.Most(d->k));
    d->pipe.Init(d->k, vi->numFrames, SrcDur100ns(vi->fpsNum, vi->fpsDen));
    d->pipe.Reset();
    d->be.engine = w.engine.get();
    d->be.grid = &d->pipe.GridOf(); d->be.most = d->k;
    d->pace.Start(d);
    d->be.guard.Configure(vi->width, vi->height);
    Bind(d);
    OpenCleaned(d, grain, *vi, "nvidia", a, pm::grain::ShownAs::Of(hdrMs));
    lk.unlock();
    Log(std::format("nvidia: output YUV 4:2:0 {}-bit {} {}x{} at {}/{} fps (x{})", d->outBits, d->outHdr ? "PQ BT.2020" : "BT.709", d->vi.width, d->vi.height, outFps.num, outFps.den, d->k));
    Publish(d, "nvidia", out, NGetFrame, NFree, core, a);
}

} // namespace pmvs
