// pm_engine on vsplugin's portable engines (see pm_engine.h): the GPU engine (engines/gpu, Vulkan) when it is built in
// and a usable Vulkan device answers, else the CPU engine (engines/portable). Both are PushFPS's portable core: block
// matching both ways, motion-compensated interpolation, the scene-cut rule; the GPU one adds PushMPC's cut guard.
// macOS (PM_APPLE_MODULE): Auto tries Apple's VideoToolbox interpolation first, through libpushmpc_engine_apple.dylib next
// to this plugin (the same apple engine Plex for Mac and IINA use; its self-test decides on this Mac). The module asks
// for phases j/k only (k = the multiplier pm_engine_decide returned), so the apple engine's k - 1 frames per pair are
// made on push and each request takes its slot round(t * k). Order: apple, then the GPU engine (MoltenVK), then the CPU.
#include "../../../base/env.h"   // the one environment reader
#include "hud_planes.h"   // hudlock::FromTri / ModeName (first path to the rule: it sets how it compiles)
#include "pm_engine.h"
#include "../../../logic/number.h"   // Printed: a number of an option
#include "../../../logic/settings/core_wire.h"   // FromAbi: pm_engine_cfg.hud_lock as the HudLock row's value
#include "portable_engine.h"
#include "shown.h"
#include "../../../logic/auto/step/failed.h"
#include "../../../logic/auto/step/patience.h"
#include "../../../engines/grain/asked.h"   // the stored word on grain removal
#include "../../../engines/gpu/grain_front.h"   // ... in front of an engine that takes its pictures from memory
#include "backend.h"   // pm::DecidePortable: the same Auto rule as every portable route
#include "held_dedup.h" // held frames: PushFPS's duplicate test on the quarter-size luma (CPU engine)
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>
#ifdef PMVS_GPU
#include "gpu_backend.h"   // DecideCut, PlanCosts
#include "../../../logic/settings/stored.h"   // OfRoute: the motion of the route's data: the motion word of the route's data
#endif
#include "../../../logic/picture/HeldFrames.h"   // the span / still rule of held frames (Retimer)
#include "../../../platform/store/system_store.h"   // StoredSettings: this system's store (the route's rows)
#include "../../../platform/store/engine_costs.h"   // PlayerPreset
#ifdef PM_DMABUF
#include "pm_dmabuf_vk.h"  // zero copy: VA-API dmabufs into and out of the GPU engine
#endif
#ifdef PM_APPLE_MODULE
#include <vector>
#include "pmeng_load.h"    // the engine modules' C interface and its loader (routes/mpv/include)
#endif

struct pm_engine {
    pm::Shown live;   // what plays, for the app and the status text
    pm::live::Lack lack;   // ... and what it heard last of grain removal
    bool gpu = false;
    int fullscreen = -1;   // pm_engine_set_fullscreen: VLC's "fullscreen" option (Auto: the window composition per shown frame)
    int engineReq = PM_ENGINE_AUTO;
#ifdef PM_APPLE_MODULE
    const pmeng_api* apApi = nullptr;      // the apple engine (VideoToolbox): its module's table
    std::unique_ptr<pme::Lent> apLent;     // ... what it keeps while one of its calls has not come back; its end closes the engine
    void* ap = nullptr;                    // ... open on this stream, when it runs
    int apK = 1;
    bool apPair = false;
    int apMost = 1;                        // so many different pictures it was told to make of them (the late rule: film)
    bool apAuto = false; double apFps = 0; // ... the count is Auto's own; the film's rate
    static constexpr int kApMost = 16;     // of the module's pictures for one of the film's (apple_convert.h kAppleMaxK)
    using Planes = std::array<std::vector<uint8_t>, 3>;
    std::vector<Planes> apBuf;             // the pair's generated frames, [j - 1] = phase j / k: as many as this count makes, and no more is held
    pm_engine_stats apSt{};
    std::string apName;
#endif
    int width = 0, height = 0, bits = 8, threads = 0, quality = 1;
    int hudLock = PM_HUD_LOCK_AUTO;   // pm_engine_cfg::hud_lock (HudMode: pushmpc::hud::Mode for the engines)
    bool transcode = false;  // pm_engine_cfg::transcode
    int64_t date = 0;        // of the picture that is pushed next, us (pm_engine_pair)
    int64_t aheadDate = 0;   // of the one that is handed over next, us (pm_engine_ahead_date)
    int64_t pairFrom = pm::grain::kNoTime, pairTo = pm::grain::kNoTime;   // the CPU engine's pair
    pm::PortablePace pace;   // the plan pm_engine_decide took and the count of each pair
    pm::step::PlayingFilm film;   // whether the film keeps up
    double speed = 1;        // the playing speed pm_engine_pair last heard of
    pm_engine_say filmSay = nullptr; void *filmSayTo = nullptr;   // pm_engine_tell
    pm::step::FailedEngines<std::string> failed; bool rests = false;   // pm_engine_failed: this engine in this film (a setting of the user's makes another one), and it is asked for nothing now
    int64_t failedAt = 0;    // date at the last failure
    int most = pmvs::kPortableMaxK;   // pm_engine_most's answer: the caller's room
    std::string preset;   // the route's stored Auto preset (settings.json vlc_portable), read once at pm_engine_open
    pmvs::portable::Engine cpu;
    pm_engine_say say = nullptr; void *sayTo = nullptr;   // pm_engine_open_grain's log
    pm_engine_cfg asked{}; bool onCard = false;   // the open's own; onCard: removal is off only because the pictures stay on the card
    // Whichever engine takes its pictures from memory (the CPU one, Apple's): those handed over ahead of their turn, oldest first, and the one whose turn it is (its test took it, its push
    // comes): copies of our own, their grain out
    struct Own { std::array<std::vector<uint8_t>, 3> p; bool clean = false; int64_t at = pm::grain::kNoTime; };   // at: its time in the film
    pm::grain::StreamFront front; std::deque<Own> waits; std::optional<Own> turn; bool anew = true;   // anew: the next one follows none

#ifdef PMVS_GPU
    std::unique_ptr<pmvs::gpu::Engine> g;
    std::deque<int> ahead;   // the slots of the pictures handed over ahead of their turn, oldest first
    int slotPrev = -1, slotCur = -1, pair = -1;
    bool cut = false;
    pm_engine_stats st{};
    std::string device;
#ifdef PM_DMABUF
    std::unique_ptr<pmdb::DmabufIO> db;   // made on first use
    bool dbTried = false;
    std::string dbWhy;
#endif
#endif
    // held frames (pm_engine_set_dedup): checked = the frame tested by pm_engine_check_dup is a new picture and its
    // push comes next; CPU engine: the quarter-size luma of the last distinct frame and of the one tested; GPU engine:
    // the tested frame's slot (the push takes it), compared with slotCur (the last distinct frame)
    bool dedup = false, haveDistinct = false, lastDup = false, checked = false;
    std::vector<uint8_t> lastQ, curQ;
    int staged = -1;
    pushmpc::held::Retimer held;   // pm_engine_held_step: the span / still rule
    uint64_t heldSeq = 0;
    bool plain = false, plainDedup = false;   // pm_engine_plain: held frames set aside for a probe
};

