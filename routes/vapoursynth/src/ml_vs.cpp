// pushmpc.Enhance, backend "ml": PushFlow (RIFE) on the GPU through pmml (pmml/): ONNX Runtime with the best EP for
// the card (TensorRT-RTX on RTX, DirectML / AMD GPU / OpenVINO / QNN on Windows, MIGraphX on Linux AMD, CoreML on
// macOS) or ncnn on Vulkan. The output keeps the source's format (YUV 4:2:0, same bits); real frames are unchanged.
// Where pmml lives: the ml_runtime argument, else the MlRuntime setting, else PMML_RUNTIME, else <plugin dir>/pmml
// (ort/<flavor>/, eps/, models/, graphs/, ncnn-models/).
// Auto: engines/ml/ml_choice.h, the same for every player: what the runtime offers on this PC, each way with what it cost here, and the one search picks the way and the
// multiplier.
#include "../../../base/env.h"   // the one environment reader
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <format>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "VapourSynth4.h"
#include "backend.h"
#include "ml_backend.h"
#include "ml_choice.h"
#include "vs_content.h"
#include "pmml/upscale.h"
#include "../../../logic/auto/anime_sr.h"   // the anime upscalers: model table, costs, Auto's pick
#include "../../../logic/auto/step/film.h"   // a late film in playback: what gives way
#include "../../../platform/store/engine_costs.h"   // PlayerPreset
#include "platform.h"
#include "../../../engine/include/pushmpc/pm_data_root.h"   // pm::MlRuntimeDirA
#include "schedule.h"
#include "vslog.h"
#include "vs_pace.h"   // what every host shares, and the count of each pair

