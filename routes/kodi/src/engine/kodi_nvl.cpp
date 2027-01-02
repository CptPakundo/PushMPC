// kodi_nvl.cpp: the add-on's engine on Linux with an NVIDIA GPU (engines/nvidia-linux, "nvl"): NVIDIA's
// VFG frame generation (or NVIDIA optical flow + PushMPC's warp where VFG does not run), RTX Video Super Resolution to
// the screen size, PushFPS's cut guard, through CUDA on the proprietary driver and NVIDIA's Video Effects runtime
// (installed by PushMPC's setup.sh with the licence step). Settings: ~/.config/pushmpc/settings.ini, as for mpv.
// The multiplier is the one Auto plan's (through nvl_auto.h), fixed for the stream (VFG's FrameMultiplier).
// Built when nvcc is available at build time (PM_NVL); everything is loaded at run time, so a machine without the
// driver or the runtime just falls through to the portable GPU engine.
#include "../../../../base/env.h"   // the one environment reader
#include "../../../../engines/gpu/grain_front.h"   // GrainBeside
#include "../../../../logic/hdr/sdr_curve.h"   // the frame average of HDR made of an ordinary film
#include "kodi_engine.h"

#if defined(PM_NVL)
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include "nvl_auto.h"
#include "nvl_cutguard.h"
#include "nvl_engine.h"
#include "nvl_host.h"   // HereCosts
#include "nvl_selftest.h"
#include "nvl_settings.h"
#include "platform.h"
#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace pmk {

using namespace pmvs::nvl;

namespace {
const GpuInfo& Probe()
{
    static std::mutex m;
    static bool done = false;
    static GpuInfo g;
    std::lock_guard<std::mutex> lk(m);
    if (done) return g;
    done = true;
    g = ProbeGpu(-1, "");
    if (g.driver && g.runtime && g.arch.vfg == pm::gpu::kVfgPort) {   // RTX 30: VFG only after the self-test passed
        const char* force = pm_env("PUSHMPC_VFG_AMPERE");
        const std::string key = SelfTestKey(g);
        int r = force ? (std::strcmp(force, "0") ? 1 : 0) : ReadSelfTest(key);
        std::string log;
        const std::string exe = SelfTestExe();
#if !defined(_WIN32)
        // Kodi's "Install from zip file" drops the executable bit of the self-test next to the library: put it back
        if (!exe.empty() && access(exe.c_str(), F_OK) == 0 && access(exe.c_str(), X_OK) != 0) chmod(exe.c_str(), 0755);
#endif
        if (r < 0) r = RunSelfTest(exe, g.runtimeDir, g.device, 120, log);
        if (r == 1) { g.caps.vfg = true; g.caps.vfgWhy.clear(); }
        else g.caps.vfgWhy = "RTX 30: the VFG compatibility self-test did not pass";
    }
    return g;
}
} // namespace