static constexpr const char *kThisFilm = "the film", *kThisEngine = "the engine";   // a pm_engine is one engine for one film
static void SetErr(char *err, size_t n, const std::string &s)
{
    if (err && n) { std::snprintf(err, n, "%s", s.c_str()); }
}
// HUD Lock: pm_engine_cfg::hud_lock -> pushmpc::hud::Mode (0 off, 1 on, 2 Auto), and its name
static int HudTri(int pm) { int v = pm::wire::kUnset; pm::wire::FromAbi(pm::settings::kAbi_hudLock, pm, v); return v; }   // pm_engine_open refused a code it does not hold
static int HudMode(int pm) { return pmvs::hudlock::FromTri(HudTri(pm)); }
static const char *HudName(int pm) { return pmvs::hudlock::ModeName(HudMode(pm)); }
extern "C" int pm_hud_lock_word(const char *word, char *note, size_t notesize)
{
    int v = pm::wire::kUnset;
    const std::string_view w = word ? word : "";
    SetErr(note, notesize, "");
    pm::wire::TellOnce(w.empty() || pm::wire::Parse(pm::settings::kTable[pm::settings::kRow_hudLock], w, v),
                       [&] { SetErr(note, notesize, "hud-lock \"" + std::string(w) + "\" not known: Auto"); });
    return pm::wire::ToAbi(pm::settings::kAbi_hudLock, v);
}

static void Say(pm_engine *e, const std::string &line) { if (e->say && !line.empty()) e->say(e->sayTo, line.c_str()); }
// the pictures lie on the card, in the GPU engine's slots; else in memory, and their grain goes in front of the engine (front)
static bool OnTheCard(const pm_engine *e)
{
#ifdef PM_APPLE_MODULE
    if (e->ap) return false;
#endif
    return e->gpu;
}
static pm::grain::Wish Waits(pm::grain::Wish w, const pm_engine_cfg &c)   // one picture waits for the next: VLC's, which has them or not
{
    return c.few_pictures ? pm::grain::Without(std::move(w), "fewPictures", "VLC has too few pictures for it here (video-filter needs pushmpc_out after postproc)") : w;
}
static pm::grain::Wish WishFor(const pm_engine_cfg &c, double fps, std::function<void(const std::string &)> log = {})   // in front of an engine that takes its pictures from memory
{
    pm::grain::Wish w = Waits(pm::grain::Asked(pm::store::StoredSettings(pm::kRouteVlcPortable)), c); w.threads = c.threads;
    const char *const d = pm_env("PUSHMPC_VK_DEVICE"), *const any = pm_env("PUSHMPC_VK_ALLOW_CPU");
    return pm::grain::OnDevice(pm::grain::OfFilm(std::move(w), fps, std::move(log)), { .processor = c.engine == PM_ENGINE_CPU, .name = d ? d : "", .allowCpu = any && *any == '1' });
}
static std::function<void(const pm::live::Lack &)> Hears(pm_engine *e) { return [e](const pm::live::Lack &l) { e->lack = l; e->live.live.Lacks(l); }; }
static pm::grain::Wish FrontWish(pm_engine *e, double fps)   // off: nobody asked for it, or the caller knows nothing of it
{
    pm::grain::Wish w = WishFor(e->asked, fps, [e](const std::string &line) { Say(e, line); }); w.on = w.on && e->say; w.lacks = Hears(e); return w;
}
extern "C" int pm_engine_lack(const pm_engine *e, char *lack, size_t n) { SetErr(lack, n, e->lack.why.empty() ? "" : pm::live::LackText(e->lack)); return e->lack.why.empty() ? 0 : 1; }
extern "C" void pm_engine_lacks(pm_engine *e, const char *lack) { e->live.live.Lacks(pm::live::ReadLack(lack)); }
extern "C" int pm_engine_grain_runs(const pm_engine_cfg *c, char *lack, size_t n, char *why, size_t whysize)
{
    const pmvs::gpu::Beside it = pmvs::gpu::AskGrain(WishFor(*c, c->fps), { c->width, c->height }, { c->width, c->height, pm::grain::ShownAs::Films() }); const bool no = *it.no.kind != 0;
    SetErr(lack, n, no ? pm::live::LackText(pm::grain::StreamFront::LackFor(it.no)) : ""); SetErr(why, whysize, no ? "grain removal: off, " + it.why : ""); return it.runs ? 1 : 0;
}
static void OpenFront(pm_engine *e, double fps)
{
    pm::grain::Wish w = FrontWish(e, fps); if (!w.on || e->front.later()) return;
    pmvs::gpu::OpenGrainFront(e->front, uint32_t(e->width), uint32_t(e->height), pm::grain::StorageOf(uint32_t(e->bits)), { e->width, e->height, pm::grain::ShownAs::Films() }, std::move(w));
    Say(e, e->front.line());
}

#ifdef PMVS_GPU
static bool OpenGpu(pm_engine *e, const pm_engine_cfg *cfg, const pm::grain::Wish &grain, const pm::areas::Wish &areas, std::string &why)
{
    auto g = std::make_unique<pmvs::gpu::Engine>();
    pmvs::gpu::Config c;
    c.width = cfg->width; c.height = cfg->height; c.bits = cfg->bits;
    pmvs::gpu::ApplySettings(c, cfg->quality, pm::stored::OfRoute(pm::kRouteVlcPortable).portableMotion, HudTri(cfg->hud_lock), areas);   // as every GPU route; motion: the VLC route's own word (settings.json)
    c.outWidth = 0; c.outHeight = 0;       // VLC keeps the source size
    c.upscaler = pmvs::gpu::Upscaler::None;
    c.sourceSlots = 6; c.outSlots = 4;
    c.onCard = cfg->on_card != 0;
    if (e->say) { c.grain = pm::grain::OfFilm(Waits(grain, *cfg), cfg->fps, [e](const std::string &line) { Say(e, line); }); c.grain.lacks = Hears(e); }
    pmvs::gpu::DeviceRequest req;
    if (const char *d = pm_env("PUSHMPC_VK_DEVICE")) req.device = d;
    if (const char *a = pm_env("PUSHMPC_VK_ALLOW_CPU")) req.allowCpu = a[0] == '1';
    if (!g->Configure(c, req, why)) return false;
    std::string no;
    e->onCard = c.onCard && c.grain.on && !cfg->few_pictures && !g->Later() && pmvs::portable::GrainOn(c.width, c.height, c.grain, no).ms > 0;
    e->device = g->Device().name;
    e->g = std::move(g);
    e->gpu = true;
    Say(e, e->g->GrainLine());
    return true;
}
// the picture whose turn is now: its slot, where it was handed over ahead (-1: it was not)
static int TakeAhead(pm_engine *e)
{
    if (e->ahead.empty()) return -1;
    const int slot = e->ahead.front();
    e->ahead.pop_front();
    return slot;
}
static void GpuForget(pm_engine *e)
{
    if (e->pair >= 0) e->g->ReleasePair(e->pair);
    if (e->slotPrev >= 0) e->g->ReleaseSlot(e->slotPrev);
    if (e->slotCur >= 0) e->g->ReleaseSlot(e->slotCur);
    e->pair = e->slotPrev = e->slotCur = -1;
    e->cut = false;
}
// a new picture in the engine's slot: the pair with the one before it, where there is one
static int GpuPair(pm_engine *e, int slot, char *err, size_t errsize)
{
    e->st.pushed++;
    if (e->slotCur < 0) { e->slotCur = slot; return 0; }
    pmvs::gpu::PairStats ps; std::string why;
    const int pair = e->g->Estimate(e->slotCur, slot, e->pair, ps, why);
    // the pair before (its fields were the temporal predictors) and its first frame are done with
    if (e->pair >= 0) e->g->ReleasePair(e->pair);
    if (e->slotPrev >= 0) e->g->ReleaseSlot(e->slotPrev);
    e->slotPrev = e->slotCur;
    e->slotCur = slot;
    e->pair = pair;
    if (pair < 0) { SetErr(err, errsize, why); return -1; }
    e->cut = pmvs::gpu::DecideCut(ps) != 0;
    e->st.pairs++;
    if (e->cut) e->st.cuts++;
    e->st.me_ms += (ps.ms - e->st.me_ms) / double(e->st.pairs);
    return 0;
}
#endif
// held frames: the tested frame's upload is dropped (a new test); HeldDrop also the last distinct frame (a seek, the end)
static void Unstage(pm_engine *e)
{
#ifdef PMVS_GPU
    if (e->staged >= 0 && e->g) e->g->ReleaseSlot(e->staged);
#endif
    e->staged = -1; e->turn.reset();
    e->lastDup = e->checked = false;
}
static void HeldDrop(pm_engine *e)
{
    Unstage(e);
    e->haveDistinct = false;
}