namespace pmvs {

namespace {

struct MInst {
    pmvs::Shown live;
    VSNode* node = nullptr;
    VSVideoInfo vi{}, inVi{};
    int k = 1;
    std::mutex lock;
    Pipeline<void*> pipe;
    VsPace pace;
    ml::MlBackend<void*> be;
    Cleaned<void*, portable::YuvView> clean;   // in front of it: film grain removal
    std::map<int64_t, SrcMeta> meta;
    uint64_t produced = 0, lastLogged = 0, srcErrors = 0;
    VSCore* core = nullptr;
    const VSAPI* api = nullptr;
    VSFrameContext* fc = nullptr;
    const VSFrame* curSrc = nullptr;
    SourceFrames held;
    pmvs::VsContent content;
    // the anime upscaler (pmml::Upscaler) on each source frame before frame generation; its result per source frame,
    // AnimeSR's carry restarts when the sources are not consecutive
    std::unique_ptr<pmml::Upscaler> up;
    // the colour PushFlow (and the upscaler) were made with, from the arguments or a guess: checked once against the
    // first real frame (no frame is read while the script loads: mpv gives a black dummy then)
    pmml::Options mlOpts; pmml::DeviceInfo mlOn; ml::Upscales ups;   // ... and what they run on
    int colMatrix = 1, colRange = 0, bits = 8;
    bool colourChecked = false;
    struct UpFrame { std::vector<uint16_t> p16[3]; std::vector<uint8_t> p8[3]; };
    std::map<int64_t, UpFrame> upFrames;
    int64_t upLast = -2;
    std::vector<uint16_t> upIn[3];
    double upMs = 0;
    // the output size stays the upscaler's for the clip: when the model failed, or the film does not keep up in playback
    // (step/film.h; only with playback=1, which mpv's script passes, never in an encode, where slower than real time is
    // normal), a cheaper model of the same scale runs, or a bicubic resize to that size, then the clip's own model again
    int upW = 0, upH = 0;
    bool upAuto = false, upPaused = false;
    int upModel = -1, upOwn = -1;              // the model running, the clip's own (Auto's pick)
    pmml::UpscaleOptions upOpts;
    std::string preset;                        // the user's Auto preset: its model ranks (AnimeSrStepDown)
    std::unique_ptr<pmml::Upscaler> upOwnUp;   // the clip's own model while a cheaper one runs (kept for the retry)
    // a late film in playback: the count gives way only where it is Auto's own
    pm::step::LateFilm late;
    bool realtime = false, kAuto = false;
    int64_t lateAt = -1;
    std::vector<float> upRows;                 // the bicubic's intermediate rows, kept across frames
};


// rows [0, n) through fn(begin, end), split over up to 8 threads (one when small)
template <class Fn> void MRows(int n, int perRow, Fn fn)
{
    const int hw = int(std::max(1u, std::thread::hardware_concurrency()));
    const int t = std::clamp(int((int64_t(n) * perRow) / 262144), 1, std::min(8, hw));
    if (t <= 1) { fn(0, n); return; }
    std::vector<std::thread> th;
    for (int i = 1; i < t; ++i) th.emplace_back(fn, n * i / t, n * (i + 1) / t);
    fn(0, n / t);
    for (auto& x : th) x.join();
}

// a plane resized with a separable bicubic (Catmull-Rom), 16-bit samples in and out, clamped to maxV. leftSited: the
// 4:2:0 chroma of MPEG-2 / H.264 / HEVC (horizontally co-sited with the left luma sample, vertically centred), else
// centre-aligned (luma). rows: the intermediate buffer, reused across calls
void MResize16(const uint16_t* src, ptrdiff_t sstride, int sw, int sh, uint16_t* dst, int dw, int dh, bool leftSited, int maxV, std::vector<float>& rows)
{
    struct Tap { int i[4]; float w[4]; };
    auto taps = [](int sn, int dn, bool left) {
        std::vector<Tap> t(static_cast<size_t>(dn));
        for (int x = 0; x < dn; ++x) {
            const double f = left ? ((2.0 * x + 0.5) * sn / dn - 0.5) / 2.0 : (x + 0.5) * sn / dn - 0.5;
            const int b = int(std::floor(f));
            const double u = f - b;
            const double w[4] = {((-0.5 * u + 1.0) * u - 0.5) * u, (1.5 * u - 2.5) * u * u + 1.0, ((-1.5 * u + 2.0) * u + 0.5) * u, (0.5 * u - 0.5) * u * u};
            for (int k = 0; k < 4; ++k) { t[size_t(x)].i[k] = std::clamp(b - 1 + k, 0, sn - 1); t[size_t(x)].w[k] = float(w[k]); }
        }
        return t;
    };
    const std::vector<Tap> tx = taps(sw, dw, leftSited), ty = taps(sh, dh, false);
    if (rows.size() < size_t(sh) * dw) rows.resize(size_t(sh) * dw);
    float* const R = rows.data();
    MRows(sh, dw, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const uint16_t* r = src + y * sstride;
            float* o = R + size_t(y) * dw;
            for (int x = 0; x < dw; ++x) { const Tap& t = tx[size_t(x)]; o[x] = t.w[0] * r[t.i[0]] + t.w[1] * r[t.i[1]] + t.w[2] * r[t.i[2]] + t.w[3] * r[t.i[3]]; }
        }
    });
    MRows(dh, dw, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const Tap& t = ty[size_t(y)];
            const float* r0 = R + size_t(t.i[0]) * dw; const float* r1 = R + size_t(t.i[1]) * dw;
            const float* r2 = R + size_t(t.i[2]) * dw; const float* r3 = R + size_t(t.i[3]) * dw;
            uint16_t* o = dst + size_t(y) * dw;
            for (int x = 0; x < dw; ++x) {
                const float v = t.w[0] * r0[x] + t.w[1] * r1[x] + t.w[2] * r2[x] + t.w[3] * r3[x];
                o[x] = uint16_t(std::clamp(int(std::lround(v)), 0, maxV));
            }
        }
    });
}

void MSetProps(MInst* d, const VSAPI* a, VSFrame* f, int64_t n, int kind) { SetTiming(a, a->getFramePropertiesRW(f), n, d->pipe.GridOf(), d->meta, d->inVi, kind); }

// Auto's anime upscaler gives way (step/film.h): a cheaper model of the same scale when one fits and opens, else the bicubic resize
void MModelDown(MInst* d, double fps)
{
    const std::string was = pm::stored::Bytes(pm::AnimeSrModel(d->upModel).id), counts = d->late.Counts();
    std::string note = "no cheaper model fits";
    const int next = pm::AnimeSrStepDown(pm::policy::OrderOf(d->preset).policy, d->upModel, unsigned(d->inVi.width), unsigned(d->inVi.height), unsigned(d->upW), unsigned(d->upH), fps, d->ups.card, d->ups.learned);
    d->late.StepGiven(pm::MonoS());
    if (next >= 0) {
        pmml::UpscaleOptions u = d->upOpts;
        const std::wstring id = pm::AnimeSrModel(next).id;
        u.model.assign(id.begin(), id.end());
        std::string ue;
        auto up = ml::CreateUpscaler(u, d->ups.on, &ue);
        if (up && up->outWidth() == d->upW && up->outHeight() == d->upH) {
            if (d->upModel == d->upOwn) d->upOwnUp = std::move(d->up);   // the clip's own model, kept for the retry
            d->up = std::move(up); d->upModel = next;
            Log("ml: anime upscaler (Auto) " + was + ": " + counts + ": the cheaper " + u.model + " from here");
            return;
        }
        note = "the cheaper " + u.model + " did not open (" + (up ? std::string("another output size") : ue) + ")";
    }
    d->upPaused = true;
    Log("ml: anime upscaler (Auto) " + was + ": " + counts + ": a bicubic resize from here (" + note + ")");
}

