// pushmpc_vs.dll: the VapourSynth (API 4) plugin pushmpc.Enhance. PushMPC's engine (pushcore: RTX VSR, NVIDIA VFG and
// the other frame generation methods, the scene-cut guard, the colour chain) for mpv's vf=vapoursynth and every player
// built on it (SMPlayer, MPC-QT with setup). Its own D3D11 device, one warm core per process (corehost.h), the
// scheduling in schedule.h, Auto from the filter's rules (autopick.h).
//
//   core.pushmpc.Enhance(clip clip[, data enable, auto_preset, smoother, sharper, cleanup, sdr_to_hdr, deband, fg_quality, fg_method,
//       vrr, upscaler, target, vsr_style, cleanup_strength, on_battery, chroma, adapter, core_dir, runtime_dir;
//       neural_rendering = off | auto | custom (Neural Rendering's own drop-down; on = custom) or a preset word,
//       neural_rendering_preset = subtle | balanced | transformative | maximum (Auto's preset alone), neural_rendering_strength =
//       cleanup_strength, neural_rendering_tone / neural_rendering_structure 0..1 (Custom's exact values); the legacy cleanup:
//       off | on (= custom), a legacy auto is off; auto_preset: visuals (the default) | smoothness (performance = smoothness, balanced = visuals);
//       float display_fps; int display_hdr, matrix, transfer, primaries, range, wait_ms])
//
// The clip must be YUV 4:2:0 integer, 8 or 9..16 bits (pushmpc.vpy converts anything else). The output is RGB24 / RGB30
// (4:4:4) or YUV420P8 / YUV420P10 (Auto at a high readback bandwidth, or chroma="420"), 10-bit whenever the source is
// deeper than 8 bits or the output is HDR, at k x the source rate, with _DurationNum/_DurationDen = source duration / k.
//
// mpv hands out no frame while the script loads, so the core opens with the colour of the previous instance of this
// stream (a seek reload), the arguments, or a guess; the first real frame confirms it or reopens the core (same
// settings, so the declared size and rate stay).
//
// R3: backends (backend.h). backend=auto|nvidia|portable (argument, else the Backend setting, else auto). nvidia is the
// R1 code below, unchanged (Windows only; everything Windows-specific is inside #ifdef _WIN32); portable is
// portable_vs.cpp (every OS). rife is a script preset in pushmpc.vpy; pushmpc.SelectBackend tells the script which
// backend Auto picks, with core.rife detected.
#include "../../../base/env.h"   // the one environment reader
#ifdef _WIN32
#include <windows.h>
#endif
#include <algorithm>
#include <cstring>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "VapourSynth4.h"
#include "backend.h"
#include "platform.h"
#include "../../../platform/store/settings_watch.h"
#ifdef _WIN32
#include "autopick.h"
#include "../../../platform/display/hdr_host.h"   // the light of the player's screen
#include "corehost.h"
#include "vs_content.h"
static_assert(pmvs::kPortableMaxK == int(PUSHCORE_MAX_MULTIPLIER), "the portable ceiling follows PUSHCORE_MAX_MULTIPLIER (backend.h)");
#endif
#include "schedule.h"
#include "vslog.h"
#include "eof_guard.h"   // mpv's unknown-length source: its end becomes a known one
#include "vs_interlace.h"   // interlaced input: measured in the picture, the clip passes through
#include "mp_params.h"   // mpv's frame-0 colour from the init dummy's _MP_IMAGE (pushmpc.MpvColour)
#include "mp_out.h"      // the output's colour in _MP_IMAGE (F1: mpv reads nothing else)
#include "vs_pace.h"      // what every host shares
#include "vs_late.h"      // a film that falls behind on the core
#include "../../../platform/os/stay_loaded.h"
#include "vs_options.h"   // the settings options (named + every wire row): the registration below, every platform
#include <cstdio>
#include <cstdlib>
#ifndef _WIN32
#include <unistd.h>
#endif

using namespace pmvs;

namespace pmvs { void PortableCreate(const VSMap* in, VSMap* out, VSCore* core, const VSAPI* a, VSNode* node, const std::string& why); }
#ifdef PUSHMPC_APPLE
namespace pmvs { void AppleCreate(const VSMap* in, VSMap* out, VSCore* core, const VSAPI* a, VSNode* node, const std::string& why); bool AppleAvailable(std::string& why); }
#endif
#ifdef PMVS_NVIDIA_VFX
namespace pmvs {
void NvLinuxProbe(const VSMap* in, const VSAPI* a, BackendProbe& p);
void NvLinuxCreate(const VSMap* in, VSMap* out, VSCore* core, const VSAPI* a, VSNode* node, const std::string& why);
int NvLinuxNvofMultiplier(const VSMap* in, const VSAPI* a, int width, int height, double fps);
}
#endif
#if PMVS_HAVE_PMML
namespace pmvs {
// false: vfgOnly and VFG-EMA cannot run this clip; nothing was set and the node is still the caller's (ml_vs.cpp)
bool MlCreate(const VSMap* in, VSMap* out, VSCore* core, const VSAPI* a, VSNode* node, const std::string& why, bool vfgOnly = false);
bool MlRuntimePresent(const std::string& dir);
std::string MlRuntimeDir(const VSMap* in, const VSAPI* a);
int MlMultiplier(const std::string& runtimeDir, const PortableSettings& ps, int w, int h, double fps, double displayHz, const std::function<std::string(const char*)>& get, bool vfgOnly, bool* fits = nullptr);   // ml_vs.cpp
bool MlVfgSwitchedOff();   // VFG-EMA's off switch (ml_vs.cpp)
}
#endif

#ifdef _WIN32
namespace {

// per source frame: durations, SAR and a copy of all its properties (mpv's vf=vapoursynth needs its own _MP_IMAGE
// and the rest back on the output frames)
struct Meta { int64_t durNum = 0, durDen = 0, sarNum = 0, sarDen = 0; std::shared_ptr<VSMap> props; };

struct Enhance {
    VSNode* node = nullptr;
    VSVideoInfo vi{};          // output
    VSVideoInfo inVi{};
    int k = 1;
    uint64_t token = 0;
    int64_t file = -1;         // round 8b: the player's file number (FileArg: Enhance file=, else player_file.h's side file; -1 = not given: as before)
    OutFmt fmt = OutFmt::Rgb24;
    bool tenBitOut = false;
    int outMatrix = 0, outTransfer = 13, outPrimaries = 1, outRange = 0;   // VapourSynth codes (range 0 = full)
    uint32_t waitMs = 10000;
    Pipeline<void*> pipe;
    VsPace pace;               // the file's cadences; the plan for them is this host's own (choice), within the graph that runs
    double planFps = 0;        // the rate the choice was planned at
    int graphK = 1; bool liveK = false;   // the running graph's count, and whether it takes a smaller one for a pair
    std::map<int64_t, Meta> meta;   // per source frame (durations, aspect)
    Meta clipMeta;
    uint64_t produced = 0, lastLogged = 0;
    // what the core was opened for
    pm::Settings settings; pm::Choice choice; pm::Display disp; pm::Source src; pm::Costs costs; pm::Gpu gpu;
    Colour colour; bool colourChecked = false;
    int mpTagLog = 0;          // the output's _MP_IMAGE colour: logged once per instance (mp_out.h)
    bool hdrRewritten = false; MpHdr10 hdr10;   // the core's output HDR10 block when it rewrote it, copied at tag time (SetOutProps also runs for repeats)
    uint64_t srcErrors = 0;    // source frames that failed (arError), logged a few times (vslog.h LogSourceError)
    PushCoreSettings ps{};
    // per getFrame call (under the host lock)
    VSCore* core = nullptr;
    const VSAPI* api = nullptr;
    VSFrameContext* fc = nullptr;
    std::vector<const VSFrame*> held;
    pmvs::VsContent content;   // class + frame rate measured on the frames (vs_content.h)
    // W4h: NR Auto's cut hold on this route (pm::NrMemoStart / NrMemoAsk, the memo's nrCut): an instance started held (src.nrCut
    // 1) counts pushcore's cut guard (frame generation only) and at the first cut asks pushmpc.lua for the re-add that plans NR off
    bool nrAuto = false; int reloadsLeft = -1;
    pm::NrCutHost nrHost; bool nrBased = false;
    // what may change while the file plays (Again)
    std::map<std::wstring, std::wstring> given;   // the filter's own setting arguments: over the stored settings at every read
    SettingsWatch watch;
    bool nrDue = false;        // the cut came: Neural Rendering goes off
    int classChanges = 0;
    bool realtime = false;     // playback, no encode (Enhance playback=1): a film that falls behind gives something up (vs_late.h)
};

std::wstring ArgStr(const VSMap* in, const VSAPI* a, const char* key)
{
    int err = 0;
    const char* v = a->mapGetData(in, key, 0, &err);
    return err || !v ? std::wstring() : Widen(v);
}
int64_t ArgInt(const VSMap* in, const VSAPI* a, const char* key, int64_t def)
{
    int err = 0;
    const int64_t v = a->mapGetInt(in, key, 0, &err);
    return err ? def : v;
}
double ArgFloat(const VSMap* in, const VSAPI* a, const char* key, double def)
{
    int err = 0;
    const double v = a->mapGetFloat(in, key, 0, &err);
    return err ? def : v;
}
int64_t PropInt(const VSMap* m, const VSAPI* a, const char* key, int64_t def, bool* present = nullptr)
{
    int err = 0;
    const int64_t v = a->mapGetInt(m, key, 0, &err);
    if (present) *present = !err;
    return err ? def : v;
}
// The range in _ColorRange codes (0 full, 1 limited). VapourSynth API 4.2+ (R7x+) uses _Range with the opposite codes
// (1 full, 0 limited, VSConstants4.h); it wins when present, _ColorRange is the fallback for older sources.
int64_t PropRange(const VSMap* m, const VSAPI* a, bool* present)
{
    bool hasNew = false;
    const int64_t r = PropInt(m, a, "_Range", 0, &hasNew);
    if (hasNew) { if (present) *present = true; return r == 1 ? 0 : 1; }
    return PropInt(m, a, "_ColorRange", 1, present);
}
bool DirExists(const std::wstring& d) { const DWORD a = GetFileAttributesW(d.c_str()); return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY); }
std::wstring Trim(std::wstring s) { while (!s.empty() && (s.back() == L'\\' || s.back() == L'/')) s.pop_back(); return s; }

