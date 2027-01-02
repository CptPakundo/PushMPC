// iina_film.cpp: see iina_film.h.
#include "iina_film.h"
#include "../../../base/env.h"   // the one environment reader
#include "hud_planes.h"   // hudlock::FromTri (first path to the rule: it sets how it compiles)
#include <algorithm>
#include <atomic>
#include "../../../base/clock.h"
#include "../../../logic/auto/step/failed.h"
#include "../../../logic/auto/step/playing.h"   // the film that plays: is it late, what it still takes
#include "../../../logic/content/content_detect.h"
#include "../../../logic/number.h"   // Printed: a number of an option
#include "../../../platform/os/status_file.h"   // the record of what plays, for the app
#include "pushmpc/content_model.h"   // the image model (pmml: CoreML, else CPU)
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <exception>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
extern "C" {
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavutil/avutil.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
#include <libavutil/dovi_meta.h>                  // pmeng.h's HDR fill
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/pixdesc.h>

// AVFrame.duration is FFmpeg 6 and later (libavutil 58); older majors (Homebrew's ffmpeg@4, libavutil 56) carry the frame's
// duration in pkt_duration. The bridge is built once per FFmpeg major (pushmpc-iina-av<libavutil major>.so)
#if LIBAVUTIL_VERSION_MAJOR >= 58
#define PM_DURATION(fr) ((fr)->duration)
#else
#define PM_DURATION(fr) ((fr)->pkt_duration)
#endif
// the decoder's interlace flag (a prior only): AVFrame.flags from libavutil 58.7, interlaced_frame before
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(58, 7, 100)
#define PM_INTERLACED(fr) (((fr)->flags & AV_FRAME_FLAG_INTERLACED) != 0)
#else
#define PM_INTERLACED(fr) ((fr)->interlaced_frame != 0)
#endif
// the interlace meter's flag (content_detect.h CombMeter: it only breaks the tie on line-doubled frames): +1 when the
// frame says interlaced, -1 otherwise (mpv's frames carry no stated field order; a missing flag is the decoder's default)
#define PM_IL_FLAG(fr) (PM_INTERLACED(fr) ? 1 : -1)
}
#include <dlfcn.h>
#include <CoreVideo/CoreVideo.h>
#include "apple_bounded.h"
#include "apple_buffers.h"
#include "backend.h"        // pmvs::kPortableMaxK: the built-in portable engine's ceiling
#include "platform.h"       // pmvs::ReadSetting, the stored settings
#include "pmeng_load.h"
#include "portable_engine.h"
#include "../../../engines/gpu/film_around.h"   // film grain removal, Colour vision assist
#include "../../../logic/hdr/side_trace.h"    // DvOfRpu
#include "../../../logic/picture/out_yuv.h"   // the colours of a film that names none
using namespace pmvs;

