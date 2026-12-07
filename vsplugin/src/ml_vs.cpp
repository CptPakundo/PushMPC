// pushmpc.Enhance, backend "ml": PushFlow (RIFE) on the GPU through pmml (pmml/): ONNX Runtime with the best EP for
// the card (TensorRT-RTX on RTX, DirectML / AMD GPU / OpenVINO / QNN on Windows, MIGraphX on Linux AMD, CoreML on
// macOS) or ncnn on Vulkan. The output keeps the source's format (YUV 4:2:0, same bits); real frames are unchanged.
// Where pmml lives: the ml_runtime argument, else the MlRuntime setting, else PMML_RUNTIME, else <plugin dir>/pmml
// (ort/<flavor>/, eps/, models/, graphs/, ncnn-models/, pmml-autobench.json written by `pmml_cli auto`).
// Auto: pmml's measured candidates for this card and size (the autobench cache) decide the backend, the tier, flow once
// and the multiplier within the frame budget; with no measurement yet: the first GPU EP found, Fast, x2.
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
#include "vs_content.h"
#include "pmml/upscale.h"
#include "../../filter/src/PushMpcAnimeSr.h"   // the anime upscalers: model table, costs, Auto's pick
#include "../../filter/src/PushMpcAnimeKeepUp.h"   // ... whether Auto's pick keeps up in playback
#include "platform.h"
#include "pmml/autobench.h"
#include "pmml/vfg_ema.h"
#include "schedule.h"
#include "vslog.h"
#include "eof_guard.h"   // mpv's unknown-length source: its end becomes a known one