// the core's output HDR10 block (CoreHost::Poll keeps OutInfo current by its generation) when it rewrote it, else none
// (the source's stays): never a mix. ABI units: primaries 1/50000, min luminance 1/10000 cd/m2, the rest cd/m2
void TakeHdr10(Enhance* d, const PushCoreOutputInfo& oi)
{
    constexpr double kPrimUnit = 50000.0, kMinLumaUnit = 10000.0;   // DXGI_HDR_METADATA_HDR10's units (pushcore_abi.h)
    d->hdrRewritten = oi.hdrOutput && oi.hdrMetaRewritten;
    if (!d->hdrRewritten) return;
    const auto& m = oi.hdr10Metadata;
    const uint16_t* xy[4] = { m.redPrimary, m.greenPrimary, m.bluePrimary, m.whitePoint };
    for (int i = 0; i < 8; ++i) d->hdr10.prim[i] = float(xy[i / 2][i % 2] / kPrimUnit);
    d->hdr10.minLuma = float(m.minMasteringLuminance / kMinLumaUnit); d->hdr10.maxLuma = float(m.maxMasteringLuminance);
    d->hdr10.cll = float(m.maxContentLightLevel); d->hdr10.fall = float(m.maxFrameAverageLightLevel);
}

void SetOutProps(Enhance* d, const VSAPI* a, VSFrame* f, int64_t n, int kind)
{
    VSMap* p = a->getFramePropertiesRW(f);
    const int64_t s = d->pipe.GridOf().Map(n).src;
    auto it = d->meta.find(s);
    const Meta m = it != d->meta.end() && it->second.durNum > 0 ? it->second : d->clipMeta;
    if (it != d->meta.end() && it->second.props) a->copyMap(it->second.props.get(), p);   // the source frame's properties first
    // mpv reads the output's colour only from _MP_IMAGE (the source's, just copied), so the blob says what comes out
    // (mp_out.h): always the matrix (4:2:0: the egress's; RGB: the one pushmpc.vpy converts with) and limited range;
    // the transfer and primaries when the core changes them: SDR out of an HDR source (the tone map: BT.709 coded for a
    // 2.2 display, gamma 2.2: PushFPS's HdrToSdr.hlsli ToneFor22Display in the engine patch named in scripts/engine-pin.json hands its
    // sRGB stage light^(1/2.2), so the stored codes are a pure 2.2 power, not the piecewise sRGB the ABI text names) or
    // HDR10 out of a source that is not PQ (RTX Video HDR, HLG: PQ BT.2020). 4:2:0: centre-sited chroma (the 2x2 average,
    // as _ChromaLocation below). (only the blob changes for gamma 2.2: the props keep _Transfer 13)
    // Before the _ColorRange below: the blob is validated against the source's props.
    {
        const bool outHdr = d->outTransfer == 16, srcHdr = IsHdrTransfer(d->colour.transfer);
        const bool newTransfer = (srcHdr && !outHdr) || (outHdr && d->colour.transfer != 16);
        const int mx = OutIs420(d->fmt) ? d->outMatrix : VpyRgbMatrix(d->vi.width, d->vi.height, d->vi.format.bitsPerSample);
        const int tr = newTransfer ? (outHdr ? 16 : 4) : -1, pr = newTransfer ? (outHdr ? 9 : 1) : -1;
        std::string why; bool absent = false;
        const bool ok = TagMpOutput(a, p, tr, pr, mx, 1, d->hdrRewritten ? &d->hdr10 : nullptr, &why, &absent, OutIs420(d->fmt) ? 1 : -1);
        if (!absent && d->mpTagLog++ == 0)
            Log(ok ? std::format("output colour for mpv: matrix {}, limited range{}", mx, newTransfer ? std::format(", transfer {} primaries {} (the source's transfer is {})", tr, pr, d->colour.transfer) : std::string(", the source's transfer"))
                   : "output colour for mpv not set (" + why + "): mpv keeps the source's colour for this output");
    }
    const Rational dur = OutputDuration(m.durNum, m.durDen, d->pipe.GridOf().K(s));
    if (dur.num > 0) { a->mapSetInt(p, "_DurationNum", dur.num, maReplace); a->mapSetInt(p, "_DurationDen", dur.den, maReplace); }
    if (it != d->meta.end() && it->second.sarNum > 0 && it->second.sarDen > 0) { a->mapSetInt(p, "_SARNum", it->second.sarNum, maReplace); a->mapSetInt(p, "_SARDen", it->second.sarDen, maReplace); }
    a->mapSetInt(p, "_Matrix", d->outMatrix, maReplace);
    a->mapSetInt(p, "_Transfer", d->outTransfer, maReplace);
    a->mapSetInt(p, "_Primaries", d->outPrimaries, maReplace);
    a->mapSetInt(p, "_ColorRange", d->outRange, maReplace);          // older VapourSynth (0 full)
    a->mapSetInt(p, "_Range", d->outRange == 0 ? 1 : 0, maReplace);   // API 4.2+ (1 full)
    if (OutIs420(d->fmt)) a->mapSetInt(p, "_ChromaLocation", 1, maReplace);   // the 2x2 average: centre
    else a->mapDeleteKey(p, "_ChromaLocation");
    a->mapSetInt(p, "PushMPCFrameKind", kind, maReplace);                       // 0 real, 1 generated, 2 repeated
    a->mapSetInt(p, "PushMPCSource", s, maReplace);
}

void BindHost(Enhance* d, CoreHost& h)
{
    h.grid = d->pace.on ? &d->pipe.GridOf() : nullptr; h.keeps = true;
    h.source = [d](int64_t s, PlaneView& v) -> bool {
        const VSFrame* f = d->api->getFrameFilter(int(s), d->node, d->fc);
        if (!f) return false;
        d->held.push_back(f);
        d->content.Push(d->api, f, s);
        const VSMap* p = d->api->getFramePropertiesRO(f);
        Meta m;
        { const Rational own = DistanceOf(f, d->api); m.durNum = own.num; m.durDen = own.den; }
        m.sarNum = PropInt(p, d->api, "_SARNum", 0); m.sarDen = PropInt(p, d->api, "_SARDen", 0);
        { const VSAPI* api = d->api; VSMap* cp = api->createMap(); api->copyMap(p, cp); m.props = std::shared_ptr<VSMap>(cp, [api](VSMap* x) { api->freeMap(x); }); }
        d->meta[s] = m;
        while (d->meta.size() > 64) d->meta.erase(d->meta.begin());
        const VSVideoFormat* vf = d->api->getVideoFrameFormat(f);
        for (int i = 0; i < 3; ++i) { v.data[i] = d->api->getReadPtr(f, i); v.stride[i] = d->api->getStride(f, i); }
        v.width = uint32_t(d->api->getFrameWidth(f, 0)); v.height = uint32_t(d->api->getFrameHeight(f, 0)); v.bits = vf->bitsPerSample;
        return true;
    };
    h.alloc = [d](uint32_t w, uint32_t hh, OutImage& img) -> bool {
        if (int(w) != d->vi.width || int(hh) != d->vi.height) return false;
        VSFrame* f = d->api->newVideoFrame(&d->vi.format, d->vi.width, d->vi.height, nullptr, d->core);
        if (!f) return false;
        for (int i = 0; i < 3; ++i) { img.data[i] = d->api->getWritePtr(f, i); img.stride[i] = d->api->getStride(f, i); }
        img.handle = f;
        return true;
    };
    h.release = [d](void* f) { d->api->freeFrame(static_cast<const VSFrame*>(f)); };
    h.tag = [d, &h](int64_t pts, bool generated, void* f) {
        TakeHdr10(d, h.OutInfo());
        SetOutProps(d, d->api, static_cast<VSFrame*>(f), d->pipe.GridOf().Index(pts), generated ? 1 : 0);
    };
}

// the output frames' colour from what the core produces
void SetOutColour(Enhance* d, const PushCoreOutputInfo& oi)
{
    const bool hdr = oi.hdrOutput != 0, yuv = OutIs420(d->fmt);
    d->outTransfer = hdr ? 16 : 13; d->outPrimaries = hdr ? 9 : 1;
    d->outMatrix = yuv ? (hdr ? 9 : 1) : 0;
    d->outRange = yuv ? 1 : 0;
}

// what the core is asked for that choice; a graph that cannot change its count live gets one fixed count, the plan's
PushCoreSettings AskFor(const Enhance* d, CoreHost& h, pm::Choice& c)
{
    pm::display::OutputLuminance light;
    pm::hdr::ScreenLight(MpvWindow(), pm::hdr::ScreenHost::Open(Log, true).get(), light);
    pm::PlanSettings ps = ToCore(d->settings, c, d->disp, d->src.w, d->src.h, d->src.hdr, d->disp.hdr, pm::kRoutePcVs, light);
    if (PushCoreStats st; ps.plan) pm::LivePlanOf(ps, c, h.Stats(st) ? int(st.liveMultiplierMax) : 0);
    return ps;
}

// what the running graph can do for a pair
void TakeGraph(Enhance* d, CoreHost& h)
{
    const PushCoreOutputInfo& oi = h.OutInfo(); PushCoreStats st;
    d->graphK = int(std::clamp<uint32_t>(oi.multiplier ? oi.multiplier : d->ps.multiplier, 1, PUSHCORE_MAX_MULTIPLIER));
    d->liveK = h.Stats(st) && st.liveMultiplierMax > 0;
}
// the count of the pair ending at a picture (vs_pace.h): the plan's for its cadence, no more than the graph makes
int PairCount(Enhance* d, long long pts, bool first)
{
    pm::SourcePace& s = d->pace.plan.source;
    s.Feed(pts, first, d->src.fps);
    if (!d->liveK) return d->graphK;
    const int k = s.Next(pm::PlanOf(d->choice), uint32_t(d->graphK));
    return k ? k : d->settings.smoother == pm::kAuto ? std::max(s.Held(d->planFps, d->graphK, d->graphK), std::min(2, d->graphK)) : d->graphK;
}