#ifdef PM_APPLE_MODULE
// libpushmpc_engine_apple.dylib from this plugin's folder, open on this stream, or null with the reason
static void *OpenApple(pm_engine *e, int smoother, double fps, double hz, pmeng_output &out, std::string &why)
{
    static const pme::EngineModule m = pme::LoadEngineModule(pme::FolderOf(reinterpret_cast<void *>(&pm_engine_open)) + "libpushmpc_engine_apple.dylib");
    if (!m) { why = "apple engine: " + m.why; return nullptr; }
    if (e->bits != 8 && e->bits != 10) { why = "apple engine: 8 or 10 bits only"; return nullptr; }
    pmeng_device dev = pmSized<pmeng_device>(); dev.mem = PMENG_MEM_CPU;
    pmeng_stream st = pmSized<pmeng_stream>();
    st.width = uint32_t(e->width); st.height = uint32_t(e->height); st.fmt = e->bits == 10 ? PMENG_FMT_YUV420P10 : PMENG_FMT_YUV420P;
    if (fps > 0) { st.fps_num = int32_t(fps * 1000 + 0.5); st.fps_den = 1000; }
    std::string o = "enable=1\n";   // the plug-in asked Enable before any open
    o += "smoother=" + (smoother == PM_SMOOTHER_AUTO ? std::string("auto") : std::to_string(smoother)) + "\n";
    o += std::string("hud_lock=") + HudName(e->hudLock) + "\n";   // HUD Lock in the apple engine
    if (hz > 0) o += pm::Printed("display_fps=%f\n", hz);
    o += "watched=0\n";   // whether the film is late is judged here, by VLC's own dates (film)
    o += "own_pictures=1\n";   // VLC shows them, or this file's own of them (front)
    o += pmvs::gpu::GrainOptions(pmvs::gpu::GrainBeside(FrontWish(e, fps), { e->width, e->height }, { e->width, e->height, pm::grain::ShownAs::Films() }));
    o += "wait_ms=" + std::to_string(int(pm::step::CallTime::kMostMs)) + "\n";   // no call holds the film for longer
    out = pmSized<pmeng_output>();
    char err[512] = {};
    void *h = m.api.open(&dev, &st, o.c_str(), &out, err, sizeof(err));
    if (!h) why = err;
    e->apApi = &m.api; if (h) e->apLent = std::make_unique<pme::Lent>(m.api, h);
    return h;
}
static void AppleClose(pm_engine *e) { e->apLent.reset(); e->ap = nullptr; e->apBuf = {}; }
#endif

extern "C" int pm_engine_grain_asked(void) { return pm::grain::Asked(pm::store::StoredSettings(pm::kRouteVlcPortable)).on ? 1 : 0; }
extern "C" pm_engine *pm_engine_open(const pm_engine_cfg *cfg, char *err, size_t errsize) { return pm_engine_open_grain(cfg, nullptr, nullptr, err, errsize); }
extern "C" pm_engine *pm_engine_open_grain(const pm_engine_cfg *cfg, pm_engine_say say, void *user, char *err, size_t errsize)
{
    if (!cfg || cfg->width < 16 || cfg->height < 16 || cfg->bits < 8 || cfg->bits > 16) { SetErr(err, errsize, cfg ? "pm_engine: bad picture size" : "pm_engine: no configuration"); return nullptr; }
    pm_engine_cfg held = *cfg;   // the values the engine runs: a refused HUD Lock code or quality as its row's Auto (reopen, calibration reuse them)
    int hud = pm::wire::kUnset;
    std::string told;
    const std::string note = pm::wire::EngineCfgHeld(held.hud_lock, held.quality, hud);
    pm::wire::TellOnce(note.empty(), [&] { told = note + "; "; SetErr(err, errsize, note); });
    cfg = &held;
    pm_engine *e = new (std::nothrow) pm_engine();
    if (!e) { SetErr(err, errsize, "pm_engine: out of memory"); return nullptr; }
    e->width = cfg->width; e->height = cfg->height; e->bits = cfg->bits; e->threads = cfg->threads; e->quality = cfg->quality;
    e->engineReq = cfg->engine;
    e->hudLock = cfg->hud_lock; e->transcode = cfg->transcode != 0;
    e->say = say; e->sayTo = user; e->asked = *cfg;
    const pm::Settings set = pm::store::StoredSettings(pm::kRouteVlcPortable);
    const pm::grain::Wish grain = pm::grain::Asked(set);
    const pm::areas::Wish areas = pm::areas::Asked(set.areas, set.areaList);
    e->preset = set.preset;   // this system's store, once (Enable: the plug-in's gate, pm_store_enabled, before any open)
    pm::PlayerPreset::Is(e->preset);
    std::string why;
#ifdef PMVS_GPU
    if (cfg->engine != PM_ENGINE_CPU) {
        if (OpenGpu(e, cfg, grain, areas, why)) return e;
        if (cfg->engine == PM_ENGINE_GPU) { SetErr(err, errsize, "GPU engine: " + why); delete e; return nullptr; }
        SetErr(err, errsize, told + "GPU engine unavailable (" + why + "): CPU engine");
    }
#else
    if (cfg->engine == PM_ENGINE_GPU) { SetErr(err, errsize, "this build has no GPU engine"); delete e; return nullptr; }
#endif
    pmvs::portable::Config c;
    c.width = cfg->width; c.height = cfg->height; c.bits = cfg->bits; c.threads = cfg->threads; c.quality = pm::wire::CpuLevel(cfg->quality);
    c.hudLock = HudMode(cfg->hud_lock);   // HUD Lock in the CPU engine (portable::Config::hudLock)
    c.areas = areas;
    std::string cpuWhy;
    if (!e->cpu.Configure(c, cpuWhy)) { SetErr(err, errsize, cpuWhy); delete e; return nullptr; }
    OpenFront(e, cfg->fps);
    return e;
}

extern "C" void pm_engine_close(pm_engine *e)
{
#ifdef PM_APPLE_MODULE
    if (e) AppleClose(e);
#endif
    if (e) HeldDrop(e);
#ifdef PMVS_GPU
    if (e && e->gpu) GpuForget(e);
#endif
    delete e;
}

