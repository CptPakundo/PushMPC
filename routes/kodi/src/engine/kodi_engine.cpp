// kodi_engine: see kodi_engine.h.
#include "../../../../base/env.h"   // the one environment reader
#include "kodi_engine.h"
#include "bounded_engine.h"
#include "hud_planes.h"   // hudlock::FromTri: the HudLock row's value as pushmpc::hud::Mode (first: hud_lock.h's fp rule)
#include "backend.h"   // pm::DecidePortable: Auto's rule, shared with every portable route
#include "portable_engine.h"   // PlanCosts: the CPU engine's measured costs
#include "../../../../platform/store/system_store.h"   // StoredSettings: this system's store (the user's Auto preset)
#include "../../../../engines/gpu/film_around.h"   // AroundFilm
#include "../../../../engines/grain/asked.h"   // the stored word on grain removal
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <map>
#include <tuple>

#ifdef PMVS_GPU
#include "gpu_backend.h"
#include "../../../../logic/settings/to_curve.h"   // CurveFor: whether this film is shown in HDR, and by which numbers
#include "../../../../logic/settings/stored.h"   // OfRoute: the motion of the route's data: the motion word of the route's data
#endif
#ifdef PMK_PMML
#include "anime_sr_engine.h"
#include "../../../../engines/ml/ml_choice.h"   // UpscalesOn: the device the anime model runs on
#endif