// open (or reuse) the core for the colour in d->colour; checks that the size and rate stay what was declared
bool OpenFor(Enhance* d, CoreHost& h, bool declared, std::string& err)
{
    d->src.hdr = IsHdrTransfer(d->colour.transfer);
    d->ps = AskFor(d, h, d->choice);
    PushCoreStreamInfo si = {};
    si.structSize = sizeof(si);
    si.width = d->src.w; si.height = d->src.h;
    si.format = d->src.tenBit ? PUSHCORE_INPUT_P010 : PUSHCORE_INPUT_NV12;
    si.fpsNum = int32_t(d->inVi.fpsNum); si.fpsDen = int32_t(d->inVi.fpsDen);
    si.range = d->colour.range; si.matrix = d->colour.matrix; si.primaries = d->colour.primaries; si.transfer = d->colour.transfer;
    si.displayHdr = d->disp.hdr ? 1u : 0u;
    CoreKey key;
    key.width = si.width; key.height = si.height; key.format = si.format; key.fpsNum = si.fpsNum; key.fpsDen = si.fpsDen;
    key.range = si.range; key.matrix = si.matrix; key.primaries = si.primaries; key.transfer = si.transfer; key.displayHdr = si.displayHdr;
    key.adapterLuid = h.DeviceLuid();
    Reuse how = Reuse::Open; double ms = 0;
    h.SetFile(d->file);   // round 8b: a new file starts the route's gate from zero; mpv's reload after a seek keeps it
    d->token = h.Acquire(key, si, d->ps, how, ms, err);
    if (!d->token) return false;
    h.Film(d->costs, d->gpu, d->file >= 0 ? std::to_string(d->file) : std::format("{}x{} {}/{}", si.width, si.height, si.fpsNum, si.fpsDen));   // no file number: the same stream again
    const PushCoreOutputInfo& oi = h.OutInfo();
    const int was = d->graphK;
    TakeGraph(d, h);
    Log(std::format("core for matrix {} transfer {} primaries {} range {}: {} in {:.0f} ms on {}; {}", si.matrix, si.transfer, si.primaries, si.range, ReuseName(how), ms, h.DeviceName(), oi.description + h.LostStatus()));
    if (declared && (d->graphK != was || int(oi.width) != d->vi.width || int(oi.height) != d->vi.height)) {
        err = std::format("the reopened core gives x{} {}x{}, the clip was declared x{} {}x{}", d->graphK, oi.width, oi.height, was, d->vi.width, d->vi.height);
        return false;
    }
    d->k = d->pace.on ? int(d->pace.plan.source.Nominal(d->src.fps, pm::PlanOf(d->choice), uint32_t(d->graphK))) : d->graphK;
    return true;
}

// the core again for what d holds now, at the declared rate and size; the frames inside are dropped, as at a seek
bool Reopen(Enhance* d, CoreHost& h, std::string& err)
{
    d->pipe.ClearWith([a = d->api](void* fr) { a->freeFrame(static_cast<const VSFrame*>(fr)); });
    if (!OpenFor(d, h, true, err)) return false;
    d->pipe.Reset();
    SetOutColour(d, h.OutInfo());
    std::string e2;
    if (!h.ConfigureEgress(d->fmt, h.OutInfo().hdrOutput != 0, e2)) { err = "4:2:0 conversion after the reopen: " + e2; return false; }
    return true;
}

// the first real frame: confirm the colour the core was opened with, or reopen it
bool CheckColour(Enhance* d, CoreHost& h, int64_t s, std::string& err)
{
    d->colourChecked = true;
    const VSFrame* f = d->api->getFrameFilter(int(s), d->node, d->fc);
    if (!f) return true;
    const VSMap* p = d->api->getFramePropertiesRO(f);
    bool hm, ht, hp, hr;
    int64_t m = PropInt(p, d->api, "_Matrix", 2, &hm);
    const int64_t t = PropInt(p, d->api, "_Transfer", 2, &ht), pr = PropInt(p, d->api, "_Primaries", 2, &hp), r = PropRange(p, d->api, &hr);
    if (!hm) m = PropInt(p, d->api, "_ColorSpace", 2, &hm);   // mpv's vf_vapoursynth: _ColorSpace (AVColorSpace = H.273), no _Matrix
    d->api->freeFrame(f);
    const Colour c = ColourFromProps(d->colour, m, hm, t, ht, pr, hp, r, hr);
    h.RememberColour(d->src.w, d->src.h, d->inVi.format.bitsPerSample, d->inVi.fpsNum, d->inVi.fpsDen, c);
    if (c == d->colour) { Log("first frame: the colour matches what the core was opened with"); return true; }
    Log(std::format("first frame: matrix {} transfer {} primaries {} range {} (opened with {} {} {} {}): reopening the core", c.matrix, c.transfer, c.primaries, c.range,
        d->colour.matrix, d->colour.transfer, d->colour.primaries, d->colour.range));
    d->colour = c;
    return Reopen(d, h, err);
}

// the stored settings with the filter's own arguments over them
pm::Settings Stored(const Enhance* d, std::string* overrides = nullptr)
{
    pm::Settings s = pm::LoadSettings();
    const std::wstring over = ApplyOptions(s, [&](const std::wstring& k) { const auto it = d->given.find(k); return it == d->given.end() ? std::wstring() : it->second; });   // the hosts' one option list (Enable: EnhanceCreate's gate)
    if (overrides) *overrides = Narrow(over);
    return s;
}

// Auto for what d holds now, under these settings and beside what runs
pm::Choice PlanFor(const Enhance* d, const pm::Settings& s, const pm::Running& run, const pm::Source& src)
{
    pm::Choice c = pm::Decide(pm::ForRoute(s, pm::kRoutePcVs), src, d->disp, d->costs, d->gpu, run);   // pushcore tone-maps for an SDR display (displayHdr 0)
    // this route reads every output frame back to the CPU: Auto stops at the readback the route sustains (schedule.h)
    if (d->settings.smoother == pm::kAuto && c.multiplier > 1) {
        const bool ten = src.tenBit || src.hdr;
        const int maxK = ReadbackMaxK(uint32_t(c.outW ? c.outW : src.w), uint32_t(c.outH ? c.outH : src.h), ten, src.fps);
        if (c.multiplier > maxK) {
            Log(std::format("Auto: x{} lowered to x{}: the CPU readback of this route sustains {:.1f} GB/s ({}x{} {}-bit 4:2:0; PushMPC's own mpv and players with PushMPC's libmpv keep the picture on the GPU)",
                c.multiplier, maxK, kReadbackLimitGBs, c.outW, c.outH, ten ? 10 : 8));
            pm::ChoiceMultOf(c, uint32_t(maxK), 0);
        }
    }
    return c;
}
pm::Choice Plan(const Enhance* d, const pm::Settings& s, const pm::Running& run) { return d->pace.plan.source.Decide(d->src, [&](const pm::Source& x) { return PlanFor(d, s, run, x); }); }
// ... under what a late film gave up (most, code: vs_late.h). since: what happened, for the count (step/count.h); beside: next to what runs, else as if nothing ran
pm::Choice Under(const Enhance* d, const pm::step::Since& since, int most, int code, bool beside = true)
{
    pm::Settings s = d->settings; s.autoCap = most;
    pm::Running run = beside ? pm::step::State{ true, d->ps.fgBackend, d->ps, false, false, 0, 0 }.running() : pm::Running{}; run.ladderUpCap = code;
    return pm::step::PlanCount(since, d->choice, s, run, [d](const pm::Settings& x, const pm::Running& r) { return Plan(d, x, r); });
}
VsLate& Late() { static VsLate l; return l; }   // the film that plays on the process's one core, under its lock
// held-frame re-timing (ToCore: Animation Auto / On): pushcore gives a source frame's outputs only once the frames after it are in (its queue), so the
// Pipeline submits that far ahead; grain removal merges with the next frame. While a file plays it only grows: the old graph does not mind
void LookAhead(Enhance* d, const PushCoreSettings& ps) { d->pipe.SetLookahead(std::max(d->pipe.Lookahead(), (ps.heldFrames ? kPushcoreLookahead : 0) + (ps.grainRemoval ? 1 : 0))); }

// an output is on its way: does the film keep up, and what gives way (step/film.h). What it is, is made by Again below. A clip whose rate was declared to the player takes no other
// count while it plays: picture steps give way there, and the next filter (mpv: at a seek) opens with the lower count
void LateLook(Enhance* d, CoreHost& h, int64_t n, const pm_pacing& pace)
{
    if (!d->realtime || h.Changing()) return;
    VsLate& late = Late(); const double now = double(pace.handoff) / 1e7;
    if (!late.Handed(d->pipe.GridOf(), n, pace, 1000.0 / d->src.fps)) return;
    bool done = false;
    const auto gives = pm::step::GiveWay(late.film, now, d->choice, d->settings.smoother == pm::kAuto && !late.owed, [&](int most, int code, bool beside) {
        if (!std::exchange(done, true)) h.CatchUp(d->token), h.Costs(d->token, d->costs);   // the film is late: only then is a plan asked for
        return Under(d, { .open = !beside }, most, code, beside);
    });
    using Gives = pm::step::LateFilm::Gives;
    if (const char* why = late.film.Kept()) Log(std::string("the film is late, ") + why);
    if (gives == Gives::Pictures) { late.owed = !d->pace.on; Log(std::format("{}: at most {} pictures a frame {}", late.film.Counts(), late.film.Cap(), late.owed ? "from the next seek on: the clip's rate was declared to the player" : "from here")); }
    if (gives == Gives::Step) Log(std::format("{}: {} gives way", late.film.Counts(), late.film.Step()));
    else if (const std::string_view back = late.film.StepBack(now); !back.empty()) Log(std::format("{} comes back: there is room for it, or the film was at a break", back));
}