// the caller's planes as the engines take them
static pmvs::portable::YuvView ViewOf(const pm_engine *e, const pm_yuv *src, int64_t date)
{
    pmvs::portable::YuvView v;
    v.width = e->width; v.height = e->height; v.bits = e->bits;
    for (int i = 0; i < 3; ++i) { v.data[i] = src->data[i]; v.stride[i] = src->stride[i]; }
    v.at = pm::grain::TimeOf(date);
    return v;
}
// a plane of theirs in bytes: a row, and how many rows
static constexpr int kPlanes = 3;
struct PlaneBytes { size_t row, rows; };
static PlaneBytes BytesOf(const pm_engine *e, int i) { return { size_t(i ? (e->width + 1) / 2 : e->width) * (e->bits > 8 ? 2 : 1), size_t(i ? (e->height + 1) / 2 : e->height) }; }
// memory for a picture of the film's size; false: there is none, and what it had of it is given back
static bool RoomFor(const pm_engine *e, std::array<std::vector<uint8_t>, kPlanes> &p)
{
    try { for (int i = 0; i < kPlanes; ++i) { const PlaneBytes b = BytesOf(e, i); p[size_t(i)].resize(b.row * b.rows); } return true; } catch (const std::bad_alloc &) { p = {}; return false; }
}
// from memory: the picture whose turn is now, as it was handed over ahead, else as the caller has it
static pmvs::portable::YuvView TurnOf(pm_engine *e, const pm_yuv *src)
{
    if (!e->turn && !e->waits.empty()) { e->turn = std::move(e->waits.front()); e->waits.pop_front(); }
    pmvs::portable::YuvView v = ViewOf(e, src, e->date);
    if (e->turn) for (int i = 0; i < kPlanes; ++i) { v.data[i] = e->turn->p[i].data(); v.stride[i] = ptrdiff_t(BytesOf(e, i).row); }
    if (e->turn) v.at = e->turn->at;
    return v;
}
static pmvs::portable::YuvOut OutOf(const pm_yuv_out *out)
{
    pmvs::portable::YuvOut o;
    for (int i = 0; i < 3; ++i) { o.data[i] = out->data[i]; o.stride[i] = out->stride[i]; }
    return o;
}
// the frame into the running engine now (the held-frame test, if any, is done)
static int PushNow(pm_engine *e, const pm_yuv *src, int contiguous, char *err, size_t errsize)
{
#ifdef PM_APPLE_MODULE
    if (e->ap) {
        const pmvs::portable::YuvView turn = TurnOf(e, src);
        pmeng_image im = pmSized<pmeng_image>();
        im.mem = PMENG_MEM_CPU; im.fmt = e->bits == 10 ? PMENG_FMT_YUV420P10 : PMENG_FMT_YUV420P;
        im.width = uint32_t(e->width); im.height = uint32_t(e->height);
        for (int i = 0; i < 3; ++i) { im.data[i] = const_cast<uint8_t *>(turn.data[i]); im.linesize[i] = turn.stride[i]; }
        const int came = e->apApi->submit(e->ap, &im, e->date, contiguous ? 0u : PMENG_SUBMIT_DISCONTINUITY); std::optional<pm_engine::Own> own = std::exchange(e->turn, {});
        if (came != PMENG_OK) {
            if (came == PMENG_STUCK && own) e->apLent->Keep(std::make_shared<pm_engine::Own>(std::move(*own)));   // it may still be read
            SetErr(err, errsize, std::string("apple engine: ") + e->apApi->last_error(e->ap)); return came == PMENG_STUCK ? PM_ENGINE_STUCK : -1;
        }
        e->pairFrom = std::exchange(e->pairTo, turn.at);
        ++e->date; e->apSt.pushed++;   // a picture whose date nobody said follows the last one
        e->apPair = false;
        const size_t bps = e->bits > 8 ? 2 : 1, cw = size_t((e->width + 1) / 2), ch = size_t((e->height + 1) / 2);
        pmeng_out_info oi = pmSized<pmeng_out_info>();
        while (e->apApi->peek(e->ap, &oi, 0) == 1) {
            if (oi.subframe == 0 || oi.subframe > e->apBuf.size() || !RoomFor(e, e->apBuf[oi.subframe - 1])) { e->apApi->skip(e->ap); continue; }   // the real frame: VLC keeps its own; no memory: a picture fewer
            auto &b = e->apBuf[oi.subframe - 1];
            pmeng_image d = pmSized<pmeng_image>();
            d.mem = PMENG_MEM_CPU; d.fmt = im.fmt; d.width = im.width; d.height = im.height;
            for (int i = 0; i < 3; ++i) { d.data[i] = b[i].data(); d.linesize[i] = ptrdiff_t(i ? cw * bps : size_t(e->width) * bps); }
            if (const int r = e->apApi->write(e->ap, &d); r != PMENG_OK) {
                SetErr(err, errsize, std::string("apple engine: ") + e->apApi->last_error(e->ap));
                if (r == PMENG_STUCK) { for (auto &p : b) e->apLent->Keep(std::make_shared<std::vector<uint8_t>>(std::move(p))); e->apPair = false; }   // it may still be written
                return -1;
            }
            e->apPair = true;
        }
        if (e->apPair) e->apSt.pairs++;
        return 0;
    }
#endif
    const pmvs::portable::YuvView v = ViewOf(e, src, e->date);
    std::string why;
#ifdef PMVS_GPU
    if (e->gpu) {
        if (!contiguous) GpuForget(e);
        int slot = e->staged;   // held frames: pm_engine_check_dup's upload of this frame
        e->staged = -1;
        if (slot < 0) slot = TakeAhead(e);
        if (slot < 0) slot = e->g->Upload(v, why);
        if (slot < 0) { SetErr(err, errsize, why); GpuForget(e); return -1; }
        return GpuPair(e, slot, err, errsize);
    }
#endif
    const pmvs::portable::YuvView turn = TurnOf(e, src); const int64_t at = turn.at;
    const bool ok = e->cpu.Push(turn, contiguous != 0, why); e->turn.reset();
    e->pairFrom = std::exchange(e->pairTo, at);
    if (!ok) SetErr(err, errsize, why);
    return ok ? 0 : -1;
}

extern "C" void pm_engine_keep(pm_engine *e, void (*release)(void *), void *its)
{
    const std::shared_ptr<void> held(its, release);   // no engine whose calls are left: let go at once
#ifdef PM_APPLE_MODULE
    if (e->apLent) e->apLent->Keep(held);
#else
    (void)e;
#endif
}
extern "C" int pm_engine_push(pm_engine *e, const pm_yuv *src, int contiguous, char *err, size_t errsize)
{
#ifdef PM_APPLE_MODULE
    if (e->ap) return PushNow(e, src, contiguous, err, errsize);   // the apple engine takes what the module pushes
#endif
    if (e->dedup) {   // held frames: a repeat of the last distinct frame leaves the pair as it is
        if (!e->checked && pm_engine_check_dup(e, src, contiguous, err, errsize) == 1) return 0;
        e->checked = false;
        std::swap(e->lastQ, e->curQ);
        e->haveDistinct = true;
    }
    return PushNow(e, src, contiguous, err, errsize);
}

extern "C" int pm_engine_have_pair(const pm_engine *e)
{
#ifdef PM_APPLE_MODULE
    if (e->ap) return e->apPair ? 1 : 0;
#endif
#ifdef PMVS_GPU
    if (e->gpu) return e->pair >= 0 ? 1 : 0;
#endif
    return e->cpu.HavePair() ? 1 : 0;
}

extern "C" int pm_engine_pair_is_cut(const pm_engine *e)
{
#ifdef PM_APPLE_MODULE
    if (e->ap) return 0;   // the apple engine holds the nearer real frame in its own slots on a cut
#endif
#ifdef PMVS_GPU
    if (e->gpu) return e->cut ? 1 : 0;
#endif
    return e->cpu.PairIsCut() ? 1 : 0;
}