namespace pmvs {

namespace {

struct MMeta { int64_t durNum = 0, durDen = 0; };

struct MInst {
    VSNode* node = nullptr;
    VSVideoInfo vi{}, inVi{};
    int k = 1;
    std::mutex lock;
    Pipeline<void*> pipe;
    ml::MlBackend<void*> be;
    std::map<int64_t, MMeta> meta;
    uint64_t produced = 0, lastLogged = 0, srcErrors = 0;
    VSCore* core = nullptr;
    const VSAPI* api = nullptr;
    VSFrameContext* fc = nullptr;
    const VSFrame* curSrc = nullptr;
    const VSFrame* lastSrc = nullptr;   // the newest source frame (a reference): props for the outputs an end settles (eof_guard.h)
    std::vector<const VSFrame*> held;
    pmvs::VsContent content;
    // the anime upscaler (pmml::Upscaler) on each source frame before frame generation; its result per source frame
    // (the repair asks for a frame more than once), AnimeSR's carry restarts when the sources are not consecutive
    std::unique_ptr<pmml::Upscaler> up;
    // the colour PushFlow (and the upscaler) were made with, from the arguments or a guess: checked once against the
    // first real frame (no frame is read while the script loads: mpv gives a black dummy then)
    pmml::Options mlOpts;
    int colMatrix = 1, colRange = 0, bits = 8;
    bool colourChecked = false;
    struct UpFrame { std::vector<uint16_t> p16[3]; std::vector<uint8_t> p8[3]; };
    std::map<int64_t, UpFrame> upFrames;
    int64_t upLast = -2;
    std::vector<uint16_t> upIn[3];
    double upMs = 0;
    // the output size stays the upscaler's for the clip: when the model failed, or Auto's pick does not keep up in
    // playback (PushMpcAnimeKeepUp.h; only with playback=1, which mpv's script passes, never in an encode, where slower
    // than real time is normal), a bicubic resize to that size runs instead for the back-off (a real trip: a cheaper model
    // of the same scale when one fits), then the clip's own model again
    int upW = 0, upH = 0;
    bool upAuto = false, upRealtime = false, upPaused = false;
    int upModel = -1, upOwn = -1;              // the model running, the clip's own (Auto's pick)
    pmml::UpscaleOptions upOpts;
    std::unique_ptr<pmml::Upscaler> upOwnUp;   // the clip's own model while a cheaper one runs (kept for the retry)
    pm::AnimeKeepUp upGuard;
    std::vector<float> upRows;                 // the bicubic's intermediate rows, kept across frames
};

double MNowS() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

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

std::string MArg(const VSMap* in, const VSAPI* a, const char* key)
{
    int err = 0;
    const char* v = a->mapGetData(in, key, 0, &err);
    return err || !v ? std::string() : std::string(v);
}
int64_t MArgI(const VSMap* in, const VSAPI* a, const char* key, int64_t def)
{
    int err = 0;
    const int64_t v = a->mapGetInt(in, key, 0, &err);
    return err ? def : v;
}

void MSetProps(MInst* d, const VSAPI* a, VSFrame* f, int64_t n, int kind)
{
    VSMap* p = a->getFramePropertiesRW(f);
    const int64_t s = n / d->k;
    auto it = d->meta.find(s);
    const int64_t dn = it != d->meta.end() && it->second.durNum > 0 ? it->second.durNum : d->inVi.fpsDen;
    const int64_t dd = it != d->meta.end() && it->second.durNum > 0 ? it->second.durDen : d->inVi.fpsNum;
    const Rational dur = OutputDuration(dn, dd, d->k);
    if (dur.num > 0) { a->mapSetInt(p, "_DurationNum", dur.num, maReplace); a->mapSetInt(p, "_DurationDen", dur.den, maReplace); }
    a->mapSetInt(p, "PushMPCFrameKind", kind, maReplace);
    a->mapSetInt(p, "PushMPCSource", s, maReplace);
}

// Auto's pick in playback that does not keep up (PushMpcAnimeKeepUp.h; its cost was a prior, card 1.0): a trip pauses
// the model for the back-off (the bicubic resize; a real trip: a cheaper model of the same scale when one fits and
// opens), then the clip's own model runs again
void MKeepUp(MInst* d, int64_t s, int srcW, int srcH)
{
    const double fps = d->inVi.fpsNum > 0 && d->inVi.fpsDen > 0 ? double(d->inVi.fpsNum) / double(d->inVi.fpsDen) : 23.976, frameMs = 1000.0 / fps;
    const pm::AnimeKeepUp::Trip trip = d->upGuard.FeedMs(d->upMs, frameMs, double(s) / fps, MNowS());
    if (trip == pm::AnimeKeepUp::Trip::None) return;
    const std::wstring wasW = pm::AnimeSrModel(d->upModel).id;
    const std::string was(wasW.begin(), wasW.end());
    const std::string counts = std::format("{} of the last {} frames ({:.1f} s) over a source frame (median of those {:.1f} ms of {:.1f})", d->upGuard.LastLate(), d->upGuard.LastSeen(),
                                           d->upGuard.LastWindowS(), d->upGuard.LastMedianMs(), frameMs);
    const std::string kind = std::format("trip {}, {}", d->upGuard.Trips(), trip == pm::AnimeKeepUp::Trip::Real ? "the long wait" : "transient");
    const double wait = d->upGuard.LastWaitS();
    std::string note = "no cheaper model fits";
    if (trip == pm::AnimeKeepUp::Trip::Real) {
        const int next = pm::AnimeSrStepDown(d->upModel, d->upGuard.OnTimeMs(), unsigned(srcW), unsigned(srcH), unsigned(d->upW), unsigned(d->upH), fps);
        if (next >= 0) {
            pmml::UpscaleOptions u = d->upOpts;
            const std::wstring id = pm::AnimeSrModel(next).id;
            u.model.assign(id.begin(), id.end());
            std::string ue;
            auto up = pmml::Upscaler::create(u, &ue);
            if (up && up->outWidth() == d->upW && up->outHeight() == d->upH) {
                if (d->upModel == d->upOwn) d->upOwnUp = std::move(d->up);   // the clip's own model, kept for the retry
                d->up = std::move(up); d->upModel = next;
                d->upGuard.ModelChanged();
                Log("ml: anime upscaler (Auto) " + was + ": " + counts + std::format(": the cheaper {} for {:.0f} s, then the clip's own model again ({})", u.model, wait, kind));
                return;
            }
            note = "the cheaper " + u.model + " did not open (" + (up ? std::string("another output size") : ue) + ")";
        }
    }
    d->upPaused = true;
    Log("ml: anime upscaler (Auto) " + was + ": " + counts + std::format(": a bicubic resize for {:.0f} s{}, then the clip's own model again ({})", wait,
                                                                     trip == pm::AnimeKeepUp::Trip::Real ? " (" + note + ")" : std::string(), kind));
}

// the source frame through the anime upscaler; v then points at the upscaled planes (same bit depth, scale x the size)
bool MUpscale(MInst* d, int64_t s, portable::YuvView& v)
{
    auto it = d->upFrames.find(s);
    if (it == d->upFrames.end()) {
        if (s != d->upLast + 1) {   // a seek: AnimeSR's carry starts again, the keep-up check's warm-up too
            if (d->up) d->up->reset();
            d->upGuard.Restart();
        }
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
        if ((d->up || d->upOwnUp) && (d->upPaused || d->upModel != d->upOwn) && d->upGuard.RetryDue(MNowS())) {
            d->upPaused = false;
            if (d->upOwnUp) { d->up = std::move(d->upOwnUp); d->upModel = d->upOwn; d->upGuard.ModelChanged(); }   // back from the cheaper model
            if (d->up) d->up->reset();
            Log("ml: anime upscaler (Auto): tried again after the wait (trip " + std::to_string(d->upGuard.Trips()) + " of " + std::to_string(pm::AnimeKeepUp::kMaxTrips) + " so far)");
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
        if (ran && d->upAuto && d->upRealtime) MKeepUp(d, s, v.width, v.height);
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
    d->be.source = [d](int64_t s, portable::YuvView& v) -> bool {
        const VSFrame* f = d->api->getFrameFilter(int(s), d->node, d->fc);
        if (!f) return false;
        d->held.push_back(f);
        d->content.Push(d->api, f, s);
        d->curSrc = f;
        if (d->lastSrc) d->api->freeFrame(d->lastSrc);
        d->lastSrc = d->api->addFrameRef(f);
        const VSMap* p = d->api->getFramePropertiesRO(f);
        int e1 = 0, e2 = 0;
        MMeta m; m.durNum = d->api->mapGetInt(p, "_DurationNum", 0, &e1); m.durDen = d->api->mapGetInt(p, "_DurationDen", 0, &e2);
        if (e1 || e2) m = {};
        d->meta[s] = m;
        while (d->meta.size() > 64) d->meta.erase(d->meta.begin());
        for (int i = 0; i < 3; ++i) { v.data[i] = d->api->getReadPtr(f, i); v.stride[i] = d->api->getStride(f, i); }
        v.width = d->api->getFrameWidth(f, 0); v.height = d->api->getFrameHeight(f, 0);
        v.bits = d->api->getVideoFrameFormat(f)->bitsPerSample;
        if (d->upW > 0) return MUpscale(d, s, v);   // the model, or after it stopped the plain resize (the output size is fixed)
        return true;
    };
    d->be.alloc = [d](portable::YuvOut& o, void*& h) -> bool {
        VSFrame* f = d->api->newVideoFrame(&d->vi.format, d->vi.width, d->vi.height, d->curSrc, d->core);
        if (!f) return false;
        for (int i = 0; i < 3; ++i) { o.data[i] = d->api->getWritePtr(f, i); o.stride[i] = d->api->getStride(f, i); }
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
    const VSMap* p = a->getFramePropertiesRO(f);
    int e = 0, matrix = d->colMatrix, range = d->colRange;
    // mpv's vf_vapoursynth sets _ColorSpace (AVColorSpace, the same H.273 codes), not _Matrix
    int64_t m = a->mapGetInt(p, "_Matrix", 0, &e);
    if (e) m = a->mapGetInt(p, "_ColorSpace", 0, &e);
    if (!e && m != 2) matrix = int(m);
    const int64_t r = a->mapGetInt(p, "_Range", 0, &e);   // VapourSynth R82+: 1 full, 0 limited
    if (!e) range = r == 1 ? 1 : 0;
    else { const int64_t c = a->mapGetInt(p, "_ColorRange", 0, &e); if (!e) range = c == 0 ? 1 : 0; }   // older: 0 full
    a->freeFrame(f);
    if (matrix == d->colMatrix && range == d->colRange) return;
    const float kr = matrix == 5 || matrix == 6 ? 0.299f : matrix == 9 ? 0.2627f : 0.2126f, kb = matrix == 5 || matrix == 6 ? 0.114f : matrix == 9 ? 0.0593f : 0.0722f;
    const pmml::Colour c = range ? pmml::Colour::full(d->bits, kr, kb) : pmml::Colour::limited(d->bits, kr, kb);
    pmml::Options o = d->mlOpts;
    o.colour = c;
    std::string err;
    auto ni = pmml::Interpolator::create(o, &err);
    if (!ni) { Log(std::format("ml: the first frame's colour (matrix {}, {} range) differs from the one assumed (matrix {}, {} range), but PushFlow could not be made again: {}", matrix, range ? "full" : "limited", d->colMatrix, d->colRange ? "full" : "limited", err)); return; }
    d->be.interp = std::move(ni);
    if (d->up) {
        pmml::UpscaleOptions u = d->upOpts;
        u.colour = c;
        std::string ue;
        if (auto nu = pmml::Upscaler::create(u, &ue)) { d->up = std::move(nu); d->upOpts = u; }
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
    if (reason == arInitial) {
        int64_t from, to;
        int64_t ends = 0;
        { std::lock_guard<std::mutex> lk(d->lock); d->pipe.Requests(n, from, to); ends = d->pipe.SrcFrames() * d->k; }
        // past the end found while playing (eof_guard.h): nothing to request, so the output fails here; a getFrame that
        // returns nothing without an error and without requests is fatal to VapourSynth (vsplugin-gpu 46008569437)
        if (n >= ends || from > to) { a->setFilterError(PastEnd(n).c_str(), fc); return nullptr; }
        frameData[0] = PackRange(from, to);
        for (int64_t i = from; i <= to; ++i) a->requestFrameFilter(int(i), d->node, fc);
        return nullptr;
    }
    if (reason == arError) {
        std::lock_guard<std::mutex> lk(d->lock);
        { int64_t rf, rt; UnpackRange(frameData[0], rf, rt); LogSourceError("ml", n, rf, d->srcErrors); }
        return nullptr;
    }
    if (reason != arAllFramesReady) return nullptr;
    int64_t requestedFrom, requestedTo; UnpackRange(frameData[0], requestedFrom, requestedTo);
    std::lock_guard<std::mutex> lk(d->lock);
    d->core = core; d->api = a; d->fc = fc;
    // the end of an unknown-length stream, found while playing (eof_guard.h): from here a clip of that many frames
    if (const int64_t end = ScanEnd(a, d->node, fc, requestedFrom, requestedTo); end >= 0 && end < d->pipe.SrcFrames()) {
        d->pipe.SetEnd(end);
        std::string e;
        d->curSrc = d->lastSrc;   // the outputs it settles take the last frame's props (mpv reads _MP_IMAGE from every one)
        const bool ended = d->be.End(end, e);
        d->curSrc = nullptr;
        if (!ended) Log(std::format("ml: the stream's end at source frame {}: {}", end, e));
        else Log(std::format("ml: the stream ends after source frame {} ({} outputs)", end - 1, end * d->k));
    }
    if (!d->colourChecked) CheckColour(d, a, fc, requestedFrom);
    if (n >= d->pipe.SrcFrames() * d->k) {   // past it: fails, as the source's request did (mpv ends there)
        for (const VSFrame* f : d->held) a->freeFrame(f); d->held.clear(); d->fc = nullptr; d->curSrc = nullptr;
        a->setFilterError(PastEnd(n).c_str(), fc);
        return nullptr;
    }
    auto r = d->pipe.Produce(n, requestedFrom, d->be, 10000);
    for (const VSFrame* f : d->held) a->freeFrame(f);
    d->held.clear();
    d->fc = nullptr; d->curSrc = nullptr;
    if (!r.ok) {
        Log(std::format("ml: frame {}: {}", n, r.err));
        a->setFilterError(("pushmpc.Enhance (ml): " + r.err).c_str(), fc);
        return nullptr;
    }
    const VSFrame* out = nullptr;
    if (!r.repeated) out = a->addFrameRef(static_cast<const VSFrame*>(r.frame));
    else {
        VSFrame* c = a->copyFrame(static_cast<const VSFrame*>(r.frame), core);
        MSetProps(d, a, c, n, 2);
        out = c;
    }
    if (++d->produced - d->lastLogged >= 2400) {
        d->lastLogged = d->produced;
        const auto st = d->be.interp->stats();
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
        if (d->lastSrc) { a->freeFrame(d->lastSrc); d->lastSrc = nullptr; }
        const auto& rc = d->be.repairCounts;
        Log(std::format("ml: instance closed after {} frames; {} held pairs (the nearer real frame, no generator); held-drawing repair: {} frames, {} parts on {} pairs ({} by phase map), {:.1f} ms a frame, spans gated {}, over budget {}",
            d->produced, d->be.heldPairs, rc.frames, rc.parts, rc.pairs, rc.mapRuns, rc.frames ? rc.ms / double(rc.frames) : 0.0, rc.gated, rc.overBudget));
    }
    a->freeNode(d->node);
    delete d;
}

std::string Env(const char* n) { const char* v = std::getenv(n); return v ? v : ""; }

// the measurements of this size in the autobench cache (any card entry; `pmml_cli auto` writes one per card + driver)
std::vector<pmml::ProbeResult> CachedResults(const std::string& file, int w, int h)
{
    std::vector<pmml::ProbeResult> r;
    const std::string suffix = " " + std::to_string(w) + "x" + std::to_string(h);
    std::string text;
    if (FILE* f = std::fopen(file.c_str(), "rb")) {
        char buf[4096];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
        std::fclose(f);
    }
    for (size_t p = 0; (p = text.find(suffix + "\"", p)) != std::string::npos; ++p) {
        const size_t q = text.rfind('"', p);
        if (q == std::string::npos) continue;
        const std::string key = text.substr(q + 1, p + suffix.size() - q - 1);
        if (pmml::cacheLoad(file, key, &r)) return r;
    }
    return r;
}

} // namespace

// the multiplier pmml's measured candidates reach for this clip (the autobench cache): -1 = not measured, 0 = none fits;
// the nvidia backend's Auto compares it with its own optical-flow tier on GPUs without VFG (backend.h PickInterp)
// vfgOnly: VFG-EMA's candidates alone (tiers vfg*; macOS Auto puts it ahead of VideoToolbox when it fits, backend.h)
static void KeepVfg(std::vector<pmml::ProbeResult>* r)
{
    r->erase(std::remove_if(r->begin(), r->end(), [](const pmml::ProbeResult& x) { return x.candidate.tier.rfind("vfg", 0) != 0; }), r->end());
}

// VFG-EMA's off switch (backend.h VfgEmaSwitchedOff): environment PUSHMPC_DISABLE_DMLVFG=1 or Unlocks DmlVfg = 0
bool MlVfgSwitchedOff() { return VfgEmaSwitchedOff(Env("PUSHMPC_DISABLE_DMLVFG"), ReadUnlockSetting("DmlVfg")); }
// ... drops its candidates from Auto's measurements
static void DropVfg(std::vector<pmml::ProbeResult>* r)
{
    r->erase(std::remove_if(r->begin(), r->end(), [](const pmml::ProbeResult& x) { return x.candidate.tier.rfind("vfg", 0) == 0; }), r->end());
}
static void DropVfgWhenOff(std::vector<pmml::ProbeResult>* r) { if (MlVfgSwitchedOff()) DropVfg(r); }
// Auto (not pinned) under the policy: only vfg* rows that passed the correctness gate (backend.h VfgGatePassed)
static void DropVfgNotGated(std::vector<pmml::ProbeResult>* r)
{
    r->erase(std::remove_if(r->begin(), r->end(), [](const pmml::ProbeResult& x) { return x.candidate.tier.rfind("vfg", 0) == 0 && !VfgGatePassed(x); }), r->end());
}

// the pmml device index of the adapter in use, for an ml_backend pin without a device number (backend.h PinBackendMatches).
// Not the player's own adapter: nothing passes it to this plugin (its GPU host also opens the first high-performance
// adapter, corehost.cpp EnsureDevice(0)). pmml's DirectML devices are listed in that same high-performance order
// (software adapters skipped), so index 0 is that adapter for dml; other EPs number their own devices (CUDA order etc.)
// Accepted for 1.0 (orchestrator, 12-06): device 0 (DXGI's first adapter, the primary display adapter) stands for the
// adapter in use. Known limit: on a multi-GPU laptop the player may render on another adapter; a LUID feed from the
// player / host into pmml::DeviceInfo would close it.
static constexpr int kMlInUseDevice = 0;

int MlMeasuredMultiplier(const std::string& runtimeDir, int width, int height, double fps, double displayHz, bool vfgOnly, bool vfgPinned, const std::string& method, bool* fits, int fixedK,
                         const std::string& reqBackend, const std::string& reqTier, const std::string& vfgWeights)
{
    if (fits) *fits = false;
    auto results = CachedResults(runtimeDir + "/pmml-autobench.json", width, height);
    DropVfgWhenOff(&results);
    // vfgOnly (the Mac): MlCreate's vfgOnly path step by step (P783, backend.h VfgOnlyEstimate: x1 pass-through, the
    // ml_backend branch, the rows it keeps (VfgOnlyRows: not pinned gate-passed only; pinned never a pre-gate row), Auto
    // without weights, its wantK / pinK / MlAutoK); the caller applied the fg_method policy already
    if (vfgOnly) {
        VfgOnlyAsk q;
        q.fixedK = fixedK; q.fps = fps; q.displayHz = displayHz; q.pinned = vfgPinned; q.switchedOff = MlVfgSwitchedOff();
        q.weightsFound = !vfgWeights.empty() || !pmml::vfgEmaFindWeights(runtimeDir).empty();
        q.method = method; q.reqBackend = reqBackend; q.reqTier = reqTier;
        pmml::Backend parsed;
        const bool parsedOk = !reqBackend.empty() && pmml::Backend::parse(reqBackend, &parsed);
        return VfgOnlyEstimate(results, q, [](const std::vector<pmml::ProbeResult>& r, double f, int k) { return pmml::choose(r, f, k); },
            [&](const pmml::ProbeResult& x) { return parsedOk && PinBackendMatches(reqBackend, parsed, x.candidate.backend, kMlInUseDevice); },
            [](const pmml::Candidate& x) { return pmml::qualityRank(x); }, [](const pmml::ProbeResult& x, int k) { return x.costMs(k); }, fits);
    }
    if (fps <= 1) fps = 23.976;
    // P783: MlCreate passes the clip through at wantK <= 1 (before any row): x1, not the x2 choose starts from
    if (MlPassesThrough(fixedK, fps, displayHz)) return 1;   // backend.h, the rule VfgOnlyEstimate uses (P791: tested there)
    // the same rule as MlCreate, from the same fg_method (the caller's argument, else the setting: backend.h VfgRowsFor)
    {
        const VfgRows rows = VfgRowsFor(method, MlVfgSwitchedOff(), !pmml::vfgEmaFindWeights(runtimeDir).empty());
        if (rows == VfgRows::None) DropVfg(&results);
        else if (rows == VfgRows::GatePassed) DropVfgNotGated(&results);
        else { KeepVfg(&results); DropVfgPreGate(&results); }   // pinned (MlCreate keeps only these)
    }
    if (results.empty()) return -1;
    // P770: MlCreate's wantK (fixedK: Enhance's smoother argument, as MlCreate reads it; 0 = Auto) and its multiplier
    const int wantK = MlWantK(fixedK, fps, displayHz);
    const auto c = pmml::choose(results, fps, wantK);
    // a pinned VFG-EMA below real time: x2 or the asked multiplier, as MlCreate runs it (backend.h VfgPinnedMultiplier;
    // pre-gate rows never count)
    const bool pinned = VfgRowsFor(method, MlVfgSwitchedOff(), true) == VfgRows::Pinned;
    const int pinK = fixedK >= 2 ? wantK : 2;
    const bool gatePassed = pinned && BestGatePassed(results, [](const pmml::Candidate& x) { return pmml::qualityRank(x); }, [pinK](const pmml::ProbeResult& x) { return x.costMs(pinK); }) != nullptr;
    // P759/P770: a real-time fit among the rows MlCreate's pin keeps (the same set as K above), not the forced pinK (the Mac text)
    if (fits) *fits = c.ok;
    return VfgPinnedMultiplier(c.ok ? MlAutoK(fixedK, c.multiplier, fps, displayHz) : 0, c.ok, pinned, gatePassed, pinK);   // the even cadence at a fixed refresh (VRR is not known here)
}

bool MlRuntimePresent(const std::string& dir)
{
    if (dir.empty()) return false;
    if (FILE* f = std::fopen((dir + "/graphs/synth-yuv.onnx").c_str(), "rb")) { std::fclose(f); return true; }
    return false;
}

std::string MlRuntimeDir(const VSMap* in, const VSAPI* a)
{
    std::string d = in ? MArg(in, a, "ml_runtime") : std::string();
    if (d.empty()) d = ReadSetting("MlRuntime");
    if (d.empty()) d = Env("PMML_RUNTIME");
    // where PushMPC's Setup puts it (Windows <LOCALAPPDATA>\PushMPC\pmml; Linux / macOS setup.sh
    // ${XDG_DATA_HOME:-~/.local/share}/pushmpc/pmml), when it is there
    if (d.empty()) {
#ifdef _WIN32
        const std::string base = Env("LOCALAPPDATA");
        const std::string def = base.empty() ? std::string() : pm::DataRootWinA(base) + "\\pmml";
        if (MlRuntimePresent(def)) d = def;
#else
        // inside the Flathub mpv XDG_DATA_HOME is the app's own folder; the runtime is in the user's (read-only override)
        const std::string xdg = Env("XDG_DATA_HOME"), home = Env("HOME");
        for (const std::string& def : { !xdg.empty() && xdg[0] == '/' ? xdg + "/pushmpc/pmml" : std::string(), home.empty() ? std::string() : home + "/.local/share/pushmpc/pmml" })
            if (d.empty() && MlRuntimePresent(def)) d = def;
#endif
    }
    return d;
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
    const std::string smoother = MArg(in, a, "smoother");
    const int fixedK = smoother.empty() ? 0 : std::atoi(smoother.c_str());
    const int wantK = MlWantK(fixedK, srcFps, err ? 0.0 : displayHz);
    // the anime upscaler (upscaler=anime [anime_model=<id>], or upscaler=auto with animation=on): enlarged pictures only
    const std::string upArg = MArg(in, a, "upscaler"), modelArg = MArg(in, a, "anime_model"), animArg = MArg(in, a, "animation");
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
    const int64_t argMatrix = MArgI(in, a, "matrix", -1), argTransfer = MArgI(in, a, "transfer", -1), argRange = MArgI(in, a, "range", -1);
    const Colour col = ColourFromProps(GuessColour(uint32_t(w), uint32_t(h), bits), argMatrix, argMatrix >= 0, argTransfer, argTransfer >= 0, -1, false, argRange, argRange >= 0);
    bool hdrOut = animeAuto && !animeAsked && !pushmpc::content::AutoAnimeSrTakesTransfer(pushmpc::content::AnimeSrFeed::CodedPlanes, int(col.transfer));
    if (hdrOut) animeNote = "not used: an HDR source (Auto: the model would see PQ / HLG code values)";
    else if (animeAsked || animeAuto) {
        const double scale = dispW > 0 && dispH > 0 ? std::min(double(dispW) / w, double(dispH) / h) : (animeAsked ? 2.0 : 0.0);
        if (scale > 1.05 && h <= 1080) {
            const int forced = modelArg.empty() ? -1 : pm::AnimeSrModelIndex(std::wstring(modelArg.begin(), modelArg.end()));
            // upscaler=anime with no model inside the share: the lightest one, over the budget (pinned values win)
            const auto pick = pm::PickAnimeSrOrLightest(unsigned(w), unsigned(h), unsigned(w * scale), unsigned(h * scale), srcFps, false, 1.0, nullptr, forced, animeAsked);
            animeModel = pick.model;
            animeNote = std::string(pick.note.begin(), pick.note.end());   // ASCII labels
        } else animeNote = "not used: the picture is not enlarged (display_w / display_h) or above 1080 lines";
    }
    if (wantK <= 1 && animeModel < 0) { Log("ml: x1: the clip passes through"); a->mapConsumeNode(out, "clip", node, maReplace); return true; }

    pmml::Options o;
    o.runtimeDir = rt;
    o.modelsDir = MArg(in, a, "ml_models").empty() ? rt + "/models" : MArg(in, a, "ml_models");
    o.graphsDir = rt + "/graphs";
    o.ncnnModelsDir = rt + "/ncnn-models";
    o.cacheDir = rt;
    o.width = w; o.height = h;
    // colour: col above (no frame is read while the script loads); matrix 5/6 BT.601, 9 BT.2020, else BT.709
    const int matrix = int(col.matrix), range = col.range == 2 ? 1 : 0;
    const float kr = matrix == 5 || matrix == 6 ? 0.299f : matrix == 9 ? 0.2627f : 0.2126f, kb = matrix == 5 || matrix == 6 ? 0.114f : matrix == 9 ? 0.0593f : 0.0722f;
    o.colour = range ? pmml::Colour::full(bits, kr, kb) : pmml::Colour::limited(bits, kr, kb);

    int k = wantK;
    bool flowOnce = false;
    std::string decision;
    const std::string reqBackend = MArg(in, a, "ml_backend"), reqTier = MArg(in, a, "ml_tier");
    // fg_method (argument, else the FgMethod setting): DmlVfg / VFG-EMA / VfgPort pins VFG-EMA (its measured, gate-passed
    // candidates only), PushFlow keeps it out
    std::string method = MArg(in, a, "fg_method");
    if (method.empty()) method = ReadSetting("FgMethod");
    const bool vfgOff = MlVfgSwitchedOff();
    bool vfgPinned = IsVfgEmaMethod(method) && reqBackend.empty();
    const bool pushflowPinned = IsPushFlowMethod(method);
    if (vfgOff) {
        if (vfgOnly && reqBackend.empty()) return decline("switched off (PUSHMPC_DISABLE_DMLVFG / DmlVfg = 0)");
        if (reqTier.rfind("vfg", 0) == 0) return fail("ml_tier " + reqTier + ": VFG-EMA is switched off (PUSHMPC_DISABLE_DMLVFG / DmlVfg = 0)");
        if (vfgPinned) Log("ml: fg_method " + method + ": VFG-EMA is switched off (PUSHMPC_DISABLE_DMLVFG / DmlVfg = 0): Auto without it");
        vfgPinned = false;
    }
    auto results = CachedResults(rt + "/pmml-autobench.json", w, h);
    DropVfgWhenOff(&results);
    if (pushflowPinned) DropVfg(&results);
    if (!vfgPinned && !kVfgEmaAutoEligible && !VfgPinOnBackend(method, reqBackend, reqTier, vfgOff)) DropVfg(&results);  // Auto policy (backend.h ApplyVfgMethod): off -> VFG-EMA only when pinned
    else if (!vfgPinned) DropVfgNotGated(&results);              // ... and under the policy only gate-passed rows (VfgGatePassed)
    if (vfgPinned) {
        KeepVfg(&results);
        if (results.empty()) return fail(std::format("fg_method {}: {} is not measured at {}x{} (pmml_cli auto with the weights installed)", method, kVfgEmaName, w, h));
        DropVfgPreGate(&results);   // never a pre-gate row, fit or not (backend.h)
        if (results.empty()) return fail(VfgPinPreGateMessage(method));
    }
    if (vfgOnly) KeepVfg(&results);
    // VFG-EMA's weights (tiers vfg*): ml_vfg_weights, else pmml's search (PMML_VFG_WEIGHTS, the table cache, the
    // installed NVIDIA library: pmml::vfgEmaFindWeights)
    o.vfgWeights = MArg(in, a, "ml_vfg_weights");
    if (o.vfgWeights.empty()) o.vfgWeights = pmml::vfgEmaFindWeights(rt);
    // ml_backend + a VFG word: the pin wins on that backend (backend.h VfgPinOnBackend)
    const bool vfgBackendPin = VfgPinOnBackend(method, reqBackend, reqTier, vfgOff);
    // Auto (not asked for): no weights = VFG-EMA cannot start, keep it out (backend.h VfgRowsFor, as MlMeasuredMultiplier)
    if (!vfgPinned && !vfgBackendPin && o.vfgWeights.empty() && VfgRowsFor(method, vfgOff, false) == VfgRows::None) {
        const size_t before = results.size();
        DropVfg(&results);
        if (results.size() != before) Log("ml: VFG-EMA left out of Auto: its weights were not found");
    }
    bool vfgRetried = false;
choose_again:   // VFG-EMA picked by Auto did not start: once more without it (VfgRetryWithoutIt, below)
    o.width = w; o.height = h;
    int vfgRowFlowOnce = -1;   // the ml_backend + VFG pin's row (below): its flowOnce
    std::string chooseWhy;
    if (reqBackend.empty() && !results.empty()) {
        const auto c = pmml::choose(results, srcFps, wantK);
        chooseWhy = c.why;
        if (c.ok) { o.backend = c.candidate.backend; o.tier = c.candidate.tier; o.vfgVariant = c.candidate.variant; flowOnce = c.candidate.flowOnce; k = MlAutoK(fixedK, c.multiplier, srcFps, err ? 0.0 : displayHz); decision = "Auto (measured): " + c.why + (k < c.multiplier ? std::format("; x{}, the even cadence at {:.2f} Hz (fixed refresh assumed)", k, displayHz) : std::string()); }
    }
    // VFG-EMA alone (macOS Auto put it ahead of VideoToolbox): only its measured fit at this clip's size and rate (the
    // measured rate can differ from the one SelectBackend saw), never the unmeasured fallback below
    // pinned VFG-EMA that does not keep up at the measured cost: still VFG-EMA (the best-ranked candidate that passed
    // its correctness gate: backend.h BestGatePassed, the cheaper one on an equal rank), at x2 or the asked multiplier
    if (vfgPinned && decision.empty()) {
        const int pinK = fixedK >= 2 ? wantK : 2;
        const pmml::ProbeResult* best = BestGatePassed(results, [](const pmml::Candidate& x) { return pmml::qualityRank(x); }, [pinK](const pmml::ProbeResult& x) { return x.costMs(pinK); });
        if (!best) return fail(VfgPinNoGateMessage(method, chooseWhy));
        o.backend = best->candidate.backend; o.tier = best->candidate.tier; o.vfgVariant = best->candidate.variant; flowOnce = best->candidate.flowOnce;
        k = pinK;
        decision = std::format("fg_method {} (your setting): {} x{}, below real time at the measured cost, it may not keep up ({})", method, o.tier, k, chooseWhy);
    }
    const bool vfgAuto = vfgOnly && reqBackend.empty();
    if (vfgAuto && decision.empty())
        return decline(results.empty() ? std::format("not measured at {}x{}", w, h) : std::format("nothing fits at {:.3f} fps ({})", srcFps, chooseWhy));
    if (decision.empty()) {
        if (!reqBackend.empty() && !pmml::Backend::parse(reqBackend, &o.backend)) return fail("ml_backend '" + reqBackend + "' is not a pmml backend");
        if (reqBackend.empty()) {
            // no measurement: the first GPU EP this runtime offers, in quality order
            std::string log;
            auto devs = pmml::listDevices(rt, &log);
            static const char* order[] = {"trt-rtx", "dml", "amdgpu", "openvino", "migraphx", "coreml", "qnn-gpu", "vulkan", "webgpu", "cpu"};
            for (const char* ep : order) {
                auto it = std::find_if(devs.begin(), devs.end(), [&](const pmml::DeviceInfo& d) { return d.backend.ep == ep; });
                if (it != devs.end()) { o.backend = it->backend; break; }
            }
            o.tier = "fast";
            k = fixedK >= 2 ? wantK : 2;
            decision = "Auto (not measured yet: run pmml_cli auto): " + o.backend.key() + ", Fast, x" + std::to_string(k);
        } else if (vfgBackendPin && !vfgRetried) {
            // ml_backend + fg_method VFG-EMA (both yours): its best gate-passed row on that backend, else PushFlow there (logged).
            // No device number in ml_backend: the rows measured on the adapter in use (backend.h PinBackendMatches)
            const int pinK = fixedK >= 2 ? wantK : 2;
            std::vector<pmml::ProbeResult> on;
            for (const auto& x : results) if (x.candidate.tier.rfind("vfg", 0) == 0 && PinBackendMatches(reqBackend, o.backend, x.candidate.backend, kMlInUseDevice)) on.push_back(x);
            const pmml::ProbeResult* best = BestGatePassed(on, [](const pmml::Candidate& x) { return pmml::qualityRank(x); }, [pinK](const pmml::ProbeResult& x) { return x.costMs(pinK); });
            if (best) {
                o.backend = best->candidate.backend;   // the measured row's own device (the create runs where it was measured)
                o.tier = best->candidate.tier; o.vfgVariant = best->candidate.variant;
                k = pinK;
                vfgRowFlowOnce = best->candidate.flowOnce ? 1 : 0;   // the row's own, as the Auto / fg_method pin paths
                const bool keepsUp = pmml::choose(on, srcFps, wantK).ok;
                decision = std::format("fg_method {} with ml_backend {} (your settings): {} x{}{}", method, o.backend.key(), o.tier, k, keepsUp ? "" : ", below real time at the measured cost, it may not keep up");
            } else {
                Log(std::format("ml: fg_method {}: {} has no measurement on ml_backend {} at {}x{} that passed its correctness gate{}: PushFlow on it", method, kVfgEmaName, o.backend.key(), w, h, o.vfgWeights.empty() ? " (and its weights were not found)" : ""));
                o.tier = "balanced";
                decision = "ml_backend " + o.backend.key() + " (your setting), x" + std::to_string(k);
            }
        } else {
            o.tier = reqTier.empty() ? "balanced" : reqTier;
            decision = "ml_backend " + o.backend.key() + " (your setting), x" + std::to_string(k);
        }
        flowOnce = vfgRowFlowOnce >= 0 ? vfgRowFlowOnce != 0 : k > 2;
    }
    if (!reqTier.empty()) o.tier = reqTier;
    if (const std::string v = MArg(in, a, "ml_flow_once"); !v.empty()) flowOnce = ParseBool(v, flowOnce);
    // line-art protection (anime round 5, pmml synth_line): ml_line_art=1 (off unless asked: the held-share gate of the
    // portable path decides it after the anime-g22 merge)
    if (const std::string v = MArg(in, a, "ml_line_art"); !v.empty()) o.lineArt = ParseBool(v, false);
    std::string e;
    std::unique_ptr<pmml::Upscaler> up;
    pmml::UpscaleOptions upOpts;
    if (animeModel >= 0) {
        pmml::UpscaleOptions u;
        u.runtimeDir = rt; u.graphsDir = rt + "/graphs"; u.cacheDir = rt; u.backend = o.backend;
        const std::wstring id = pm::AnimeSrModel(animeModel).id;
        u.model = std::string(id.begin(), id.end());
        u.io = pmml::UpscaleIo::Yuv420; u.colour = o.colour; u.width = w; u.height = h;
        std::string ue;
        up = pmml::Upscaler::create(u, &ue);
        upOpts = u;
        if (up) { o.width = up->outWidth(); o.height = up->outHeight(); Log("ml: anime upscaler " + animeNote + "; " + up->describe()); }
        else Log("ml: anime upscaler not used (" + ue + ")");
    } else if (!animeNote.empty()) Log("ml: anime upscaler " + animeNote);
    auto interp = pmml::Interpolator::create(o, &e);
    if (!interp && !vfgAuto && !vfgRetried && VfgRetryWithoutIt(o.tier, vfgPinned || vfgBackendPin, reqTier)) {
        // Auto picked VFG-EMA and it did not start: PushFlow instead, never an error on Enhance for this (pinned values win: above)
        Log("ml: " + std::string(kVfgEmaName) + " did not start (" + e + "): choosing again without it");
        DropVfg(&results);
        vfgRetried = true;
        o.backend = pmml::Backend{}; o.tier.clear(); o.vfgVariant.clear(); flowOnce = false; k = wantK; decision.clear();
        goto choose_again;
    }
    if (!interp) return vfgAuto ? decline("it did not start: " + e) : fail(e);
    Log("ml: " + decision + (o.tier.rfind("vfg", 0) == 0 ? "; " + VfgEmaLabel(o.backend.ep) : std::string()));
    Log("ml: " + interp->describe() + (flowOnce ? "; flow once" : "; network per timestep"));

    auto* d = new MInst();
    d->node = node = GuardUnknownLength(node, core, a);   // mpv's unknown-length source (eof_guard.h); not on the pass-through paths above
    d->inVi = *vi;
    d->content.Init(cdKey, *vi, cdMemo.cls, cdMemo.cg);
    d->k = k;
    d->vi = *vi;
    if (up) { d->vi.width = d->upW = up->outWidth(); d->vi.height = d->upH = up->outHeight(); d->up = std::move(up); d->upAuto = animeAuto && !animeAsked; d->upRealtime = realtime; d->upModel = d->upOwn = animeModel; d->upOpts = upOpts;
              d->upGuard.NewModel(); }
    const Rational outFps = OutputRate(vi->fpsNum, vi->fpsDen, k);
    d->vi.fpsNum = outFps.num; d->vi.fpsDen = outFps.den;
    d->vi.numFrames = int(OutputFrames(vi->numFrames, k));
    d->be.interp = std::move(interp);
    d->mlOpts = o; d->colMatrix = matrix; d->colRange = range; d->bits = bits;
    d->be.bits = bits;
    d->be.flowOnce = flowOnce;
    // HUD Lock: the setting (HudLock), then the argument
    int hudTri = ParseTri(ReadSetting("HudLock"), -1);
    if (const std::string v = MArg(in, a, "hud_lock"); !v.empty()) hudTri = ParseTri(v, hudTri);
    d->be.hudLock = hudlock::FromTri(hudTri);
    d->be.fullRange = range != 0;
    d->pipe.Init(k, vi->numFrames, SrcDur100ns(vi->fpsNum, vi->fpsDen));
    // the held-drawing repair (HeldRepair.h; PUSHMPC_REGION_REPAIR=0 off): outputs 3 source frames late; off for VFG-EMA
    // (backend.h RegionRepairForTier, the tier actually created)
    { const char* rr = std::getenv("PUSHMPC_REGION_REPAIR"); d->be.regionRepair = k > 1 && RegionRepairForTier(o.tier) && !(rr && std::atoi(rr) == 0); }
    d->be.frames = vi->numFrames;
    d->pipe.SetLookahead(d->be.RepairLookahead());
    d->pipe.Reset();
    d->be.grid = d->pipe.GridOf();
    MBind(d);
    Log(std::format("HUD Lock: {}", hudlock::ModeName(d->be.hudLock)));
    Log(std::format("ml: output YUV 4:2:0 {}-bit {}x{} at {}/{} fps (x{}); held-pair bypass <= {} code; held-drawing repair {}", bits, d->vi.width, d->vi.height, outFps.num, outFps.den, k, kHeldPairMaxCodes,
                    d->be.regionRepair ? "on (lookahead 3)" : (RegionRepairForTier(o.tier) ? "off" : "off (VFG-EMA)")));
    VSFilterDependency deps[] = { { node, rpGeneral } };
    a->createVideoFilter(out, "Enhance", &d->vi, MGetFrame, MFree, fmUnordered, deps, 1, d, core);
    return true;
}

} // namespace pmvs