// Auto again while the file plays, for what changed: a lost upscaler, what a late film gave up, a setting of the user's, the class measured in the picture, the scene cut Neural
// Rendering waited for. The clip's size and rate were declared to mpv: a plan that keeps them takes over beside the running graph and nothing stops;
// another count does too where each picture brings its own (vs_pace.h); for anything else the user's own change asks mpv's script to add the filter again now
// (change_over.h WayOf), as a class or a cut does; what else Auto changes by itself is the next seek's or file's
void Again(Enhance* d, CoreHost& h)
{
    h.Live().box.Look(d->watch.Last());   // as the last look found them: the status text's rows change nothing else
    if (h.Changing()) return;
    const bool lost = h.EachSecond(d->gpu, d->src, d->disp, d->choice, d->settings.preset), user = d->watch.Look([&] { return Stored(d); }), cut = std::exchange(d->nrDue, false);
    const bool cls = d->content.ClassMoved() && d->classChanges < pm::kVsReloadsPerFile;   // as often as the script would add it again
    const bool rate = d->pace.on && d->pace.plan.source.Moved();   // a second cadence, or one the container does not name
    VsLate& late = Late();
    if (user && d->realtime) late.Anew(d->watch.Last().preset, d->disp.refreshHz, d->src.fps, d->disp.vrr);
    const int most = d->realtime && !late.owed ? late.film.Cap() : late.most, code = d->realtime ? late.film.Code() : 0;
    const bool gave = most != late.most || code != late.code, broke = late.most && !most;   // the limit goes where the film breaks
    if (!lost && !user && !cls && !cut && !rate && !gave) return;
    late.most = most; late.code = code;
    const pm::Settings settings = d->settings; const pm::Source src = d->src;
    if (user) { d->settings = d->watch.Last(); d->nrAuto = d->settings.cleanUp == pm::kNrAuto && d->gpu.has(pm::kCapNr); d->src.nrCut = 0; d->nrHost = {}; d->nrBased = false; d->content.ClearNr(); }
    if (cls) {
        d->src.contentClass = d->content.Class(); d->src.contentCg = d->content.Cg(); d->src.contentConf = 0.9f;
        if (d->src.nrCut != 2) d->src.nrCut = d->nrHost.Step(d->nrAuto, d->settings.nrPreset, d->src.contentClass, d->src.contentCg, d->ps.nr != 0);
    }
    h.Costs(d->token, d->costs);
    pm::Choice c = Under(d, { .broke = broke, .user = user, .cadence = rate, .drawn = cls }, most, code);   // mpv makes a new instance at a seek: that one plans anew
    if (rate) d->pace.plan.source.Take();
    if (rate && !lost && !user && !cls && !cut && !gave && !pm::PlanOf(c) && !pm::PlanOf(d->choice) && !d->pace.plan.source.OffTag()) return;   // no one rate for the cadences: what runs stays
    const bool fits = d->settings.enable && d->settings.vrr == settings.vrr && (d->pace.on || c.multiplier == d->choice.multiplier) && c.outW == d->choice.outW && c.outH == d->choice.outH;
    const auto back = [d, settings, src, cls, cut, user](const std::string& why) {
        const bool again = pm::WayOf({ .user = user, .shape = false }) == pm::Way::Reopen;
        Log("Auto again while the file plays: not made (" + why + ")" + (again ? ": the filter is added again now" : ""));
        if (again) AskReopen();
        d->settings = settings; d->src = src; d->nrAuto = settings.cleanUp == pm::kNrAuto && d->gpu.has(pm::kCapNr);
        if (cut) d->content.ReleaseNr(true);
        if (cls) d->content.AskReload();
    };
    if (!fits && (user || !lost)) return back("the clip's size or rate would change, and both were declared to the player");
    if (!fits) {   // only the upscaler's part of the new plan
        const pm::Choice next = std::exchange(c, d->choice);
        c.srMethod = next.srMethod; c.animeModel = next.animeModel; c.srFamily = next.srFamily; c.srLevel = next.srLevel;
        pm::ChooseSharpness(d->settings, c);
    }
    const PushCoreSettings ps = AskFor(d, h, c);
    LookAhead(d, ps);
    d->classChanges += cls;
    Log(std::format("Auto again while the file plays:{}{}{}{}{}{} x{} {}, {}, Neural Rendering {}", gave ? " a late film;" : "", rate ? " the source's own rate;" : "", lost ? " the upscaler stopped;" : "", user ? " a setting changed;" : "", cls ? " the class was measured;" : "", cut ? " a scene cut;" : "",
        c.multiplier, Narrow(pm::FgMethodLabel(c.fgMethod, d->gpu)), Narrow(c.sharperNote), c.nr ? "on" : "off"));
    h.ChangeTo(ps, { .size = true, .count = !d->pace.on }, user, [d, &h, c, ps, cls, back](const std::string& why, bool) {
        if (!why.empty()) return back(why);
        d->choice = c; d->ps = ps; d->planFps = d->pace.plan.source.RateOf(d->src.fps);
        TakeGraph(d, h);
        if (cls) d->content.PlanMade(d->src.contentClass, d->src.contentCg);
    });
}

const VSFrame* VS_CC EnhanceGetFrame(int n, int reason, void* inst, void** frameData, VSFrameContext* fc, VSCore* core, const VSAPI* a)
{
    auto* d = static_cast<Enhance*>(inst);
    CoreHost& h = CoreHost::Get();
    if (reason == arInitial) {
        int64_t from, to;
        int64_t ends = 0;
        { std::lock_guard<std::mutex> lk(h.Lock()); d->pipe.Requests(n, from, to); ends = d->pipe.End(); }
        // past the end found while playing (eof_guard.h): nothing to request, so the output fails here; a getFrame that
        // returns nothing without an error and without requests is fatal to VapourSynth (vsplugin-gpu 46008569437)
        if (n >= ends || from > to) { a->setFilterError(PastEnd(n).c_str(), fc); return nullptr; }
        frameData[0] = PackRange(from, to);
        for (int64_t i = from; i <= to; ++i) a->requestFrameFilter(int(i), d->node, fc);
        return nullptr;
    }
    if (reason == arError) {
        std::lock_guard<std::mutex> lk(h.Lock());
        { int64_t rf, rt; UnpackRange(frameData[0], rf, rt); LogSourceError("nvidia", n, rf, d->srcErrors); }
        return nullptr;
    }
    if (reason != arAllFramesReady) return nullptr;
    std::lock_guard<std::mutex> lk(h.Lock());
    if (!h.Owns(d->token)) { a->setFilterError("pushmpc.Enhance: a newer script instance took over PushMPC's core (only one Enhance per process)", fc); return nullptr; }
    int64_t requestedFrom, requestedTo;
    if (!d->pace.Ready(d, n, frameData, fc, a, requestedFrom, requestedTo)) return nullptr;
    d->core = core; d->api = a; d->fc = fc;
    // the end of an unknown-length stream (mpv), found while playing (eof_guard.h): from here a clip of that many frames,
    // so the Pipeline clamps to its last frame (the flagged end frame is never submitted to pushcore) and the last
    // frame's K - 1 generated slots repeat it, as for a known length: K x N outputs. With held-frame re-timing pushcore
    // holds the last frames back for its look-ahead: no backend End is needed either, its poll lets them go after 250 ms
    // without a new source frame (the Pipeline waits up to wait_ms for them)
    if (const int64_t end = ScanEnd(a, d->node, fc, requestedFrom, requestedTo); end >= 0 && end < d->pipe.SrcFrames()) {
        d->pipe.SetEnd(end);
        Log(std::format("the stream ends after source frame {} ({} outputs)", end - 1, d->pipe.End()));
    }
    if (n >= d->pipe.End()) {   // past it: fails, as the source's request did (mpv ends there)
        d->fc = nullptr;
        a->setFilterError(PastEnd(n).c_str(), fc);
        return nullptr;
    }
    BindHost(d, h);
    std::string err;
    if (!d->colourChecked && !CheckColour(d, h, requestedFrom, err)) {
        Log("frame " + std::to_string(n) + ": " + err);
        a->setFilterError(("pushmpc.Enhance: " + err).c_str(), fc);
        d->fc = nullptr;
        return nullptr;
    }
    Again(d, h);
    auto r = d->pipe.Produce(n, requestedFrom, h, d->waitMs, requestedTo);
    for (const VSFrame* f : d->held) a->freeFrame(f);
    d->held.clear();
    d->fc = nullptr;
    if (!r.ok) {
        Log(std::format("frame {}: {}", n, r.err));
        a->setFilterError(("pushmpc.Enhance: " + r.err).c_str(), fc);
        return nullptr;
    }
    const VSFrame* out = nullptr;
    if (!r.repeated) out = a->addFrameRef(static_cast<const VSFrame*>(r.frame));
    else {
        VSFrame* c = a->copyFrame(static_cast<const VSFrame*>(r.frame), core);
        SetOutProps(d, a, c, n, 2);
        out = c;
    }
    h.Handed(d->pipe.GridOf().Map(n).sub != 0);
    LateLook(d, h, n, r.pace);
    if (++d->produced - d->lastLogged >= 2400) {
        d->lastLogged = d->produced;
        const auto& c = d->pipe.Count();
        PushCoreStats st;
        const bool haveStats = h.Stats(st);
        Log(std::format("{} frames out: {} submitted, {} generated, {} repeated (missing generated), {} resets, {} off-grid pts{}", d->produced, c.submitted, c.generated,
            c.repeats, c.discontinuities, c.offGrid, haveStats ? std::format("; pushcore skipped {} generated, {} cuts held", st.skippedGenerated, st.cutGuardCuts) : std::string()));
    }
    // W4h: a held instance reads pushcore's cut guard count every 12 output frames; the first reading is the baseline (the
    // hold starts there: NrCutHost::Step from 0 with NR running and the class pick-off); at the next counted cut it asks once
    // for the re-add that plans NR off (memo nrCut 2). Stepped with the class it was created with until its own detector
    // has measured one (0 = not measured yet)
    if (d->src.nrCut == 1 && d->produced % 12 == 0) {
        PushCoreStats st;
        if (h.Stats(st)) {
            d->nrHost.FeedCore(st.cutGuardCuts);
            const int was = d->nrHost.hold.state;
            const int cls = d->content.Class() ? d->content.Class() : d->src.contentClass;
            const bool cg = d->content.Class() ? d->content.Cg() : d->src.contentCg;
            const int now = d->nrHost.Step(d->nrAuto, d->settings.nrPreset, cls, cg, d->ps.nr != 0);
            if (!d->nrBased && now == 1) { d->nrBased = true; Log(std::format("Neural Rendering Auto: held on until the next scene cut (hand-drawn animation measured; pushcore's cut count {} is the baseline)", st.cutGuardCuts)); }
            if (d->nrHost.TakeRelease()) {
                d->content.ReleaseNr(false);
                d->src.nrCut = 2; d->nrDue = true;
                Log(std::format("Neural Rendering Auto: scene cut (pushcore's cut count {}, baseline {}): it goes off now (hand-drawn animation; until a settings change or the next file)",
                    st.cutGuardCuts, st.cutGuardCuts - (d->nrHost.cuts - d->nrHost.hold.baseCuts)));
            } else if (was == 1 && now == 0) {
                d->content.ClearNr();
                Log("Neural Rendering Auto: the hold ended before a cut (the class changed, Neural Rendering stopped or Auto is off): no switch-off");
            }
        }
    }
    return out;
}

void VS_CC EnhanceFree(void* inst, VSCore*, const VSAPI* a)
{
    auto* d = static_cast<Enhance*>(inst);
    CoreHost& h = CoreHost::Get();
    {
        std::lock_guard<std::mutex> lk(h.Lock());
        d->pipe.ClearWith([a](void* f) { a->freeFrame(static_cast<const VSFrame*>(f)); });
        const auto& c = d->pipe.Count();
        Log(std::format("instance closed after {} frames ({} submitted, {} generated, {} repeated, {} resets); the core stays warm; {}", d->produced, c.submitted, c.generated, c.repeats, c.discontinuities, pm::PacingText(c.pacing)));
        h.Release(d->token);
    }
    a->freeNode(d->node);
    delete d;
}

// paths: the plugin arguments, the filter's overrides (HKCU\Software\PushMPC\Filter), the installed layout
HostPaths NvidiaPaths(const VSMap* in, const VSAPI* a)
{
    HostPaths paths;
    paths.coreDir = Trim(ArgStr(in, a, "core_dir"));
    if (paths.coreDir.empty()) paths.coreDir = pm::InstalledPart(L"core", L"CoreFolder");
    paths.runtimeDir = Trim(ArgStr(in, a, "runtime_dir"));
    if (paths.runtimeDir.empty()) paths.runtimeDir = pm::InstalledPart(L"runtime", L"RuntimeRoot");
    if (!DirExists(paths.runtimeDir)) paths.runtimeDir = paths.coreDir;
    if (DirExists(paths.coreDir + L"\\shaders")) paths.shaderDir = paths.coreDir + L"\\shaders";
    if (const std::wstring logs = LogFolder(); !logs.empty()) paths.logFile = logs + L"\\pushcore-engine-vsplugin.log";
    return paths;
}