namespace pmiina {

Av g_av;
std::atomic<double> g_displayFps{ 0 }, g_containerFps{ 0 }, g_speed{ 1 };
std::atomic<bool> g_rateReset{ false };
std::atomic<int> g_ilVerdict{ 0 };
std::atomic<int> g_contentClass{ 0 };

bool Av::Load()
{
    auto sym = [](const char* n) { return dlsym(RTLD_DEFAULT, n); };
#define PM_SYM(field, name) field = reinterpret_cast<decltype(field)>(sym(name)); if (!field) { Log("FFmpeg symbol %s not found", name); return false; }
    PM_SYM(avutil_version, "avutil_version") PM_SYM(avfilter_version, "avfilter_version") PM_SYM(frame_alloc, "av_frame_alloc")
    PM_SYM(frame_free, "av_frame_free") PM_SYM(frame_copy_props, "av_frame_copy_props") PM_SYM(frame_get_buffer, "av_frame_get_buffer")
    PM_SYM(frame_move_ref, "av_frame_move_ref") PM_SYM(frame_unref, "av_frame_unref") PM_SYM(frame_ref, "av_frame_ref") PM_SYM(buffer_create, "av_buffer_create")
    PM_SYM(buffer_ref, "av_buffer_ref") PM_SYM(buffer_unref, "av_buffer_unref") PM_SYM(frame_remove_side_data, "av_frame_remove_side_data") PM_SYM(hwframe_ctx_alloc, "av_hwframe_ctx_alloc")
    PM_SYM(hwframe_ctx_init, "av_hwframe_ctx_init") PM_SYM(hwdevice_ctx_create, "av_hwdevice_ctx_create")
    PM_SYM(hwframe_transfer_data, "av_hwframe_transfer_data")
#undef PM_SYM
    return true;
}

namespace {

// the originals of the hooked functions
int (*o_parse2)(AVFilterGraph*, const char*, AVFilterInOut**, AVFilterInOut**) = nullptr;
AVFilterContext* (*o_alloc_filter)(AVFilterGraph*, const AVFilter*, const char*) = nullptr;
int (*o_create_filter)(AVFilterContext**, const AVFilter*, const char*, const char*, void*, AVFilterGraph*) = nullptr;
void (*o_graph_free)(AVFilterGraph**) = nullptr;
int (*o_add_frame)(AVFilterContext*, AVFrame*) = nullptr;
unsigned (*o_failed_requests)(AVFilterContext*) = nullptr;
int (*o_get_frame_flags)(AVFilterContext*, AVFrame*, int) = nullptr;
AVRational (*o_get_frame_rate)(const AVFilterContext*) = nullptr;
// ------------------------------------------------------------------------------------------------ one marked graph
pushmpc::content::ContentDetector g_content;   // filter thread only
int g_film = 0;                                // the film's number here, for what a late one gave up; filter thread only
pm::step::FailedEngines<int> g_stuck;          // Apple's engine that did not come back in this film: after the second time not again (failed.h); filter thread only
int g_smoother = -1;                            // settings.ini Smoother for DecideK (-1: not read yet); filter thread only
std::vector<float> g_vtThumb;                   // the image model's thumbnail of a VideoToolbox frame (filter thread)

void ReleasePixelBuffer(void* opaque, uint8_t*) { CVPixelBufferRelease(static_cast<CVPixelBufferRef>(opaque)); }

AVPixelFormat SwFormatOf(OSType f)
{
    switch (f) {
    case kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange: case kCVPixelFormatType_420YpCbCr8BiPlanarFullRange: return AV_PIX_FMT_NV12;
    case kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange: case kCVPixelFormatType_420YpCbCr10BiPlanarFullRange: return AV_PIX_FMT_P010;
    default: return AV_PIX_FMT_NONE;
    }
}

apple::Colour ColourOf(const AVFrame* f)
{
    apple::Colour c;
    const pm::FilmColour film = pm::Completed({ int(f->colorspace), int(f->color_primaries), int(f->color_trc), int(f->color_range) }, pm::kMpvTakes, f->width, f->height);
    c.matrix = film.matrix; c.transfer = film.transfer; c.primaries = film.primaries;
    c.fullRange = f->color_range == AVCOL_RANGE_JPEG;
    return c;
}

constexpr double kOtherRate = 0.05;     // so far off, of itself, the measured rate is another one than the container's
constexpr double kSoughtBackS = 5;      // a picture so much earlier than the image model's next one: the film was sought back
constexpr int kFlagsSaid = 3, kPlanes = 3;   // so many pictures' interlace flags are logged

struct FreeFrame { void operator()(AVFrame* f) const { g_av.frame_free(&f); } };
using Held = std::unique_ptr<AVFrame, FreeFrame>;

// Film grain removal in front of whichever engine runs (engines/grain/stage.h): the bridge shows the film's own pictures, which are the cleaned ones then. mpv makes a new graph at every seek,
// so it goes from one graph of a film to the next, and what is known of the film's grain stays
struct Grain {
    pm::grain::Stage<Held> stage; pm::grain::Storage store{}; int w = 0, h = 0, format = 0; double fps = 0; std::string of; apple::BuffersLike buffers, finished;   // of: what it was opened for; new buffers for the film's pictures, and for the engine's, which may be larger
    bool Takes(const AVFrame* f) const { return f->width == w && f->height == h && f->format == format; }
    void Rate(double now, const std::string& preset) { if (std::fabs(now - fps) > kOtherRate * now) stage.front.may(pm::grain::MayTake(fps = now, preset)); }   // measured, another one than it was opened for; a seek alone judges nothing anew
};
// ... that of the graph before, which `its` changes places with. Never destroyed: at the program's end its device may be gone
void ChangeKept(std::unique_ptr<Grain>& its) { static auto* const kept = new std::unique_ptr<Grain>(); static std::mutex lock; const std::lock_guard<std::mutex> lk(lock); kept->swap(its); }

// Colour vision assist behind whatever makes the pictures, and where nothing does (See)
struct Seen { portable::SeenLayer lays; pm::vision::Film film; apple::BuffersLike buffers; bool said = false; };

// the pictures' dates as they pass one place
struct Dates {
    int64_t last = AV_NOPTS_VALUE, before = AV_NOPTS_VALUE;
    bool Follows(int64_t pts) const { return last != AV_NOPTS_VALUE && pts != AV_NOPTS_VALUE && pts > last && (before == AV_NOPTS_VALUE || pts - last <= 3 * std::max<int64_t>(1, last - before)); }
    void Passed(int64_t pts) { before = last; last = pts; }
};

struct Bridge {
    enum class Mode { Unset, Apple, Module, Portable, Alone, Pass } mode = Mode::Unset;   // Alone: no engine, the film's own pictures without their grain
    std::unique_ptr<apple::BoundedEngine> apple;
    std::unique_ptr<portable::Engine> port;
    const pmeng_api* api = nullptr;         // the engine module (Mode::Module)
    void* eng = nullptr;
    std::unique_ptr<pme::Lent> lent;        // what it keeps while one of its calls has not come back; its end closes the engine
    uint32_t engFmt = PMENG_FMT_NONE;
    bool engDownload = false;               // VideoToolbox frames are downloaded for it
    bool engFailed = false;                 // it stopped in the film, which goes on without it (pmeng.h without)
    std::deque<Held> out;
    bool eofIn = false;
    int k = 1;
    int wantK = 0;                          // what DecideK asked for at the engine's set-up (before the engine's own ceiling)
    double decidedFps = 0;                  // the source rate it was decided with
    bool redecided = false;                 // set up again once for the measured rate (never more per graph)
    apple::SrContent srContent;             // the content hint the apple engine's upscaler order was chosen with
    bool contentRedone = false;             // set up again once for the measured content (never more per graph)
    Dates came, went;                       // as mpv hands the pictures over, and as the engine gets them
    std::optional<pm::live::Held> live; pm::live::Lack lack;   // what plays, for the app: the module tells of its own engine, this file of the others; and what it was told that does not run
    std::unique_ptr<Seen> seen; std::string unseen; pm::live::Lack noSeen;   // Colour vision assist over every picture that leaves (null: off); why it was left out of this film, in words and as the app hears it
    std::unique_ptr<Grain> grain; double grainS = 0;   // null: nothing waits; the seconds it took of the thread since the engine's last picture
    AVFrame* prevFrame = nullptr;           // props template of the previous source frame
    AVBufferRef* outFrames = nullptr;       // our AVHWFramesContext (super resolution changes the size)
    AVBufferRef* device = nullptr;
    uint64_t in = 0, produced = 0, emitted = 0;
    pm::step::KeptFilm film;                // whether the film keeps up (logic/auto/step/playing.h): mpv makes a new graph at every seek
    std::string why;
    void CloseModule() { lent.reset(); eng = nullptr; api = nullptr; }
    ~Bridge()
    {
        if (grain) { grain->stage.drop(); ChangeKept(grain); }
        if (prevFrame) g_av.frame_free(&prevFrame);
        if (outFrames) g_av.buffer_unref(&outFrames);
        if (device) g_av.buffer_unref(&device);
        if (api && eng) { char st[512] = {}; api->stats(eng, st, sizeof(st)); Log("engine stats: %s", st); CloseModule(); }
    }
};
std::mutex g_lock;
std::map<AVFilterGraph*, std::shared_ptr<Bridge>> g_graphs;    // marked graphs
std::map<AVFilterContext*, AVFilterGraph*> g_ctx;              // their filter contexts

std::shared_ptr<Bridge> BridgeOf(const AVFilterContext* ctx)
{
    auto c = g_ctx.find(const_cast<AVFilterContext*>(ctx));
    if (c == g_ctx.end()) return nullptr;
    auto g = g_graphs.find(c->second);
    return g == g_graphs.end() ? nullptr : g->second;
}

double MpvDouble(const char* name) { return std::string(name) == "display-fps" ? g_displayFps.load() : g_containerFps.load(); }

// The source rate, measured on the bridge's own input: the median frame step of the decoded timestamps
// (pushmpc::content::IntervalMeter, as Kodi and the VapourSynth filter measure it), not the container's tag ("29.97" on
// a 24p body). mpv's estimated-vf-fps, which pushmpc.lua reads, cannot serve here: it is the rate at the filter chain's
// OUTPUT (the bridge's own frames, source x k: the vsplugin CI and iina_bridge_host.c read it as such), so taking it
// as the source rate would divide k back into itself after a seek. The meter runs on mpv's core thread (Feed) and lives
// across graphs (mpv rebuilds the graph on a seek); the plugin thread asks for a reset at each new file (g_rateReset,
// MPV_EVENT_START_FILE). container-fps stays the prior until 8 steps are measured.
pushmpc::content::IntervalMeter g_rate;            // mpv's core thread only
std::atomic<double> g_measuredFps{ 0 };
// Interlaced input, measured in the picture as the DirectShow filter, Kodi and the VapourSynth routes do
// (content_detect.h CombMeter on the native luma: 24 moving frames, half or more combed; 240 frames without enough motion
// count as progressive); the decoder's interlace flag is only logged. Interlaced: the graph passes through from that
// frame on (the frames already generated go out first), and the file's later graphs (a seek) start passing through.
// Per file, on mpv's core thread (the verdict is read there too).
pushmpc::content::CombMeter g_comb;
int g_ilSeen = 0, g_ilFlagged = 0;
bool g_ilDone = false;
std::string g_ilWhy;
double SourceFps()
{
    const double m = g_measuredFps.load();
    return m > 1.0 ? m : MpvDouble("container-fps");
}

// multiplier ceilings per engine: the bridge asks for up to the highest, then each engine takes what it can do (apple:
// apple::kAppleMaxK, 16: VideoToolbox's low-latency x = 4 grid or frame-rate conversion, its self-test decides; the
// engine module reports its own; the built-in portable engine: pmvs::kPortableMaxK in backend.h, 16)
constexpr int kBridgeAppleMaxK = apple::kAppleMaxK, kBridgePortableMaxK = pmvs::kPortableMaxK, kBridgeMaxK = 16;
static_assert(kBridgeMaxK >= kBridgePortableMaxK && kBridgeMaxK >= kBridgeAppleMaxK, "the bridge asks for the highest engine ceiling");

// what is done around the engine with this film (engines/gpu/film_around.h); w, h: of a finished picture
pm::vision::Film SeenFilm(const AVFrame* f, const pmvs::PortableSettings& s)
{
    pmeng_image im = pmSized<pmeng_image>(); pmeng_image_hdr_meta(&im, f); pm::FilmColour c; c.matrix = f->colorspace; c.primaries = f->color_primaries; c.transfer = f->color_trc; c.range = f->color_range;
    return pm::vision::FilmOf(s.vision, pm::Completed(c, pm::kMpvTakes, f->width, f->height), pm::DvOfRpu(im.dovi, im.dovi_rpu_profile, im.dovi_bl_full_range != 0) == pm::DvIn::P5);
}
gpu::Around AroundOf(gpu::Size film, const pm::vision::Film& seen, pmvs::PortableSettings s, double fps, int w, int h)
{
    s.grain.film = "film " + std::to_string(g_film); return gpu::AroundFilm(WishOf(s, fps, {}), film, gpu::SeeingOf(s, seen, w, h, fps));
}

int DecideK(double srcFps)
{
    if (const char* e = pm_env("PUSHMPC_IINA_K"); e && *e) return std::clamp(atoi(e), 1, kBridgeMaxK);
    const double disp = MpvDouble("display-fps");
    if (srcFps <= 0) srcFps = SourceFps();
    // the Apple route's rule (settings.ini Smoother pinned wins; Auto: the even cadence, 24p at 240 Hz x10, 120 Hz x5;
    // display unknown: x2). The setting is read once per file (the rate check may ask on every frame)
    if (g_smoother < 0) g_smoother = pmvs::LoadPortableSettings().smoother;
    return std::clamp(apple::DecideAppleK(g_smoother, srcFps, disp).k, 1, kBridgeMaxK);
}

// an output AVFrame from a CVPixelBuffer (retained by the frame)
AVFrame* WrapPixelBuffer(Bridge& b, const AVFrame* tmpl, CVPixelBufferRef pb, int64_t pts, int64_t duration)
{
    AVFrame* f = g_av.frame_alloc();
    if (!f) { CVPixelBufferRelease(pb); return nullptr; }
    g_av.frame_copy_props(f, tmpl);
    f->format = AV_PIX_FMT_VIDEOTOOLBOX;
    f->width = int(CVPixelBufferGetWidth(pb)); f->height = int(CVPixelBufferGetHeight(pb));
    f->data[3] = reinterpret_cast<uint8_t*>(pb);
    f->buf[0] = g_av.buffer_create(reinterpret_cast<uint8_t*>(pb), 0, ReleasePixelBuffer, pb, 0);
    f->pts = pts;
    PM_DURATION(f) = duration;
    const bool sameSize = tmpl->hw_frames_ctx && f->width == tmpl->width && f->height == tmpl->height;
    if (sameSize) f->hw_frames_ctx = g_av.buffer_ref(tmpl->hw_frames_ctx);
    else {
        if (b.outFrames) {   // made for another output size (the engine was set up again with another upscaler)
            const auto* oc = reinterpret_cast<const AVHWFramesContext*>(b.outFrames->data);
            if (oc->width != f->width || oc->height != f->height) g_av.buffer_unref(&b.outFrames);
        }
        if (!b.outFrames) {
            AVBufferRef* dev = tmpl->hw_frames_ctx ? reinterpret_cast<AVHWFramesContext*>(tmpl->hw_frames_ctx->data)->device_ref : nullptr;
            if (!dev && !b.device && g_av.hwdevice_ctx_create(&b.device, AV_HWDEVICE_TYPE_VIDEOTOOLBOX, nullptr, nullptr, 0) < 0) { Log("no VideoToolbox device"); }
            if (!dev) dev = b.device;
            if (dev) {
                AVBufferRef* fr = g_av.hwframe_ctx_alloc(dev);
                auto* hc = reinterpret_cast<AVHWFramesContext*>(fr->data);
                hc->format = AV_PIX_FMT_VIDEOTOOLBOX;
                hc->sw_format = SwFormatOf(CVPixelBufferGetPixelFormatType(pb));
                hc->width = f->width; hc->height = f->height;
                if (g_av.hwframe_ctx_init(fr) < 0) { Log("av_hwframe_ctx_init failed"); g_av.buffer_unref(&fr); }
                b.outFrames = fr;
            }
        }
        if (b.outFrames) f->hw_frames_ctx = g_av.buffer_ref(b.outFrames);
    }
    return f;
}

bool ConfigureApple(Bridge& b, const AVFrame* f, CVPixelBufferRef pb)
{
    std::string err, info;
    if (g_stuck.Out(std::to_string(g_film), 0, apple::kName, err)) { b.why = err; return false; }
    apple::Config c;
    c.width = f->width; c.height = f->height;
    const OSType fmt = CVPixelBufferGetPixelFormatType(pb);
    c.bits = SwFormatOf(fmt) == AV_PIX_FMT_P010 ? 10 : 8;
    c.srcFps = SourceFps();
    c.k = std::min(b.k, kBridgeAppleMaxK);
    c.colour = ColourOf(f);
    if (const char* sr = pm_env("PUSHMPC_IINA_SR")) c.sr = sr;
    // Auto's upscaler order follows the picture: settings.ini Content (anime | live) pinned wins, else the class measured
    // so far (ContentDetect; until its first decision: live action); PUSHMPC_IINA_CONTENT pins it for tests
    const char* ct = pm_env("PUSHMPC_IINA_CONTENT");
    b.srContent = apple::SrContentFor(ct && *ct ? std::string(ct) : pmvs::ReadSetting("Content"), g_contentClass.load());
    c.anime = b.srContent.anime;
    // the temporal noise filter: settings.ini NoiseFilter / NoiseFilterStrength (off by default), PUSHMPC_IINA_NOISE_FILTER overrides
    const pmvs::PortableSettings nf = pmvs::PortableSettingsWith([](const char* n) { return std::string(n) == "noise_filter" ? pm_env_str("PUSHMPC_IINA_NOISE_FILTER") : std::string(); });
    c.beside = [film = gpu::Size{ c.width, c.height }, seen = SeenFilm(f, nf), nf, fps = c.srcFps, k = c.k](int w, int h) { return AroundOf(film, seen, nf, fps, w, h).Of(k); };
    c.preset = nf.preset; c.denoise = nf.noiseFilter; c.denoiseStrength = nf.noiseStrength; c.hudLock = hudlock::FromTri(nf.hudLock); c.areas = nf.areas;
    b.apple = std::make_unique<apple::BoundedEngine>([](const std::string&) { pm::live::Facts off; off.off = pm::live::kLeft; pm::live::Held::One().Say(off); });   // the log has it where the call was made
    b.apple->log = [](const std::string& m) { Log("%s", m.c_str()); };
    if (!b.apple->Configure(c, err, info)) { b.why = err; b.apple.reset(); return false; }
    b.k = std::max(1, b.apple->K());   // what VideoToolbox runs here
    Log("apple engine: %s", info.c_str());
    return true;
}

// software yuv420p / yuv420p10 through the portable engine (CPU)
bool ConfigurePortable(Bridge& b, const AVFrame* f)
{
    if (f->format != AV_PIX_FMT_YUV420P && f->format != AV_PIX_FMT_YUV420P10) { b.why += "; portable: format " + std::to_string(f->format) + " not supported"; return false; }
    b.k = std::min(b.k, kBridgePortableMaxK);
    if (b.k < 2) return false;
    portable::Config c; c.width = f->width; c.height = f->height; c.bits = f->format == AV_PIX_FMT_YUV420P10 ? 10 : 8;
    const pmvs::PortableSettings s = pmvs::LoadPortableSettings(); c.hudLock = hudlock::FromTri(s.hudLock); c.areas = s.areas;
    b.port = std::make_unique<portable::Engine>();
    std::string err;
    if (!b.port->Configure(c, err)) { b.why += "; portable: " + err; b.port.reset(); return false; }
    Log("portable engine (CPU) %dx%d %d-bit, x%d", c.width, c.height, c.bits, b.k);
    return true;
}

// ------------------------------------------------------------------------------------------------ the engine module
// libpushmpc_engine.dylib (pmeng.h): PUSHMPC_ENGINE, next to this plugin, or the Mac engine bundle pushmpc-setup unpacked
const pmeng_api* EngineModule()
{
    static pme::EngineModule m;
    static std::once_flag once;
    std::call_once(once, [] {
        std::vector<std::string> paths;
        if (const char* e = pm_env("PUSHMPC_ENGINE"); e && *e) paths.push_back(e);
        if (const std::string d = pme::FolderOf(reinterpret_cast<void*>(&EngineModule)); !d.empty()) paths.push_back(d + "libpushmpc_engine.dylib");
        const char* xdg = pm_env("XDG_DATA_HOME"); const char* home = pm_env("HOME");
        const std::string data = xdg && *xdg ? std::string(xdg) : std::string(home ? home : "") + "/.local/share";
        paths.push_back(data + "/pushmpc/plex-mac/libpushmpc_engine.dylib");
        for (const std::string& p : paths) {
            m = pme::LoadEngineModule(p);
            if (m) { Log("engine module: %s (%s)", p.c_str(), m.api.version()); return; }
            Log("engine module: %s: %s", p.c_str(), m.why.c_str());
        }
        Log("engine module: none found (pushmpc-setup install unpacks it); the built-in engines only");
    });
    return m ? &m.api : nullptr;
}

uint32_t PmFormat(int f)
{
    switch (f) {
    case AV_PIX_FMT_YUV420P: return PMENG_FMT_YUV420P;
    case AV_PIX_FMT_YUV420P10: return PMENG_FMT_YUV420P10;
    case AV_PIX_FMT_NV12: return PMENG_FMT_NV12;
    case AV_PIX_FMT_P010: return PMENG_FMT_P010;
    default: return PMENG_FMT_NONE;
    }
}

// software frames (or VideoToolbox frames, downloaded) through the engine module: Auto picks apple, then
// portable-vulkan (MoltenVK), then portable-cpu. vfgOnly (P830): VFG-EMA alone through the module's ml engine (backend=ml,
// ml_vfg_only: measured at this size, gate passed, x2 or more), tried ahead of the zero-copy apple engine; no engine = no
// change (logged, b.why untouched)
bool ConfigureModule(Bridge& b, const AVFrame* f, bool vfgOnly = false)
{
    const pmeng_api* api = EngineModule();
    if (!api) { b.why += "; no engine module"; return false; }
    int sw = f->format;
    const bool vt = f->format == AV_PIX_FMT_VIDEOTOOLBOX;
    if (vt) sw = f->data[3] ? SwFormatOf(CVPixelBufferGetPixelFormatType(reinterpret_cast<CVPixelBufferRef>(f->data[3]))) : AV_PIX_FMT_NONE;
    const uint32_t fmt = PmFormat(sw);
    if (fmt == PMENG_FMT_NONE) { b.why += "; engine module: format " + std::to_string(sw) + " not supported"; return false; }
    pmeng_device dev = pmSized<pmeng_device>(); dev.mem = PMENG_MEM_CPU;
    pmeng_stream st = pmSized<pmeng_stream>(); st.width = uint32_t(f->width); st.height = uint32_t(f->height); st.fmt = fmt;
    const double fps = SourceFps();
    if (fps > 0) { st.fps_num = int32_t(std::lround(fps * 1000)); st.fps_den = 1000; }
    st.range = f->color_range; st.matrix = f->colorspace; st.primaries = f->color_primaries; st.transfer = f->color_trc;
    pmeng_output out = pmSized<pmeng_output>();
    std::string opts;
    if (vfgOnly) {
        // the measured multiplier decides (the display's rate: the even cadence); a pinned Smoother or PUSHMPC_IINA_K stays fixed
        const char* ek = pm_env("PUSHMPC_IINA_K");
        if ((ek && *ek) || g_smoother >= 2) opts += "smoother=" + std::to_string(b.k) + "\n";
        if (const double d = MpvDouble("display-fps"); d > 0) opts += pm::Printed("display_fps=%f\n", d);
        opts += "backend=ml\nml_vfg_only=1\n";
    } else {
        opts += "smoother=" + std::to_string(b.k) + "\n";
        if (const char* be = pm_env("PUSHMPC_IINA_BACKEND"); be && *be) opts += std::string("backend=") + be + "\n";
    }
    opts += "wait_ms=" + std::to_string(int(pm::step::CallTime::kMostMs)) + "\n";   // no call holds the film for longer; Feed knows what to do then
    if (std::string out; !vfgOnly && (pm::EnginesAway::Is(apple::kName) || g_stuck.Out(std::to_string(g_film), 0, apple::kName, out))) opts += "backend=portable-vulkan\n";   // Apple's stands: not that one again through the module
    const pmvs::PortableSettings all = pmvs::LoadPortableSettings(); opts += "own_pictures=1\n" + gpu::AroundOptions(AroundOf({ f->width, f->height }, SeenFilm(f, all), all, fps, f->width, f->height));   // this path shows the source itself as the real frame (subframe 0 is skipped), its grain out where that is wanted (Grain), and lays the assist over all of them (See)
    char err[512] = {};
    void* h = api->open(&dev, &st, opts.c_str(), &out, err, sizeof(err));
    if (!h && vfgOnly) { Log("VFG-EMA not used: %s", err); return false; }
    // a module built without the ml engine answers backend=ml with another engine: only the ml engine counts here
    if (vfgOnly && std::strcmp(out.engine, "ml") != 0) { api->close(h); Log("VFG-EMA not used: the engine module has no ml engine (%s)", out.engine); return false; }
    if (!h) { b.why += std::string("; engine module: ") + err; return false; }
    if (out.mem != PMENG_MEM_CPU || out.fmt != fmt || out.width != st.width || out.height != st.height) {
        api->close(h); b.why += "; engine module: unexpected output"; return false;
    }
    b.api = api; b.eng = h; b.lent = std::make_unique<pme::Lent>(*api, h); b.engFmt = fmt; b.engDownload = vt; b.k = std::max(1, int(out.multiplier));
    Log("engine: %s: %s", out.engine, out.description);
    return true;
}

pmeng_image ImageOf(const AVFrame* f, uint32_t fmt)
{
    pmeng_image im = pmSized<pmeng_image>();
    im.mem = PMENG_MEM_CPU; im.fmt = fmt; im.width = uint32_t(f->width); im.height = uint32_t(f->height);
    im.range = f->color_range; im.matrix = f->colorspace; im.primaries = f->color_primaries; im.transfer = f->color_trc;
    pmeng_image_hdr_meta(&im, f);
    for (int i = 0; i < 4; ++i) { im.data[i] = f->data[i]; im.linesize[i] = f->linesize[i]; }
    return im;
}

AVFrame* NewSoftFrame(const AVFrame* tmpl, int64_t pts, int64_t duration)
{
    AVFrame* o = g_av.frame_alloc();
    if (!o) return nullptr;
    g_av.frame_copy_props(o, tmpl);
    o->format = tmpl->format; o->width = tmpl->width; o->height = tmpl->height;
    if (g_av.frame_get_buffer(o, 0) < 0) { g_av.frame_free(&o); return nullptr; }
    o->pts = pts; PM_DURATION(o) = duration;
    return o;
}

// ---- film grain removal
constexpr int kLuma = 0;
int SwOf(const AVFrame* f) { return f->format == AV_PIX_FMT_VIDEOTOOLBOX ? f->data[3] ? SwFormatOf(CVPixelBufferGetPixelFormatType(reinterpret_cast<CVPixelBufferRef>(f->data[3]))) : AV_PIX_FMT_NONE : f->format; }
std::optional<pm::grain::Storage> LumaOf(const AVFrame* f)
{
    switch (SwOf(f)) {
    case AV_PIX_FMT_YUV420P: case AV_PIX_FMT_NV12: return pm::grain::kNv12;
    case AV_PIX_FMT_YUV420P10: return pm::grain::StorageOf(10);
    case AV_PIX_FMT_P010: return pm::grain::kP010;
    default: return std::nullopt;
    }
}
// a picture's planes in memory while this lives, the decoder's own buffer too
class Planes {
public:
    Planes(const AVFrame* f, bool writes) : m_f(f), m_pb(f->format == AV_PIX_FMT_VIDEOTOOLBOX ? reinterpret_cast<CVPixelBufferRef>(f->data[3]) : nullptr), m_how(writes ? 0 : kCVPixelBufferLock_ReadOnly)
    { if (m_pb && CVPixelBufferLockBaseAddress(m_pb, m_how) != kCVReturnSuccess) m_ok = false; }
    ~Planes() { if (m_pb && m_ok) CVPixelBufferUnlockBaseAddress(m_pb, m_how); }
    Planes(const Planes&) = delete; Planes& operator=(const Planes&) = delete;
    pm::grain::Shown Of(int plane) const { if (!m_ok) return {}; return m_pb ? pm::grain::Shown{ CVPixelBufferGetBaseAddressOfPlane(m_pb, size_t(plane)), CVPixelBufferGetBytesPerRowOfPlane(m_pb, size_t(plane)) } : pm::grain::Shown{ m_f->data[plane], size_t(m_f->linesize[plane]) }; }
private:
    const AVFrame* m_f; CVPixelBufferRef m_pb; CVOptionFlags m_how; bool m_ok = true;
};
void CopyRows(const pm::grain::Shown& from, const pm::grain::Shown& to, size_t rows) { for (size_t y = 0; y < rows; ++y) std::memcpy(static_cast<uint8_t*>(to.data) + y * to.pitch, static_cast<const uint8_t*>(from.data) + y * from.pitch, std::min(from.pitch, to.pitch)); }
// the same picture with another luma (rows of `pitch` bytes), in memory of our own; null: it cannot be made
Held WithLuma(Bridge& b, const AVFrame* f, std::vector<uint8_t> luma, size_t pitch, apple::BuffersLike& buffers)
{
    if (f->format == AV_PIX_FMT_VIDEOTOOLBOX) {
        std::string err; auto* const pb = static_cast<CVPixelBufferRef>(buffers.Of(f->data[3], err)); if (!pb) { Log("grain removal: %s", err.c_str()); return {}; }
        Held o(WrapPixelBuffer(b, f, pb, f->pts, PM_DURATION(f))); if (!o) return {};   // it has pb from here on
        const Planes from(f, false), to(o.get(), true); const pm::grain::Shown colours = from.Of(1); if (!colours.data || !to.Of(1).data) return {};
        CopyRows({ luma.data(), pitch }, to.Of(kLuma), size_t(f->height)); CopyRows({ colours.data, colours.pitch }, to.Of(1), size_t((f->height + 1) / 2)); return o;
    }
    Held o(g_av.frame_alloc()); if (!o || g_av.frame_ref(o.get(), f) < 0) return {};   // the colours stay where they are
    AVBufferRef** const room = std::find(std::begin(o->buf), std::end(o->buf), nullptr); if (room == std::end(o->buf)) return {};
    auto* const own = new std::vector<uint8_t>(std::move(luma));
    if (!(*room = g_av.buffer_create(own->data(), own->size(), [](void* its, uint8_t*) { delete static_cast<std::vector<uint8_t>*>(its); }, own, 0))) { delete own; return {}; }
    o->data[kLuma] = own->data(); o->linesize[kLuma] = int(pitch); return o;
}
// the app hears why it does not run, or that it does again: from the engine's set-up on, of which nothing was told
void Tell(Bridge& b, const pm::live::Lack& l)
{
    if (b.mode != Bridge::Mode::Module) pm::live::Held::Lacks(l); else if (b.api->set) (void)b.api->set(b.eng, ("lacks=" + pm::live::LackText(l) + "\n").c_str());
}
void Lacks(Bridge& b, const pm::live::Lack& l) { if (l != std::exchange(b.lack, l)) Tell(b, l); }   // of grain removal
// ---- Colour vision assist, behind the engine's set-up as grain removal. The light of the finished pictures, for that one
pm::grain::ShownAs OpenSeen(Bridge& b, const AVFrame* f)
{
    static constexpr const char* kRow = pm::settings::kTable[pm::settings::kRow_colourVision].key; const pmvs::PortableSettings s = pmvs::LoadPortableSettings(); b.seen.reset(); b.noSeen = {}; if (!s.vision.On()) return pm::grain::ShownAs::Films();
    const auto off = [&](const std::string& why, pm::live::Lack l) { l.row = kRow; Tell(b, b.noSeen = l); if (why != std::exchange(b.unseen, why)) Log("Colour vision assist: %s", why.c_str()); return pm::grain::ShownAs::Films(); };
    const pm::vision::Film film = SeenFilm(f, s); if (film.foreign) return off(pm::vision::kForeign, { "", "dolby" });
    const auto store = LumaOf(f); if (!store) return off("left out, pictures of the format " + std::to_string(f->format) + " are not taken", { "", "other" });
    const int w = b.apple ? b.apple->OutWidth() : f->width, h = int(int64_t(f->height) * w / f->width); const gpu::Around around = AroundOf({ f->width, f->height }, film, s, b.decidedFps, w, h);
    const int sw = SwOf(f); const bool ten = sw == AV_PIX_FMT_P010 || sw == AV_PIX_FMT_YUV420P10; portable::Seeing as = gpu::SeeingOf(s, film, w, h, b.decidedFps); as.name = "film " + std::to_string(g_film);
    b.seen.reset(new Seen{ portable::SeenLayer(as, ten ? 10 : 8, sw == AV_PIX_FMT_P010 ? 6 : 0), film, {} }); (void)off(around.seen.Words(), around.seen.lack); return around.Light();
}
// A picture on its way to the player, whoever made it, in a copy: the decoder and the engine still look at theirs. What the film says of the light of each picture does not fit it any more
void See(Bridge& b, AVFrame* f)
{
    if (!b.seen || !LumaOf(f)) return; Held own; const int colours = (f->height + 1) / 2;
    if (f->format == AV_PIX_FMT_VIDEOTOOLBOX) {
        std::string err; auto* const pb = static_cast<CVPixelBufferRef>(b.seen->buffers.Of(f->data[3], err)); if (pb) own.reset(WrapPixelBuffer(b, f, pb, f->pts, PM_DURATION(f)));   // it has pb from here on
    } else own.reset(NewSoftFrame(f, f->pts, PM_DURATION(f)));
    {
        const Planes from(f, false); bool copied = bool(own); const bool three = SwOf(f) == AV_PIX_FMT_YUV420P || SwOf(f) == AV_PIX_FMT_YUV420P10;
        if (own) { const Planes to(own.get(), true); for (int i = 0; copied && i < (three ? kPlanes : 2); ++i) { const pm::grain::Shown a = from.Of(i), c = to.Of(i); if ((copied = a.data && c.data)) CopyRows(a, c, size_t(i ? colours : f->height)); }
            if (copied) { const auto at = [&](int i) { return static_cast<uint8_t*>(to.Of(i).data); }; const int bytes = SwOf(f) == AV_PIX_FMT_P010 ? 2 : 1; b.seen->lays.over({ at(0), ptrdiff_t(to.Of(0).pitch), at(1), three ? at(2) : at(1) + bytes, ptrdiff_t(to.Of(1).pitch), three ? 1 : 2 }, f->width, f->height); } }
        if (!copied) { if (!std::exchange(b.seen->said, true)) Log("Colour vision assist: a picture could not be copied: it goes out as it is"); return; }
    }
    for (const AVFrameSideDataType t : { PMENG_PICTURE_LIGHT }) g_av.frame_remove_side_data(own.get(), t);
    g_av.frame_unref(f); g_av.frame_move_ref(f, own.get());
}
// behind the engine's set-up: what it makes may be larger than the film. light: of its finished pictures
void OpenGrain(Bridge& b, const AVFrame* f, const pm::grain::ShownAs& light)
{
    static constexpr const char* kRow = pm::settings::kTable[pm::settings::kRow_grainRemoval].key; b.lack = { kRow };   // the records forgot what was told before this set-up
    std::unique_ptr<Grain> kept; ChangeKept(kept);
    const pmvs::PortableSettings s = pmvs::LoadPortableSettings(); pm::grain::Wish w = WishOf(s, b.decidedFps, [](const std::string& line) { Log("%s", line.c_str()); }); w.film = "film " + std::to_string(g_film);
    if (b.grain) { b.grain->Rate(b.decidedFps, s.preset); return Lacks(b, b.grain->stage.front.lack()); }   // the engine is set up again with the measured rate
    if (!w.on) return;
    const auto store = LumaOf(f); if (!store) { Lacks(b, { kRow, "other" }); Log("grain removal: off, pictures of the format %d are not taken", f->format); return; }
    const int outW = b.apple ? b.apple->OutWidth() : f->width, outH = int(int64_t(f->height) * outW / f->width);
    const std::string of = pm::Fmt("%d %dx%d %d %dx%d %g %d %d %s", g_film, f->width, f->height, SwOf(f), outW, outH, w.strength, w.back, NamesProcessor(s), s.preset.c_str());
    if (kept && kept->of == of) { b.grain = std::move(kept); b.grain->Rate(b.decidedFps, s.preset); return Lacks(b, b.grain->stage.front.lack()); }
    b.grain = std::make_unique<Grain>(); b.grain->of = of; b.grain->store = *store; b.grain->w = f->width; b.grain->h = f->height; b.grain->format = f->format; b.grain->fps = b.decidedFps;
    gpu::OpenGrainStage(b.grain->stage, uint32_t(f->width), uint32_t(f->height), *store, { outW, outH, light }, std::move(w)); Log("%s", b.grain->stage.front.line().c_str());
    Lacks(b, b.grain->stage.front.lack()); if (!b.grain->stage.later()) b.grain.reset();
}
// a finished picture gets its grain again, where that is asked for. A decoder's or an engine's buffer is written only in a copy: the engine makes the next pair of it
void PutBack(Bridge& b, Held& o)
{
    auto* const lays = b.grain->stage.front.lays(); if (!lays || o->pts == AV_NOPTS_VALUE) return;
    if (o->format == AV_PIX_FMT_VIDEOTOOLBOX) {
        std::vector<uint8_t> same; size_t pitch = 0;
        { const Planes from(o.get(), false); const pm::grain::Shown luma = from.Of(kLuma); if (!luma.data) return; pitch = luma.pitch; same.resize(pitch * size_t(o->height)); std::memcpy(same.data(), luma.data, same.size()); }
        if (Held own = WithLuma(b, o.get(), std::move(same), pitch, b.grain->finished)) o = std::move(own); else return;
    }
    const Planes to(o.get(), true); if (const pm::grain::Shown luma = to.Of(kLuma); luma.data) lays->over(luma, uint32_t(o->width), uint32_t(o->height), b.grain->store, pm::grain::TimeOf(o->pts));
}
bool Make(Bridge& b, AVFrame* f);
// What is whole goes to the engine, in order. all: nothing follows the newest one. The engine cannot go on: its picture and those behind it go out as they are, and the bridge passes the film through
void Give(Bridge& b, bool all)
{
    pm::grain::Stage<Held>& stage = b.grain->stage;
    const auto go = [&] { (void)stage.give([&](auto& it) {
        const double from = pm::MonoS(); Held p = std::move(it.picture);
        if (!it.clean.empty()) if (Held own = WithLuma(b, p.get(), std::move(it.clean), stage.pitch(), b.grain->buffers)) p = std::move(own);
        b.grainS += pm::MonoS() - from; const size_t before = b.out.size();
        if (b.mode == Bridge::Mode::Pass || !Make(b, p.get())) { b.mode = Bridge::Mode::Pass; b.out.push_back(std::move(p)); }
        for (size_t i = before; i < b.out.size(); ++i) PutBack(b, b.out[i]);
        return pm::grain::Took::Yes; }); };
    if (all) stage.end();
    Lacks(b, stage.front.lack()); go(); if (b.mode == Bridge::Mode::Pass) { stage.end(); go(); }
}

// one source frame through the bridge's engine; false: the engine cannot take it (the graph then passes through)
bool Feed(Bridge& b, AVFrame* f)
{
    ++b.in;
    {   // the source rate from the input timestamps (microseconds: mpv's lavfi time base)
        if (g_rateReset.exchange(false)) {
            g_rate.Reset(); g_measuredFps.store(0);
            g_comb.Reset(); g_ilSeen = g_ilFlagged = 0; g_ilDone = false; g_ilVerdict.store(0); g_ilWhy.clear();
            g_smoother = -1;   // settings.ini Smoother: read again for the new file
            ++g_film;
        }
        const bool disc = f->pts == AV_NOPTS_VALUE || b.came.last == AV_NOPTS_VALUE || f->pts <= b.came.last;
        if (f->pts != AV_NOPTS_VALUE && g_rate.Push(double(f->pts) / 1e6, disc)) {
            g_measuredFps.store(g_rate.fps());
            Log("source rate measured from the frame timestamps: %.3f fps (container-fps says %.3f)", g_rate.fps(), MpvDouble("container-fps"));
        }
        // set up before the measurement with another rate (the container's tag) whose multiplier differs: once more, with
        // the measured one (a new pair starts; the frames already out stay)
        const double m = g_measuredFps.load();
        if (!b.redecided && b.mode != Bridge::Mode::Unset && b.mode != Bridge::Mode::Pass && m > 1.0 && b.decidedFps > 0 &&
            std::fabs(m - b.decidedFps) / m > kOtherRate && DecideK(m) != b.wantK) {
            b.redecided = true;
            Log("the measured %.3f fps asks for x%d (set up with %.3f fps: x%d): the engine is set up again", m, DecideK(m), b.decidedFps, b.wantK);
            b.apple.reset(); b.port.reset();
            b.CloseModule();
            b.mode = Bridge::Mode::Unset; b.why.clear();
            b.came = b.went = {};   // no pair across the new set-up
        }
        // the apple engine chose its upscaler before the picture was measured (or a scene since then decided otherwise):
        // once per graph, set it up again so Auto's order follows the measured class (ArtCNN first for anime)
        if (!b.contentRedone && b.mode == Bridge::Mode::Apple && b.apple &&
            apple::SrContentRedo(b.srContent, g_contentClass.load(), pm_env("PUSHMPC_IINA_SR") ? pm_env("PUSHMPC_IINA_SR") : "auto", b.apple->OutWidth() != f->width)) {
            b.contentRedone = true;
            Log("the picture measures as %s (the upscaler was chosen for %s): the engine is set up again", g_contentClass.load() == 1 ? "anime" : "live action",
                b.srContent.anime ? "anime" : "live action");
            b.apple.reset();
            b.mode = Bridge::Mode::Unset; b.why.clear();
            b.came = b.went = {};   // no pair across the new set-up
        }
    }
    const bool combed = g_ilVerdict.load() == 2;   // measured interlaced earlier in this file (an earlier graph): no engine, and no grain removal, for the rest of it
    if (combed && b.mode != Bridge::Mode::Unset) { b.mode = Bridge::Mode::Pass; return false; }
    if (b.mode == Bridge::Mode::Unset) {
        b.live.reset(); pm::live::Held::One().Film(g_film);   // before anybody tells it anything
        b.decidedFps = SourceFps();
        b.k = b.wantK = combed ? 1 : DecideK(b.decidedFps);
        // P830: VFG-EMA first (the Apple route's rule: measured, gate passed, x2 or more), else the apple engine as before
        bool vfgOn = false;
        if (combed) b.why = "interlaced: " + g_ilWhy + ", earlier in this file";
        else if (pmvs::BridgeTriesVfgFirst(b.k, pm_env("PUSHMPC_IINA_BACKEND") ? pm_env("PUSHMPC_IINA_BACKEND") : "")) {
            const std::string w = b.why;
            vfgOn = ConfigureModule(b, f, true);
            if (!vfgOn) b.why = w;
        }
        if (vfgOn) { b.mode = Bridge::Mode::Module; Log("engine: VFG-EMA through the engine module, ahead of VideoToolbox"); }
        else if (!combed && f->format == AV_PIX_FMT_VIDEOTOOLBOX && f->data[3] && ConfigureApple(b, f, reinterpret_cast<CVPixelBufferRef>(f->data[3]))) { b.mode = Bridge::Mode::Apple; Log("engine: apple (VideoToolbox, zero copy)"); }
        else if (b.k >= 2 && ConfigureModule(b, f)) b.mode = Bridge::Mode::Module;
        else if (!combed && ConfigurePortable(b, f)) { b.mode = Bridge::Mode::Portable; Log("engine: portable-cpu (built in)"); }
        if (b.mode != Bridge::Mode::Module) b.live.emplace();
        const pm::grain::ShownAs light = OpenSeen(b, f); if (!combed) OpenGrain(b, f, light); else b.lack = {};
        if (b.mode == Bridge::Mode::Unset) {
            b.mode = b.grain ? Bridge::Mode::Alone : Bridge::Mode::Pass; b.k = 1;
            if (b.grain) Log("no frame generation here (%s): grain removal alone", b.why.empty() ? "x1" : b.why.c_str()); else Log("pass-through: %s", b.why.c_str());
        }
        if (b.mode == Bridge::Mode::Pass && b.lack.why.empty() && b.noSeen.why.empty()) b.live.reset();   // the film as it is, and nothing to say of it
        if (b.live) {
            static constexpr const char* kIds[] = { "apple", "portable-cpu", "grain", "" }; const int outW = b.apple ? b.apple->OutWidth() : f->width;
            (*b.live)->Say(pm::live::EngineFacts(kIds[b.mode == Bridge::Mode::Apple ? 0 : b.mode == Bridge::Mode::Portable ? 1 : b.mode == Bridge::Mode::Alone ? 2 : 3], unsigned(f->width), unsigned(f->height), unsigned(outW), unsigned(int64_t(f->height) * outW / f->width), b.decidedFps, b.k));
        }
    }
    if (b.mode == Bridge::Mode::Pass) return false;
    const double hz = MpvDouble("display-fps");
    if (!b.film.Plays() && hz > 0) b.film.Play(std::to_string(g_film), pmvs::LoadPortableSettings().preset, b.decidedFps, b.mode == Bridge::Mode::Portable ? hz : 0, false, pm::MonoS(), [](const std::string& line) { Log("%s", line.c_str()); });   // only the processor's engine makes any phase: the others keep a whole part of their count
    b.film.Speed(g_speed.load(), pm::MonoS());
    {   // what the picture is, measured (pts in mpv's lavfi time base, microseconds)
        using namespace pushmpc::content;
        Cells c;
        if (f->format == AV_PIX_FMT_YUV420P || f->format == AV_PIX_FMT_YUV420P10) {
            c = f->format == AV_PIX_FMT_YUV420P
                ? CellsFromYuv(static_cast<const uint8_t*>(f->data[0]), f->linesize[0], static_cast<const uint8_t*>(f->data[1]), static_cast<const uint8_t*>(f->data[2]), f->linesize[1], f->width, f->height, 8, true)
                : CellsFromYuv(reinterpret_cast<const uint16_t*>(f->data[0]), f->linesize[0] / 2, reinterpret_cast<const uint16_t*>(f->data[1]), reinterpret_cast<const uint16_t*>(f->data[2]), f->linesize[1] / 2, f->width, f->height, 10, true);
            if (!g_ilDone) {   // the meter's flag (PM_IL_FLAG): +1 when the frame says interlaced, else -1 (a missing flag is a default)
                if (f->format == AV_PIX_FMT_YUV420P) g_comb.Push(static_cast<const uint8_t*>(f->data[0]), ptrdiff_t(f->linesize[0]), f->width, f->height, 0, PM_IL_FLAG(f));
                else g_comb.Push(reinterpret_cast<const uint16_t*>(f->data[0]), ptrdiff_t(f->linesize[0] / 2), f->width, f->height, 2, PM_IL_FLAG(f));
            }
        } else if (f->format == AV_PIX_FMT_VIDEOTOOLBOX && f->data[3]) {
            CVPixelBufferRef pb = reinterpret_cast<CVPixelBufferRef>(f->data[3]);
            const Planes in(f, false); const pm::grain::Shown luma = in.Of(kLuma), colours = in.Of(1);
            if (CVPixelBufferGetPlaneCount(pb) == 2 && luma.data && colours.data) {
                const OSType t = CVPixelBufferGetPixelFormatType(pb);
                const bool p10 = t == kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange || t == kCVPixelFormatType_420YpCbCr10BiPlanarFullRange;
                const int w = int(CVPixelBufferGetWidth(pb)), h = int(CVPixelBufferGetHeight(pb));
                const void *const y = luma.data, *const uv = colours.data; const ptrdiff_t ys = ptrdiff_t(luma.pitch), cs = ptrdiff_t(colours.pitch);
                c = p10 ? CellsFromYuv(static_cast<const uint16_t*>(y), ys / 2, static_cast<const uint16_t*>(uv), static_cast<const uint16_t*>(nullptr), cs / 2, w, h, 16, true)
                        : CellsFromYuv(static_cast<const uint8_t*>(y), ys, static_cast<const uint8_t*>(uv), static_cast<const uint8_t*>(nullptr), cs, w, h, 8, true);
                if (!g_ilDone) {   // P010-style words: the sample in the high bits
                    if (p10) g_comb.Push(static_cast<const uint16_t*>(y), ys / 2, w, h, 8, PM_IL_FLAG(f));
                    else g_comb.Push(static_cast<const uint8_t*>(y), ys, w, h, 0, PM_IL_FLAG(f));
                }
#if defined(PUSHMPC_CONTENT_MODEL) && PUSHMPC_CONTENT_MODEL
                static double vtNext = -1; const double tt = double(f->pts) / 1e6;
                if (f->pts != AV_NOPTS_VALUE && (vtNext < 0 || tt >= vtNext || tt < vtNext - kSoughtBackS)) {
                    vtNext = tt + 1.0;
                    g_vtThumb = p10 ? ClipInput(static_cast<const uint16_t*>(y), ys / 2, static_cast<const uint16_t*>(uv), static_cast<const uint16_t*>(nullptr), cs / 2, w, h, 16, true)
                                    : ClipInput(static_cast<const uint8_t*>(y), ys, static_cast<const uint8_t*>(uv), static_cast<const uint8_t*>(nullptr), cs, w, h, 8, true);
                }
#endif
            }
        }
        if (b.came.last == AV_NOPTS_VALUE || f->pts == AV_NOPTS_VALUE || f->pts <= b.came.last) g_content.Discontinuity();
#if defined(PUSHMPC_CONTENT_MODEL) && PUSHMPC_CONTENT_MODEL
        if (c.ok() && f->pts != AV_NOPTS_VALUE) {   // the thumbnail: software frames here, VideoToolbox frames above (g_vtThumb)
            static std::unique_ptr<ContentModel> model; static double next = -1;
            const double t = double(f->pts) / 1e6;
            if (!model) model = std::make_unique<ContentModel>([](const std::string& m) { Log("%s", m.c_str()); });
            double p, pt;
            double pc; if (model->Take(p, pt, pc)) g_content.SetImageEvidence(p, pt, pc);
            if (!model->Failed() && !g_vtThumb.empty()) { model->Offer(std::move(g_vtThumb), t); g_vtThumb.clear(); }
            else if (!model->Failed() && (f->format == AV_PIX_FMT_YUV420P || f->format == AV_PIX_FMT_YUV420P10) && (next < 0 || t >= next || t < next - kSoughtBackS)) {
                next = t + 1.0;
                auto in = f->format == AV_PIX_FMT_YUV420P
                    ? ClipInput(static_cast<const uint8_t*>(f->data[0]), f->linesize[0], static_cast<const uint8_t*>(f->data[1]), static_cast<const uint8_t*>(f->data[2]), f->linesize[1], f->width, f->height, 8, true)
                    : ClipInput(reinterpret_cast<const uint16_t*>(f->data[0]), f->linesize[0] / 2, reinterpret_cast<const uint16_t*>(f->data[1]), reinterpret_cast<const uint16_t*>(f->data[2]), f->linesize[1] / 2, f->width, f->height, 10, true);
                if (!in.empty()) model->Offer(std::move(in), t);
            }
        }
#endif
        if (c.ok() && f->pts != AV_NOPTS_VALUE && g_content.Push(c, double(f->pts) / 1e6)) g_contentClass.store(g_content.Current().cls);
    }
    if (!g_ilDone) {   // interlacing: decided once per file (the filter's rule: 24 moving frames, or 240 frames without motion)
        using pushmpc::content::CombMeter;
        if (++g_ilSeen <= kFlagsSaid) Log("frame %d: %s (the decoder's flag: a prior; the picture decides)", g_ilSeen - 1, PM_INTERLACED(f) ? "interlaced" : "progressive");
        if (PM_INTERLACED(f)) ++g_ilFlagged;
        if (g_comb.verdict() != CombMeter::kMeasuring || g_ilSeen >= CombMeter::kGiveUp) {
            g_ilDone = true;
            const bool il = g_comb.verdict() == CombMeter::kInterlaced;
            char why[320];
            if (il) snprintf(why, sizeof(why), "interlaced input (field combing measured on %d of %d moving frames)", g_comb.combed(), g_comb.measured());
            else snprintf(why, sizeof(why), "progressive (measured): %d of %d moving frames combed%s; flags said %d of %d frames interlaced", g_comb.combed(), g_comb.measured(),
                          g_comb.verdict() != CombMeter::kMeasuring ? ""
                          : g_comb.skippedDoubled() >= CombMeter::kNeed ? " (doubled-ambiguous: line-doubled frames with no field order and no interlaced flag, treated as progressive)"
                                                                        : " (too little motion to tell: treated as progressive)", g_ilFlagged, g_ilSeen);
            g_ilWhy = why;
            g_ilVerdict.store(il ? 2 : 1);
            if (il) { Log("interlaced: %s: pass-through at the source rate from here", why); b.mode = Bridge::Mode::Pass; return false; }
            Log("%s", why);
        }
    }
    const bool follows = b.came.Follows(f->pts); b.came.Passed(f->pts);
    if (!b.grain) return Make(b, f);
    const double from = pm::MonoS();
    {
        Held own(g_av.frame_alloc()); const Planes planes(f, false); const pm::grain::Shown luma = planes.Of(kLuma);
        if (!own || !luma.data || !b.grain->Takes(f)) { Log("grain removal: a picture cannot be read: pass-through from here"); b.mode = Bridge::Mode::Pass; return false; }
        const int64_t at = f->pts == AV_NOPTS_VALUE ? pm::grain::kNoTime : pm::grain::TimeOf(f->pts); if (g_av.frame_ref(own.get(), f) < 0) { b.mode = Bridge::Mode::Pass; return false; }
        b.grain->stage.come(std::move(own), { luma.data, luma.pitch, uint32_t(f->width), uint32_t(f->height) }, !follows, at);
    }
    b.grainS += pm::MonoS() - from; Give(b, false);
    return true;
}
// a picture of the film into the engine, and what comes of the pair it ends into the queue, itself last; false: the engine cannot go on, and the picture is as it was
bool Make(Bridge& b, AVFrame* f)
{
    const int takes = b.film.Most(b.k);   // no more different pictures than a late film still takes
    const int64_t inPts = f->pts, lastPts = b.went.last;
    const bool contiguous = b.went.Follows(f->pts);
    const int64_t step = lastPts != AV_NOPTS_VALUE && f->pts != AV_NOPTS_VALUE ? f->pts - lastPts : 0;
    const double workFrom = pm::MonoS(); const size_t before = b.out.size();
    std::string err;
    if (b.mode == Bridge::Mode::Apple) {
        if (f->format != AV_PIX_FMT_VIDEOTOOLBOX) { Log("the stream left VideoToolbox decoding: pass-through"); b.mode = Bridge::Mode::Pass; return false; }
        struct Made { std::vector<void*> gen; void* cur = nullptr; ~Made() { for (void* pb : gen) Drop(pb); Drop(cur); } static void Drop(void* pb) { if (pb) CVPixelBufferRelease(static_cast<CVPixelBufferRef>(pb)); } } made;   // what did not get into the queue goes
        std::vector<void*>& gen = made.gen; void*& cur = made.cur;
        bool havePair = false;
        if (!b.apple->ProcessBuffer(f->data[3], ColourOf(f), f->pts == AV_NOPTS_VALUE ? int64_t(b.in) : f->pts, contiguous, takes, gen, cur, havePair, err)) {
            Log("apple engine: %s: pass-through from here", err.c_str());
            if (b.apple->Stands()) g_stuck.Note(std::to_string(g_film), 0, apple::kName, err);
            b.mode = Bridge::Mode::Pass;
            return false;
        }
        const int64_t dur = step > 0 ? step / b.k : PM_DURATION(f) / std::max(1, b.k);
        for (size_t j = 0; j < gen.size(); ++j) {
            Held o(WrapPixelBuffer(b, f, static_cast<CVPixelBufferRef>(std::exchange(gen[j], nullptr)), lastPts + step * int64_t(j + 1) / b.k, dur));
            if (o) b.out.push_back(std::move(o));
        }
        if (Held o{ WrapPixelBuffer(b, f, static_cast<CVPixelBufferRef>(std::exchange(cur, nullptr)), f->pts, havePair ? dur : PM_DURATION(f)) }) b.out.push_back(std::move(o));
    } else if (b.mode == Bridge::Mode::Module) {
        AVFrame* src = f;
        Held dl;   // downloaded
        if (b.engDownload) {
            if (f->format != AV_PIX_FMT_VIDEOTOOLBOX) { Log("the stream left VideoToolbox decoding: pass-through"); b.mode = Bridge::Mode::Pass; return false; }
            dl.reset(g_av.frame_alloc());
            if (!dl || g_av.hwframe_transfer_data(dl.get(), f, 0) < 0) { Log("download failed: pass-through"); b.mode = Bridge::Mode::Pass; return false; }
            if (PmFormat(dl->format) != b.engFmt) { Log("the downloaded format differs: pass-through"); b.mode = Bridge::Mode::Pass; return false; }
            g_av.frame_copy_props(dl.get(), f);
            src = dl.get();
        } else if (PmFormat(f->format) != b.engFmt) { Log("the format changed: pass-through"); b.mode = Bridge::Mode::Pass; return false; }
        const pmeng_image im = ImageOf(src, b.engFmt);
        const uint32_t flags = contiguous ? 0u : PMENG_SUBMIT_DISCONTINUITY;
        // the engine cannot go on: the film does, from this picture on without it (what was made before it goes out first)
        const auto held = [](AVFrame* f) { AVFrame* const own = g_av.frame_alloc(); if (own) g_av.frame_move_ref(own, f); return std::shared_ptr<void>(own, [](void* p) { AVFrame* f = static_cast<AVFrame*>(p); if (f) g_av.frame_free(&f); }); };
        const auto failed = [&](int r, AVFrame* its = nullptr) {   // its: the picture that call was to fill
            Log("engine module: %s: pass-through from here", b.api->last_error(b.eng));
            if (r == PMENG_STUCK && its) b.lent->Keep(held(its));   // it may still be written
            b.engFailed = true; b.mode = Bridge::Mode::Pass;
            return false;
        };
        if (const int r = b.api->submit(b.eng, &im, f->pts == AV_NOPTS_VALUE ? int64_t(b.in) : f->pts, flags); r != PMENG_OK) {
            if (r == PMENG_STUCK) if (AVFrame* same = g_av.frame_alloc()) { if (g_av.frame_ref(same, src) >= 0) b.lent->Keep(held(same)); g_av.frame_free(&same); }   // it may still be read; the film shows it meanwhile
            return failed(r);
        }
        const int64_t dur = step > 0 ? step / b.k : PM_DURATION(f) / std::max(1, b.k);
        pmeng_out_info oi = pmSized<pmeng_out_info>();
        bool generated = false;
        for (int got; (got = b.api->peek(b.eng, &oi, 0)) != 0;) {
            if (got < 0) return failed(got);
            const auto turn = [&](uint32_t j) { return j * uint32_t(takes) / std::max(1u, oi.multiplier); };   // a late film: the first picture of each of its turns is made
            if (oi.subframe == 0 || step <= 0 || (takes < b.k && turn(oi.subframe) == turn(oi.subframe - 1))) { b.api->skip(b.eng); continue; }   // the real frame: the source itself, below
            Held o(NewSoftFrame(src, lastPts + step * int64_t(oi.subframe) / std::max(1, int(oi.multiplier)), dur));
            if (!o) { b.api->skip(b.eng); continue; }
            const pmeng_image di = ImageOf(o.get(), b.engFmt);
            if (const int r = b.api->write(b.eng, &di); r != PMENG_OK) return failed(r, o.get());
            b.out.push_back(std::move(o));
            generated = true;
        }
        if (Held o{ g_av.frame_alloc() }) { g_av.frame_copy_props(o.get(), src); g_av.frame_move_ref(o.get(), src); PM_DURATION(o) = generated ? dur : PM_DURATION(o); b.out.push_back(std::move(o)); }
    } else if (b.mode == Bridge::Mode::Alone) {
        if (Held o{ g_av.frame_alloc() }) { g_av.frame_move_ref(o.get(), f); b.out.push_back(std::move(o)); }
    } else {
        portable::YuvView v; v.width = f->width; v.height = f->height; v.bits = f->format == AV_PIX_FMT_YUV420P10 ? 10 : 8;
        for (int i = 0; i < kPlanes; ++i) { v.data[i] = f->data[i]; v.stride[i] = f->linesize[i]; }
        if (!b.port->Push(v, contiguous, err)) { Log("portable engine: %s: pass-through", err.c_str()); b.mode = Bridge::Mode::Pass; return false; }
        const int64_t dur = step > 0 ? step / takes : PM_DURATION(f) / std::max(1, takes);
        if (b.port->HavePair() && step > 0)
            for (int j = 1; j < takes; ++j) {
                Held o(NewSoftFrame(f, lastPts + step * j / takes, dur));
                if (!o) break;
                portable::YuvOut yo; for (int i = 0; i < kPlanes; ++i) { yo.data[i] = o->data[i]; yo.stride[i] = o->linesize[i]; }
                b.port->Generate(float(j) / float(takes), yo);
                b.out.push_back(std::move(o));
            }
        if (Held o{ g_av.frame_alloc() }) { g_av.frame_copy_props(o.get(), f); g_av.frame_move_ref(o.get(), f); PM_DURATION(o) = b.port->HavePair() ? dur : PM_DURATION(o); b.out.push_back(std::move(o)); }
    }
    g_av.frame_unref(f);   // it is in the queue: whatever fails from here on, nobody hands it out again (Takes)
    b.film.Worked((pm::MonoS() - workFrom + std::exchange(b.grainS, 0)) * 1000);
    const int64_t now = pm::Mono100ns();
    if (!contiguous) b.film.Seek(pm::MonoS());
    for (size_t i = before; i < b.out.size(); ++i) if (b.out[i]->pts != AV_NOPTS_VALUE) b.film.Handed({ .handoff = now }, b.out[i]->pts * 10, int64_t(b.in), g_smoother == PM_SMOOTHER_AUTO ? b.k : 1);
    b.went.Passed(inPts);   // (f may have been moved into the output queue)
    b.produced = b.in;
    return true;
}
// ------------------------------------------------------------------------------------------------ the hooks
// Who calls here is C: what cannot be had, memory above all, ends nobody's player. Each hook that makes something does it in here, and where it came to nothing its film goes on without it
template <class Does> bool Spared(const char* what, Does&& does)
{
    try { does(); return true; } catch (const std::exception& e) { Log("%s: %s: the film goes on without it", what, e.what()); return false; }
}
// a picture of the film for the bridge; true: it has it, and hands it out. One that cannot be worked on costs itself and the one before it, which waited: as it came it is shown, where it still is, and no
// pair reaches over it. An engine that could not be set up is not tried again in this graph
bool Takes(Bridge& b, AVFrame* f)
{
    bool takes = false; if (Spared("a picture", [&] { takes = Feed(b, f); })) return takes;
    if (b.grain) b.grain->stage.drop();
    b.came = b.went = {}; b.grainS = 0;
    if (b.mode == Bridge::Mode::Unset) { b.mode = Bridge::Mode::Pass; return false; }
    if (b.mode != Bridge::Mode::Pass && f->buf[0]) (void)Spared("the picture as it came", [&] { if (Held own{ g_av.frame_alloc() }) { b.out.push_back(nullptr); g_av.frame_move_ref(own.get(), f); b.out.back() = std::move(own); } });
    return b.mode != Bridge::Mode::Pass;
}
// nothing follows the picture that waits: it goes out, or is lost
void Ends(Bridge& b) { if (b.grain && !Spared("the last picture", [&] { Give(b, true); })) b.grain->stage.drop(); }
int H_parse2(AVFilterGraph* g, const char* filters, AVFilterInOut** in, AVFilterInOut** out)
{
    const int r = o_parse2(g, filters, in, out);
    if (r >= 0 && filters && strstr(filters, "@pushmpc")) {
        std::lock_guard<std::mutex> lk(g_lock);
        if (!Spared("a marked graph", [&] { g_graphs[g] = std::make_shared<Bridge>(); })) g_graphs.erase(g); else Log("marked graph '%s'", filters);
    }
    return r;
}
AVFilterContext* H_alloc_filter(AVFilterGraph* g, const AVFilter* f, const char* name)
{
    AVFilterContext* c = o_alloc_filter(g, f, name);
    if (c) { std::lock_guard<std::mutex> lk(g_lock); (void)Spared("a filter", [&] { g_ctx[c] = g; }); }
    return c;
}
int H_create_filter(AVFilterContext** c, const AVFilter* f, const char* name, const char* args, void* opaque, AVFilterGraph* g)
{
    const int r = o_create_filter(c, f, name, args, opaque, g);
    if (r >= 0 && c && *c) { std::lock_guard<std::mutex> lk(g_lock); (void)Spared("a filter", [&] { g_ctx[*c] = g; }); }
    return r;
}
void H_graph_free(AVFilterGraph** g)
{
    std::shared_ptr<Bridge> gone;   // its engine ends behind the lock: a call that stands there holds up no other film
    if (g && *g) {
        std::lock_guard<std::mutex> lk(g_lock);
        auto it = g_graphs.find(*g);
        if (it != g_graphs.end()) {
            Log("graph closed: %llu frames in, %llu out (x%d)", (unsigned long long)it->second->in, (unsigned long long)it->second->emitted, it->second->k);
            gone = std::move(it->second); g_graphs.erase(it);
        }
        for (auto c = g_ctx.begin(); c != g_ctx.end();) c = c->second == *g ? g_ctx.erase(c) : std::next(c);
    }
    gone.reset();
    o_graph_free(g);
}
int H_add_frame(AVFilterContext* ctx, AVFrame* f)
{
    std::shared_ptr<Bridge> b;
    { std::lock_guard<std::mutex> lk(g_lock); b = BridgeOf(ctx); }
    if (b && f && b->engFailed && b->api->without) (void)b->api->without(b->eng, "");   // the status text says so and goes on with the film
    if (!b || b->mode == Bridge::Mode::Pass) return o_add_frame(ctx, f);
    if (!f) { Ends(*b); b->eofIn = true; return 0; }
    if (Takes(*b, f)) { g_av.frame_unref(f); return 0; }
    Ends(*b);   // the one that waited goes out before this one
    // the engine cannot take it: queued output first, then this frame through the real graph
    return o_add_frame(ctx, f);
}
unsigned H_failed_requests(AVFilterContext* ctx)
{
    std::shared_ptr<Bridge> b;
    { std::lock_guard<std::mutex> lk(g_lock); b = BridgeOf(ctx); }
    if (!b || b->mode == Bridge::Mode::Pass) return o_failed_requests(ctx);
    return b->out.empty() && !b->eofIn ? 1u : 0u;
}
int H_get_frame_flags(AVFilterContext* ctx, AVFrame* f, int flags)
{
    std::shared_ptr<Bridge> b;
    { std::lock_guard<std::mutex> lk(g_lock); b = BridgeOf(ctx); }
    if (!b) return o_get_frame_flags(ctx, f, flags);
    if (!b->out.empty()) {
        g_av.frame_move_ref(f, b->out.front().get());
        b->out.pop_front();
        ++b->emitted;
        (void)Spared("Colour vision assist", [&] { See(*b, f); });
        return 0;
    }
    if (b->mode == Bridge::Mode::Pass) { const int r = o_get_frame_flags(ctx, f, flags); if (r >= 0) (void)Spared("Colour vision assist", [&] { See(*b, f); }); return r; }
    return b->eofIn ? AVERROR_EOF : AVERROR(EAGAIN);
}
AVRational H_get_frame_rate(const AVFilterContext* ctx)
{
    AVRational r = o_get_frame_rate(ctx);
    std::shared_ptr<Bridge> b;
    { std::lock_guard<std::mutex> lk(g_lock); b = BridgeOf(ctx); }
    if (b && b->mode != Bridge::Mode::Pass && b->k > 1 && r.num > 0) r.num *= b->k;
    return r;
}

} // namespace

const std::vector<Hook>& Hooks()
{
    static const std::vector<Hook> all = {
    { "avfilter_graph_parse2", reinterpret_cast<void**>(&o_parse2), reinterpret_cast<void*>(&H_parse2), true },
    { "avfilter_graph_alloc_filter", reinterpret_cast<void**>(&o_alloc_filter), reinterpret_cast<void*>(&H_alloc_filter), true },
    { "avfilter_graph_create_filter", reinterpret_cast<void**>(&o_create_filter), reinterpret_cast<void*>(&H_create_filter), true },
    { "avfilter_graph_free", reinterpret_cast<void**>(&o_graph_free), reinterpret_cast<void*>(&H_graph_free), true },
    { "av_buffersrc_add_frame", reinterpret_cast<void**>(&o_add_frame), reinterpret_cast<void*>(&H_add_frame), true },
    { "av_buffersrc_get_nb_failed_requests", reinterpret_cast<void**>(&o_failed_requests), reinterpret_cast<void*>(&H_failed_requests), true },
    { "av_buffersink_get_frame_flags", reinterpret_cast<void**>(&o_get_frame_flags), reinterpret_cast<void*>(&H_get_frame_flags), true },
    { "av_buffersink_get_frame_rate", reinterpret_cast<void**>(&o_get_frame_rate), reinterpret_cast<void*>(&H_get_frame_rate), false },
    };
    return all;
}

} // namespace pmiina