// output n is on its way: is the film late, and what gives way
void MLate(MInst* d, int64_t n)
{
    const Pos at = d->pipe.GridOf().Map(n);
    const double now = pm::MonoS(), fps = d->inVi.fpsNum > 0 && d->inVi.fpsDen > 0 ? double(d->inVi.fpsNum) / double(d->inVi.fpsDen) : 23.976;
    const bool next = at.src != d->lateAt;
    if (next && at.src != d->lateAt + 1 && d->late.Break(now)) Log("ml: a seek: the made pictures given up are back");
    d->lateAt = at.src;
    d->late.Picture({ .handoff = pm::Mono100ns() }, d->pipe.GridOf().Pts(at.src, at.sub));
    if (next) {
        d->late.Work((d->upW > 0 ? d->upMs : 0.0) + d->be.lastMs, 1000.0 / fps);
        const auto gives = d->late.Judge(now, d->kAuto ? d->pipe.GridOf().K(at.src) : 1, [d](std::string_view type, int) { return type == pm::step::kAnimeStep && d->upAuto && d->up && !d->upPaused; });
        if (const char* why = d->late.Kept()) Log(std::string("ml: the film is late, ") + why);
        if (gives == pm::step::LateFilm::Gives::Step) MModelDown(d, fps);
        else if (gives == pm::step::LateFilm::Gives::Pictures) Log(std::format("ml: {}: at most {} pictures a frame from here", d->late.Counts(), d->late.Most(d->k)));
    }
    d->be.most = d->late.Most(d->be.grid->K(at.src));
}

// the source frame through the anime upscaler; v then points at the upscaled planes (same bit depth, scale x the size)
bool MUpscale(MInst* d, int64_t s, portable::YuvView& v)
{
    auto it = d->upFrames.find(s);
    if (it == d->upFrames.end()) {
        if (s != d->upLast + 1 && d->up) d->up->reset();   // a seek: AnimeSR's carry starts again
        d->upLast = s;
        pmml::Frame in;
        for (int i = 0; i < 3; ++i) {
            const int w = i ? v.width / 2 : v.width, h = i ? v.height / 2 : v.height;
            if (v.bits > 8) { in.plane[i] = reinterpret_cast<const uint16_t*>(v.data[i]); in.stride[i] = v.stride[i] / 2; continue; }
            d->upIn[i].resize(size_t(w) * h);
            for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) d->upIn[i][size_t(y) * w + x] = v.data[i][y * v.stride[i] + x];
            in.plane[i] = d->upIn[i].data(); in.stride[i] = w;
        }
        MInst::UpFrame u;
        const int ow = d->upW, oh = d->upH;
        pmml::OutFrame out;
        for (int i = 0; i < 3; ++i) { const int w = i ? ow / 2 : ow, h = i ? oh / 2 : oh; u.p16[i].resize(size_t(w) * h); out.plane[i] = u.p16[i].data(); out.stride[i] = w; }
        std::string err;
        const auto t0 = std::chrono::steady_clock::now();
        bool ran = false;
        if ((d->up || d->upOwnUp) && (d->upPaused || d->upModel != d->upOwn) && !d->late.StepBack(pm::MonoS()).empty()) {
            d->upPaused = false;
            if (d->upOwnUp) { d->up = std::move(d->upOwnUp); d->upModel = d->upOwn; }   // back from the cheaper model
            if (d->up) d->up->reset();
            Log("ml: anime upscaler (Auto): the clip's own model again: there is room for it, or the film was at a break");
        }
        if (d->up && !d->upPaused) {
            ran = d->up->run(in, out, &err);
            if (!ran) { Log("ml: anime upscaler failed (" + err + "): a bicubic resize to " + std::to_string(ow) + "x" + std::to_string(oh) + " from now on"); d->up.reset(); }
        }
        if (!ran)   // a bicubic resize at the same output size (the clip's size is fixed)
            for (int i = 0; i < 3; ++i) {
                const int sw = i ? v.width / 2 : v.width, sh = i ? v.height / 2 : v.height;
                MResize16(in.plane[i], in.stride[i], sw, sh, u.p16[i].data(), i ? ow / 2 : ow, i ? oh / 2 : oh, i > 0, (1 << v.bits) - 1, d->upRows);
            }
        d->upMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (v.bits <= 8)
            for (int i = 0; i < 3; ++i) { u.p8[i].resize(u.p16[i].size()); for (size_t k = 0; k < u.p16[i].size(); ++k) u.p8[i][k] = uint8_t(u.p16[i][k]); u.p16[i].clear(); }
        it = d->upFrames.emplace(s, std::move(u)).first;
        while (d->upFrames.size() > 8) d->upFrames.erase(d->upFrames.begin());
    }
    const int ow = d->upW, oh = d->upH;
    for (int i = 0; i < 3; ++i) {
        const int w = i ? ow / 2 : ow;
        if (v.bits > 8) { v.data[i] = reinterpret_cast<const uint8_t*>(it->second.p16[i].data()); v.stride[i] = w * 2; }
        else { v.data[i] = it->second.p8[i].data(); v.stride[i] = w; }
    }
    v.width = ow; v.height = oh;
    return true;
}