// the R1 path; node: the validated clip (owned from here on)
void NvidiaCreate(const VSMap* in, VSMap* out, VSCore* core, const VSAPI* a, VSNode* node)
{
    auto fail = [&](const std::string& m) { Log("create failed: " + m); a->mapSetError(out, ("pushmpc.Enhance: " + m).c_str()); };
    // the declared rate is replaced by the one measured on this stream by an earlier instance (vs_content.h)
    VSVideoInfo viM = *a->getVideoInfo(node);
    std::string rateNote; const std::string cdKey = pmvs::ApplyMeasuredRate(viM, &rateNote);
    if (!rateNote.empty()) Log(rateNote);
    const pmvs::StreamMemo cdMemo = pmvs::Recall(cdKey);
    const VSVideoInfo* vi = &viM;
    const VSVideoFormat& f = vi->format;

    // settings: HKCU\Software\PushMPC, then the plugin arguments
    auto* d = new Enhance();
    ForEachOption([&](const char* n) { if (std::wstring v = ArgStr(in, a, n); !v.empty()) d->given[std::wstring(n, n + std::strlen(n))] = std::move(v); });
    std::string overrides;
    const pm::Settings s = Stored(d, &overrides);
    d->watch.Start(s);
    const std::wstring chromaArg = ArgStr(in, a, "chroma");
    const Chroma chroma = chromaArg == L"444" ? Chroma::C444 : chromaArg == L"420" ? Chroma::C420 : Chroma::Auto;
    const bool warp = _wcsicmp(ArgStr(in, a, "adapter").c_str(), L"warp") == 0;
    const double displayFps = ArgFloat(in, a, "display_fps", 0);
    const int displayHdrArg = int(ArgInt(in, a, "display_hdr", -1));

    const HostPaths paths = NvidiaPaths(in, a);

    d->pace.Begin(in, a, *vi, "nvidia");
    d->pace.count = [d](long long pts, bool first) { return PairCount(d, pts, first); };
    d->node = node = GuardUnknownLength(node, core, a);   // mpv's unknown-length source (eof_guard.h); EnhanceCreate's Off pass-through is not wrapped
    d->inVi = *vi;
    d->content.Init(cdKey, *vi, cdMemo.cls, cdMemo.cg);
    d->content.HostDecides(); d->content.notes = CoreHost::Get().Notes();
    CoreHost::Get().Live().box.Cost([to = d->content.notes](double ms) { to->Work(pm::measure::element::StatusText, ms); });   // what the status text's paintings take
    d->settings = s;
    d->waitMs = uint32_t(std::clamp<int64_t>(ArgInt(in, a, "wait_ms", 10000), 100, 120000));
    d->file = FileArg(in, a);   // round 8b: the player's file number (the argument, else the mpv scripts' side file)
    CoreHost& h = CoreHost::Get();
    std::string err;
    std::lock_guard<std::mutex> lk(h.Lock());
    if (!h.Load(paths, err) || !h.EnsureDevice(0, warp ? AdapterPick::Warp : AdapterPick::Auto, err)) { a->freeNode(node); delete d; return fail(err); }

    // the colour to open with: the arguments, else what the last instance of this stream saw, else a guess
    const uint32_t w = uint32_t(vi->width), hh = uint32_t(vi->height);
    Colour col = GuessColour(w, hh, f.bitsPerSample);
    const bool recalled = h.RecallColour(w, hh, f.bitsPerSample, vi->fpsNum, vi->fpsDen, col);
    const int64_t am = ArgInt(in, a, "matrix", -1), at = ArgInt(in, a, "transfer", -1), ap = ArgInt(in, a, "primaries", -1), ar = ArgInt(in, a, "range", -1);
    col = ColourFromProps(col, am, am >= 0, at, at >= 0, ap, ap >= 0, ar, ar >= 0);
    d->colour = col;
    d->colourChecked = am >= 0 && at >= 0 && ap >= 0;   // all given: the arguments are the truth

    // the GPU as Auto sees it
    PushCoreCaps caps;
    const bool known = h.Caps(caps);
    pm::Gpu g = pm::GpuOf(known ? &caps : nullptr, pm::kRoutes[pm::kRoutePcVs].stages, [](const char* t) { return Widen(t); });
    if (!known) for (auto& r : g.reason) r = L"PushMPC's core did not answer";
    h.LostFor(d->file).Strike(g);
    h.SaveCosts(); d->costs = h.CostsOf(g); d->gpu = g;   // with what the filter before a seek measured of this film

    d->src.w = UINT(w); d->src.h = UINT(hh);
    d->src.fps = vi->fpsNum > 0 && vi->fpsDen > 0 ? double(vi->fpsNum) / double(vi->fpsDen) : 23.976;
    d->src.contentClass = cdMemo.cls; d->src.contentConf = cdMemo.cls ? 0.9f : 0.f; d->src.contentCg = cdMemo.cg;   // measured on this stream (earlier instance)
    d->src.hdr = IsHdrTransfer(col.transfer); d->src.tenBit = f.bitsPerSample > 8; d->src.bppEq = -1;
    {   // W4h: NR Auto's cut hold kept in the stream's memo for this file (pm::NrMemoStart); reloads_left: pushmpc.lua's
        // re-adds left for this file (not passed: the file's first add, 2)
        d->nrAuto = s.cleanUp == pm::kNrAuto && g.has(pm::kCapNr);
        d->reloadsLeft = int(ArgInt(in, a, "reloads_left", -1));
        d->content.SetFile(d->file);
        bool spent = false;
        d->src.nrCut = pm::NrMemoStart(cdMemo.nrCut, cdMemo.nrFile, d->file, d->nrAuto, d->reloadsLeft, &spent);
        if (cdMemo.nrCut == 1 && d->src.nrCut != 1) d->content.ClearNr();
        if (spent) Log("Neural Rendering Auto: hand-drawn animation: the scene-cut wait is dropped (pushmpc.lua's 2 re-adds for this file are used): switched off now, mid-shot");
        else if (d->src.nrCut) Log(d->src.nrCut == 1 ? "Neural Rendering Auto: held on until the next scene cut (hand-drawn animation measured)" : "Neural Rendering Auto: off since a scene cut (hand-drawn animation; until a settings change or the next file)");
        d->content.nrAsk = [d](int cls, bool cg) {
            const bool pickOff = d->nrAuto && !pm::NrAutoPick(d->settings.nrPreset, cls, cg).on;
            bool spentAsk = false;
            const int r = pm::NrMemoAsk(d->nrAuto, d->ps.nr != 0, pickOff, d->file, d->reloadsLeft, &spentAsk);
            if (spentAsk) Log("Neural Rendering Auto: hand-drawn animation measured, but fewer than 2 of pushmpc.lua's re-adds are left for this file: no scene-cut wait, the class re-add switches it off (mid-shot)");
            else if (r == 1) Log("Neural Rendering Auto: hand-drawn animation measured: the class re-add keeps it on until the next scene cut");
            return r;
        };
    }
    pm::TellRoute(s, pm::kRoutePcVs, Log);
    const HWND wnd = MpvWindow();
    d->disp = ResolveDisplay(pm::QueryDisplay(wnd, s.vrr, g.nvidia()), wnd != nullptr, s.vrr, displayFps, displayHdrArg, int(ArgInt(in, a, "display_fs", -1)));
    d->realtime = ArgInt(in, a, "playback", 0) != 0;
    VsLate& late = Late();
    if (d->realtime) late.Open(d->file >= 0 ? std::to_string(d->file) : std::string(), s.preset, pm::MonoS(), d->disp.refreshHz, d->src.fps, d->disp.vrr);
    late.most = d->realtime ? late.film.Cap() : 0; late.code = d->realtime ? late.film.Code() : 0;
    d->choice = Under(d, { .open = true }, late.most, late.code, false);
    d->pace.plan.source.Take(); d->planFps = d->pace.plan.source.RateOf(d->src.fps);
    if (PushCoreStats st; h.Stats(st) && !st.liveMultiplierMax) pm::ChoiceMultOf(d->choice, uint32_t(d->choice.multiplier), 0);   // the warm core's graphs cannot change their count: one for all
    const pm::Choice& c = d->choice;

    Log(std::format("script instance: {}x{} {}-bit, {}/{} fps, {} frames; colour {} (matrix {} transfer {} primaries {} range {}); settings from the registry{}",
        w, hh, f.bitsPerSample, vi->fpsNum, vi->fpsDen, vi->numFrames, d->colourChecked ? "from the arguments" : recalled ? "from the last instance of this stream" : "guessed until the first frame",
        col.matrix, col.transfer, col.primaries, col.range, overrides.empty() ? std::string() : ", overridden:" + overrides));
    Log(std::format("display {}: {:.3f} Hz{}, {}x{}, HDR {}; VRR {} ({}); GPU {} ({})", Narrow(d->disp.name), d->disp.refreshHz, displayFps > 1 ? " (mpv's display_fps)" : "", d->disp.width, d->disp.height,
        d->disp.hdr ? "on" : "off", d->disp.vrr ? "on" : "off", Narrow(d->disp.vrrHow), Narrow(g.name), Narrow(pm::FamilyName(g.family))));
    Log(std::format("Auto: x{} {} (quality {}), SR {} level {} -> {}x{}, Neural Rendering {}, predicted {:.2f} of {:.2f} ms | {} | {} | {} | Neural Rendering: {}", c.multiplier, Narrow(pm::FgMethodLabel(c.fgMethod, g)), c.fgQuality,
        c.sr ? "on" : "off", c.srLevel, c.outW, c.outH, c.nr ? "on" : "off", c.predictedMs, c.budgetMs, Narrow(c.smootherNote), Narrow(c.sharperNote), Narrow(c.stoppedAt),
        Narrow(c.cleanNote)));   // W4a: the note (an NR Auto preset, or the engine default look on an older core)

    if (!OpenFor(d, h, false, err)) { a->freeNode(node); delete d; return fail("pushcore_open: " + err); }
    const PushCoreOutputInfo& oi = h.OutInfo();

    // the output format: 4:4:4 RGB, or 4:2:0 on the GPU when the readback would be too much
    d->tenBitOut = f.bitsPerSample > 8 || d->ps.videoHdr || oi.hdrOutput;
    d->vi = *vi;
    const Rational outFps = SetRate(d->vi, *vi, d->k, d->pace.Most(d->k));
    const double outFpsD = outFps.num > 0 ? double(outFps.num) / double(outFps.den) : d->src.fps * d->k;
    const ChromaDecision cd = DecideChroma(chroma, oi.width, oi.height, d->tenBitOut, outFpsD);
    d->fmt = d->tenBitOut ? (cd.use420 ? OutFmt::Yuv420P10 : OutFmt::Rgb30) : (cd.use420 ? OutFmt::Yuv420P8 : OutFmt::Rgb24);
    if (!h.ConfigureEgress(d->fmt, oi.hdrOutput != 0, err)) {
        Log("4:2:0 conversion unavailable (" + err + "): 4:4:4");
        d->fmt = d->tenBitOut ? OutFmt::Rgb30 : OutFmt::Rgb24;
        h.ConfigureEgress(d->fmt, oi.hdrOutput != 0, err);
    }
    SetOutColour(d, oi);
    Log(std::format("output {} {}x{} at {}/{} fps ({:.3f}, x{}); {}", OutFmtName(d->fmt), oi.width, oi.height, outFps.num, outFps.den, outFpsD, d->k, cd.why));

    const bool rgb = !OutIs420(d->fmt);
    if (!a->queryVideoFormat(&d->vi.format, rgb ? cfRGB : cfYUV, stInteger, d->tenBitOut ? 10 : 8, rgb ? 0 : 1, rgb ? 0 : 1, core)) {
        h.Release(d->token); a->freeNode(node); delete d; return fail("queryVideoFormat failed");
    }
    d->vi.width = int(oi.width); d->vi.height = int(oi.height);
    d->clipMeta.durNum = vi->fpsDen; d->clipMeta.durDen = vi->fpsNum;
    d->pipe.Init(d->k, vi->numFrames, SrcDur100ns(vi->fpsNum, vi->fpsDen));
    LookAhead(d, d->ps);
    d->pipe.Reset();
    d->pace.Start(d);

    VSFilterDependency deps[] = { { node, rpGeneral } };
    a->createVideoFilter(out, "Enhance", &d->vi, EnhanceGetFrame, EnhanceFree, fmUnordered, deps, 1, d, core);
}