// in memory: a finished picture gets its grain again, where that is asked for
static void LayBack(pm_engine *e, const pmvs::portable::YuvOut &o, int64_t at)
{
    if (auto *const lays = e->front.lays()) lays->over({ o.data[0], size_t(o.stride[0]) }, uint32_t(e->width), uint32_t(e->height), pm::grain::StorageOf(uint32_t(e->bits)), at);
}
extern "C" int pm_engine_generate(pm_engine *e, float t, const pm_yuv_out *out)
{
#ifdef PM_APPLE_MODULE
    if (e->ap) {
        if (!e->apPair) return -1;
        int j = int(t * float(e->apK) + 0.5f);
        j = j < 1 ? 1 : j > e->apK - 1 ? e->apK - 1 : j;
        const auto &b = e->apBuf[size_t(j - 1)];
        if (b[0].empty()) return -1;
        const size_t bps = e->bits > 8 ? 2 : 1, cw = size_t((e->width + 1) / 2), ch = size_t((e->height + 1) / 2);
        for (int r = 0; r < e->height; ++r) std::memcpy(out->data[0] + r * out->stride[0], b[0].data() + size_t(r) * e->width * bps, size_t(e->width) * bps);
        for (int i = 1; i < 3; ++i) for (size_t r = 0; r < ch; ++r) std::memcpy(out->data[i] + r * out->stride[i], b[i].data() + r * cw * bps, cw * bps);
        LayBack(e, OutOf(out), pm::grain::TimeBetween(e->pairFrom, e->pairTo, double(j) / e->apK));
        e->apSt.generated++;
        return 0;
    }
#endif
    const pmvs::portable::YuvOut o = OutOf(out);
#ifdef PMVS_GPU
    if (e->gpu) {
        if (e->pair < 0) return -1;
        const int mode = e->cut ? (t < 0.5f ? 1 : 2) : 0;   // a cut: the nearer real frame, no morph
        int slot = -1; uint64_t ticket = 0; std::string why;
        const auto t0 = std::chrono::steady_clock::now();
        if (e->g->Generate(e->pair, t, mode, slot, ticket, why) && e->g->Wait(ticket, why)) {
            e->g->Read(slot, o);    // frees the readback slot
            e->st.generated++;
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            e->st.gen_ms += (ms - e->st.gen_ms) / double(e->st.generated);
            return 0;
        }
        if (slot >= 0) e->g->ReleaseOut(slot);
        pm_engine_failed(e, ("a picture could not be made: " + why).c_str());
        return -1;
    }
#endif
    e->cpu.Generate(t, o); LayBack(e, o, pm::grain::TimeBetween(e->pairFrom, e->pairTo, t));
    return 0;
}

extern "C" void pm_engine_forget(pm_engine *e)
{
#ifdef PM_APPLE_MODULE
    if (e->ap) { e->apApi->flush(e->ap); e->apPair = false; return; }
#endif
    HeldDrop(e);
#ifdef PMVS_GPU
    if (e->gpu) { GpuForget(e); return; }
#endif
    e->cpu.Forget();
}

extern "C" void pm_engine_stats_get(const pm_engine *e, pm_engine_stats *out)
{
#ifdef PM_APPLE_MODULE
    if (e->ap) { *out = e->apSt; return; }
#endif
#ifdef PMVS_GPU
    if (e->gpu) { *out = e->st; return; }
#endif
    const auto &s = e->cpu.Stat();
    out->pushed = s.pushed; out->pairs = s.pairs; out->cuts = s.cuts; out->generated = s.generated;
    out->me_ms = s.meMs; out->gen_ms = s.genMs;
}

extern "C" int pm_engine_threads(const pm_engine *e)
{
#ifdef PM_APPLE_MODULE
    if (e->ap) return 0;
#endif
    return e->gpu ? 0 : e->cpu.Threads();
}

extern "C" const char *pm_engine_name(const pm_engine *e)
{
    static thread_local std::string s;
#ifdef PM_APPLE_MODULE
    if (e->ap) { s = e->apName; return s.c_str(); }
#endif
#ifdef PMVS_GPU
    if (e->gpu) { s = "GPU engine (Vulkan) on " + e->device; return s.c_str(); }
#endif
    s = "CPU engine, " + std::to_string(e->cpu.Threads()) + " threads";
    return s.c_str();
}

extern "C" const char *pm_engine_hud(const pm_engine *e)
{
    static thread_local std::string s;
    s = pmvs::hudlock::Line(HudMode(e ? e->hudLock : PM_HUD_LOCK_AUTO), e ? e->cpu.Cfg().areas : pm::areas::Wish{});
#ifdef PM_APPLE_MODULE
    if (e && e->ap) { s += " (apple engine)"; return s.c_str(); }
#endif
#ifdef PMVS_GPU
    if (e && e->gpu && e->g) { s = e->g->HudLine(); return s.c_str(); }
#endif
    return s.c_str();
}

extern "C" void pm_engine_set_fullscreen(pm_engine *e, int fullscreen) { if (e) e->fullscreen = fullscreen; }

// what plays, for the app: the portable engine at the source's rate
static void SayLive(pm_engine *e, int k)
{
    if (e->rests) return;   // why it stopped stands until it is tried again, whatever the film gives up meanwhile
#ifdef PM_APPLE_MODULE
    if (e->ap) { e->live.Say("apple", e->width, e->height, e->apFps, k); return; }
#endif
    e->live.Say(e->gpu ? "portable-vulkan" : "portable-cpu", e->width, e->height, e->pace.ask->facts.fps, k);
}

static void FilmOpen(pm_engine *e)   // VLC makes one engine for a film; a seek and what else happens to it is told
{
    if (e->film.Opened()) return;
    e->film.Told([e](const std::string& line) { if (e->filmSay) e->filmSay(e->filmSayTo, line.c_str()); });
    e->film.Open("", e->preset, pm::MonoS()); e->pace.film = &e->film;
}
#ifdef PM_APPLE_MODULE
// Apple's engine keeps its number of pictures; in a late film fewer of them are different ones
static void AppleTakes(pm_engine *e)
{
    const int most = e->film.Most(e->apK);
    if (most != std::exchange(e->apMost, most) && e->apApi->set) (void)e->apApi->set(e->ap, ("most=" + std::to_string(most) + "\n").c_str());
}
#endif

extern "C" int pm_engine_decide(pm_engine *e, int smoother, double src_fps, double display_hz, char *why, size_t whysize)
{
#ifdef PM_APPLE_MODULE
    // Auto: VideoToolbox first (its own self-test and multiplier rule); else the engine opened above
    std::string appleWhy;
    if (e->engineReq == PM_ENGINE_AUTO && smoother != PM_SMOOTHER_OFF && !pm_env("PUSHMPC_VLC_NO_APPLE")) {
        AppleClose(e);
        pmeng_output out{};
        e->ap = OpenApple(e, smoother, src_fps, display_hz, out, appleWhy);
        if (e->ap && out.multiplier >= 2 && out.multiplier <= uint32_t(e->kApMost)) {
            e->apK = int(out.multiplier); e->apBuf.resize(size_t(e->apK - 1));
            e->apName = std::string("apple engine (VideoToolbox): ") + out.description;
            SetErr(why, whysize, "x" + std::to_string(e->apK) + " (the apple engine's rule)");
            e->apMost = e->apK; e->apAuto = smoother == PM_SMOOTHER_AUTO; e->apFps = src_fps; SayLive(e, e->apK);
            FilmOpen(e); e->film.Rate(src_fps * e->speed); e->film.Screen(display_hz, false); e->film.Decided(); AppleTakes(e);
            OpenFront(e, src_fps);   // the engine opened first took it out by itself, on the card
            return e->apK;
        }
        AppleClose(e);
    }
#endif
    // the costs: what was measured of the engine that runs (portable_engine.h, gpu_backend.h PlanCosts); no trial here: this is the video thread
    pm::PortableAsk ask{ pm::PortableFactsFor(true, smoother, src_fps, display_hz, e->height, e->fullscreen, e->gpu != 0,
                                                                       e->fullscreen == 1 ? 0.0 : -1.0, [&] {   // only when the plan reads the costs (pm::PortableFactsFor)
#ifdef PMVS_GPU
        if (e->gpu) return pmvs::gpu::PlanCosts(*e->g);
#endif
        return pmvs::portable::PlanCosts(e->width, e->height, e->bits, e->threads, pm::wire::CpuLevel(e->quality), HudMode(e->hudLock) != 0, e->front.later() ? pmvs::gpu::GrainBeside(e->front.wish(), { e->width, e->height }, { e->width, e->height, pm::grain::ShownAs::Films() }) : pm::GrainMs{})();
    }, pmvs::VrrActive), e->preset, pm::kRouteVlcPortable };
    ask.facts.most = e->most;
    FilmOpen(e);
    const int k = e->pace.Open(std::move(ask));
    e->film.Decided();
    std::string pre;
#ifdef PM_APPLE_MODULE
    if (!appleWhy.empty()) pre += "VideoToolbox not used (" + appleWhy + "); ";
#endif
    SetErr(why, whysize, pre + e->pace.plan.why);
    SayLive(e, k);
    return k;
}