class NvlEngine final : public IEngine {
public:
    explicit NvlEngine(const EngineCfg& c) : m_cfg(c) {}
    bool Open(std::string& why)
    {
        if (pm_env("PUSHMPC_KODI_NO_NVL")) { why = "off (PUSHMPC_KODI_NO_NVL)"; return false; }
        const GpuInfo& g = Probe();
        if (!g.driver) { why = g.why; return false; }
        if (!g.runtime) { why = "NVIDIA's Video Effects runtime is not installed (" + g.runtimeWhy + ")"; return false; }
        pm::Settings p = pm::ForRoute(pmvs::StoredSettings(pm::kRouteKodiNvl), pm::kRouteKodiNvl);   // this system's own store and the route's fixed words, under Kodi's own HUD Lock, SDR to HDR and pinned Smoother
        p.hudLock = m_cfg.hudLock; p.sdrToHdr = m_cfg.sdrToHdr;
        if (m_cfg.smoother != pm::wire::kUnset) p.smoother = m_cfg.smoother;
        m_grain = GrainWish(m_cfg, p);
        Settings s = ToNvl(p); s.seen = m_cfg.vision;
        if (m_cfg.smoother >= 2) s.smoother = std::min(s.smoother, 8);
        // Kodi's Auto upscaling (outHeight set): RTX VSR to that size; else the source size
        if (m_cfg.outHeight > 0 && m_cfg.upscaler) { s.targetW = m_cfg.outWidth; s.targetH = m_cfg.outHeight; s.targetScreen = false; }
        else { s.targetH = m_cfg.height; s.targetScreen = false; s.sharper = -1; }
        Source src; src.w = m_cfg.width; src.h = m_cfg.height;
        src.fps = m_cfg.srcFps > 1 ? m_cfg.srcFps : 23.976; src.hdr = m_cfg.hdr; src.tenBit = m_cfg.bits > 8;
        Display d; d.refreshHz = m_cfg.displayHz; d.ReadHdr(m_cfg.screenHdr);
        if (!s.hdrPeakSet && m_cfg.screenPeak >= kHdrPeakLeast) s.hdrPeak = std::min(m_cfg.screenPeak, kHdrPeakMost);
        const Costs costs = HereCosts(g, src, s.targetH);
        std::optional<double> hdrMs; pmvs::gpu::Beside removal; Plan plan = DecideBehindGrain(s, src, d, g.caps, costs, hdrMs, [&](pm::Extent shown, std::optional<double> hdrTakes) {
            removal = pmvs::gpu::AskGrain(m_grain, { src.w, src.h }, { int(shown.w), int(shown.h), ShownIn(hdrTakes, SeenMs(s, src, g.caps, costs, CardCosts(costs)).ms) }); return removal.takes; });   // frames.cpp opens it, by the same rule
        m_why = plan.why;
        if (!plan.Works()) { why = "nothing to do on this GPU for this video (" + plan.why + ")"; return false; }
        EngineConfig ec;
        ec.srcW = m_cfg.width; ec.srcH = m_cfg.height; ec.bits = m_cfg.bits; ec.srcHdr = m_cfg.hdr; ec.light = m_cfg.light; ec.plan = plan;
        ec.ampere = plan.k >= 2 && !plan.nvof && g.arch.vfg == pm::gpu::kVfgPort;
        ec.hdrPeak = float(s.hdrPeak);
        ec.as = pm::HandedOut(m_cfg.matrix, m_cfg.fullRange ? pm::YuvColour::kFull : pm::YuvColour::kLimited, plan.hdr);   // as the real pictures beside them
        std::string err;
        const auto start = [&](std::string& e) { m_e = std::make_unique<Engine>(); return m_e->Open(g, ec, e); };
        bool open = start(err);
        if (!open && plan.hdr && (plan.k >= 2 || plan.vsr)) {   // the film without HDR before a film without this engine
            plan.hdr = ec.plan.hdr = false; ec.as = pm::HandedOut(m_cfg.matrix, m_cfg.fullRange ? pm::YuvColour::kFull : pm::YuvColour::kLimited, false);
            m_why += "; RTX Video HDR did not start (" + err + ")"; err.clear();
            open = start(err);
        }
        if (!open) {
            if (plan.k >= 2 && plan.vsr) {   // frame generation failed: upscaling only, as pushcore's fallback chain does
                ec.plan.k = 1; ec.plan.nvof = false; ec.ampere = false;
                if (!start(err)) { why = err; return false; }
            } else { why = err; return false; }
        }
        m_k = std::max(1, m_e->Config().plan.k);
        const Plan& ep = m_e->Config().plan;
        m_outW = ep.vsr ? ep.outW : m_cfg.width;
        m_outH = ep.vsr ? ep.outH : m_cfg.height;
        std::string grain, seen;
        if (Sees()) { const SeenOut no = SeenOutOf(*m_e, plan); m_seenLack = no.lack; seen = "; Colour vision assist: " + (no.words.empty() ? pm::vision::Words({ m_cfg.vision, {}, m_cfg.light }) : no.words); }
        m_light = ShownIn(ep.hdr ? hdrMs : std::nullopt, plan.seen.On() ? plan.seenMs : 0);
        if (ep.hdr) {
            m_hdr = { s.hdrPeak, pm::hdr::SdrCurveFor(1, float(s.hdrPeak), 0, false).average };   // no word of NVIDIA's on the average: the one our own curve keeps to
            if (removal.runs && m_grain.back) grain = "; film grain is taken out and not put back while the film is shown in HDR";
            m_grain.back = false;   // its codes are of the film's light, these pictures have another
        }
        m_guard.Configure(m_cfg.width, m_cfg.height);
        m_fmt.bits = m_cfg.bits; m_fmt.full = m_cfg.fullRange; m_fmt.matrix = m_cfg.matrix > 0 ? m_cfg.matrix : 1;
        m_desc = "NVIDIA (" + g.name + "): " + m_e->Describe() + "; " + m_e->HudLogLine() + grain + seen;   // the engine's HUD Lock as it runs (the caller logs the description)
        return true;
    }
    std::string Describe() const override { return m_desc; }
    std::vector<std::string> Names() const override { return { kNvidiaName }; }
    bool IsGpu() const override { return true; }
    int OutWidth() const override { return m_outW; }
    int OutHeight() const override { return m_outH; }
    int FixedK() const override { return m_k; }
    Hdr10 Hdr() const override { return m_hdr; }
    bool Sees() const override { return m_cfg.vision.On(); }
    pm::live::Lack SeenLack() const override { return m_seenLack; }
    pm::grain::Wish Grain() const override { return m_grain; }
    pm::grain::ShownAs Shown() const override { return m_light; }
    bool Push(const pm_yuv& src, bool contiguous, bool /*makes: its count is fixed*/, std::string& err) override
    {
        SrcView v;
        for (int i = 0; i < 3; ++i) { v.data[i] = src.data[i]; v.stride[i] = src.stride[i]; }
        v.width = m_cfg.width; v.height = m_cfg.height; v.bits = m_cfg.bits; v.fmt = m_fmt;
        const bool cont = contiguous && m_have;
        m_parity ^= 1;
        CutDecision cut;
        const bool gpuGuard = m_e->HasGpuGuard();
        if (!gpuGuard)
            cut = m_guard.Push([&](int x, int y) -> uint32_t {
                const uint8_t* row = v.data[0] + v.stride[0] * y;
                const uint32_t c = v.bits > 8 ? reinterpret_cast<const uint16_t*>(row)[x] : row[x];
                return GuardLuma(c, v.bits, v.fmt.full);
            }, cont);
        if (!m_e->Upload(v, m_parity, err)) { m_have = false; return false; }
        // HUD Lock: this real frame's update now, with the pair known here (Real may emit B before the pair's generated
        // frames: without it the engine would take an unpaired emit for a fresh start)
        if (!m_e->HudPair(cont, err)) { m_have = false; return false; }
        if (cont && m_k >= 2 && m_e->HasFlow() && !m_e->Flow(m_parity, err)) { m_have = false; return false; }
        if (gpuGuard && m_k >= 2 && !m_e->Guard(m_parity, cont, err)) { m_have = false; return false; }
        m_cut = gpuGuard ? false : cut.cut;   // the GPU guard holds A on the GPU by itself
        if (m_cut) ++m_stats.cuts;
        m_pair = cont;
        m_have = true;
        m_nextJ = 1;
        ++m_stats.pushed;
        if (m_pair) ++m_stats.pairs;
        return true;
    }
    bool HavePair() const override { return m_pair; }
    bool PairIsCut() const override { return m_cut; }
    bool Generate(float t, const pm_yuv_out& out, std::string& err) override
    {
        if (!m_pair) { err = "no pair"; return false; }
        const int j = std::clamp(int(std::lround(double(t) * m_k)), 1, m_k - 1);
        const int slot = m_cut ? m_e->Emit(1 - m_parity, err) : m_e->Generate(m_parity, j, m_k, m_nextJ == 1, err);   // the first of the pair rebinds the inputs
        m_nextJ = j + 1;
        if (slot < 0) return false;
        const bool ok = Take(slot, out, err);
        if (ok && !m_cut) ++m_stats.generated;
        return ok;
    }
    bool Real(bool current, const pm_yuv_out& out, std::string& err) override
    {
        if (!m_have) { err = "no picture"; return false; }
        if (!m_hdr && !LaysSeen() && m_outW == m_cfg.width && m_outH == m_cfg.height) return false;   // the caller copies its own frame
        const int slot = m_e->Emit(current || !m_pair ? m_parity : 1 - m_parity, err);
        return slot >= 0 && Take(slot, out, err);
    }
    void Forget() override
    {
        std::string err;
        m_e->Drain(err);
        m_guard.Reset();
        m_have = m_pair = m_cut = false;
    }
    EngineStats Stats() const override { return m_stats; }
    int DecideK(int, double, double, std::string& why) override { why = "x" + std::to_string(m_k) + " (NVIDIA, Auto: " + m_why + ")"; return m_k; }

private:
    // a finished slot into the caller's planes, converted to the stream's depth (8 bits, or 10 in 16-bit words); HDR10 has 10
    bool Take(int slot, const pm_yuv_out& out, std::string& err)
    {
        if (!m_e->Wait(slot, 2000)) { m_e->Release(slot); err = "the GPU did not finish a frame in time"; return false; }
        const OutView o = m_e->View(slot);
        const int ib = o.bits > 8 ? 2 : 1, ob = m_hdr || m_cfg.bits > 8 ? 2 : 1;
        for (int i = 0; i < 3; ++i) {
            const int w = i ? (m_outW + 1) / 2 : m_outW, h = i ? (m_outH + 1) / 2 : m_outH;
            for (int y = 0; y < h; ++y) {
                const uint8_t* s = o.data[i] + o.pitch[i] * size_t(y);
                uint8_t* d = out.data[i] + out.stride[i] * y;
                if (ib == ob) { std::memcpy(d, s, size_t(w) * ib); continue; }
                const auto* s16 = reinterpret_cast<const uint16_t*>(s); for (int x = 0; x < w; ++x) d[x] = uint8_t(std::min(255, (s16[x] + 2) >> 2));   // an HDR film of 8 bits; no picture has fewer than its film
            }
        }
        m_e->Release(slot);
        return true;
    }
    EngineCfg m_cfg;
    std::unique_ptr<Engine> m_e;
    CutGuard m_guard;
    InFormat m_fmt;
    int m_k = 1, m_outW = 0, m_outH = 0, m_parity = 1, m_nextJ = 1;
    bool m_have = false, m_pair = false, m_cut = false;
    std::string m_desc, m_why;
    pm::grain::Wish m_grain; pm::grain::ShownAs m_light = pm::grain::ShownAs::Films();
    Hdr10 m_hdr; pm::live::Lack m_seenLack;
    EngineStats m_stats;
};

std::unique_ptr<IEngine> OpenNvl(const EngineCfg& cfg, std::string& why)
{
    auto e = std::make_unique<NvlEngine>(cfg);
    if (!e->Open(why)) return nullptr;
    return e;
}

} // namespace pmk
#else
namespace pmk {
std::unique_ptr<IEngine> OpenNvl(const EngineCfg&, std::string& why) { why = "this build has no NVIDIA engine"; return nullptr; }
} // namespace pmk
#endif