// R3: what Auto needs to know about pushcore (once per process: mpv reloads the script on every seek)
void ProbeNvidia(const VSMap* in, const VSAPI* a, BackendProbe& p)
{
    static std::mutex m;
    static bool done = false;
    static BackendProbe cached;
    std::lock_guard<std::mutex> lk(m);
    if (!done) {
        done = true;
        cached.nvidiaBuilt = true;
        { wchar_t v[8] = {}; cached.anyGpuDisabled = pm_env_w(L"PUSHMPC_DISABLE_ANYGPUCORE", v, 8) > 0 && v[0] == L'1'; }
        CoreHost& h = CoreHost::Get();
        std::string err;
        std::lock_guard<std::mutex> hl(h.Lock());
        PushCoreCaps caps;
        if (h.Load(NvidiaPaths(in, a), err) && h.Caps(caps)) { cached.pushcoreLoaded = true; cached.gpuFamily = caps.family; cached.gpuName = caps.adapter; cached.capsAvailable = caps.available; }
        if (cached.pushcoreLoaded) Log(std::format("backend probe: {} family {} caps 0x{:X}{}", cached.gpuName, cached.gpuFamily, cached.capsAvailable, cached.anyGpuDisabled ? " (pushcore on non-RTX GPUs switched off)" : ""));
        else Log("backend probe: pushcore not usable" + (err.empty() ? std::string(" (no answer about the graphics card)") : ": " + err));
    }
    p.nvidiaBuilt = cached.nvidiaBuilt; p.pushcoreLoaded = cached.pushcoreLoaded; p.gpuFamily = cached.gpuFamily; p.gpuName = cached.gpuName;
    p.capsAvailable = cached.capsAvailable; p.anyGpuDisabled = cached.anyGpuDisabled;
}

} // namespace
#endif // _WIN32