void MBind(MInst* d)
{
    d->clean.source = [d](int64_t s, portable::YuvView& v) -> bool {
        const VSFrame* f = Hold(d->held, s, d->api->getFrameFilter(int(s), d->node, d->fc), d->api);
        if (!f) return false;
        d->content.Push(d->api, f, s);
        KeepMeta(d->meta, s, f, d->api);
        ReadPlanes(f, d->api, v);
        return true;
    };
    d->be.source = [d](int64_t s, portable::YuvView& v) -> bool {
        if (!d->clean.Picture(s, v)) return false;
        d->curSrc = d->held.at(s);
        if (d->upW > 0) return MUpscale(d, s, v);   // the model, or after it stopped the plain resize (the output size is fixed)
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
    d->be.tag = [d](int64_t pts, bool generated, void* f) { MSetProps(d, d->api, static_cast<VSFrame*>(f), d->pipe.GridOf().Index(pts), generated ? 1 : 0); };
}

// the colour PushFlow was made with against the first real frame's (once): made again when they differ. Under mpv the
// colour is not read while the script loads (a frame requested then is a black dummy), so it may be a guess.
void CheckColour(MInst* d, const VSAPI* a, VSFrameContext* fc, int64_t s)
{
    d->colourChecked = true;
    const VSFrame* f = a->getFrameFilter(int(s), d->node, fc);
    if (!f) return;
    const FrameCodes own = CodesOf(f, a);
    const int matrix = own.matrix >= 0 ? own.matrix : d->colMatrix, range = own.full >= 0 ? own.full : d->colRange;
    a->freeFrame(f);
    if (matrix == d->colMatrix && range == d->colRange) return;
    const float kr = matrix == 5 || matrix == 6 ? 0.299f : matrix == 9 ? 0.2627f : 0.2126f, kb = matrix == 5 || matrix == 6 ? 0.114f : matrix == 9 ? 0.0593f : 0.0722f;
    const pmml::Colour c = range ? pmml::Colour::full(d->bits, kr, kb) : pmml::Colour::limited(d->bits, kr, kb);
    pmml::Options o = d->mlOpts;
    o.colour = c;
    std::string err;
    auto ni = d->be.interp ? ml::Create(o, d->mlOn, &err) : nullptr;
    if (d->be.interp && !ni) { Log(std::format("ml: the first frame's colour (matrix {}, {} range) differs from the one assumed (matrix {}, {} range), but PushFlow could not be made again: {}", matrix, range ? "full" : "limited", d->colMatrix, d->colRange ? "full" : "limited", err)); return; }
    if (ni) d->be.interp = std::move(ni);
    if (d->up) {
        pmml::UpscaleOptions u = d->upOpts;
        u.colour = c;
        std::string ue;
        if (auto nu = ml::CreateUpscaler(u, d->ups.on, &ue)) { d->up = std::move(nu); d->upOpts = u; }
        else Log("ml: the anime upscaler keeps the assumed colour (" + ue + ")");
    }
    Log(std::format("ml: the first frame's colour (matrix {}, {} range) differs from the one assumed (matrix {}, {} range): PushFlow made again with it",
                    matrix, range ? "full" : "limited", d->colMatrix, d->colRange ? "full" : "limited"));
    d->mlOpts = o; d->colMatrix = matrix; d->colRange = range;
    d->be.fullRange = range != 0;   // HUD Lock's scale follows
}

const VSFrame* VS_CC MGetFrame(int n, int reason, void* inst, void** frameData, VSFrameContext* fc, VSCore* core, const VSAPI* a)
{
    auto* d = static_cast<MInst*>(inst);
    if (reason == arInitial) { RequestFrames(d, d->lock, n, frameData, fc, a); return nullptr; }
    if (reason == arError) { SourceFailed(d, d->lock, "ml", n, frameData[0]); return nullptr; }
    if (reason != arAllFramesReady) return nullptr;
    std::lock_guard<std::mutex> lk(d->lock);
    int64_t requestedFrom, requestedTo;
    if (!d->pace.Ready(d, n, frameData, fc, a, requestedFrom, requestedTo)) return nullptr;
    d->core = core; d->api = a; d->fc = fc;
    // the end of an unknown-length stream, found while playing (eof_guard.h): from here a clip of that many frames
    if (const int64_t end = ScanEnd(a, d->node, fc, requestedFrom, requestedTo); end >= 0 && end < d->pipe.SrcFrames()) {
        d->pipe.SetEnd(end);
        if (std::string e; !d->clean.End(end, e)) Log("ml: " + e);
        Log(std::format("ml: the stream ends after source frame {} ({} outputs)", end - 1, d->pipe.End()));
    }
    if (!d->colourChecked) CheckColour(d, a, fc, requestedFrom);
    if (n >= d->pipe.End()) {   // past it: fails, as the source's request did (mpv ends there)
        d->fc = nullptr; d->curSrc = nullptr;
        a->setFilterError(PastEnd(n).c_str(), fc);
        return nullptr;
    }
    auto r = d->pipe.Produce(n, requestedFrom, d->clean, 10000);
    FreeHeld(d->held, a, d->clean.Oldest());
    d->fc = nullptr; d->curSrc = nullptr;
    const VSFrame* const out = Answer(r, n, "ml", "ml", fc, core, a, [&](VSFrame* c) { MSetProps(d, a, c, n, 2); });
    if (!r.ok) return nullptr;
    if (d->realtime) MLate(d, n);
    if (++d->produced - d->lastLogged >= 2400) {
        d->lastLogged = d->produced;
        const auto st = d->be.interp ? d->be.interp->stats() : pmml::Stats{};
        Log(std::format("ml: {} frames out, {} generated, {} cuts, {} held pairs; last pair {:.1f} ms (network {:.1f} ms, rebuild {:.1f} ms)", d->produced, d->be.generated,
                        d->be.cuts, d->be.heldPairs, d->be.lastMs, st.netMs, st.synthMs));
    }
    return out;
}

void VS_CC MFree(void* inst, VSCore*, const VSAPI* a)
{
    auto* d = static_cast<MInst*>(inst);
    {
        std::lock_guard<std::mutex> lk(d->lock);
        d->pipe.ClearWith([a](void* f) { a->freeFrame(static_cast<const VSFrame*>(f)); });
        FreeHeld(d->held, a);
        Log(std::format("ml: instance closed after {} frames; {} held pairs (the nearer real frame, no generator)",
            d->produced, d->be.heldPairs) + "; " + pm::PacingText(d->pipe.Count().pacing));
    }
    a->freeNode(d->node);
    delete d;
}

} // namespace