extern "C" int pm_engine_most(pm_engine *e)
{
#ifdef PM_APPLE_MODULE
    if (e->ap) return e->apK;   // its generated frames are those of the k it was opened with
#endif
    e->pace.ask->facts.most = e->most = e->pace.Most();
    return e->most;
}

extern "C" int pm_engine_pair(pm_engine *e, int64_t date_us, int first, double speed, char *why, size_t whysize)
{
    SetErr(why, whysize, "");
    e->date = date_us;
    double fps = e->pace.ask ? e->pace.ask->facts.fps : 0;
#ifdef PM_APPLE_MODULE
    if (e->ap) fps = e->apFps;
#endif
    if (!e->film.Opened()) return 0;
    // the dates run at the playing speed, and so does a picture's time here (Rate): another speed is a break and another rate
    const double now = pm::MonoS();
    if (speed > 0 && std::exchange(e->speed, speed) != speed) { e->film.Rate(fps * speed); e->film.Seek(now, "another playing speed"); }
    else if (first) e->film.Seek(now);
    std::string out; const bool due = first || (e->transcode && date_us - e->failedAt >= e->failed.kAgainUs), again = e->rests && due && !e->failed.Out(kThisFilm, {}, kThisEngine, out);   // it failed in the film, and may be tried once more
    if (again) e->rests = false;
    if (e->rests) return 1;
#ifdef PM_APPLE_MODULE
    if (e->ap) { AppleTakes(e); if (!again) return 0; SayLive(e, e->apK); return e->apK; }
#endif
    const auto count = e->pace.Pair(date_us * 10, first || again, speed);
    if (count.moved) SetErr(why, whysize, e->pace.plan.why);
    if (count.moved || again) SayLive(e, e->pace.Nominal());
    return e->film.Cap() == 1 ? 1 : std::max(2, count.k);   // 1: only where a late film takes no added pictures
}

extern "C" void pm_engine_tell(pm_engine *e, pm_engine_say say, void *user) { e->filmSay = say; e->filmSayTo = user; }
extern "C" void pm_engine_failed(pm_engine *e, const char *why)
{
    pm_engine_forget(e);
    if (e->rests || e->plain || !e->film.Opened()) return;   // a probe's picture; a host that asks for no pair's count would never hear that it rests
    e->rests = true; e->failedAt = e->date; std::string out; e->failed.Note(kThisFilm, {}, kThisEngine, why);
    const bool over = e->failed.Out(kThisFilm, {}, kThisEngine, out);
    if (e->filmSay) e->filmSay(e->filmSayTo, ("the engine failed in the film, which goes on without added pictures " + (over ? "from here on: " + out : (e->transcode ? "for the next " + std::to_string(e->failed.kAgainUs / 1000000) + " s of it: " : std::string("until the next seek: ")) + why)).c_str());
    e->live.Stopped(why);
}
extern "C" int pm_engine_rests(const pm_engine *e) { return e->rests ? 1 : 0; }
extern "C" void pm_engine_came(pm_engine *e, const int64_t *due_us, const int64_t *there_us, int n, const pm_pair_work *work)
{
    if (e->transcode || !e->film.Opened() || n < 1) return;
    e->film.Pair({ work->wanted, work->made, double(work->search_us) / 1e3, double(work->make_us) / 1e3, double(work->span_us) / 1e3, work->in_time != 0, double(work->idle_us) / 1e3 });
    for (int i = 0; i < n; ++i) e->film.Handed({ .due = due_us[i] * 10, .ready = there_us[i] * 10, .handoff = there_us[i] * 10 }, due_us[i] * 10);
#ifdef PM_APPLE_MODULE
    if (e->ap) { (void)e->film.Look(pm::MonoS(), e->apAuto ? e->apK : 1); AppleTakes(e); return; }
#endif
    if (e->film.Look(pm::MonoS(), e->pace.Auto(e->pace.plan.k)) == pm::step::PlayingFilm::Gives::Pictures) SayLive(e, e->film.Most(e->pace.Nominal()));
}

// ---- zero copy (pm_engine.h): VA-API dmabufs straight into the GPU engine and back
#ifdef PM_DMABUF
static bool DbReady(pm_engine *e)
{
    if (!e->gpu) { e->dbWhy = "the CPU engine runs (no Vulkan device)"; return false; }
    if (e->bits != 8 && e->bits != 10) { e->dbWhy = "only 8-bit (NV12) and 10-bit (P010) surfaces"; return false; }
    if (!e->dbTried) {
        e->dbTried = true;
        auto db = std::make_unique<pmdb::DmabufIO>();
        if (db->Init(e->g->Ctx(), e->dbWhy)) e->db = std::move(db);
    }
    return e->db != nullptr;
}
// a dmabuf into a free source slot (the import lives until the upload has run); -2: the import failed
static int DbUpload(pm_engine *e, const pm_dmabuf *src, int64_t date, std::string &why)
{
    pmdb::Imported im;
    if (!e->db->Import(*src, false, im, why)) return -2;
    uint64_t ticket = 0;
    const int slot = e->g->UploadWith([&](VkCommandBuffer cb, const pmvs::gpu::Engine::PlanarDesc &d, std::string &er) {
        return e->db->RecordIn(cb, im, d, er); }, ticket, why, pm::grain::TimeOf(date));
    std::string werr;
    if (ticket) e->g->Wait(ticket, werr);
    e->db->Recycle();
    e->db->Release(im);
    return slot;
}
// a frame into the dmabuf dst, written and finished; make(rec, out, ticket, why): the engine's call that records it
template <class Make> static int DbOut(pm_engine *e, const pm_dmabuf *dst, Make &&make, char *err, size_t errsize)
{
    std::string why, werr;
    pmdb::Imported im;
    if (!e->db->Import(*dst, true, im, why)) { SetErr(err, errsize, why); return -1; }
    int out = -1;
    uint64_t ticket = 0;
    const pmvs::gpu::Engine::PackedRecorder rec = [&](VkCommandBuffer cb, const pmvs::gpu::Engine::PackedDesc &d, std::string &er) { return e->db->RecordOut(cb, im, d, er); };
    const bool ok = make(rec, out, ticket, why);
    const bool waited = ticket && e->g->Wait(ticket, werr);
    if (out >= 0) e->g->ReleaseOut(out);
    e->db->Recycle();
    e->db->Release(im);
    if (!ok || !waited) { SetErr(err, errsize, ok ? werr : why); return -1; }
    return 0;
}
#endif