namespace {

std::string DataArg(const VSMap* in, const VSAPI* a, const char* key)
{
    int err = 0;
    const char* v = a->mapGetData(in, key, 0, &err);
    return err || !v ? std::string() : std::string(v);
}

// deinterlaced input (deinterlaced=1): a fixed Smoother (the argument, else the setting) asks for the output rate over the
// source it was set for, so it is halved on the fields (x4 of 30i = x2 of 60p, at least x2). Returns the halved
// multiplier, 0 = not halved; k: the Smoother it came from. EnhanceCreate passes it on as smoother (MlCreate reads it);
// Choose's script path (SelectBackend) reads the same (P783)
int DeinterlacedSmoother(const VSMap* in, const VSAPI* a, int* k = nullptr)
{
    if (pmvs::IlArgInt(in, a, "deinterlaced", 0) != 1) return 0;
    const int kk = pmvs::PortableSettingsWith([&](const char* n) { return DataArg(in, a, n); }).smoother;
    if (k) *k = kk;
    return kk >= 2 ? std::max(2, (kk + 1) / 2) : 0;
}

// P798: the clip pushmpc.SelectBackend describes (width, height, bits, fpsnum, fpsden from pushmpc.vpy; the clip Enhance
// gets): its size (0 = not given), the declared rate (0 = none) and the rate MlCreate runs it at (pmvs::RunFpsOf: the
// stream's measured rate when an earlier instance remembered one, else the declared; a script without bits: the declared)
struct ScriptClip { int w = 0, h = 0; double declared = 0, run = 23.976; };
ScriptClip ScriptClipArgs(const VSMap* in, const VSAPI* a)
{
    ScriptClip c;
    int e1 = 0, e2 = 0, e3 = 0, e4 = 0, eb = 0;
    const int w = int(a->mapGetInt(in, "width", 0, &e1)), h = int(a->mapGetInt(in, "height", 0, &e2));
    const int64_t fn = a->mapGetInt(in, "fpsnum", 0, &e3), fd = a->mapGetInt(in, "fpsden", 0, &e4);
    const int bits = int(a->mapGetInt(in, "bits", 0, &eb));
    if (!e1 && !e2 && w > 0 && h > 0) { c.w = w; c.h = h; }
    const bool rate = !e3 && !e4 && fn > 0 && fd > 0;
    if (rate) c.declared = double(fn) / double(fd);
    c.run = pmvs::RunFpsOf(c.w, c.h, eb ? 0 : bits, rate ? fn : 0, rate ? fd : 0);
    return c;
}

// backend: the argument, else the Backend setting (registry / settings.ini), else auto
// noVfg: Auto without VFG-EMA (its MlCreate declined this clip: the rule then answers as for "does not fit")
BackendChoice Choose(const VSMap* in, VSCore* core, const VSAPI* a, bool forScript, bool noVfg = false)
{
    std::string req = DataArg(in, a, "backend");
    if (req.empty()) req = ReadSetting("Backend");
    if (req.empty()) req = "auto";
    BackendProbe p;
    const std::string lreq = LowerAscii(req);
#if defined(PMVS_NVIDIA_VFX)   // Linux x86-64, Windows on Arm: CUDA + the Video Effects runtime (engines/nvidia-linux)
    if (lreq == "auto" || lreq == "nvidia") NvLinuxProbe(in, a, p);
#elif defined(_WIN32)           // Windows x64: pushcore (any DirectX 12 GPU)
    if (lreq == "auto" || lreq == "nvidia" || lreq == "pushcore") ProbeNvidia(in, a, p);
#endif
#ifdef PUSHMPC_APPLE
    p.appleBuilt = true;
    if (lreq == "auto" || lreq == "apple") p.appleAvailable = AppleAvailable(p.appleWhy);
#endif
#if PMVS_HAVE_PMML
    p.mlBuilt = true;
    if (lreq == "auto" || lreq == "ml" || (p.nvidiaNoFg && forScript)) p.mlAvailable = MlRuntimePresent(MlRuntimeDir(forScript ? nullptr : in, a));
    p.mlVfgOff = MlVfgSwitchedOff();
    // fg_method: the argument (Enhance's, or SelectBackend's from pushmpc.vpy), else the setting, as MlCreate
    const PortableSettings mls = PortableSettingsWith([&](const char* n) { return DataArg(in, a, n); });   // + the Auto preset MlCreate ranks by
    const std::string& vfgMethod = mls.fgMethod;
    p.mlVfgPinned = IsVfgEmaMethod(vfgMethod) && !p.mlVfgOff;   // the user's VFG-EMA pin (backend.h PickInterp, the Mac text)
    (void)vfgMethod;
    // P770 / P783: the smoother argument as MlCreate reads it (the row, the argument alone), so the printed xK is the one it runs. Enhance's map is
    // already halved on deinterlaced input (EnhanceCreate); SelectBackend gets smoother / deinterlaced from pushmpc.vpy
    // (when given) and halves the same way here
    const int halfK = forScript ? DeinterlacedSmoother(in, a) : 0;
    [[maybe_unused]] const int fixedK = halfK ? halfK : PortableSettingsWith([&](const char* n) { return DataArg(in, a, n); }, pm::kRouteVsMl).smoother;
#ifdef PUSHMPC_APPLE
    // a Mac: VFG-EMA's measured fit for this clip (Auto puts it ahead of VideoToolbox when it fits at x2 or more):
    // the clip's size and rate from SelectBackend's optional arguments, or from Enhance's clip
    if (lreq == "auto" && p.mlAvailable && (noVfg || p.mlVfgOff || !VfgEmaInAuto(vfgMethod))) p.mlVfgK = 0;   // the Auto policy or a VFG pin (fg_method argument, else the setting, as MlCreate)
    else if (lreq == "auto" && p.mlAvailable) {
        int w = 0, h = 0, e5 = 0;
        double fps = 0;
        const double disp = a->mapGetFloat(in, "display_fps", 0, &e5);
        if (forScript) {
            const ScriptClip sc = ScriptClipArgs(in, a);
            w = sc.w, h = sc.h;
            fps = sc.run;   // MlCreate's rate for this stream (P798: pushmpc.vpy passes bits, the stream key's last field)
        } else if (VSNode* n = a->mapGetNode(in, "clip", 0, nullptr)) {
            const VSVideoInfo* vi = a->getVideoInfo(n);
            w = vi->width, h = vi->height;
            fps = pmvs::RunFps(*vi);   // MlCreate's rate: the stream's measured one when remembered, else the declared (P791)
            a->freeNode(n);
        }
        // fixedK above; ml_backend / ml_tier / ml_vfg_weights as MlCreate reads them (Enhance's; SelectBackend has none: the
        // script's Enhance(backend auto) then chooses again with them). The plan: MlCreate's own.
        // Rate: as MlCreate (the measured rate when remembered): Enhance's clip through pmvs::RunFps; SelectBackend's
        // numbers (with bits) through pmvs::RunFpsOf (P798; without bits: the declared fpsnum / fpsden)
        PortableSettings asks = mls; asks.smoother = fixedK;
        if (w > 0 && h > 0) p.mlVfgK = MlMultiplier(MlRuntimeDir(forScript ? nullptr : in, a), asks, w, h, fps, e5 ? 0.0 : disp, [&](const char* n) { return forScript ? std::string() : DataArg(in, a, n); }, true, &p.mlVfgFits);
    }
#endif
#endif
    // Enhance itself cannot run rife (a script preset): only SelectBackend reports it
    if (forScript) {
        int err = 0;
        const int64_t hint = a->mapGetInt(in, "rife", 0, &err);
        p.rifeAvailable = err ? a->getPluginByNamespace("rife", core) != nullptr : hint != 0;
#if defined(PMVS_NVIDIA_VFX)
        // no VFG here: the clip's size and rate (SelectBackend's optional arguments) let Auto compare the measured
        // interpolators (pmml's autobench, the optical-flow tier's own measurements) before the script chains one
        if (p.nvidiaNoFg) {
            int e5 = 0;
            const ScriptClip sc = ScriptClipArgs(in, a);
            const int w = sc.w, h = sc.h;
            const double disp = a->mapGetFloat(in, "display_fps", 0, &e5);
            const double fps = sc.declared > 0 ? sc.declared : 23.976;   // the optical-flow tier runs the declared rate (NvLinuxCreate)
            if (w > 0 && h > 0) {
                p.srcHeight = h;
                if (p.nvidiaNvof) p.nvofK = NvLinuxNvofMultiplier(in, a, w, h, fps);
#if PMVS_HAVE_PMML
                // the fg_method MlCreate sees at the rate it runs (P798: the remembered one, sc.run)
                if (PortableSettings asks = mls; p.mlAvailable) { asks.smoother = fixedK; p.mlK = MlMultiplier(MlRuntimeDir(nullptr, a), asks, w, h, sc.run, e5 ? 0.0 : disp, [](const char*) { return std::string(); }, false); }
#endif
            }
        }
#endif
    }
    return SelectBackend(req, p);
}

// the one Enable gate of the plugin's script entry points (AUDIT-31 F4, ruling K7-1): the stored settings, then the call's enable
// argument; off, each answers before any check, measurement or probe (the backend choice loads pushcore, the GPU and ML runtimes)
bool PushMpcOff(const VSMap* in, const VSAPI* a, const char* entry)
{
    if (pm::store::Enabled(pm::kRouteCount, [&](const char* n) { return DataArg(in, a, n); })) return false;
    Log(std::string(entry) + ": PushMPC is off (Enable = 0): the clip passes through");
    return true;
}

// What the user sets while the clip plays, where nothing else takes it in: an engine that runs without pushcore, and a clip that passes through because PushMPC
// is switched off (route: none). The clip goes through a node that changes nothing and asks for a new filter (vs_content.h AskReopen). Here an engine's pictures
// go to the player, so the status text is told of each
struct Watch {
    VSNode* node = nullptr;
    pm::StoredWatch watch;
    bool off = false; double ms = 0;   // PushMPC is switched off; the time between two pictures
    pm::live::Held live;
};
const VSFrame* VS_CC WatchGetFrame(int n, int reason, void* inst, void**, VSFrameContext* fc, VSCore*, const VSAPI* a)
{
    auto* w = static_cast<Watch*>(inst);
    if (reason == arAllFramesReady) {
        const VSFrame* f = a->getFrameFilter(n, w->node, fc); int none = 0;
        if (f && !w->off) w->live->Handed(pm::Mono100ns(), w->ms, a->mapGetInt(a->getFramePropertiesRO(f), "PushMPCFrameKind", 0, &none) == 1);
        return f;
    }
    if (reason != arInitial) return nullptr;
    if (!w->off) w->live->box.Look(w->watch.Last());
    if (w->watch.Changed()) { Log("a setting changed while the file plays: the filter is added again now"); AskReopen(); }
    a->requestFrameFilter(n, w->node, fc);
    return nullptr;
}
void VS_CC WatchFree(void* inst, VSCore*, const VSAPI* a) { auto* w = static_cast<Watch*>(inst); a->freeNode(w->node); delete w; }
void Watched(const VSMap* in, VSMap* out, pm::RouteId route, VSCore* core, const VSAPI* a)
{
    if (a->mapGetError(out)) return;
    auto* w = new Watch{ a->mapGetNode(out, "clip", 0, nullptr),
        pm::StoredWatch(route, [given = DataArg(in, a, "enable")](const char* n) { return std::strcmp(n, "enable") ? std::string() : given; }) };
    const VSVideoInfo vi = *a->getVideoInfo(w->node);
    w->off = route == pm::kRouteCount; w->ms = vi.fpsNum > 0 && vi.fpsDen > 0 ? 1000.0 * double(vi.fpsDen) / double(vi.fpsNum) : 0.0;
    a->clearMap(out);
    const VSFilterDependency deps[] = { { w->node, rpStrictSpatial } };
    a->createVideoFilter(out, "EnhanceWatch", &vi, WatchGetFrame, WatchFree, fmUnordered, deps, 1, w, core);
}

void VS_CC EnhanceCreate(const VSMap* in, VSMap* out, void*, VSCore* core, const VSAPI* a)
{
    ReopenAsked() = false;
    auto fail = [&](const std::string& m) { Log("create failed: " + m); a->mapSetError(out, ("pushmpc.Enhance: " + m).c_str()); };
    VSNode* node = a->mapGetNode(in, "clip", 0, nullptr);
    if (PushMpcOff(in, a, "Enhance")) {
        a->mapConsumeNode(out, "clip", node, maReplace);
        return Watched(in, out, pm::kRouteCount, core, a);
    }
    const VSVideoInfo* vi = a->getVideoInfo(node);
    const VSVideoFormat& f = vi->format;
    if (f.colorFamily != cfYUV || f.sampleType != stInteger || f.subSamplingW != 1 || f.subSamplingH != 1 || f.bitsPerSample < 8 || f.bitsPerSample > 16
        || vi->width <= 0 || vi->height <= 0 || vi->numFrames <= 0) {
        a->freeNode(node);
        return fail("the clip must be YUV 4:2:0, 8 to 16 bits, constant size and format (pushmpc.vpy converts others)");
    }
    {   // the colour arguments: pushmpc.lua's user-data (mpv's video-params) or pushmpc.MpvColour (frame 0's params)
        auto arg = [&](const char* k) { int e = 0; const int64_t v = a->mapGetInt(in, k, 0, &e); return e ? std::string("-") : std::to_string(v); };
        Log("colour arguments: matrix " + arg("matrix") + " transfer " + arg("transfer") + " primaries " + arg("primaries") + " range " + arg("range") + " (- = none: guessed from the format)");
    }
    {   // the player's file number (a new one: the held-frame route's gate starts from zero on a reused core)
        const char* from = "";
        const int64_t fn = FileArg(in, a, &from);
        if (fn >= 0) Log("player file " + std::to_string(fn) + " (" + from + ")");
        pm::live::Held::One().Film(fn);
    }
    // interlaced input (vs_interlace.h): measured in the picture; interlaced, the clip passes through at the source rate.
    // interlace_check=0: decided before (pushmpc.vpy calls pushmpc.Interlace once for its whole chain)
    if (pmvs::IlArgInt(in, a, "interlace_check", 1)) {
        const pmvs::IlDecision il = pmvs::DecideInterlace(node, core, a);
        node = il.node;
        if (il.aside) { a->mapConsumeNode(out, "clip", node, maReplace); return; }
    }
    // deinterlaced in front (pushmpc.lua's deinterlaced=1: mpv's double-rate deinterlacer): a fixed Smoother is the
    // output rate over the source it was set for, so it is halved on the fields (x4 of 30i = x2 of 60p, at least x2)
    struct MapFree { const VSAPI* api; VSMap* m; ~MapFree() { if (m) api->freeMap(m); } } inCopy{ a, nullptr };
    {
        int k = 0;
        if (const int halfK = DeinterlacedSmoother(in, a, &k)) {   // the same rule SelectBackend applies (Choose)
            inCopy.m = a->createMap();
            a->copyMap(in, inCopy.m);
            const std::string half = std::to_string(halfK);
            a->mapSetData(inCopy.m, "smoother", half.c_str(), -1, dtUtf8, maReplace);
            Log("deinterlaced input: frame generation x" + std::to_string(k) + " of the source = x" + half + " of its fields");
            in = inCopy.m;
        }
    }
    BackendChoice c = Choose(in, core, a, false);
    [[maybe_unused]] const auto tell = [](pm::RouteId r) { pm::store::TellRoute(r, [](const std::string& line) { Log(line); }); };   // pushcore's own create names its line itself
    for (int attempt = 0;; ++attempt) {
        if (!c.ok) { a->freeNode(node); return fail(c.why); }
        if (c.kind == BackendKind::Portable) { tell(pm::kRouteVsPortable); PortableCreate(in, out, core, a, node, c.why); return Watched(in, out, pm::kRouteVsPortable, core, a); }   // both wrap an unknown-length source (eof_guard.h)
#ifdef PUSHMPC_APPLE
        if (c.kind == BackendKind::Apple) { tell(pm::kRouteVsApple); AppleCreate(in, out, core, a, node, c.why); return Watched(in, out, pm::kRouteVsApple, core, a); }
#endif
#if PMVS_HAVE_PMML
        if (c.kind == BackendKind::Ml) {
            if (MlCreate(in, out, core, a, node, c.why, c.mlVfg && attempt == 0)) { tell(pm::kRouteVsMl); return Watched(in, out, pm::kRouteVsMl, core, a); }
            // VFG-EMA declined this clip (MlCreate logged why; the node is still ours): Auto again without it, as when it
            // does not fit (a Mac: VideoToolbox), never PushFlow unmeasured in its place
            c = Choose(in, core, a, false, true);
            continue;
        }
#endif
        break;
    }
    if (c.kind == BackendKind::Rife) { a->freeNode(node); return fail("rife is a script preset: use pushmpc.vpy (it chains core.rife)"); }
#if defined(PMVS_NVIDIA_VFX)
    tell(pm::kRouteNvl);
    NvLinuxCreate(in, out, core, a, node, c.why);
    Watched(in, out, pm::kRouteNvl, core, a);
#elif defined(_WIN32)
    Log("backend: " + c.why);
    NvidiaCreate(in, out, core, a, node);
#else
    a->freeNode(node);
    fail(c.why);
#endif
}

// pushmpc.SelectBackend([backend, rife, core_dir, runtime_dir, cuda_device, width, height, fpsnum, fpsden, display_fps, fg_method,
// smoother, deinterlaced, bits, enable]) -> {backend: "nvidia"|"apple"|"ml"|"portable"|"rife"|"off", why, interp}
void VS_CC SelectCreate(const VSMap* in, VSMap* out, void*, VSCore* core, const VSAPI* a)
{
    const bool off = PushMpcOff(in, a, "SelectBackend");   // off: backend "off" (Enhance passes the clip through), nothing chosen
    const BackendChoice c = off ? BackendChoice{} : Choose(in, core, a, true);
    if (!off && !c.ok) { a->mapSetError(out, ("pushmpc.SelectBackend: " + c.why).c_str()); return; }
    if (!off) Log("SelectBackend: " + c.why);
    a->mapSetData(out, "backend", off ? "off" : BackendName(c.kind), -1, dtUtf8, maReplace);
    a->mapSetData(out, "why", off ? "PushMPC is off (Enable = 0)" : c.why.c_str(), -1, dtUtf8, maReplace);
    a->mapSetData(out, "interp", c.interp.c_str(), -1, dtUtf8, maReplace);
}

// pushmpc.Interlace(clip) -> {clip, interlaced, telecine, why}: the interlace decision of pushmpc.Enhance (vs_interlace.h) once for
// a script's whole chain (pushmpc.vpy: also the rife preset, which has no Enhance). clip: the clip to go on with (mpv's
// unknown-length source wrapped in its measuring guard); interlaced = 1: output it as it is (interlaced input, or on a
// clip of known length telecine: telecine = 1 then)
void VS_CC InterlaceCreate(const VSMap* in, VSMap* out, void*, VSCore* core, const VSAPI* a)
{
    VSNode* node = a->mapGetNode(in, "clip", 0, nullptr);
    pmvs::IlDecision il; il.node = node; il.why = "PushMPC is off (Enable = 0)";   // off: the clip as it came, no frame measured
    if (!PushMpcOff(in, a, "Interlace")) il = pmvs::DecideInterlace(node, core, a);
    a->mapConsumeNode(out, "clip", il.node, maReplace);
    a->mapSetInt(out, "interlaced", il.aside ? 1 : 0, maReplace);
    a->mapSetInt(out, "telecine", il.telecine ? 1 : 0, maReplace);   // a known-length clip measured as 2:3 pulldown (interlaced = 1 too)
    a->mapSetData(out, "why", il.why.c_str(), -1, dtUtf8, maReplace);
}

// pushmpc.Rate(clip, fpsnum, fpsden) -> clip: the player's source declares this rate while every frame keeps its own distance to the next one (eof_guard.h)
void VS_CC RateCreate(const VSMap* in, VSMap* out, void*, VSCore* core, const VSAPI* a)
{
    const int64_t num = ArgI(in, a, "fpsnum", 0), den = ArgI(in, a, "fpsden", 0);
    if (num <= 0 || den <= 0) { a->mapSetError(out, "pushmpc.Rate: fpsnum and fpsden must be above 0"); return; }
    const Rational r = Reduce(num, den);
    a->mapConsumeNode(out, "clip", WrapGuard(a->mapGetNode(in, "clip", 0, nullptr), core, a, {}, false, r.num, r.den), maReplace);
}

// where pushmpc.lua looks for "the plugin could not read frame 0's colour" (next to vs_content.h's status file)
std::string MpvColourStatusPath() { return pm::SideFile("vs", ".colour"); }

// pushmpc.MpvColour(clip video_in[, data mpvver]) -> {ok, matrix, transfer, primaries, range (-1: not known), why}
// mpv's frame-0 colour while pushmpc.vpy loads (mp_params.h): one frame is requested on mpv's raw input at its last
// index (numFrames - 1, never requested again, so the black dummy's pixels never reach an output); mpv logs "Frame
// requested during init" for it, by design. mpvver (pushmpc.lua passes mpv-version when it added the filter before
// decoding): below 0.39 nothing is read; when the read fails then, the status file asks pushmpc.lua to add the filter
// again with mpv's own video-params. PUSHMPC_MPV_COLOUR_FAIL=1 forces the failure (CI).
void VS_CC MpvColourCreate(const VSMap* in, VSMap* out, void*, VSCore*, const VSAPI* a)
{
    MpFrameColour r;
    std::string ver;
    { int e = 0; const char* v = a->mapGetData(in, "mpvver", 0, &e); if (!e && v) ver = v; }
    int vmaj = 0, vmin = 0;
    const bool haveVer = MpVersion(ver, vmaj, vmin);
    VSNode* node = a->mapGetNode(in, "clip", 0, nullptr);
    const VSVideoInfo* vi = a->getVideoInfo(node);
    if (const char* f = pm_env("PUSHMPC_MPV_COLOUR_FAIL"); f && std::atoi(f) == 1) r.why = "forced (PUSHMPC_MPV_COLOUR_FAIL=1)";
    else if (haveVer && (vmaj == 0 && vmin < 39)) r.why = "mpv " + ver + " sets no _MP_IMAGE (0.39 and newer do)";
    else if (vi->numFrames <= 0) r.why = "the clip has no frames";
    else {
        char err[256] = {};
        const VSFrame* f = a->getFrame(vi->numFrames - 1, node, err, sizeof err);
        if (!f) r.why = std::string("no frame while the script loads (") + err + ")";
        else {
            const VSMap* p = a->getFramePropertiesRO(f);
            int e = 0;
            const char* blob = a->mapGetData(p, "_MP_IMAGE", 0, &e);
            const int n = e ? 0 : a->mapGetDataSize(p, "_MP_IMAGE", 0, &e);
            auto prop = [&](const char* k, int64_t def) { int pe = 0; const int64_t v = a->mapGetInt(p, k, 0, &pe); return pe ? def : v; };
            r = ParseMpImage(reinterpret_cast<const uint8_t*>(blob), n > 0 ? size_t(n) : 0, a->getFrameWidth(f, 0), a->getFrameHeight(f, 0), int(prop("_SARNum", 0)), int(prop("_SARDen", 0)),
                             int(prop("_ColorSpace", -1)), int(prop("_ColorRange", -1)));
            a->freeFrame(f);
        }
    }
    a->freeNode(node);
    if (r.ok) std::remove(MpvColourStatusPath().c_str());   // no failure report from an earlier load stays behind
    if (r.ok)
        Log(std::format("colour from mpv's first-frame params: matrix {} transfer {} primaries {} range {} (libplacebo primaries {} transfer {} system {} levels {}; mpv {})",
                        r.matrix, r.transfer, r.primaries, r.range, r.plPrimaries, r.plTransfer, r.plSystem, r.plLevels, ver.empty() ? "version not given" : ver));
    else {
        Log("colour from mpv's first-frame params: not read (" + r.why + ")" + (haveVer ? "; pushmpc.lua adds the filter again with mpv's colour" : ""));
        if (haveVer)
            if (FILE* sf = std::fopen(MpvColourStatusPath().c_str(), "w")) { std::fprintf(sf, "colour=unknown\nwhy=%s\n", r.why.c_str()); std::fclose(sf); }
    }
    a->mapSetInt(out, "ok", r.ok ? 1 : 0, maReplace);
    a->mapSetInt(out, "matrix", r.matrix, maReplace);
    a->mapSetInt(out, "transfer", r.transfer, maReplace);
    a->mapSetInt(out, "primaries", r.primaries, maReplace);
    a->mapSetInt(out, "range", r.range, maReplace);
    a->mapSetData(out, "why", r.why.c_str(), -1, dtUtf8, maReplace);
}

} // namespace