// VFG-EMA's off switch: the unlock DmlVfg Off (environment PUSHMPC_DISABLE_DMLVFG=1 or Unlocks DmlVfg = 0)
bool MlVfgSwitchedOff() { return ReadUnlockSetting(pmu::Unlock::DmlVfg) == pmu::UnlockMode::Off; }

// what MlCreate asks for a clip of this size and rate; get: the arguments (Enhance's, or SelectBackend's)
static ml::Ask AskOf(const PortableSettings& ps, int w, int h, double fps, double displayHz, int fullscreen, const std::function<std::string(const char*)>& get, bool vfgOnly)
{
    return { { pm::PortableFactsFor(true, ps.smoother, fps, displayHz, h, fullscreen, true, fullscreen == 1 ? 0.0 : -1.0, pm::PortableCosts{}, VrrActive), ps.preset, pm::kRouteVsMl },
             w, h, get("ml_backend"), get("ml_tier"), ps.flowOnce, ps.fgMethod, MlVfgSwitchedOff(), vfgOnly };
}
// the multiplier this engine would run a clip at (1: it makes no added pictures): the nvidia backend's Auto compares it with its own optical-flow tier on GPUs without VFG
// (backend.h PickInterp). vfgOnly: VFG-EMA alone (macOS Auto puts it ahead of VideoToolbox); fits: that many keep up here
int MlMultiplier(const std::string& runtimeDir, const PortableSettings& ps, int w, int h, double fps, double displayHz, const std::function<std::string(const char*)>& get, bool vfgOnly, bool* fits)
{
    std::string why; const ml::Ask ask = AskOf(ps, w, h, fps, displayHz, -1, get, vfgOnly);
    const pm::PortablePlan plan = ml::Choose(ask, ml::Ways(ask, ml::Look(runtimeDir, w, h, get("ml_vfg_weights")), pm::cost_file::Load(), why)).plan;
    if (fits) *fits = plan.k > 1 && plan.costMs <= plan.budgetMs;
    return plan.k;
}

