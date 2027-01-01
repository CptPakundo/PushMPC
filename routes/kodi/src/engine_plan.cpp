// engine_plan.cpp: does PushMPC decode the main video, with which engine, output size and multiplier
#include "adapter.h"
#include "../../../engine/include/pushmpc/pm_data_root.h"   // the data root from the names table; pm::MlRuntimeDirA
#include "../../../platform/gpu/nvidia/cuda_there.h"   // CudaLack
#include "../../../platform/store/engine_costs.h"   // PlayerPreset
#include "../../../logic/auto/policy_set.h"   // NumberOf: Auto's share of a source frame (the preset data)

extern "C" double pm_display_hz(const char** of);   // platform/display/display_hz.cpp

namespace pmkodi {

namespace {
constexpr int kMinSide = 16;             // a smaller picture stays with Kodi
constexpr int kMaxBits = 10;
constexpr double kRateTolerance = 0.05;  // timestamps this close to the stream's rate change nothing
constexpr int kAnimeMaxLines = 1080;     // the anime upscalers take pictures up to here
constexpr int kFixedFrom = 9;            // multipliers from here are taken as set, not decided by the engine
enum { kNoUpscaler, kNis, kFsr1 };       // EngineCfg::upscaler

bool HasDolbyVision(const AVStream* st)
{
    const AVCodecParameters* p = st->codecpar;
    if (p->codec_tag == MKTAG('d', 'v', 'h', '1') || p->codec_tag == MKTAG('d', 'v', 'h', 'e')) return true;
    return av_packet_side_data_get(p->coded_side_data, p->nb_coded_side_data, AV_PKT_DATA_DOVI_CONF) != nullptr;
}

// Kodi full screen (Auto: no window composition per shown frame), on every platform: Kodi's own rendering resolution
// (kodi::gui::GetVideoResolution) is RES_WINDOW (15) in windowed mode, RES_DESKTOP (16) and up full screen
constexpr int kKodiResWindow = 15;
int KodiFullscreen() { const int r = kodi::gui::GetVideoResolution(); return r < 0 ? -1 : r != kKodiResWindow ? 1 : 0; }

// the picture's display shape fitted into the screen, even sides
void FitScreen(const InputSys* in, const AVStream* st, int& ow, int& oh)
{
    const double dar = DisplayAspect(st);
    ow = in->plan.screenW; oh = int(std::lround(in->plan.screenW / dar));
    if (oh > in->plan.screenH) { oh = in->plan.screenH; ow = int(std::lround(in->plan.screenH * dar)); }
    ow &= ~1; oh &= ~1;
}

// the upscaler and output size: Auto = NIS to the screen on the GPU engine, except on Windows, where Kodi's DXVA
// renderer can run RTX / Intel Video Super Resolution on the add-on's pictures (better than any shader upscaler)
void DecideUpscale(const InputSys* in, const AVStream* st, pmk::EngineCfg& c, std::string& why)
{
    const AVCodecParameters* p = st->codecpar;
    int mode = Config(in)[ks::kKodi_kodiUpscale];   // the upscale row's value (Value: by its word)
    // the anime upscaler (pmml: ArtCNN / CuNNy / AnimeSR, Setup's anime models): asked for (Anime), or Auto once the decoder
    // MEASURES drawn animation (ContentDetect and its DrawnPolicy; prepared here as animeAutoModel, switched by the decoder) when the
    // picture is enlarged; the engine then runs at its output size (anime_sr_engine.h)
    const bool autoAnime = mode == Value(ks::kKodi_kodiUpscale, "Auto");
    std::string hdrNote;
    if (mode == Value(ks::kKodi_kodiUpscale, "Anime") || autoAnime) {
        const std::string rt = PmmlRuntime();
        const AVCodecParameters* q = st->codecpar;
        const bool bigger = Enlarged(q, in->plan.screenW, in->plan.screenH);
        // Auto on HDR: the add-on's engines feed the model the decoded planes (PQ / HLG code values, not the SDR
        // pictures it is trained on): left out there (content_detect.h AutoAnimeSrTakesTransfer)
        const int tr = CodePoint(Transfer(in));
        const bool hdrOut = autoAnime && !pushmpc::content::AutoAnimeSrTakesTransfer(pushmpc::content::AnimeSrFeed::CodedPlanes, tr);
        if (hdrOut && !rt.empty()) hdrNote = "; no anime upscaler on an HDR source here (it would see PQ / HLG code values)";
        if (!rt.empty() && bigger && q->height <= kAnimeMaxLines && !hdrOut) {
            // pinned (Anime) with no model inside the share: the lightest one, over the budget (pinned values win)
            pmk::EngineCfg on = c; on.pmmlRuntime = rt; const pmk::AnimeCosts costs = pmk::AnimeCostsOf(on);
            const auto pick = pm::PickAnimeSrOrLightest(pm::policy::OrderOf(pmk::StoredPreset()).policy, unsigned(q->width), unsigned(q->height), unsigned(std::max(in->plan.screenW, q->width)), unsigned(std::max(in->plan.screenH, q->height)),
                                                        PlanFpsOrFilm(in), false, costs.card, costs.learned.data(), -1, mode == Value(ks::kKodi_kodiUpscale, "Anime"));
#if defined(_WIN32)
            // Windows: in the add-on, the anime upscaler would turn Kodi's Video Super Resolution off for the whole
            // stream (win_anime_route.h); this route (no pushcore) keeps Kodi's scaler, the anime upscaler is a setting
            if (pick.model >= 0 && autoAnime) {
                pmk::WinAnimeIn wi;
                wi.srcW = q->width; wi.srcH = q->height; wi.screenW = in->plan.screenW; wi.screenH = in->plan.screenH;
                wi.autoModel = AnimeModelId(pick.model);
                why = pmk::PlanWindowsAnime(wi).why;
                mode = Value(ks::kKodi_kodiUpscale, "Auto");
            } else
#endif
            if (pick.model >= 0 && autoAnime) {
                // Auto: prepared only; the plain route below runs until the picture is measured as drawn (always a
                // plain model here: the decoder's AnimeAutoSwitch picks a variant only where the DrawnPolicy allows it)
                c.animeAutoModel = pmk::AnimeModelPlain(AnimeModelId(pick.model));
                c.pmmlRuntime = rt;
                FitScreen(in, st, c.animeAutoOutW, c.animeAutoOutH);
                // the plain route upscales to that same size from the start (NIS), so switching the anime model on or off
                // later never changes the decoder's output size (AnimeAutoConfig)
                if (in->plan.screenW > 0) mode = Value(ks::kKodi_kodiUpscale, "NIS");
                why = "upscaling: NIS to the screen; the anime upscaler takes over once the picture is measured as drawn animation";
            } else if (pick.model >= 0) {
                c.animeModel = AnimeModelId(pick.model);
                c.pmmlRuntime = rt;
                why = "upscaling: anime upscaler " + std::string(pick.note.begin(), pick.note.end()) + (mode == Value(ks::kKodi_kodiUpscale, "Anime") ? " (your setting)" : " (Auto, animation)");
                if (in->plan.screenW > 0) mode = Value(ks::kKodi_kodiUpscale, "NIS");   // NIS from its output to the screen when that is still larger
            }
        } else if (mode == Value(ks::kKodi_kodiUpscale, "Anime")) {
            why = rt.empty() ? "upscaling: anime upscaler: pmml's runtime with the anime models is not installed" : "upscaling: anime upscaler: the picture is not enlarged";
            mode = Value(ks::kKodi_kodiUpscale, "Auto");
        }
        if (mode == Value(ks::kKodi_kodiUpscale, "Anime")) mode = Value(ks::kKodi_kodiUpscale, "Auto");
    }
    if (in->plan.kodiEnlarges && mode == Value(ks::kKodi_kodiUpscale, "Auto")) { if (why.empty()) why = "upscaling: Kodi's video scaler (Windows: RTX / Intel Video Super Resolution when enabled in Kodi)" + hdrNote; return; }
    if (mode == Value(ks::kKodi_kodiUpscale, "Auto")) mode = Value(ks::kKodi_kodiUpscale, "NIS");
    if (mode == Value(ks::kKodi_kodiUpscale, "Kodi") || mode == Value(ks::kKodi_kodiUpscale, "X2")) { why = mode == Value(ks::kKodi_kodiUpscale, "Kodi") ? "upscaling: Kodi's video scaler (your setting)" : "upscaling: x2 in the add-on (test)"; return; }
    if (in->plan.screenW <= 0 || in->plan.screenH <= 0) { why = "upscaling: screen size unknown: Kodi's video scaler"; return; }
    int ow = 0, oh = 0;
    FitScreen(in, st, ow, oh);
    if (!Enlarged(p, ow, oh)) { pmk::NotEnlarged(c); why = "upscaling: the screen is not larger than the video: none"; return; }
    c.upscaler = mode == Value(ks::kKodi_kodiUpscale, "FSR") ? kFsr1 : kNis;
    // square pixels at the output: the upscaler also undoes anamorphic storage
    c.outWidth = ow; c.outHeight = oh;
    c.upscalerByAuto = Config(in)[ks::kKodi_kodiUpscale] == Value(ks::kKodi_kodiUpscale, "Auto");
    why = std::string("upscaling: ") + (mode == Value(ks::kKodi_kodiUpscale, "FSR") ? "FSR1" : "NIS") + " to " + std::to_string(ow) + "x" + std::to_string(oh) +
          (Config(in)[ks::kKodi_kodiUpscale] == Value(ks::kKodi_kodiUpscale, "Auto") ? " (Auto)" : " (your setting)") + hdrNote;
}
} // namespace

std::string AnimeModelId(int model)
{
    const std::wstring id = pm::AnimeSrModel(model).id;
    return std::string(id.begin(), id.end());
}
// pmml's runtime with the anime models: pm::MlRuntimeFolder's one order (no settings reader here: off Windows no stored rank)
std::string PmmlRuntime() { return pm::MlRuntimeDirA(pm::AnimeSrMarks()); }

void PlanDecide(InputSys* in)
{
    in->plan.decode = false;
    in->plan.k = 1;
    const AVStream* st = FileVideo(in);
    if (!st) return;
    const AVCodecParameters* p = st->codecpar;
    int rate = 0, scale = 0;
    in->plan.fps = StreamFps(st, rate, scale);
    std::string why;
    const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(AVPixelFormat(p->format));
    const int bits = d ? d->comp[0].depth : 8;
    ColourMeasure(in, st, bits);
    const AVColorTransferCharacteristic trc = Transfer(in);
    double probeFps = 0;   // from the decoded timestamps
    if (!Config(in)[ks::kKodi_enable]) why = Config(in).readable ? "off in the add-on settings" : "Kodi could not read the add-on settings";
    else if (!avcodec_find_decoder(p->codec_id)) why = std::string("no decoder for ") + avcodec_get_name(p->codec_id);
    else if (HasDolbyVision(st)) why = "Dolby Vision: Kodi's own decoder keeps it";
    else if (IsHdrTransfer(trc) && PM_KODI22 && !Config(in)[ks::kKodi_kodiHdr]) why = "HDR is off in the add-on settings";
    else if (IsHdrTransfer(trc) && !PM_KODI22 && !Config(in)[ks::kKodi_kodiHdr21Sdr])
        why = "HDR: Kodi 21 cannot take HDR pictures from an add-on (frame generation in SDR is an add-on setting)";
    // every stream is measured
    else if (const auto il = IlProbe(in, st, probeFps);
             il == pushmpc::content::InterlaceMeter::kInterlaced || il == pushmpc::content::InterlaceMeter::kTelecine)
        why = il == pushmpc::content::InterlaceMeter::kTelecine ? "film in a TV signal (2:3 pulldown measured): Kodi plays it as it does without PushMPC"
                                                                : "interlaced (field combing measured): Kodi deinterlaces it";
    else if (p->width < kMinSide || p->height < kMinSide) why = "picture too small";
    // the frame rate the decoded timestamps show wins over the container's tag (measured while probing above)
    if (why.empty() && probeFps > 1.0 && (in->plan.fps <= 0 || std::fabs(probeFps - in->plan.fps) / probeFps > kRateTolerance)) {
        Log(ADDON_LOG_INFO, "frame rate measured from the timestamps: %.3f fps (the stream says %.3f)", probeFps, in->plan.fps);
        in->plan.fps = probeFps;
    }
    // its own check: chained onto the frame-rate branch, a >10-bit stream with a measured rate skipped the refusal
    if (why.empty() && bits > kMaxBits) why = "more than 10 bits per sample";
    if (!why.empty()) {
        Log(ADDON_LOG_INFO, "video stays with Kodi's decoder: %s", why.c_str());
        return;
    }
    in->plan.decode = true;
    in->plan.toneMap = !PM_KODI22 && IsHdrTransfer(trc);   // only reached with the setting on
    if (in->plan.toneMap) Log(ADDON_LOG_INFO, "HDR on Kodi 21: tone-mapped to SDR BT.709 for frame generation (add-on setting)");
    in->plan.bits = bits;
    in->plan.outW = p->width; in->plan.outH = p->height;
}

bool PlanLate(InputSys* in)
{
    if (in->plan.decode || !in->plan.playback || !OptionsChanged(in)) return false;
    OptionsRead(in);
    if (!Config(in)[ks::kKodi_enable]) return false;
    InputSys look;   // deciding reads ahead: in a reader of its own, the film stays at its place
    look.settings = in->settings;
    if (FileOpen(&look, in->file.url)) PlanDecide(&look);
    FileClose(&look);
    if (!look.plan.decode) return false;
    InPlan& to = in->plan;
    const InPlan& p = look.plan;
    to.decode = true; to.fps = p.fps; to.bits = p.bits; to.toneMap = p.toneMap; to.outW = p.outW; to.outH = p.outH;
    in->colour = look.colour;
    Log(ADDON_LOG_INFO, "a setting changed while the film plays: Kodi opens the video again with PushMPC");
    return true;
}

void PlanPrepare(InputSys* in)
{
    BetweenStop();
    in->plan.playback = true;
    const AVStream* st = FileVideo(in);
    if (in->plan.prepared || !in->plan.decode || !st) return;
    in->plan.prepared = true;
    const AVCodecParameters* p = st->codecpar;
    const int bits = in->plan.bits;
    std::string why;
    BufsDecide(in, bits);
    in->plan.cfg = pmk::EngineCfg{};
    in->plan.cfg.width = p->width; in->plan.cfg.height = p->height; in->plan.cfg.bits = bits > 8 && !in->plan.toneMap && !Force8Bit(in) ? 10 : 8;
    in->plan.cfg.threads = Config(in)[ks::kKodi_portableThreads]; in->plan.cfg.quality = Config(in)[ks::kKodi_portableQuality];
    in->plan.cfg.backend = Config(in)[ks::kKodi_kodiEngine];   // the Engine row's value: CPU / GPU pin an engine; Auto and Core (pushcore first, Windows) leave the engines' Auto
#if defined(__ANDROID__) && defined(PM_AHB)
    in->plan.cfg.external = true;   // decoder frames straight into the engine (AImageReader hardware buffers)
#endif
#if PM_KODI22 && defined(_WIN32)
    in->plan.cfg.semiPlanar = true;   // NV12 / P010: the DXVA renderer uploads them with a plain copy
#endif
    if (DmaBufs(in) && in->plan.cfg.bits > 8) in->plan.cfg.semiPlanar = true;   // 10-bit dma-bufs as P010 (DRM_FORMAT_P010)
    in->plan.cfg.enable = Config(in)[ks::kKodi_enable] != 0;
    if (!in->plan.cfg.enable) {   // switched off while the film plays: the decoded pictures as they are; the next film is Kodi's own decoder's
        in->plan.engine.reset();
        in->plan.k = 1; in->plan.outW = p->width; in->plan.outH = p->height;
        EngineRuns(in, nullptr, p->width, p->height, p->width, p->height, 1);
        Log(ADDON_LOG_INFO, "PushMPC is off: the pictures pass as they are");
        return;
    }
    std::string upWhy, engWhy;
    const char* of = "your setting";
    const double hz = Config(in)[ks::kKodi_kodiDisplayHz] > 0 ? double(Config(in)[ks::kKodi_kodiDisplayHz]) : pm_display_hz(&of);
    Log(ADDON_LOG_INFO, "screen: %.3f Hz (%s)", hz, of);
    in->plan.cfg.matrix = Matrix(in);   // the content measurement reads both on every route
    in->plan.cfg.wide = Wide(in, in->plan.cfg.matrix);
    in->plan.cfg.fullRange = OutRange(in) == pm::YuvColour::kFull;
    in->plan.cfg.preset = pmk::StoredPreset();   // what gives way in a late film and the screen its count is paced on, on every route too
    pm::PlayerPreset::Is(in->plan.cfg.preset);
    in->plan.cfg.srcFps = in->plan.fps; in->plan.cfg.displayHz = hz;
    in->plan.live.Lacks({ pm::live::EngineAway().row });   // asked anew, whichever engine it was
    in->plan.cfg.lacks = [in](const pm::live::Lack& l) { in->plan.live.Lacks(l); };
#if defined(_WIN32)
    if (PcPrepare(in, st, bits, hz, engWhy)) return;
#endif
    in->plan.cfg.smoother = Config(in)[ks::kKodi_smoother];
    in->plan.cfg.hudLock = Config(in)[ks::kKodi_hudLock];
    in->plan.cfg.hdr = IsHdrTransfer(Transfer(in)) && !in->plan.toneMap;
    in->plan.cfg.light = in->plan.cfg.hdr ? Transfer(in) == AVCOL_TRC_SMPTE2084 ? pm::Light::Pq : pm::Light::Hlg : pm::Light::Sdr;
    if (Config(in)[ks::kKodi_kodiUpscale] != Value(ks::kKodi_kodiUpscale, "X2")) in->plan.cfg.vision = pmk::StoredVision();   // the test path scales the engine's pictures itself
    in->plan.cfg.bppEq = pm::BitsPerPixel(FileBits(in), uint32_t(p->width), uint32_t(p->height), PlanFpsOrFilm(in), 0);
    ScreenAsk(in);
    DecideUpscale(in, st, in->plan.cfg, upWhy);
    in->plan.cfg.fullscreen = KodiFullscreen();
    in->plan.cfg.opens = !in->screen.plays;   // a film that a decoder of ours had is under way, whoever asks for another engine: what it has stays, and what was left out when it opened stays out
    if (in->plan.cfg.opens) in->plan.notLarger = false;
    const auto kodis = [&](const char* why) { pmk::NotEnlarged(in->plan.cfg); upWhy += why; };
    if (in->plan.notLarger && in->plan.cfg.upscalerByAuto) kodis("; not in this film, which had no time for it when it opened: Kodi's video scaler");
    const int up = Config(in)[ks::kKodi_kodiUpscale] == Value(ks::kKodi_kodiUpscale, "X2") ? 2 : 1;
    in->plan.cfg.matrix = (in->plan.cfg.outHeight ? TakenFor(in, in->plan.cfg.outWidth, in->plan.cfg.outHeight) : TakenFor(in, p->width * up, p->height * up)).matrix;   // of the pictures it gets
    in->plan.engine = pmk::OpenEngine(in->plan.cfg, EngineLeft(in), engWhy);
    in->plan.cfg.opens = false;   // an engine that comes later joins the film
    in->plan.live.Lacks(pm::CudaLack(in->plan.cfg.backend == Value(ks::kKodi_kodiEngine, "Auto")));
    if (in->plan.cfg.upscaler && in->plan.engine) {
        const bool card = in->plan.engine->IsGpu(); const char* const why = card ? "; not here: Kodi's video scaler" : "; the CPU engine has no upscaler: Kodi's video scaler";
        if (in->plan.cfg.animeModel.empty() && in->plan.engine->OutWidth() == p->width && in->plan.engine->OutHeight() == p->height) { in->plan.notLarger = card; kodis(why); }   // card: the film has no time for it, the engine's line says so
        else if (!card) upWhy += why;   // behind an anime model, which enlarges by itself
    }
    if (in->plan.engine) in->colour.range = AVColorRange(OutRange(in));
    if (!in->plan.engine) {
        why = "no engine (" + engWhy + "): x1";
    } else if (in->plan.engine->FixedK() > 0) {   // the NVIDIA engine: its own Auto plan, fixed for the stream
        in->plan.k = std::max(1, in->plan.engine->DecideK(Config(in)[ks::kKodi_smoother], in->plan.fps, hz, why));
    } else if (Config(in)[ks::kKodi_smoother] >= kFixedFrom) {
        in->plan.k = std::min(Config(in)[ks::kKodi_smoother], in->plan.engine->MaxK());
        why = "x" + std::to_string(in->plan.k) + (in->plan.k < Config(in)[ks::kKodi_smoother] ? " (your setting x" + std::to_string(Config(in)[ks::kKodi_smoother]) +
              ", this engine's highest)" : " (your setting)");
    } else {
        in->plan.k = std::max(1, in->plan.engine->DecideK(Config(in)[ks::kKodi_smoother], in->plan.fps, hz, why));
    }
    ScreenTell(in);
    pm::live::Lack unseen = in->plan.engine ? in->plan.engine->SeenLack() : pm::live::Lack{}; unseen.row = ks::kTable[ks::kRow_colourVision].key;
    if (!pm::live::Runs(unseen)) in->plan.cfg.vision = {};   // left out: nobody lays it, also no engine that comes later
    in->plan.live.Lacks(unseen);
    if (in->plan.engine) in->plan.k = std::clamp(in->plan.k, 1, std::max(1, in->plan.engine->MaxK()));
    in->plan.outW = in->plan.engine ? in->plan.engine->OutWidth() * up : p->width * up;
    in->plan.outH = in->plan.engine ? in->plan.engine->OutHeight() * up : p->height * up;
    if (in->plan.engine) pmk::TellRoute(*in->plan.engine, [](const std::string& line) { Log(ADDON_LOG_INFO, "%s", line.c_str()); });
    EngineRuns(in, in->plan.engine.get(), p->width, p->height, in->plan.outW, in->plan.outH, in->plan.k);
    LogVideo(in, p, hz);
    Log(ADDON_LOG_INFO, "engine: %s%s", in->plan.engine ? in->plan.engine->Describe().c_str() : "none", engWhy.empty() ? "" : (" [" + engWhy + "]").c_str());
    Log(ADDON_LOG_INFO, "HUD Lock: %s", in->plan.cfg.hudLock == 1 ? "on" : in->plan.cfg.hudLock == 0 ? "off" : "auto");
    Log(ADDON_LOG_INFO, "%s; output %dx%d", upWhy.c_str(), in->plan.outW, in->plan.outH);
    Log(ADDON_LOG_INFO, "multiplier: %s", why.c_str());
}

void PlanAgain(InputSys* in)
{
#if defined(_WIN32)
    if (!in->shown || in->pc.route) return;
    in->plan.prepared = false;
    PlanPrepare(in);
#endif
}

void PlanUserSet(InputSys* in)
{
    OptionsRead(in);
    in->plan.prepared = false;
    PlanPrepare(in);
}
void PlanScreen(InputSys* in, int w, int h) { in->plan.screenW = w; in->plan.screenH = h; }
void PlanSpeed(InputSys* in, int speed)
{
    const int was = in->speed.exchange(speed);
    if (speed != was && speed) pm::step::PostBreak(in->breaks, was ? pm::step::Broke::Speed : pm::step::Broke::Stand);   // a pause counts when it ends
}
double PlayingSpeed(const InputSys* in) { return in->speed / 1000.0; }
bool Playback(const InputSys* in) { return in->plan.playback; }
bool PlanOurs(const InputSys* in) { return in->plan.decode && in->plan.prepared; }
int PlanK(const InputSys* in) { return in->plan.k; }
double PlanFrameUs(const InputSys* in) { return in->plan.fps > 0 ? 1e6 / in->plan.fps : 0.0; }
double PlanFpsOrFilm(const InputSys* in) { return in->plan.fps > 0 ? in->plan.fps : kFilmFps; }
bool ToneMap(const InputSys* in) { return in->plan.toneMap; }
int PlanOutW(const InputSys* in) { return in->plan.outW; }
int PlanOutH(const InputSys* in) { return in->plan.outH; }
int ScreenW(const InputSys* in) { return in->plan.screenW; }
int ScreenH(const InputSys* in) { return in->plan.screenH; }
bool Enlarged(const AVCodecParameters* p, int w, int h)
{
    constexpr int kTenths = 11;
    return w > p->width * kTenths / 10 || h > p->height * kTenths / 10;
}
const pmk::EngineCfg& EngineConfig(const InputSys* in) { return in->plan.cfg; }
std::unique_ptr<pmk::IEngine> TakeEngine(InputSys* in) { return std::move(in->plan.engine); }
void EngineRuns(InputSys* in, const pmk::IEngine* e, int w, int h, int outW, int outH, int k)
{
    if (e && e->Stands()) return;   // the call that stands was one of the plan's own: EngineLeft has said so
    pm::live::Facts f = pm::live::EngineFacts(e ? e->Names().back() : "", unsigned(w), unsigned(h), unsigned(outW), unsigned(outH), in->plan.fps, k);
    f.st.hdr = e && e->Hdr();
    in->plan.live.Say(f);
}
pmk::Left EngineLeft(InputSys* in)
{
    return [in](const std::string& why, bool ends) {
        if (ends) return Log(ADDON_LOG_WARNING, "the engine's end is left to itself (%s)", why.c_str());
        Log(ADDON_LOG_WARNING, "the engine does not answer (%s): the film goes on without it", why.c_str());
        pm::live::Facts off; off.off = pm::live::kLeft; in->plan.live.Say(off);
    };
}
void PlanOutput(InputSys* in, int k, int w, int h) { in->plan.k = k; in->plan.outW = w; in->plan.outH = h; }
void LogVideo(const InputSys* in, const AVCodecParameters* p, double hz)
{
    Log(ADDON_LOG_INFO, "video: %s %dx%d %d-bit %.3f fps, display %.2f Hz, screen %dx%d", avcodec_get_name(p->codec_id), p->width,
        p->height, in->plan.bits, in->plan.fps, hz, in->plan.screenW, in->plan.screenH);
}

} // namespace pmkodi