VS_EXTERNAL_API(void) VapourSynthPluginInit2(VSPlugin* plugin, const VSPLUGINAPI* vspapi)
{
    pm::StayLoaded(reinterpret_cast<const void*>(&VapourSynthPluginInit2));   // VapourSynth frees its plugins with each core, mpv's at every seek: what was measured and the warm core stay
    vspapi->configPlugin("com.pushmpc.enhance", "pushmpc", "PushMPC: frame generation (pushcore on NVIDIA RTX; PushFPS's portable core elsewhere), RTX VSR, scene-cut guard",
                         VS_MAKE_VERSION(1, 1), VAPOURSYNTH_API_VERSION, 0, plugin);
    vspapi->registerFunction("Enhance",
        ("clip:vnode;" + DataOpts(false) + "chroma:data:opt;adapter:data:opt;core_dir:data:opt;runtime_dir:data:opt;display_fps:float:opt;display_hdr:int:opt;"
        "matrix:int:opt;transfer:int:opt;primaries:int:opt;range:int:opt;wait_ms:int:opt;"
        "backend:data:opt;portable_quality:data:opt;portable_threads:data:opt;portable_device:data:opt;dedup:data:opt;motion:data:opt;sharpness:float:opt;"
        "display_w:int:opt;display_h:int:opt;display_fs:int:opt;apple_sr:data:opt;apple_fi:data:opt;noise_filter:data:opt;noise_filter_strength:data:opt;cuda_device:int:opt;hdr_peak:data:opt;display_peak:float:opt;"
        "ml_runtime:data:opt;ml_models:data:opt;ml_backend:data:opt;ml_tier:data:opt;ml_flow_once:data:opt;ml_line_art:data:opt;ml_vfg_weights:data:opt;anime_model:data:opt;animation:data:opt;playback:int:opt;"
        "interlace_check:int:opt;deinterlaced:int:opt;file:data:opt;reloads_left:int:opt;test_pair_ms:float:opt;test_picture_ms:float:opt;" + DataOpts(true)).c_str(),
        "clip:vnode;", EnhanceCreate, nullptr, plugin);
    vspapi->registerFunction("Interlace", "clip:vnode;enable:data:opt;","clip:vnode;interlaced:int;telecine:int;why:data;", InterlaceCreate, nullptr, plugin);
    vspapi->registerFunction("Rate", "clip:vnode;fpsnum:int;fpsden:int;", "clip:vnode;", RateCreate, nullptr, plugin);
    vspapi->registerFunction("MpvColour", "clip:vnode;mpvver:data:opt;", "ok:int;matrix:int;transfer:int;primaries:int;range:int;why:data;", MpvColourCreate, nullptr, plugin);
    vspapi->registerFunction("SelectBackend", "backend:data:opt;rife:int:opt;core_dir:data:opt;runtime_dir:data:opt;cuda_device:int:opt;width:int:opt;height:int:opt;fpsnum:int:opt;fpsden:int:opt;display_fps:float:opt;display_hdr:int:opt;display_h:int:opt;display_fs:int:opt;fg_method:data:opt;smoother:data:opt;deinterlaced:int:opt;bits:int:opt;enable:data:opt;", "backend:data;why:data;interp:data;", SelectCreate, nullptr, plugin);
}
