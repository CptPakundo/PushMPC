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
#include <memory>
#include <string>
#include <vector>
#include "VapourSynth4.h"
#include "backend.h"
#include "ml_backend.h"
#include "ml_choice.h"
#include "vs_content.h"
#include "pmml/upscale.h"
#include "../../../logic/auto/anime_sr.h"   // the anime upscalers: model table, costs, Auto's pick
#include "../../../platform/store/engine_costs.h"   // PlayerPreset
#include "platform.h"
#include "../../../engine/include/pushmpc/pm_data_root.h"   // pm::MlRuntimeDirA
#include "schedule.h"
#include "vslog.h"
#include "vs_film.h"   // what every host shares, its getFrame and its bound

namespace pmvs {

namespace {

struct MInst : Host {
    static constexpr const char *kName = pm::kMlName, *kWho = kName, *kSays = kName, *kTells = kName;
    static constexpr double kOpenMs = pm::kModelsOpenMs;   // its networks are read and compiled
    ml::MlBackend<void*> be;
    Cleaned<void*, portable::YuvView> clean;   // around it: film grain removal, Colour vision assist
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
    std::vector<float> upRows;                 // the bicubic's intermediate rows, kept across frames
    std::shared_ptr<pm::RowCrew> crew = pm::RowCrew::Of(0);   // ... and its threads, the process's: none is started before it runs
    int count = 1;                             // of the pair the film was judged at last (Late)
    ~MInst() { std::string e; if (api) clean.Flush(e); }
    Backend<void*>& Front() { return clean; }
    int64_t Oldest() const { return clean.Oldest(); }
    bool End(int64_t end, std::string& e) { return clean.End(end, e); }
    void Before(int64_t from);
    static bool Late(MInst& d, int64_t n, const pm_pacing& p);
    void Step();
    void Props(VSFrame* f, int64_t n, int kind) { VSMap* const p = api->getFramePropertiesRW(f); TellSeen(api, p, seen); SetTiming(api, p, n, pipe.GridOf(), meta, inVi, kind); }
    std::string Counts() const
    {
        const auto st = be.interp ? be.interp->stats() : pmml::Stats{};
        return std::format("{} generated, {} cuts, {} held pairs; last pair {:.1f} ms (network {:.1f} ms, rebuild {:.1f} ms)", be.generated, be.cuts, be.heldPairs, be.lastMs, st.netMs, st.synthMs);
    }
    std::string Closes() const { return std::format("{} held pairs: the nearer real frame, no generator", be.heldPairs); }
};


// Auto's anime upscaler gives way (step/film.h): a cheaper model of the same scale when one fits and opens, else the bicubic resize
void MModelDown(MInst* d, double fps)
{
    const std::string was = pm::stored::Bytes(pm::AnimeSrModel(d->upModel).id), counts = d->pace.plan.film->Counts();
    std::string note = "no cheaper model fits";
    const int next = pm::AnimeSrStepDown(pm::policy::OrderOf(d->preset).policy, d->upModel, unsigned(d->inVi.width), unsigned(d->inVi.height), unsigned(d->upW), unsigned(d->upH), fps, d->ups.card, d->ups.learned);
    d->pace.plan.film->StepGiven(pm::MonoS());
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
bool MInst::Late(MInst& d, int64_t n, const pm_pacing& p)
{
    if (!d.pace.plays) return false;
    pm::step::PlayingFilm& film = *d.pace.plan.film; const Grid& grid = d.pipe.GridOf(); const int k = d.count = grid.K(grid.Map(n).src);
    const bool step = Handed(film, grid, n, p) && film.Look(double(p.handoff) / 1e7, d.pace.ours ? k : 1, [&d](std::string_view type, int) { return type == pm::step::kAnimeStep && d.upAuto && d.up && !d.upPaused; }) == pm::step::PlayingFilm::Gives::Step;
    d.be.most = film.Most(k);
    return step;
}
void MInst::Step()
{
    MModelDown(this, inVi.fpsNum > 0 && inVi.fpsDen > 0 ? double(inVi.fpsNum) / double(inVi.fpsDen) : 23.976);
    be.most = pace.plan.film->Most(count);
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
        if ((d->up || d->upOwnUp) && (d->upPaused || d->upModel != d->upOwn) && !d->pace.plan.film->StepBack(pm::MonoS()).empty()) {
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
                Resize16(in.plane[i], in.stride[i], sw, sh, u.p16[i].data(), i ? ow / 2 : ow, i ? oh / 2 : oh, i > 0, (1 << v.bits) - 1, d->upRows, *d->crew);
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
    BindCleaned<portable::YuvView, portable::YuvOut>(d, [](MInst* i, int64_t s, portable::YuvView& v, const VSFrame*) { return i->upW <= 0 || MUpscale(i, s, v); });   // the model, or after it stopped the plain resize (the output size is fixed)
    d->be.tag = [d](int64_t pts, bool generated, void* f) { d->Props(static_cast<VSFrame*>(f), d->pipe.GridOf().Index(pts), generated ? 1 : 0); };
}

// the colour PushFlow was made with against the first real frame's (once): made again when they differ. Under mpv the
// colour is not read while the script loads (a frame requested then is a black dummy), so it may be a guess.
void CheckColour(MInst* d, int64_t s)
{
    d->colourChecked = true;
    const VSAPI* const a = d->api; const VSFrame* f = d->Source(s);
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

void MInst::Before(int64_t from) { if (!colourChecked) CheckColour(this, from); }

} // namespace

// VFG-EMA's off switch: the unlock DmlVfg Off (environment PUSHMPC_DISABLE_DMLVFG=1 or Unlocks DmlVfg = 0)
bool MlVfgSwitchedOff() { return ReadUnlockSetting(pmu::Unlock::DmlVfg) == pmu::UnlockMode::Off; }

// what MlCreate asks for a clip of this size and rate; get: the arguments (Enhance's, or SelectBackend's)
// film: the picture as it comes; w, h: as the network gets it, and as it is shown: the anime upscaler runs in front of it
static ml::Ask AskOf(const PortableSettings& ps, gpu::Size film, int w, int h, double fps, double displayHz, int fullscreen, const std::function<std::string(const char*)>& get, bool vfgOnly, const pm::vision::Film& seen = {})
{
    pm::PortableAsk plan{ pm::PortableFactsFor(true, ps.smoother, fps, displayHz, h, fullscreen, true, fullscreen == 1 ? 0.0 : -1.0, pm::PortableCosts{}, VrrActive), ps.preset, pm::kRouteVsMl };
    const gpu::Around around = gpu::AroundFilm(WishOf(ps, fps), film, gpu::SeeingOf(ps, seen, w, h, fps)); plan.facts.grain = around.grain; plan.facts.each.vision = around.seen.takes;
    return { std::move(plan), w, h, get("ml_backend"), get("ml_tier"), ps.flowOnce, ps.fgMethod, MlVfgSwitchedOff(), vfgOnly };
}
// the multiplier this engine would run a clip at (1: it makes no added pictures): the nvidia backend's Auto compares it with its own optical-flow tier on GPUs without VFG
// (backend.h PickInterp). vfgOnly: VFG-EMA alone (macOS Auto puts it ahead of VideoToolbox); fits: that many keep up here
int MlMultiplier(const std::string& runtimeDir, const PortableSettings& ps, int w, int h, double fps, double displayHz, const std::function<std::string(const char*)>& get, bool vfgOnly, bool* fits)
{
    std::string why; const ml::Ask ask = AskOf(ps, { w, h }, w, h, fps, displayHz, -1, get, vfgOnly);
    const pm::PortablePlan plan = ml::Choose(ask, ml::Ways(ask, ml::Look(runtimeDir, w, h, get("ml_vfg_weights")), pm::cost_file::Load(), why)).plan;
    if (fits) *fits = plan.k > 1 && plan.costMs <= plan.budgetMs;
    return plan.k;
}

bool MlRuntimePresent(const std::string& dir) { return pm::Holds(pm::stored::Path(dir), pm::GraphMarks()); }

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
    if (std::string away; vfgOnly ? FilmOf<MInst>::Calls::Away(MInst::kName, away) : PassedAway<MInst>(out, a, node)) { if (vfgOnly) Log("ml: VFG-EMA not used for this clip: " + away); return !vfgOnly; }
    auto decline = [&](const std::string& m) { Log("ml: VFG-EMA not used for this clip: " + m); return false; };
    Log("backend: " + why);
    // the declared rate is replaced by the one measured on this stream by an earlier instance (vs_content.h)
    VSVideoInfo viM = *a->getVideoInfo(node);
    std::string rateNote; const std::string cdKey = pmvs::ApplyMeasuredRate(viM, &rateNote);
    if (!rateNote.empty()) Log(rateNote);
    const pmvs::StreamMemo cdMemo = pmvs::Recall(cdKey);
    const VSVideoInfo* vi = &viM;
    const std::string rt = MlRuntimeDir(in, a);
    if (!MlRuntimePresent(rt)) return fail("no pmml runtime (graphs/addt.onnx) in '" + rt + "'");
    const int w = vi->width, h = vi->height, bits = vi->format.bitsPerSample;
    const double srcFps = pmvs::RateOf(viM);   // viM: ApplyMeasuredRate above (P791: = pmvs::RunFps, which Choose's estimate uses)
    int err = 0;
    const double displayHz = a->mapGetFloat(in, "display_fps", 0, &err);
    // playback (mpv's script passes playback=1): Auto's anime pick is checked against real time; an encode never is (an
    // encode may pass display_fps for its frame rate)
    int errPlayback = 0;
    const bool realtime = a->mapGetInt(in, "playback", 0, &errPlayback) != 0 && !errPlayback;
    const PortableSettings ps = SettingsOf(in, a, pm::kRouteVsMl);   // the settings, then the arguments (smoother: the argument alone)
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
    // (pushmpc.lua passes mpv's video-params), else a guess (schedule.h GuessColour), and Before checks it against the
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
    auto film = std::make_unique<FilmOf<MInst>>(srcFps, realtime); MInst* const d = film->d; std::string no;
    const auto stands = [&] { return vfgOnly ? decline(no) : PassedAway<MInst>(out, a, node, no); };
    const pmml::Upscaler* up = nullptr;
    pmml::UpscaleOptions upOpts;
    if (animeModel >= 0) {
        pmml::UpscaleOptions u;
        u.runtimeDir = rt; u.graphsDir = rt + "/graphs"; u.cacheDir = rt; u.backend = ups.on.backend;
        const std::wstring id = pm::AnimeSrModel(animeModel).id;
        u.model = std::string(id.begin(), id.end());
        u.io = pmml::UpscaleIo::Yuv420; u.colour = o.colour; u.width = w; u.height = h;
        std::string ue;
        (void)film->Open(ue, [u, on = ups.on](MInst& i, std::string& e) { i.up = ml::CreateUpscaler(u, on, &e); return i.up != nullptr; });
        if (!film->d) { no = ue; return stands(); }
        up = d->up.get(); upOpts = u;
        if (up) { o.width = up->outWidth(); o.height = up->outHeight(); Log("ml: anime upscaler " + animeNote + "; " + up->describe()); }
        else Log("ml: anime upscaler not used (" + ue + ")");
    } else if (!animeNote.empty()) Log("ml: anime upscaler " + animeNote);
    const pm::vision::Film seen = SeenOf(in, a, *vi, ps);
    d->pace.Begin(in, a, *vi, "ml");
    o.vfgWeights = get("ml_vfg_weights"); if (o.vfgWeights.empty()) o.vfgWeights = pmml::vfgEmaFindWeights(rt);
    const auto opened = std::make_shared<ml::Opened>(); ml::Opened& got = *opened;
    if (!film->Open(no, [opened, o, ask = AskOf(ps, { w, h }, o.width, o.height, srcFps, err ? 0.0 : displayHz, int(ArgI(in, a, "display_fs", -1)), get, vfgOnly, seen), looks = ml::Look(rt, o.width, o.height, o.vfgWeights)](MInst& i, std::string&) {
            *opened = ml::Open(ask, looks, o, i.pace.plan, [](const std::string& line) { Log(line); }); return true; })) return stands();
    if (!got.on && vfgOnly) return decline(got.why);
    if (!got.on && !got.none && !up) return fail(got.why);
    if (!got.on && !up) { Log("ml: x1 (" + got.why + ")"); PassOn(ps, "ml", in, out, core, a, node); return true; }
    const int k = got.on ? d->pace.plan.Nominal() : 1; const bool flowOnce = got.way.runs.flowOnce;
    Log("ml: " + got.why);
    if (got.on) { o.backend = got.way.runs.backend; o.tier = got.way.runs.tier; o.vfgVariant = got.way.runs.variant; Log("ml: " + got.on->describe() + (flowOnce ? "; flow once" : "; network per timestep")); }

    d->mlOn = got.way.on; d->ups = ups;
    d->node = node = GuardUnknownLength(node, core, a);   // mpv's unknown-length source (eof_guard.h); not on the pass-through paths above
    d->inVi = *vi;
    d->content.Init(cdKey, *vi, cdMemo.cls, cdMemo.cg);
    d->k = k;
    d->vi = *vi;
    if (up) { d->vi.width = d->upW = up->outWidth(); d->vi.height = d->upH = up->outHeight(); d->upAuto = animeAuto && !animeAsked; d->upModel = d->upOwn = animeModel; d->upOpts = upOpts; }
    pm::PlayerPreset::Is(ps.preset);
    d->preset = ps.preset;
    const auto& ask = d->pace.plan.ask;
    d->pace.Play(k, ps.preset, ask ? ask->facts.fps : srcFps, ask ? ask->facts.displayHz : displayHz, ask && ask->facts.vrr == 1, ps.smoother <= 0, "ml", true);   // fewer pictures of its own, the rest repeat: also where the rate was declared
    const Rational outFps = SetRate(d->vi, *vi, k, d->pace.Most(k));
    d->be.interp = std::move(got.on);
    d->mlOpts = o; d->colMatrix = matrix; d->colRange = range; d->bits = bits;
    d->be.bits = bits;
    d->be.flowOnce = flowOnce;
    // HUD Lock: the setting (HudLock), then the argument
    d->be.hudLock = hudlock::FromTri(ps.hudLock);
    d->be.areas = ps.areas;
    d->be.fullRange = range != 0;
    d->pipe.Init(k, vi->numFrames, SrcDur100ns(vi->fpsNum, vi->fpsDen));
    d->pipe.Reset();
    d->be.grid = &d->pipe.GridOf();
    d->pace.Start(d);
    MBind(d);
    const portable::Seeing seeing = gpu::SeeingOf(ps, seen, d->vi.width, d->vi.height, srcFps); const gpu::Around around = seen.On() ? gpu::AroundFilm(WishOf(ps, srcFps), { w, h }, seeing) : gpu::Around{};
    if (!film->Open(no, [ps, v = *vi, a, around, seeing](MInst& i, std::string&) { OpenCleaned(&i, ps, v, MInst::kWho, a, around, seeing); return true; })) return PassedAway<MInst>(out, a, node, no);
    Log(hudlock::Line(d->be.hudLock, d->be.areas));
    Log(std::format("ml: output YUV 4:2:0 {}-bit {}x{} at {}/{} fps (x{}); held-pair bypass <= {} code", bits, d->vi.width, d->vi.height, outFps.num, outFps.den, k, kHeldPairMaxCodes));
    FilmOf<MInst>::Publish(std::move(film), MInst::kName, out, core, a);
    return true;
}

} // namespace pmvs