bool MlRuntimePresent(const std::string& dir)
{
    if (dir.empty()) return false;
    if (FILE* f = std::fopen((dir + "/graphs/synth-yuv.onnx").c_str(), "rb")) { std::fclose(f); return true; }
    return false;
}

// the ml_runtime argument, else pm::MlRuntimeFolder's one order (a folder holding pmml's graphs; Setup's per-user folder
// is among its data roots: Windows <LOCALAPPDATA>\PushMPC\pmml, Linux / macOS $XDG_DATA_HOME then ~/.local/share)
std::string MlRuntimeDir(const VSMap* in, const VSAPI* a)
{
    const std::string d = in ? ArgS(in, a, "ml_runtime") : std::string();
    return d.empty() ? pm::MlRuntimeDirA(pm::GraphMarks(), LoadPortableSettings().runtime) : d;
}

// false only with vfgOnly when VFG-EMA cannot run this clip (no measurement of it at this size, none that fits at the
// clip's rate, or its sessions fail): nothing is set on out and the node is still the caller's (pushmpc_vs.cpp then
// asks Auto again without VFG-EMA: VideoToolbox on a Mac), never the unmeasured PushFlow Fast
bool MlCreate(const VSMap* in, VSMap* out, VSCore* core, const VSAPI* a, VSNode* node, const std::string& why, bool vfgOnly)
{
    auto fail = [&](const std::string& m) { Log("ml: create failed: " + m); a->freeNode(node); a->mapSetError(out, ("pushmpc.Enhance (ml): " + m).c_str()); return true; };
    auto decline = [&](const std::string& m) { Log("ml: VFG-EMA not used for this clip: " + m); return false; };
    Log("backend: " + why);
    // the declared rate is replaced by the one measured on this stream by an earlier instance (vs_content.h)
    VSVideoInfo viM = *a->getVideoInfo(node);
    std::string rateNote; const std::string cdKey = pmvs::ApplyMeasuredRate(viM, &rateNote);
    if (!rateNote.empty()) Log(rateNote);
    const pmvs::StreamMemo cdMemo = pmvs::Recall(cdKey);
    const VSVideoInfo* vi = &viM;
    const std::string rt = MlRuntimeDir(in, a);
    if (!MlRuntimePresent(rt)) return fail("no pmml runtime (graphs/synth-yuv.onnx) in '" + rt + "'");
    const int w = vi->width, h = vi->height, bits = vi->format.bitsPerSample;
    const double srcFps = pmvs::RateOf(viM);   // viM: ApplyMeasuredRate above (P791: = pmvs::RunFps, which Choose's estimate uses)
    int err = 0;
    const double displayHz = a->mapGetFloat(in, "display_fps", 0, &err);
    // playback (mpv's script passes playback=1): Auto's anime pick is checked against real time; an encode never is (an
    // encode may pass display_fps for its frame rate)
    int errPlayback = 0;
    const bool realtime = a->mapGetInt(in, "playback", 0, &errPlayback) != 0 && !errPlayback;
    const PortableSettings ps = PortableSettingsWith([&](const char* n) { return ArgS(in, a, n); }, pm::kRouteVsMl);   // the settings, then the arguments (smoother: the argument alone)
    const std::function<std::string(const char*)> get = [&](const char* n) { return ArgS(in, a, n); };
    const ml::Upscales ups = ml::UpscalesOn(pmml::listDevices(rt, &rateNote), get("ml_backend"), pm::cost_file::Load());
    // the anime upscaler (upscaler=anime [anime_model=<id>], or upscaler=auto with animation=on): enlarged pictures only
    const std::string upArg = ArgS(in, a, "upscaler"), modelArg = ArgS(in, a, "anime_model"), animArg = ArgS(in, a, "animation");
    const bool animeAsked = upArg == "anime" || upArg == "Anime";
    const bool animeAuto = (upArg.empty() || upArg == "auto" || upArg == "Auto") && (animArg == "on" || animArg == "1" || (animArg.empty() && cdMemo.cls == 1));   // or measured drawn (vs_content.h)
    int dispW = 0, dispH = 0;
    { int e1 = 0, e2 = 0; dispW = int(a->mapGetInt(in, "display_w", 0, &e1)); dispH = int(a->mapGetInt(in, "display_h", 0, &e2)); if (e1 || e2) dispW = dispH = 0; }
    int animeModel = -1;
    std::string animeNote;
    // Auto on HDR (PQ / HLG, the first frame's _Transfer): this plugin feeds the model the decoded planes, i.e. PQ / HLG
    // code values, not the SDR pictures it is trained on: left out (content_detect.h AutoAnimeSrTakesTransfer)
    // No frame is read here: under mpv a frame requested while the script loads is a black dummy, and it stayed in the
    // cache in front of the end guard (Homebrew Intel: a black first output). The colour comes from the arguments
    // (pushmpc.lua passes mpv's video-params), else a guess (schedule.h GuessColour), and MGetFrame checks it against the
    // first real frame (CheckColour: PushFlow is made again when it differs).
    const int64_t argMatrix = ArgI(in, a, "matrix", -1), argTransfer = ArgI(in, a, "transfer", -1), argRange = ArgI(in, a, "range", -1);
    const Colour col = ColourFromProps(GuessColour(uint32_t(w), uint32_t(h), bits), argMatrix, argMatrix >= 0, argTransfer, argTransfer >= 0, -1, false, argRange, argRange >= 0);
    bool hdrOut = animeAuto && !animeAsked && !pushmpc::content::AutoAnimeSrTakesTransfer(pushmpc::content::AnimeSrFeed::CodedPlanes, int(col.transfer));
    if (hdrOut) animeNote = "not used: an HDR source (Auto: the model would see PQ / HLG code values)";
    else if (animeAsked || animeAuto) {
        const double scale = dispW > 0 && dispH > 0 ? std::min(double(dispW) / w, double(dispH) / h) : (animeAsked ? 2.0 : 0.0);
        if (!ups.there) animeNote = "not used: the runtime lists no GPU";
        else if (scale > 1.05 && h <= 1080) {
            const int forced = modelArg.empty() ? -1 : pm::AnimeSrModelIndex(std::wstring(modelArg.begin(), modelArg.end()));
            // upscaler=anime with no model inside the share: the lightest one, over the budget (pinned values win)
            const auto pick = pm::PickAnimeSrOrLightest(pm::policy::OrderOf(ps.preset).policy, unsigned(w), unsigned(h), unsigned(w * scale), unsigned(h * scale), srcFps, false, ups.card, ups.learned, forced, animeAsked);
            animeModel = pick.model;
            animeNote = std::string(pick.note.begin(), pick.note.end());   // ASCII labels
        } else animeNote = "not used: the picture is not enlarged (display_w / display_h) or above 1080 lines";
    }

    pmml::Options o;
    o.runtimeDir = rt;
    o.modelsDir = ArgS(in, a, "ml_models").empty() ? rt + "/models" : ArgS(in, a, "ml_models");
    o.graphsDir = rt + "/graphs";
    o.ncnnModelsDir = rt + "/ncnn-models";
    o.cacheDir = rt;
    o.width = w; o.height = h;
    // colour: col above (no frame is read while the script loads); matrix 5/6 BT.601, 9 BT.2020, else BT.709
    const int matrix = int(col.matrix), range = col.range == 2 ? 1 : 0;
    const float kr = matrix == 5 || matrix == 6 ? 0.299f : matrix == 9 ? 0.2627f : 0.2126f, kb = matrix == 5 || matrix == 6 ? 0.114f : matrix == 9 ? 0.0593f : 0.0722f;
    o.colour = range ? pmml::Colour::full(bits, kr, kb) : pmml::Colour::limited(bits, kr, kb);

    // line-art protection (anime round 5, pmml synth_line): ml_line_art=1 (off unless asked: the held-share gate of the
    // portable path decides it after the anime-g22 merge)
    o.lineArt = ps.lineArt;
    std::unique_ptr<pmml::Upscaler> up;
    pmml::UpscaleOptions upOpts;
    if (animeModel >= 0) {
        pmml::UpscaleOptions u;
        u.runtimeDir = rt; u.graphsDir = rt + "/graphs"; u.cacheDir = rt; u.backend = ups.on.backend;
        const std::wstring id = pm::AnimeSrModel(animeModel).id;
        u.model = std::string(id.begin(), id.end());
        u.io = pmml::UpscaleIo::Yuv420; u.colour = o.colour; u.width = w; u.height = h;
        std::string ue;
        up = ml::CreateUpscaler(u, ups.on, &ue);
        upOpts = u;
        if (up) { o.width = up->outWidth(); o.height = up->outHeight(); Log("ml: anime upscaler " + animeNote + "; " + up->describe()); }
        else Log("ml: anime upscaler not used (" + ue + ")");
    } else if (!animeNote.empty()) Log("ml: anime upscaler " + animeNote);
    auto made = std::make_unique<MInst>();
    made->pace.Begin(in, a, *vi, "ml");
    o.vfgWeights = get("ml_vfg_weights"); if (o.vfgWeights.empty()) o.vfgWeights = pmml::vfgEmaFindWeights(rt);
    ml::Opened got = ml::Open(AskOf(ps, o.width, o.height, srcFps, err ? 0.0 : displayHz, int(ArgI(in, a, "display_fs", -1)), get, vfgOnly), ml::Look(rt, o.width, o.height, o.vfgWeights), o, made->pace.plan, [](const std::string& line) { Log(line); });
    if (!got.on && vfgOnly) return decline(got.why);
    if (!got.on && !got.none && !up) return fail(got.why);
    if (!got.on && !up) { Log("ml: x1 (" + got.why + ")"); PassOn(ps, "ml", in, out, core, a, node); return true; }
    const int k = got.on ? made->pace.plan.Nominal() : 1; const bool flowOnce = got.way.runs.flowOnce;
    Log("ml: " + got.why);
    if (got.on) { o.backend = got.way.runs.backend; o.tier = got.way.runs.tier; o.vfgVariant = got.way.runs.variant; Log("ml: " + got.on->describe() + (flowOnce ? "; flow once" : "; network per timestep")); }

    MInst* const d = made.release();
    d->mlOn = got.way.on; d->ups = ups;
    d->node = node = GuardUnknownLength(node, core, a);   // mpv's unknown-length source (eof_guard.h); not on the pass-through paths above
    d->inVi = *vi;
    d->content.Init(cdKey, *vi, cdMemo.cls, cdMemo.cg);
    d->k = k;
    d->vi = *vi;
    if (up) { d->vi.width = d->upW = up->outWidth(); d->vi.height = d->upH = up->outHeight(); d->up = std::move(up); d->upAuto = animeAuto && !animeAsked; d->upModel = d->upOwn = animeModel; d->upOpts = upOpts; }
    pm::PlayerPreset::Is(ps.preset);
    d->preset = ps.preset; d->realtime = realtime; d->kAuto = ps.smoother <= 0;
    d->late = pm::step::LateFilm(pm::policy::OrderOf(d->preset));
    if (const auto& ask = d->pace.plan.ask) d->late.Shown(ask->facts.displayHz, ask->facts.fps, ask->facts.vrr == 1);
    const Rational outFps = SetRate(d->vi, *vi, k, d->pace.Most(k));
    d->be.interp = std::move(got.on);
    d->mlOpts = o; d->colMatrix = matrix; d->colRange = range; d->bits = bits;
    d->be.bits = bits;
    d->be.flowOnce = flowOnce;
    // HUD Lock: the setting (HudLock), then the argument
    d->be.hudLock = hudlock::FromTri(ps.hudLock);
    d->be.fullRange = range != 0;
    d->pipe.Init(k, vi->numFrames, SrcDur100ns(vi->fpsNum, vi->fpsDen));
    d->pipe.Reset();
    d->be.grid = &d->pipe.GridOf();
    d->pace.Start(d);
    MBind(d);
    OpenCleaned(d, ps, *vi, "ml");
    Log(std::format("HUD Lock: {}", hudlock::ModeName(d->be.hudLock)));
    Log(std::format("ml: output YUV 4:2:0 {}-bit {}x{} at {}/{} fps (x{}); held-pair bypass <= {} code", bits, d->vi.width, d->vi.height, outFps.num, outFps.den, k, kHeldPairMaxCodes));
    Publish(d, "ml", out, MGetFrame, MFree, core, a);
    return true;
}

} // namespace pmvs