extern "C" int pm_engine_tap_ok(pm_engine *e)
{
#ifdef PM_DMABUF
    return e && e->gpu && e->g && e->g->TapAvailable() && DbReady(e) ? 1 : 0;
#else
    (void)e;
    return 0;
#endif
}

extern "C" int pm_engine_tap_dmabuf(pm_engine *e, const pm_dmabuf *src, int clip, uint32_t *words, size_t cap, int *cw, int *ch, char *err, size_t errsize)
{
#ifdef PM_DMABUF
    if (!pm_engine_tap_ok(e)) { SetErr(err, errsize, "no GPU tap here"); return -1; }
    std::string why;
    const bool here = !e->ahead.empty();   // handed over ahead: the newest one is this picture, still as it came
    const int slot = here ? e->ahead.back() : DbUpload(e, src, e->date, why);   // else a slot of its own: the pair's slots stay as they are
    if (slot < 0) { SetErr(err, errsize, why); return -1; }
    std::vector<uint32_t> w;
    int x = 0, y = 0;
    const bool ok = e->g->Tap(slot, clip != 0, w, x, y, why);
    if (!here) e->g->ReleaseSlot(slot);
    if (!ok) { SetErr(err, errsize, why); return -1; }
    if (w.size() > cap) { SetErr(err, errsize, "the tap's buffer is too small"); return -1; }
    std::memcpy(words, w.data(), w.size() * 4);
    *cw = x; *ch = y;
    return int(w.size());
#else
    (void)e; (void)src; (void)clip; (void)words; (void)cap; (void)cw; (void)ch;
    SetErr(err, errsize, "this build has no zero-copy path");
    return -1;
#endif
}

extern "C" int pm_engine_dmabuf_ok(const pm_engine *e, const char **why)
{
#ifdef PM_DMABUF
    pm_engine *m = const_cast<pm_engine *>(e);
    const bool ok = DbReady(m);
    if (why) *why = ok ? "" : m->dbWhy.c_str();
    return ok ? 1 : 0;
#else
    (void)e;
    if (why) *why = "this build has no zero-copy path (Linux, the GPU engine and the SPIR-V of vk/*.comp)";
    return 0;
#endif
}

extern "C" int pm_engine_push_dmabuf(pm_engine *e, const pm_dmabuf *src, int contiguous, char *err, size_t errsize)
{
#ifdef PM_DMABUF
    if (!DbReady(e)) { SetErr(err, errsize, e->dbWhy); return -1; }
    std::string why;
    // held frames: a repeat of the last distinct frame leaves the pair as it is
    if (e->dedup && !e->checked && pm_engine_check_dup_dmabuf(e, src, contiguous, err, errsize) == 1) return 0;
    int slot = e->staged;   // pm_engine_check_dup*'s upload of this frame
    e->staged = -1;
    if (slot < 0) slot = TakeAhead(e);
    if (slot < 0) {
        slot = DbUpload(e, src, e->date, why);
        if (slot == -2) { SetErr(err, errsize, why); return -1; }   // not imported: the caller copies (the test stands)
        if (slot < 0) { SetErr(err, errsize, why); GpuForget(e); return -1; }
    }
    if (e->dedup) { e->checked = false; e->haveDistinct = true; }
    if (!contiguous) GpuForget(e);
    return GpuPair(e, slot, err, errsize);
#else
    (void)e; (void)src; (void)contiguous;
    SetErr(err, errsize, "no zero-copy path in this build");
    return -1;
#endif
}

extern "C" int pm_engine_generate_dmabuf(pm_engine *e, float t, const pm_dmabuf *dst, char *err, size_t errsize)
{
#ifdef PM_DMABUF
    if (!DbReady(e)) { SetErr(err, errsize, e->dbWhy); return -1; }
    if (e->pair < 0) { SetErr(err, errsize, "no pair yet"); return -1; }
    const int mode = e->cut ? (t < 0.5f ? 1 : 2) : 0;   // a cut: the nearer real frame, as pm_engine_generate
    const auto t0 = std::chrono::steady_clock::now();
    if (DbOut(e, dst, [&](const auto &rec, int &out, uint64_t &ticket, std::string &why) { return e->g->GenerateWith(e->pair, t, mode, rec, out, ticket, why); }, err, errsize) != 0) return -1;
    e->st.generated++;
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    e->st.gen_ms += (ms - e->st.gen_ms) / double(e->st.generated);
    return 0;
#else
    (void)e; (void)t; (void)dst;
    SetErr(err, errsize, "no zero-copy path in this build");
    return -1;
#endif
}

// ---- held frames (pm_engine.h): PushFPS's duplicate test against the last distinct frame pushed
extern "C" void pm_engine_set_dedup(pm_engine *e, int on)
{
    HeldDrop(e);
    e->dedup = on != 0;
    e->held.Configure(2, 1);   // only spans and stills are read: k 2 = the rule runs (1 passes through), cap 1 = no multiplier
}

extern "C" int pm_engine_held_step(pm_engine *e, int repeat, int gap, int *span, int *shown)
{
    using St = pushmpc::held::Retimer::Step;
    static_assert(int(St::New) == int(PM_HELD_NEW) && int(St::Repeat) == int(PM_HELD_REPEAT) && int(St::StillEnd) == int(PM_HELD_STILL_END) && int(St::StillStart) == int(PM_HELD_STILL_START));
    const St st = e->held.Next(e->heldSeq++, repeat != 0, gap != 0);
    *span = st.span; *shown = st.shown;
    return int(st.kind);
}

extern "C" int pm_engine_held_reset(pm_engine *e)
{
    return e->held.Reset() ? 1 : 0;
}

#ifdef PMVS_GPU
// the GPU engine: the uploaded frame against slotCur (the last distinct frame) with the engine's Duplicate pass; a new
// picture stays uploaded for its push, a repeat's slot is freed. A failed test counts as a new picture.
static int GpuStage(pm_engine *e, int slot, int contiguous, char *err, size_t errsize)
{
    bool dup = false;
    if (contiguous && e->slotCur >= 0) {
        pmvs::gpu::DedupStats ds;
        std::string why;
        if (!e->g->Duplicate(e->slotCur, slot, ds, why)) { e->staged = slot; e->checked = true; SetErr(err, errsize, why); return -1; }
        dup = ds.duplicate;
    }
    if (dup) e->g->ReleaseSlot(slot);
    else e->staged = slot;
    e->lastDup = dup;
    e->checked = !dup;
    return dup ? 1 : 0;
}
#endif

extern "C" int pm_engine_check_dup(pm_engine *e, const pm_yuv *src, int contiguous, char *err, size_t errsize)
{
    Unstage(e);   // only the last distinct frame stays (CPU: lastQ; GPU: slotCur)
    if (!e->dedup) return 0;
#ifdef PMVS_GPU
    if (OnTheCard(e)) {
        std::string why;
        int slot = TakeAhead(e);
        if (slot < 0) slot = e->g->Upload(ViewOf(e, src, e->date), why);
        if (slot < 0) { SetErr(err, errsize, why); return -1; }
        return GpuStage(e, slot, contiguous, err, errsize);
    }
#endif
    (void)err; (void)errsize;
    const pmvs::portable::YuvView v = TurnOf(e, src);
    pmvs::held::QuarterLuma(v.data[0], v.stride[0], e->width, e->height, e->bits > 8 ? 2 : 1, e->bits > 8 ? e->bits - 8 : 0, e->curQ);
    e->lastDup = contiguous && e->haveDistinct && pmvs::held::QuarterDuplicate(e->lastQ, e->curQ, e->width, e->height);
    e->checked = !e->lastDup;   // a new picture: the next push takes this test
    return e->lastDup ? 1 : 0;
}