namespace pmk {

pm::PortableAsk PlanAsk(const EngineCfg& c, int smoother, double srcFps, double displayHz, bool gpu, const std::function<pm::PortableCosts()>& costs, std::function<int(int)> refresh)
{
    if (!refresh) refresh = pmvs::VrrActive;
    return { pm::PortableFactsFor(c.enable, pm::wire::ToAbi(pm::settings::kAbi_smoother, smoother), srcFps, displayHz, c.height,
                                  c.fullscreen, gpu, c.fullscreen == 1 ? 0.0 : -1.0, costs, refresh), c.preset, pm::kRouteKodiPortable };
}

VkPick VkOf()
{
    VkPick p;
    if (const char* e = pm_env("PUSHMPC_VK_ALLOW_CPU")) p.allowCpu = e[0] == '1';
    if (const char* d = pm_env("PUSHMPC_VK_DEVICE")) p.device = d;
    return p;
}
static pm::Source FilmOf(const EngineCfg& m)
{
    pm::Source src; src.w = uint32_t(m.width); src.h = uint32_t(m.height); src.hdr = m.hdr; src.tenBit = m.bits > 8; src.bppEq = m.bppEq; if (m.srcFps > 1) src.fps = m.srcFps;
    return src;
}
pmvs::portable::Seeing SeeingOf(const EngineCfg& c, int w, int h) { return { { c.vision, { c.matrix, c.fullRange ? pm::YuvColour::kFull : pm::YuvColour::kLimited }, c.light }, w, h, c.srcFps, c.preset, {}, c.threads }; }
pm::grain::Wish GrainWish(const EngineCfg& c, const pm::Settings& set)
{
    pm::grain::Wish w = pm::grain::OfFilm(pm::grain::Asked(set, FilmOf(c)), c.srcFps); w.threads = c.threads; VkPick on = VkOf();
    return pm::grain::OnDevice(std::move(w), { .processor = c.backend == pm::wire::Value(pm::settings::kKodi_kodiEngine, "CPU"), .name = std::move(on.device), .allowCpu = on.allowCpu });
}

// ------------------------------------------------------------------------------------------------- the CPU engine
class CpuEngine : public IEngine {
public:
    explicit CpuEngine(const EngineCfg& c) : m_cfg(c) {}
    ~CpuEngine() override { if (m_e) pm_engine_close(m_e); }
    bool Open(std::string& why)
    {
        pm_engine_cfg c{};
        c.width = m_cfg.width; c.height = m_cfg.height; c.bits = m_cfg.bits; c.threads = m_cfg.threads; c.quality = m_cfg.quality;
        c.hud_lock = pm::wire::ToAbi(pm::settings::kAbi_hudLock, m_cfg.hudLock);
        char err[256] = {};
        m_e = pm_engine_open(&c, err, sizeof(err));
        if (!m_e) why = err;
        const pm::Settings set = pm::store::StoredSettings(pm::kRouteKodiPortable);
        m_grain = GrainWish(m_cfg, set);
        if (m_cfg.vision.On()) m_around = Around();
        m_left = pm::areas::Words(pm::areas::Asked(set.areas, set.areaList));   // as pm_engine_open took them
        return m_e != nullptr;
    }
    std::string Describe() const override { return "CPU (PushFPS portable core, " + std::to_string(pm_engine_threads(m_e)) + " threads)" + (m_left.empty() ? "" : "; " + m_left); }
    std::vector<std::string> Names() const override { return { kCpuName }; }
    bool IsGpu() const override { return false; }
    int OutWidth() const override { return m_cfg.width; }
    int OutHeight() const override { return m_cfg.height; }
    bool Push(const pm_yuv& src, bool contiguous, bool /*makes: asked only where they are*/, std::string& err) override
    {
        char e[256] = {};
        if (pm_engine_push(m_e, &src, contiguous ? 1 : 0, e, sizeof(e)) != 0) { err = e; return false; }
        return true;
    }
    bool HavePair() const override { return pm_engine_have_pair(m_e) != 0; }
    bool PairIsCut() const override { return pm_engine_pair_is_cut(m_e) != 0; }
    bool Generate(float t, const pm_yuv_out& out, std::string&) override { return pm_engine_generate(m_e, t, &out) == 0; }
    bool Real(bool, const pm_yuv_out&, std::string&) override { return false; }
    void Forget() override { pm_engine_forget(m_e); }
    void SetDedup(bool on) override { pm_engine_set_dedup(m_e, on ? 1 : 0); }
    bool LastDup() const override { return pm_engine_last_dup(m_e) != 0; }
    pm::grain::Wish Grain() const override { return m_grain; }   // in front of it, as at the GPU engine
    pm::grain::ShownAs Shown() const override { return m_around.Light(); }
    pm::live::Lack SeenLack() const override { return m_around.seen.lack; }   // the output stage lays the assist; whether there is time for it is known here
    EngineStats Stats() const override
    {
        pm_engine_stats s{};
        pm_engine_stats_get(m_e, &s);
        return EngineStats{s.pushed, s.pairs, s.cuts, s.generated, s.me_ms, s.gen_ms};
    }
    int MaxK() const override { return pm::kPortableMaxK; }
    int DecideK(int smoother, double srcFps, double displayHz, std::string& why) override
    {
        const pmvs::gpu::Around around = Around();
        return Take(PlanAsk(m_cfg, smoother, srcFps, displayHz, false,
                            pmvs::portable::PlanCosts(m_cfg.width, m_cfg.height, m_cfg.bits, m_cfg.threads, pm::wire::CpuLevel(m_cfg.quality), pmvs::hudlock::FromTri(m_cfg.hudLock) != 0, around.grain, around.seen.takes)), why);
    }

private:
    pmvs::gpu::Around Around() const { return pmvs::gpu::AroundFilm(m_grain, { m_cfg.width, m_cfg.height }, SeeingOf(m_cfg, m_cfg.width, m_cfg.height)); }
    EngineCfg m_cfg; pmvs::gpu::Around m_around;   // m_around: with the assist alone
    pm_engine* m_e = nullptr;
    std::string m_left;   // what the log says of the areas left alone
    pm::grain::Wish m_grain;
};

#ifdef PMVS_GPU
// ------------------------------------------------------------------------------------------------- the GPU engine
static std::optional<pm::hdr::SdrCurve> CurveOfFilm(const EngineCfg& m, pm::Settings s)
{
    s.sdrToHdr = m.sdrToHdr;   // Kodi's own word (screen_hdr.cpp)
    pm::Display d; d.refreshHz = m.displayHz; d.hdr = m.screenHdr > 0; d.hdrRead = m.screenHdr >= 0;
    return pm::CurveFor(s, FilmOf(m), d, float(m.screenPeak), float(m.screenFull));
}
class GpuEngine : public IEngine {
public:
    explicit GpuEngine(const EngineCfg& c) : m_cfg(c) {}
    ~GpuEngine() override { ReleaseAll(); }
    bool Open(std::string& why)
    {
        pmvs::gpu::DeviceRequest req;
        const VkPick on = VkOf(); req.allowCpu = on.allowCpu; req.device = on.device;
        const pm::Settings set = pm::store::StoredSettings(pm::kRouteKodiPortable);
        m_grain = GrainWish(m_cfg, set);
        if (m_cfg.external) m_grain = pm::grain::Without(std::move(m_grain), "onCard", "the decoder's pictures stay on the graphics card, straight from it to the screen");
        pmvs::gpu::Config c;
        c.width = m_cfg.width; c.height = m_cfg.height; c.bits = m_cfg.bits;
        // the user's settings as every GPU route; motion: the Kodi route's own word (settings.json, Kodi has no motion setting)
        pmvs::gpu::ApplySettings(c, m_cfg.quality, pm::stored::OfRoute(pm::kRouteKodiPortable).portableMotion, m_cfg.hudLock, pm::areas::Asked(set.areas, set.areaList));
        c.upscaler = m_cfg.upscaler == 1 ? pmvs::gpu::Upscaler::Nis : m_cfg.upscaler == 2 ? pmvs::gpu::Upscaler::Fsr : pmvs::gpu::Upscaler::None;
        if (c.upscaler != pmvs::gpu::Upscaler::None) { c.outWidth = m_cfg.outWidth; c.outHeight = m_cfg.outHeight; c.twoSteps = set.twoSteps > 0; }
        c.sharpness = c.upscaler == pmvs::gpu::Upscaler::Nis ? 0.1f : 0.5f;   // the mpv route's defaults
        c.sourceSlots = 6; c.outSlots = 4;
        c.semiPlanarOut = m_cfg.semiPlanar; c.msbOut = m_cfg.semiPlanar;
        c.importable = c.onCard = m_cfg.external;
        c.hudFullRange = m_cfg.fullRange;
        c.grain = m_grain; c.grain.on = false;   // it goes in front of this engine (frames.cpp); what is put back is laid here
        if (const auto curve = CurveOfFilm(m_cfg, set)) c.hdr.emplace(*curve, pm::YuvColour{ m_cfg.matrix, m_cfg.fullRange ? pm::YuvColour::kFull : pm::YuvColour::kLimited }, m_cfg.wide);
        if (m_cfg.vision.On()) c.seen.emplace(m_cfg.vision, pm::YuvColour{ m_cfg.matrix, m_cfg.fullRange ? pm::YuvColour::kFull : pm::YuvColour::kLimited }, m_cfg.light);
        c.byAuto = m_cfg.opens && m_cfg.upscalerByAuto; c.hdrMayGo = m_cfg.opens && m_cfg.sdrToHdr != 1;
        if (std::string no; const auto card = m_grain.on ? pmvs::gpu::Context::Get(req, no) : nullptr)   // by the light this engine is asked for: what runs in front of it takes the same card's time, whether grain goes back or not
            if (const pm::GrainMs front = pmvs::gpu::GrainBeside(m_grain, { c.width, c.height }, { c.width, c.height, pmvs::gpu::LightOf(card->Info(), c) }); !front.processor) c.grain.inFront = front.ms;
        if (c.seen || (m_cfg.opens && (c.hdr || c.upscaler != pmvs::gpu::Upscaler::None))) c.film = PlanAsk(m_cfg, m_cfg.smoother, m_cfg.srcFps, m_cfg.displayHz, true, pm::PortableCosts{});
        if (!m_e.Configure(c, req, why)) return false;
        if (m_cfg.opens && m_cfg.lacks) m_cfg.lacks(m_e.Larger().lack);   // what was left out as the film opened stays out in it
        if (m_e.Cfg().upscaler == pmvs::gpu::Upscaler::None) m_cfg.upscaler = 0;
        return true;
    }
    std::string Describe() const override
    {
        std::string s = "GPU (Vulkan: " + m_e.Device().Describe() + ")";
        if (m_cfg.upscaler) s += std::string(", ") + pmvs::gpu::UpscalerName(m_e.Cfg().upscaler) + " to " +
                                 std::to_string(OutWidth()) + "x" + std::to_string(OutHeight());
        if (const std::string& how = m_e.Larger().words; !how.empty()) s += " (" + how + ")";
        s += "; " + m_e.HudLine();
        if (const auto& hdr = m_e.Cfg().hdr) s += pm::Printed("; SDR to HDR: PushMPC's curve, up to %.0f cd/m2", double(hdr->curve.Peak()));
        if (const std::string& light = m_e.Light().words; !light.empty()) s += "; " + light;
        if (const auto& seen = m_e.Cfg().seen) s += "; Colour vision assist: " + pm::vision::Words({ seen->wish, seen->film, seen->light });
        else if (const std::string& out = m_e.Seen().words; !out.empty()) s += "; " + out;
        return s;
    }
    std::vector<std::string> Names() const override { return { kVulkanName }; }
    bool IsGpu() const override { return true; }
    int OutWidth() const override { return m_e.OutWidth(); }
    int OutHeight() const override { return m_e.OutHeight(); }
    Hdr10 Hdr() const override { const auto& hdr = m_e.Cfg().hdr; return hdr ? Hdr10{ hdr->curve.Peak(), hdr->curve.average, hdr->curve } : Hdr10{}; }
    pm::live::Lack HdrLack() const override { return m_e.Light().lack; }
    bool Sees() const override { return m_cfg.vision.On(); }
    pm::live::Lack SeenLack() const override { return m_e.Seen().lack; }
    bool Push(const pm_yuv& src, bool contiguous, bool makes, std::string& err) override
    {
        // keep the previous and the current picture; the one before is no longer referenced
        if (m_prevSlot >= 0 && m_prevPrevPending >= 0) { m_e.ReleaseSlot(m_prevPrevPending); m_prevPrevPending = -1; }
        pmvs::portable::YuvView v;
        v.width = m_cfg.width; v.height = m_cfg.height; v.bits = m_cfg.bits;
        for (int i = 0; i < 3; ++i) { v.data[i] = src.data[i]; v.stride[i] = src.stride[i]; }
        v.at = m_at;
        const int slot = m_e.Upload(v, err);
        if (slot < 0) return false;
        m_e.GivesBack(m_at, m_back);
        return PushSlot(slot, contiguous && makes, err);
    }
    bool PushExternal(const SlotFiller& fill, bool contiguous, bool makes, std::string& err) override
    {
        if (m_prevSlot >= 0 && m_prevPrevPending >= 0) { m_e.ReleaseSlot(m_prevPrevPending); m_prevPrevPending = -1; }
        const int slot = fill(&m_e, err);
        if (slot < 0) return false;
        return PushSlot(slot, contiguous && makes, err);
    }
    bool PushSlot(int slot, bool pairs, std::string& err)
    {
        ++m_stats.pushed;
        m_lastDup = false;
        if (m_dedup && pairs && m_curSlot >= 0) {   // held frames: a repeat of the last distinct frame keeps the pair
            pmvs::gpu::DedupStats ds;
            if (!m_e.Duplicate(m_curSlot, slot, ds, err)) { m_e.ReleaseSlot(slot); return false; }
            if (ds.duplicate) { m_e.ReleaseSlot(slot); m_lastDup = true; return true; }
        }
        const int oldPair = m_pair;
        m_pair = -1;
        m_cut = false;
        if (pairs && m_curSlot >= 0) {
            pmvs::gpu::PairStats st;
            m_pair = m_e.Estimate(m_curSlot, slot, oldPair, st, err);
            if (m_pair < 0) { if (oldPair >= 0) m_e.ReleasePair(oldPair); m_e.ReleaseSlot(slot); return false; }
            m_cut = pmvs::gpu::DecideCut(st) != 0;
            ++m_stats.pairs;
            if (m_cut) ++m_stats.cuts;
            m_stats.meMs += (st.ms - m_stats.meMs) / double(m_stats.pairs);
        }
        if (oldPair >= 0) m_e.ReleasePair(oldPair);
        m_prevPrevPending = m_prevSlot;
        m_prevSlot = m_curSlot;
        m_curSlot = slot;
        return true;
    }
    bool HavePair() const override { return m_pair >= 0; }
    bool PairIsCut() const override { return m_cut; }
    bool Generate(float t, const pm_yuv_out& out, std::string& err) override
    {
        if (m_pair < 0) return false;
        const int mode = m_cut ? (t < 0.5f ? 1 : 2) : 0;
        int o = -1;
        uint64_t ticket = 0;
        if (!m_e.Generate(m_pair, t, mode, o, ticket, err, m_shows) || !m_e.Wait(ticket, err)) { if (o >= 0) m_e.ReleaseOut(o); return false; }
        Copy(o, out);
        ++m_stats.generated;
        return true;
    }
    bool Real(bool current, const pm_yuv_out& out, std::string& err) override
    {
        // where the engine changes nothing of it the caller copies its own picture (exact bytes), unless that one lies otherwise than what leaves (NV12 / P010) or not in memory
        const int slot = current || m_prevSlot < 0 ? m_curSlot : m_prevSlot;
        if (slot < 0 || (!m_cfg.semiPlanar && !m_cfg.external && !m_e.Changes(slot))) return false;
        int o = -1;
        uint64_t ticket = 0;
        if (!m_e.Real(slot, o, ticket, err, m_shows) || !m_e.Wait(ticket, err)) { if (o >= 0) m_e.ReleaseOut(o); return false; }
        Copy(o, out);
        return true;
    }
    void Forget() override { ReleaseAll(); m_e.Restart(); }
    pm::grain::Wish Grain() const override { return m_grain; }   // the decoder's waiting picture: its real pictures go out from the planes too, not only through here
    pm::grain::ShownAs Shown() const override { return pmvs::gpu::LightOf(m_e.Device(), m_e.Cfg()); }
    void Comes(int64_t at, const pm::grain::Back& back) override { m_at = at; m_back = back; }
    void Shows(int64_t at) override { m_shows = at; }
    bool Laid() const override { return m_e.PutsBack(); }
    void SetDedup(bool on) override { m_dedup = on; m_lastDup = false; }
    bool LastDup() const override { return m_lastDup; }
    EngineStats Stats() const override { return m_stats; }
    bool Layout(OutLayout& l) const override
    {
        const pmvs::gpu::OutputLayout o = m_e.Layout();
        l.pitchY = o.pitchY; l.pitchC = o.pitchC; l.offU = o.offU; l.offV = o.offV; l.size = o.stride;
        return true;
    }
    bool CanImport() const override { return m_e.DmaBufImport(); }
    int Import(int fd, uint64_t size, std::string& err) override { return m_e.ImportOutput(fd, size, err); }
    void ReleaseImport(int id) override { m_e.ReleaseOutput(id); }
    uint64_t HostAlignment() const override { return m_e.HostImportAlignment(); }
    int ImportHost(void* ptr, uint64_t size, std::string& err) override { return m_e.ImportHostOutput(ptr, size, err); }
    bool GenerateInto(float t, int id, std::string& err) override
    {
        if (m_pair < 0) { err = "no pair"; return false; }
        uint64_t ticket = 0;
        if (!m_e.GenerateInto(m_pair, t, m_cut ? (t < 0.5f ? 1 : 2) : 0, id, ticket, err, m_shows) || !m_e.Wait(ticket, err)) return false;
        ++m_stats.generated;
        return true;
    }
    bool RealInto(bool current, int id, std::string& err) override
    {
        const int slot = current || m_prevSlot < 0 ? m_curSlot : m_prevSlot;
        if (slot < 0) { err = "no picture"; return false; }
        uint64_t ticket = 0;
        return m_e.RealInto(slot, id, ticket, err, m_shows) && m_e.Wait(ticket, err);
    }
    int MaxK() const override { return pm::kPortableMaxK; }
    int DecideK(int smoother, double srcFps, double displayHz, std::string& why) override   // smoother: the row's value
    {
        return Take(PlanAsk(m_cfg, smoother, srcFps, displayHz, true, [&] {
            pm::PortableCosts c = pmvs::gpu::PlanCosts(m_e);   // only when the plan reads the costs (pm::PortableFactsFor)
            const pm::GrainMs::Back back = c.grain.back; c.grain = pmvs::gpu::GrainBeside(m_grain, { m_cfg.width, m_cfg.height }, { OutWidth(), OutHeight(), Shown() }); c.grain.back = back;   // taken out in front, put back here
            if (!c.guess) m_stats.genMs = c.genMs;
            return c;
        }), why);
    }

private:
    void Copy(int o, const pm_yuv_out& out)
    {
        pmvs::portable::YuvOut y;
        for (int i = 0; i < 3; ++i) { y.data[i] = out.data[i]; y.stride[i] = out.stride[i]; }
        m_e.Read(o, y);
    }
    void ReleaseAll()
    {
        if (m_pair >= 0) m_e.ReleasePair(m_pair);
        for (int* s : {&m_prevPrevPending, &m_prevSlot, &m_curSlot})
            if (*s >= 0) { m_e.ReleaseSlot(*s); *s = -1; }
        m_pair = -1;
        m_cut = false;
    }
    EngineCfg m_cfg;
    pmvs::gpu::Engine m_e;
    int m_curSlot = -1, m_prevSlot = -1, m_prevPrevPending = -1, m_pair = -1;
    bool m_cut = false;
    EngineStats m_stats;
    pm::grain::Wish m_grain;
    int64_t m_at = pm::grain::kNoTime, m_shows = pm::grain::kNoTime; pm::grain::Back m_back;   // Comes, Shows
    bool m_dedup = false, m_lastDup = false;   // held frames (SetDedup)
};
bool GpuBuilt() { return true; }
#else
bool GpuBuilt() { return false; }
#endif

bool NonNull(const void* p) { return p != nullptr; }
std::string StoredPreset() { return pm::store::StoredSettings(pm::kRouteKodiPortable).preset; }
bool StoredEnlarges() { return pm::store::StoredSettings(pm::kRouteKodiPortable).sharper != pm::kOff; }
int StoredSdrToHdr() { return pm::store::StoredSettings(pm::kRouteKodiPortable).sdrToHdr; }
pm::vision::Wish StoredVision() { return pm::vision::Asked(pm::store::StoredSettings(pm::kRouteKodiPortable)); }
bool StoredEnabled() { return pm::store::Enabled(pm::kRouteKodiPortable); }
void TellRoute(const IEngine& e, const std::function<void(const std::string&)>& log)
{
    const pm::RouteId route = e.FixedK() > 0 ? pm::kRouteKodiNvl : pm::kRouteKodiPortable;
    pm::store::TellRoute(route, log);
}

#ifdef PMK_PMML
// where an anime model runs here and what the models take there. The runtime is asked for its devices once in this process
static pmvs::ml::Upscales AnimeRunsOn(const EngineCfg& c)
{
    static std::mutex m; static std::map<std::string, std::vector<pmml::DeviceInfo>> seen;
    std::lock_guard<std::mutex> lk(m);
    auto at = seen.find(c.pmmlRuntime);
    if (at == seen.end()) { std::string log; at = seen.emplace(c.pmmlRuntime, pmml::listDevices(c.pmmlRuntime, &log)).first; }
    return pmvs::ml::UpscalesOn(at->second, c.pmmlBackend, pm::cost_file::Load());   // the processor only when named (tests)
}
#endif
AnimeCosts AnimeCostsOf(const EngineCfg& c)
{
    AnimeCosts a; a.learned.fill(-1);
#ifdef PMK_PMML
    const auto on = AnimeRunsOn(c); a.card = on.card; std::copy(std::begin(on.learned), std::end(on.learned), a.learned.begin());
#else
    (void)c;
#endif
    return a;
}

// one whose call has not come back is not opened again: it would wait for the same thing
static bool Away(const EngineCfg& c, const char* engine, std::string& why)
{
    if (!pm::BoundedEngine<IEngine, int>::Away(engine, why)) return false;
    if (c.lacks) c.lacks(pm::live::EngineAway());
    return true;
}
static std::unique_ptr<IEngine> OpenOwn(const EngineCfg& cfgIn, std::string& why)
{
    EngineCfg cfg = cfgIn;
    constexpr int kCpu = pm::wire::Value(pm::settings::kKodi_kodiEngine, "CPU");   // the Engine row's CPU (your setting)
#ifdef PMK_PMML
    // the anime upscaler: the inner engine runs at its output size; it falls back to the plain engine when it cannot start
    if (!cfg.animeModel.empty() && !cfg.external) {
        pmml::UpscaleOptions u;
        u.runtimeDir = cfg.pmmlRuntime; u.graphsDir = cfg.pmmlRuntime + "/graphs"; u.cacheDir = cfg.pmmlRuntime;
        u.model = cfg.animeModel; u.io = pmml::UpscaleIo::Yuv420; u.colour = pmml::Colour::limited(cfg.bits);
        u.width = cfg.width; u.height = cfg.height;
        std::string ue;
        const bool away = Away(cfg, kAnimeName, ue); const auto ups = away ? pmvs::ml::Upscales{} : AnimeRunsOn(cfg);
        u.backend = ups.on.backend;
        auto up = ups.there ? pmvs::ml::CreateUpscaler(u, ups.on, &ue) : nullptr;
        if (up) {
            EngineCfg inner = cfg;
            inner.animeModel.clear();
            inner.width = up->outWidth(); inner.height = up->outHeight();
            if (inner.outWidth > 0 && inner.outWidth <= inner.width * 11 / 10 && inner.outHeight <= inner.height * 11 / 10) { inner.upscaler = 0; inner.outWidth = inner.outHeight = 0; }
            std::string innerWhy;
            auto e = OpenOwn(inner, innerWhy);
            if (e) {
                why = innerWhy + "; anime upscaler " + cfg.animeModel + " first";
                return std::make_unique<AnimeSrEngine>(std::move(up), std::move(e), cfg.width, cfg.height, cfg.bits);
            }
            ue = innerWhy;
        }
        why = "anime upscaler " + cfg.animeModel + " not used (" + (ue.empty() ? std::string("no GPU execution provider in the pmml runtime") : ue) + "); ";
        cfg.animeModel.clear();
    }
#endif
    std::string gpuWhy, nvlWhy;
#if defined(PM_NVL)
    // Linux with an NVIDIA GPU: NVIDIA VFG / optical flow and RTX VSR first (Auto, or the GPU choice); the portable
    // GPU engine wherever it does not run (no driver, no runtime installed, nothing to do). Off for the dma-buf
    // in-place path's P010 and for GPU frames (those need the portable GPU engine).
    if (cfg.backend != kCpu && !cfg.semiPlanar && !cfg.external) {
        if (auto n = Away(cfg, kNvidiaName, nvlWhy) ? nullptr : OpenNvl(cfg, nvlWhy)) { why = "NVIDIA engine"; return n; }
    }
#endif
#ifdef PMVS_GPU
    if (cfg.backend != kCpu) {
        auto g = std::make_unique<GpuEngine>(cfg);
        if (!Away(cfg, kVulkanName, gpuWhy) && g->Open(gpuWhy)) { if (!nvlWhy.empty()) why = "NVIDIA engine not used: " + nvlWhy; return g; }
        if (cfg.backend == pm::wire::Value(pm::settings::kKodi_kodiEngine, "GPU")) { why = "GPU engine: " + gpuWhy; return nullptr; }
    }
#else
    gpuWhy = "this build has no GPU engine";
#endif
    auto c = std::make_unique<CpuEngine>(cfg);
    std::string cpuWhy;
    if (!c->Open(cpuWhy)) { why += "CPU engine: " + cpuWhy; return nullptr; }
    why += cfg.backend == kCpu ? "CPU engine (your setting)" : "no usable GPU (" + gpuWhy + (nvlWhy.empty() ? "" : "; NVIDIA: " + nvlWhy) + "): CPU engine";
    return c;
}
std::unique_ptr<IEngine> OpenEngine(const EngineCfg& cfg, Left left, std::string& why)
{
    auto e = OpenOwn(cfg, why);
    return e ? std::make_unique<BoundedEngine>(std::move(e), std::move(left), cfg.srcFps) : nullptr;
}

} // namespace pmk