extern "C" int pm_engine_check_dup_dmabuf(pm_engine *e, const pm_dmabuf *src, int contiguous, char *err, size_t errsize)
{
#ifdef PM_DMABUF
    Unstage(e);
    if (!e->dedup) return 0;
    if (!DbReady(e)) { SetErr(err, errsize, e->dbWhy); return -1; }
    std::string why;
    int slot = TakeAhead(e);
    if (slot < 0) slot = DbUpload(e, src, e->date, why);
    if (slot < 0) { SetErr(err, errsize, why); return -1; }
    return GpuStage(e, slot, contiguous, err, errsize);
#else
    (void)e; (void)src; (void)contiguous;
    SetErr(err, errsize, "no zero-copy path in this build");
    return -1;
#endif
}

extern "C" int pm_engine_last_dup(const pm_engine *e) { return e->lastDup ? 1 : 0; }

// ---- film grain removal (pm_engine.h)
extern "C" int pm_engine_later(const pm_engine *e)
{
#ifdef PMVS_GPU
    if (OnTheCard(e)) return e->g->Later();
#endif
    return e->front.later();
}
extern "C" int pm_engine_left_on_card(const pm_engine *e) { return e->onCard ? 1 : 0; }
extern "C" int pm_engine_off_card(pm_engine *e)
{
    if (!std::exchange(e->onCard, false)) return 0;
#ifdef PMVS_GPU
    GpuForget(e);
#ifdef PM_DMABUF
    e->db.reset(); e->dbTried = false;   // of the engine that goes
#endif
    e->asked.on_card = 0;
    const pm::Settings set = pm::store::StoredSettings(pm::kRouteVlcPortable);
    std::string why;
    if (!OpenGpu(e, &e->asked, pm::grain::Asked(set), pm::areas::Asked(set.areas, set.areaList), why)) Say(e, "the engine is not opened again (" + why + "): grain removal stays off");
#endif
    return pm_engine_later(e);
}
#ifdef PMVS_GPU
// upload(why): the picture's slot; under 0: not taken
template <class Upload> static int Ahead(pm_engine *e, int follows, Upload &&upload, char *err, size_t errsize)
{
    std::string why = "no picture is taken ahead";
    if (!pm_engine_later(e)) { SetErr(err, errsize, why); return -1; }
    if (!follows) e->g->Restart();
    const int slot = upload(why);
    if (slot < 0) { SetErr(err, errsize, why); return -1; }
    e->ahead.push_back(slot);
    return 0;
}
#endif
extern "C" void pm_engine_ahead_date(pm_engine *e, int64_t date_us) { e->aheadDate = date_us; }
extern "C" int pm_engine_ahead(pm_engine *e, const pm_yuv *src, int follows, char *err, size_t errsize)
{
#ifdef PMVS_GPU
    if (OnTheCard(e)) return Ahead(e, follows, [&](std::string &why) { return e->g->Upload(ViewOf(e, src, e->aheadDate), why); }, err, errsize);
#endif
    if (!pm_engine_later(e)) { SetErr(err, errsize, "no picture is taken ahead"); return -1; }
    pm_engine::Own o; if (!RoomFor(e, o.p)) { SetErr(err, errsize, "no memory for a picture that waits"); return -1; }
    for (int i = 0; i < kPlanes; ++i) { const PlaneBytes b = BytesOf(e, i); for (size_t y = 0; y < b.rows; ++y) std::memcpy(&o.p[i][y * b.row], src->data[i] + ptrdiff_t(y) * src->stride[i], b.row); }
    const bool anew = std::exchange(e->anew, false) || !follows; const auto before = e->front.next({ { o.p[0].data(), BytesOf(e, 0).row, uint32_t(e->width), uint32_t(e->height) }, anew });
    if (!anew && !e->waits.empty()) {
        pm_engine::Own &was = e->waits.back(); was.clean = before == pm::grain::Front::Before::Cleaned && e->front.cleaned({ was.p[0].data(), BytesOf(e, 0).row });
        if (auto *const lays = e->front.lays()) lays->film(was.at, was.clean ? e->front.back() : pm::grain::Back{});
    }
    o.at = pm::grain::TimeOf(e->aheadDate); e->waits.push_back(std::move(o));
    return 0;
}
extern "C" int pm_engine_ahead_dmabuf(pm_engine *e, const pm_dmabuf *src, int follows, char *err, size_t errsize)
{
#ifdef PM_DMABUF
    if (!DbReady(e)) { SetErr(err, errsize, e->dbWhy); return -1; }
    return Ahead(e, follows, [&](std::string &why) { return DbUpload(e, src, e->aheadDate, why); }, err, errsize);
#else
    (void)e; (void)src; (void)follows;
    SetErr(err, errsize, "no zero-copy path in this build");
    return -1;
#endif
}
extern "C" int pm_engine_cleaned(const pm_engine *e)
{
#ifdef PMVS_GPU
    if (OnTheCard(e)) return !e->ahead.empty() && e->g->Cleaned(e->ahead.front()) ? 1 : 0;
#endif
    return !e->waits.empty() && e->waits.front().clean ? 1 : 0;
}
extern "C" int pm_engine_real(pm_engine *e, const pm_yuv_out *dst, char *err, size_t errsize)
{
#ifdef PMVS_GPU
    if (!e->ahead.empty()) {
        int out = -1; uint64_t ticket = 0; std::string why;
        const bool ok = e->g->Real(e->ahead.front(), out, ticket, why) && e->g->Wait(ticket, why);
        if (ok) e->g->Read(out, OutOf(dst)); else { if (out >= 0) e->g->ReleaseOut(out); SetErr(err, errsize, why); }
        return ok ? 0 : -1;
    }
#endif
    if (!e->waits.empty()) {
        for (int i = 0; i < kPlanes; ++i) { const PlaneBytes b = BytesOf(e, i); for (size_t y = 0; y < b.rows; ++y) std::memcpy(dst->data[i] + ptrdiff_t(y) * dst->stride[i], &e->waits.front().p[i][y * b.row], b.row); }
        LayBack(e, OutOf(dst), e->waits.front().at);
        return 0;
    }
    SetErr(err, errsize, "no picture was handed over");
    return -1;
}
extern "C" int pm_engine_real_dmabuf(pm_engine *e, const pm_dmabuf *dst, char *err, size_t errsize)
{
#ifdef PM_DMABUF
    if (!DbReady(e) || e->ahead.empty()) { SetErr(err, errsize, e->ahead.empty() ? "no picture was handed over" : e->dbWhy); return -1; }
    return DbOut(e, dst, [&](const auto &rec, int &out, uint64_t &ticket, std::string &why) { return e->g->RealWith(e->ahead.front(), rec, out, ticket, why); }, err, errsize);
#else
    (void)e; (void)dst;
    SetErr(err, errsize, "no zero-copy path in this build");
    return -1;
#endif
}
extern "C" void pm_engine_ahead_drop(pm_engine *e, int all)
{
#ifdef PMVS_GPU
    for (int slot; (slot = TakeAhead(e)) >= 0 && (e->g->ReleaseSlot(slot), all);) {}
    if (all && e->g) e->g->Restart();
#endif
    if (all) { e->waits.clear(); e->anew = true; } else if (!e->waits.empty()) e->waits.pop_front();
}

extern "C" void pm_engine_plain(pm_engine *e, int on)
{
    if (e->plain == (on != 0)) return;
    pm_engine_forget(e);   // what ran before the probe, or the probe's own frames
    e->plain = on != 0;
    std::swap(e->dedup, e->plainDedup);
}
