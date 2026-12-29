// SPDX-License-Identifier: GPL-3.0-or-later
// PushMPC capture mode: engines on frames in host memory (cap_engines.h).
#include "hud_planes.h"         // HUD Lock (engines/portable; first path to the rule: it sets how it compiles)
#include "cap_engines.h"
#include "../../../base/bounded_calls.h"
#include "../../../platform/os/exit_first.h"   // the end asks for it
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include "backend.h"            // DecidePortable (logic/auto/portable_k.h), the settings (routes/vapoursynth/src)
#include "platform.h"           // ReadSetting, the settings' parsers
#include "../../../engine/include/pushmpc/pm_data_root.h"   // pm::MlRuntimeDirA, pm::DataRoots
#include "portable_engine.h"
#include "../../../engines/gpu/grain_front.h"
#include "pmml/pmml.h"
#include "../../../engines/ml/ml_choice.h"
#if defined(__APPLE__) && defined(PMC_HAVE_APPLE)
#include "apple_engine.h"
#endif
#ifdef PMC_HAVE_NVL
#include <cstring>
#include <deque>
#include <memory>
#include "nvl_backend.h"        // the plugin's nvidia backend on Linux (engines/nvidia-linux), used as it is
#include "nvl_host.h"
#include "nvl_settings.h"
#endif

namespace pmc {
namespace {

// HUD Lock's mode for an engine: --hud-lock, else the setting HudLock (default Auto)
int HudMode(const EngineRequest& r)
{
    return r.hudLock >= 0 ? r.hudLock : pmvs::hudlock::FromTri(pmvs::LoadPortableSettings().hudLock);
}
// what the user left alone ("Areas left alone"), and what Describe says of both
pm::areas::Wish Areas() { return pmvs::LoadPortableSettings().areas; }
std::string HudWords(int mode, const pm::areas::Wish& areas) { const std::string left = pm::areas::Words(areas); return std::string("; HUD Lock ") + pmvs::hudlock::ModeName(mode) + (left.empty() ? "" : "; " + left); }

// ... and of grain removal, in front of an engine
pm::grain::Wish Grain(const EngineRequest& r, std::function<void(const std::string&)> log = {}) { return pm::grain::OnDevice(GrainWish(r.srcFps, std::move(log)), { .processor = r.processor }); }

int Quality()
{
    return pm::wire::CpuLevel(pmvs::LoadPortableSettings().quality);
}

// ------------------------------------------------------------------------------------------------ cpu
class CpuEngine : public HostEngine {
public:
    bool Open(const EngineRequest& r, std::string& why)
    {
        pmvs::portable::Config c;
        c.width = r.w; c.height = r.h; c.bits = r.bits; c.quality = Quality();
        c.hudLock = HudMode(r);   // inside the engine: updated on each pushed frame, composed in Generate
        c.areas = Areas();
        m_pq = r.pq;
        if (!m_e.Configure(c, why)) return false;
        // the costs only where a plan reads them: the request's fact, else the one store's
        if (r.smoother == PM_SMOOTHER_AUTO) m_costs = r.calibration ? pm::PortableCosts{ pmvs::portable::PairMs(*r.calibration, c.hudLock != 0), r.calibration->genMs } :
            pmvs::portable::PlanCosts(r.w, r.h, r.bits, m_e.Threads(), c.quality, c.hudLock != 0, pmvs::gpu::GrainBeside(Grain(r), { r.w, r.h }, { r.w, r.h, pm::grain::ShownAs::Films() }))();
        m_desc = "PushFPS portable engine on the CPU (" + std::to_string(m_e.Threads()) + " threads)" + HudWords(c.hudLock, c.areas);
        return true;
    }
    std::string Describe() const override { return m_desc; }
    pm::grain::Finished Finished() const override { return kAsCaptured; }
    std::optional<pm::PortableAsk> Plan(const std::string& preset, int vrr) const override { return PlanAsk(m_costs, m_e.Cfg().height, vrr, preset, false); }
    bool Push(const I420& f, bool contiguous, std::string& err) override
    {
        pmvs::portable::YuvView v;
        v.width = f.w; v.height = f.h; v.bits = f.bits;
        v.data[0] = f.y.data(); v.data[1] = f.u.data(); v.data[2] = f.v.data();
        v.stride[0] = f.w * f.bps(); v.stride[1] = v.stride[2] = f.cw() * f.bps();
        return m_e.Push(v, contiguous, err);
    }
    bool Render(float t, I420& out, std::string& err) override
    {
        if (!m_e.HavePair()) { err = "no pair"; return false; }
        const auto& c = m_e.Cfg();
        if (!out.Same(c.width, c.height, c.bits)) out.Resize(c.width, c.height, c.bits);
        out.pq = m_pq;
        pmvs::portable::YuvOut o;
        o.data[0] = out.y.data(); o.data[1] = out.u.data(); o.data[2] = out.v.data();
        o.stride[0] = out.w * out.bps(); o.stride[1] = o.stride[2] = out.cw() * out.bps();
        m_e.Generate(t, o);
        return true;
    }
private:
    pmvs::portable::Engine m_e;
    pm::PortableCosts m_costs;
    bool m_pq = false;
    std::string m_desc;
};

// ------------------------------------------------------------------------------------------------ ml (pmml)
std::string MlDir() { return pm::MlRuntimeDirA(pm::GraphMarks(), pmvs::LoadPortableSettings().runtime); }   // the one order

class MlEngine : public HostEngine {
public:
    bool Open(const EngineRequest& r, std::string& why)
    {
        const std::string rt = MlDir();
        if (rt.empty()) { why = "the PushFlow runtime (pmml) is not installed"; return false; }
        pmml::Options o;
        o.runtimeDir = rt; o.modelsDir = rt + "/models"; o.graphsDir = rt + "/graphs"; o.ncnnModelsDir = rt + "/ncnn-models"; o.cacheDir = rt;
        o.width = r.w; o.height = r.h;
        // the network's float input from 16-bit codes: pmml's own conversion with this picture's depth and matrix
        // (an HDR capture: 10 bit, BT.2020 NCL; it interpolates the PQ signal, as every route does); output in the same codes
        o.colour = r.pq ? pmml::Colour::limited(r.bits, 0.2627f, 0.0593f) : pmml::Colour::limited(r.bits);
        m_bits = r.bits; m_pq = r.pq;
        const double fps = r.srcFps > 0 ? r.srcFps : 23.976, hz = r.displayHz > 0 ? r.displayHz : 60;
        const pmvs::PortableSettings s = pmvs::LoadPortableSettings();
        pm::PortableAsk plan{ pm::PortableFactsFor(true, PM_SMOOTHER_AUTO, fps, hz, r.h, 1, true, 0.0, pm::PortableCosts{}, [](int) { return 1; }), s.preset, pm::kRouteCapture };   // a picture for each refresh of the screen, whichever way fits
        plan.facts.grain = pmvs::gpu::GrainBeside(Grain(r), { r.w, r.h }, { r.w, r.h, pm::grain::ShownAs::Films() });
        pmvs::ml::Opened got = pmvs::ml::Open({ plan, r.w, r.h }, pmvs::ml::Look(rt, r.w, r.h), o, m_pace, [](const std::string& line) { std::fprintf(stderr, "%s\n", line.c_str()); });
        if (!got.on) { why = got.why; return false; }
        m_interp = std::move(got.on); m_phases = got.way.runs.flowOnce ? std::max(2, m_pace.plan.k - 1) : 1;
        m_w = r.w; m_h = r.h;
        m_hud.Configure(HudMode(r), unsigned(r.bits), true, s.areas.boxes);   // the captured pictures are limited range
        m_desc = "PushFlow (RIFE) through pmml: " + m_interp->describe() + (m_phases > 1 ? " (flow once per pair)" : "") + HudWords(m_hud.Mode(), s.areas);
        return true;
    }
    std::string Describe() const override { return m_desc; }
    pm::grain::Finished Finished() const override { return kAsCaptured; }
    bool Push(const I420& f, bool contiguous, std::string& err) override
    {
        m_cur ^= 1;
        To16(f, m_p[m_cur]);
        m_have = contiguous && m_seen;
        m_seen = true;
        // HUD Lock learns from A -> B before any frame between them is rendered (no A: start over)
        if (m_hud.On()) m_hud.Real(In(m_p[m_cur]), In(m_p[m_have ? m_cur ^ 1 : m_cur]), m_w & ~1, m_h & ~1, !m_have);
        if (!m_have) return true;
        pmml::Frame a = View(m_p[m_cur ^ 1]), b = View(m_p[m_cur]);
        return m_interp->setPair(a, b, m_phases, &err);
    }
    bool Render(float t, I420& out, std::string& err) override
    {
        if (!m_have) { err = "no pair"; return false; }
        for (int i = 0; i < 3; ++i) m_o[i].resize(i ? size_t(m_w / 2) * size_t(m_h / 2) : size_t(m_w) * size_t(m_h));
        pmml::OutFrame o;
        for (int i = 0; i < 3; ++i) { o.plane[i] = m_o[i].data(); o.stride[i] = i ? m_w / 2 : m_w; }
        if (!m_interp->render(t, o, &err)) return false;
        // HUD Lock: the locked pixels from A (nothing when not composing)
        m_hud.Compose(pmvs::hudlock::PackedOut(m_o[0].data(), m_o[1].data(), m_o[2].data(), m_w, m_w / 2), In(m_p[m_cur ^ 1]));
        if (!out.Same(m_w, m_h, m_bits)) out.Resize(m_w, m_h, m_bits);
        out.pq = m_pq;
        std::vector<uint8_t>* dst[3] = { &out.y, &out.u, &out.v };
        const uint16_t top = uint16_t((1u << m_bits) - 1);
        for (int i = 0; i < 3; ++i) {
            const size_t n = std::min(m_o[i].size(), dst[i]->size() / size_t(out.bps()));
            if (m_bits <= 8) { for (size_t k = 0; k < n; ++k) (*dst[i])[k] = uint8_t(std::min<uint16_t>(255, m_o[i][k])); }
            else for (size_t k = 0; k < n; ++k) { const uint16_t v = std::min(top, m_o[i][k]); (*dst[i])[2 * k] = uint8_t(v & 255); (*dst[i])[2 * k + 1] = uint8_t(v >> 8); }
        }
        return true;
    }
private:
    struct P16 { std::vector<uint16_t> p[3]; };
    void To16(const I420& f, P16& o) const
    {
        const std::vector<uint8_t>* s[3] = { &f.y, &f.u, &f.v };
        for (int i = 0; i < 3; ++i) {
            const size_t n = s[i]->size() / size_t(f.bps());
            o.p[i].resize(n);
            if (f.bits <= 8) for (size_t k = 0; k < n; ++k) o.p[i][k] = (*s[i])[k];
            else for (size_t k = 0; k < n; ++k) o.p[i][k] = uint16_t((*s[i])[2 * k] | ((*s[i])[2 * k + 1] << 8));
        }
    }
    pmvs::hudlock::Planes<uint16_t> In(const P16& p) const
    {
        pmvs::hudlock::Planes<uint16_t> q;
        q.y = p.p[0].data(); q.u = p.p[1].data(); q.v = p.p[2].data(); q.ys = size_t(m_w); q.cs = size_t((m_w + 1) / 2);   // I420's chroma rows
        return q;
    }
    pmml::Frame View(const P16& p) const
    {
        pmml::Frame f;
        for (int i = 0; i < 3; ++i) { f.plane[i] = p.p[i].data(); f.stride[i] = i ? m_w / 2 : m_w; }
        return f;
    }
    std::unique_ptr<pmml::Interpolator> m_interp;
    P16 m_p[2];
    std::vector<uint16_t> m_o[3];
    pmvs::hudlock::PlaneLock m_hud;
    int m_cur = 0, m_w = 0, m_h = 0, m_phases = 1, m_bits = 8; pm::PortablePace m_pace;
    bool m_have = false, m_seen = false, m_pq = false;
    std::string m_desc;
};

// ------------------------------------------------------------------------------------------------ apple
#if defined(__APPLE__) && defined(PMC_HAVE_APPLE)
class AppleEngine : public HostEngine {
public:
    bool Open(const EngineRequest& r, std::string& why)
    {
        const auto& caps = pmvs::apple::Probe();
        if (!caps.AnyInterpolation()) { why = "this Mac offers no VideoToolbox frame interpolation (macOS 15.4 or later)"; return false; }
        const double fps = r.srcFps > 0 ? r.srcFps : 23.976, hz = r.displayHz > 0 ? r.displayHz : 60;
        int k = r.smoother >= 2 ? r.smoother : std::clamp(int(std::ceil(hz / fps - 0.02)), 2, 8);
        pmvs::apple::Config c;
        c.width = r.w; c.height = r.h; c.bits = r.bits; c.k = k; c.sr = "off"; c.srcFps = fps; c.preset = pmvs::LoadPortableSettings().preset;
        c.beside = [wish = Grain(r), film = pmvs::gpu::Size{ r.w, r.h }, k](int w, int h) { return pmvs::gpu::GrainBeside(wish, film, { w, h, pm::grain::ShownAs::Films() }).Of(k); };
        c.hudLock = HudMode(r);   // inside the engine (on the locked buffers, before super resolution)
        c.areas = Areas();
        m_bits = r.bits; m_pq = r.pq;
        std::string info;
        if (!m_e.Configure(c, why, info)) return false;
        m_k = m_e.K();
        m_w = m_e.OutWidth(); m_h = m_e.OutHeight();
        m_desc = "Apple VideoToolbox: " + info;   // info names HUD Lock's mode
        return true;
    }
    std::string Describe() const override { return m_desc; }
    pm::grain::Finished Finished() const override { return kAsCaptured; }
    int Steps() const override { return m_k; }
    bool Push(const I420& f, bool contiguous, std::string& err) override
    {
        pmvs::apple::PlanarView v;
        v.width = f.w; v.height = f.h; v.bits = f.bits;
        v.data[0] = f.y.data(); v.data[1] = f.u.data(); v.data[2] = f.v.data();
        v.stride[0] = f.w * f.bps(); v.stride[1] = v.stride[2] = f.cw() * f.bps();
        m_gen.resize(size_t(std::max(0, m_k - 1)));
        std::vector<pmvs::apple::PlanarOut> outs(m_gen.size());
        for (size_t i = 0; i < m_gen.size(); ++i) {
            if (!m_gen[i].Same(m_w, m_h, m_bits)) m_gen[i].Resize(m_w, m_h, m_bits);
            m_gen[i].pq = m_pq;
            outs[i].data[0] = m_gen[i].y.data(); outs[i].data[1] = m_gen[i].u.data(); outs[i].data[2] = m_gen[i].v.data();
            outs[i].stride[0] = m_w * m_gen[i].bps(); outs[i].stride[1] = outs[i].stride[2] = m_gen[i].cw() * m_gen[i].bps();
        }
        if (!m_cur.Same(m_w, m_h, m_bits)) m_cur.Resize(m_w, m_h, m_bits);
        m_cur.pq = m_pq;
        pmvs::apple::PlanarOut cur;
        cur.data[0] = m_cur.y.data(); cur.data[1] = m_cur.u.data(); cur.data[2] = m_cur.v.data();
        cur.stride[0] = m_w * m_cur.bps(); cur.stride[1] = cur.stride[2] = m_cur.cw() * m_cur.bps();
        pmvs::apple::Colour col;   // BT.709 limited; an HDR capture: BT.2020 PQ (VapourSynth codes 9 / 16 / 9)
        if (m_pq) { col.matrix = 9; col.transfer = 16; col.primaries = 9; }
        m_pts += 417083;
        return m_e.Process(v, col, m_pts, contiguous, outs, cur, m_have, err);
    }
    bool Render(float t, I420& out, std::string& err) override
    {
        if (!m_have || m_gen.empty()) { err = "no pair"; return false; }
        const int j = std::clamp(int(std::lround(t * m_k)), 1, m_k - 1);
        out = m_gen[size_t(j - 1)];
        return true;
    }
private:
    pmvs::apple::Engine m_e;
    std::vector<I420> m_gen;
    I420 m_cur;
    int m_k = 2, m_w = 0, m_h = 0, m_bits = 8;
    bool m_pq = false;
    int64_t m_pts = 0;
    bool m_have = false;
    std::string m_desc;
};
#endif


// ------------------------------------------------------------------------------------------------ nvl (Linux NVIDIA)
#ifdef PMC_HAVE_NVL
void NvlLog(const std::string& m) { std::fprintf(stderr, "pushmpc-capture: %s\n", m.c_str()); }

// The plugin's Linux nvidia backend as a k-step engine: nvl::NvlBackend (the same submit / poll order, cut guard and
// optical-flow tier as in mpv) on nvl::Engine, decided by nvl::Decide (Auto: VFG where it runs, RTX 30 after its
// self-test, else the optical-flow tier; RTX VSR to the window's size; RTX Video HDR off: the overlay is SDR). Each push
// runs the pair to the end and keeps its k - 1 generated frames and the enhanced real frame.
class NvlEngine : public HostEngine {
public:
    ~NvlEngine() override
    {
        if (!m_eng) return;
        std::string e;
        m_be.Flush(e);
    }
    bool Open(const EngineRequest& r, std::string& why)
    {
        using namespace pmvs::nvl;
        const GpuInfo& g = ProbeGated(-1, pmvs::ReadSetting("NvidiaVfxRuntime"), NvlLog);
        if (!g.driver) { why = g.why; return false; }
        if (!g.runtime) { why = g.runtimeWhy; return false; }
        Settings s = LoadSettings();
        if (r.smoother >= 0) s.smoother = r.smoother;
        if (r.hudLock >= 0) pmvs::hudlock::SetHudLock(s, r.hudLock);   // HUD Lock: --hud-lock over the setting (nvl_settings.h)
        // an SDR overlay: no RTX Video HDR; an HDR overlay (HDR10): the user's SdrToHdr setting (Auto: on), HDR captures stay HDR
        if (!r.hdrOut) s.sdrToHdr = -1;
        if (s.targetScreen && r.displayH > 0) s.targetH = TargetForDisplay(r.displayH);
        Source src; src.w = r.w; src.h = r.h; src.fps = r.srcFps > 0 ? r.srcFps : 23.976;
        src.hdr = r.pq; src.tenBit = r.bits > 8;
        Display d; d.refreshHz = r.displayHz; d.ReadHdr(r.hdrOut);   // the overlay is this route's own
        const Costs c = HereCosts(g, src.w, src.h, s.targetH);
        std::optional<double> hdrMs; auto plan = DecideBehindGrain(s, src, d, g.caps, c, hdrMs, [&](pm::Extent shown, std::optional<double> hdrTakes) {
            m_out = { int(shown.w), int(shown.h), pm::grain::ShownAs::Of(hdrTakes) }; return pmvs::gpu::GrainBeside(Grain(r), { src.w, src.h }, m_out); });   // no type's name: Plan is the engine's own function here (HostEngine)
        if (!r.hdrOut) plan.hdr = false;
        if (plan.k <= 1 && !plan.vsr) { why = "nothing to do here (" + plan.why + ")"; return false; }
        EngineConfig cfg;
        cfg.srcW = r.w; cfg.srcH = r.h; cfg.bits = r.bits; cfg.srcHdr = r.pq; cfg.plan = plan; cfg.targetH = s.targetH;
        cfg.ampere = plan.k >= 2 && !plan.nvof && g.arch.vfg == pm::gpu::kVfgPort;
        m_eng = std::make_unique<Engine>();
        std::string err;
        if (!m_eng->Open(g, cfg, err)) {
            if (cfg.plan.k < 2 || !cfg.plan.vsr) { why = err; m_eng.reset(); return false; }
            // frame generation failed: upscaling only, as pushcore's fallback chain does
            NvlLog(std::string("nvidia: ") + (cfg.plan.nvof ? "the optical-flow tier" : "VFG") + " could not start (" + err + "): upscaling only");
            cfg.plan.k = 1; cfg.plan.nvof = false; cfg.ampere = false; m_less = true;
            m_eng = std::make_unique<Engine>();
            if (!m_eng->Open(g, cfg, err)) { why = err; m_eng.reset(); return false; }
        }
        if (m_eng->OutHdr() == r.pq) m_out.light = pm::grain::ShownAs::Films();
        NvlLog("nvidia: " + m_eng->HudLogLine());   // the engine's HUD Lock as it runs (asked for, available, exact or not)
        const auto& ep = m_eng->Config().plan;
        m_k = std::max(1, ep.k);
        m_be.engine = m_eng.get();
        m_grid = pmvs::Grid(1e7 / src.fps, m_k);
        m_be.grid = &m_grid; m_be.most = m_k;
        m_be.guard.Configure(r.w, r.h);
        m_be.source = [this](int64_t, SrcView& v) -> bool {
            if (!m_src) return false;
            v.data[0] = m_src->y.data(); v.data[1] = m_src->u.data(); v.data[2] = m_src->v.data();
            v.stride[0] = m_src->w * m_src->bps(); v.stride[1] = v.stride[2] = m_src->cw() * m_src->bps();
            v.width = m_src->w; v.height = m_src->h; v.bits = m_src->bits;
            v.fmt.bits = m_src->bits; v.fmt.full = false; v.fmt.matrix = m_src->pq ? 9 : 1;   // the converter's: BT.709, or BT.2020 for PQ
            return true;
        };
        m_be.alloc = [this](const OutView& o, int& slot) -> bool {
            m_store.emplace_back();
            I420& p = m_store.back();
            // HDR (the engine's PQ BT.2020 output) stays 10 bit; a deeper SDR output goes to 8 bit
            const bool keep = m_eng->OutHdr() && o.bits > 8;
            p.Resize(o.width, o.height, keep ? o.bits : 8);
            p.pq = m_eng->OutHdr();
            uint8_t* dst[3] = { p.y.data(), p.u.data(), p.v.data() };
            for (int i = 0; i < 3; ++i) {
                const int w = i ? p.cw() : p.w, h = i ? p.ch() : p.h;
                for (int y = 0; y < h; ++y) {
                    const uint8_t* row = o.data[i] + o.pitch[i] * size_t(y);
                    uint8_t* out = dst[i] + size_t(y) * size_t(w) * size_t(p.bps());
                    if (keep || o.bits <= 8) {
                        std::memcpy(out, row, size_t(w) * size_t(p.bps()));
                    } else {
                        const uint16_t* r16 = reinterpret_cast<const uint16_t*>(row);
                        const int sh = o.bits - 8;
                        for (int x = 0; x < w; ++x) out[x] = uint8_t(std::min(255, (int(r16[x]) + (1 << (sh - 1))) >> sh));
                    }
                }
            }
            slot = int(m_store.size()) - 1;
            return true;
        };
        m_be.release = [](int) {};
        m_desc = "NVIDIA Video Effects on " + g.name + ": " + ep.why;
        return true;
    }
    std::string Describe() const override { return m_desc; }
    int Steps() const override { return m_k; }
    bool Less() const override { return m_less; }
    pm::grain::Finished Finished() const override { return m_out; }
    bool EnhancesReal() const override { return true; }
    bool Push(const I420& f, bool contiguous, std::string& err) override
    {
        std::vector<pmvs::Out<int>> outs;
        m_store.clear();
        const int64_t s = ++m_s;
        m_src = &f;
        const bool ok = m_be.CanSubmit() && m_be.Submit(s, m_grid.Pts(s), !contiguous, err);
        m_src = nullptr;
        if (!ok) { if (err.empty()) err = "nvidia: no free output slot"; return false; }
        // the pair's generated frames (k - 1, or none after a jump), then the real frame
        const size_t want = size_t(contiguous && m_k >= 2 ? m_k : 1);
        while (outs.size() < want) {
            const size_t before = outs.size();
            if (!m_be.Poll(2000, outs, err)) return false;
            if (outs.size() == before) { err = "nvidia: the GPU did not finish in time"; return false; }
        }
        m_gen.clear();
        m_have = false;
        for (auto& o : outs) {
            if (o.generated) m_gen.push_back(std::move(m_store[size_t(o.frame)]));
            else { m_real = std::move(m_store[size_t(o.frame)]); m_have = true; }
        }
        m_store.clear();
        return m_have;
    }
    bool Render(float t, I420& out, std::string& err) override
    {
        if (m_gen.empty()) { err = "no pair"; return false; }
        const int j = std::clamp(int(std::lround(t * m_k)), 1, int(m_gen.size()));
        out = m_gen[size_t(j - 1)];
        return true;
    }
    bool RenderReal(I420& out, std::string& err) override
    {
        if (!m_have) { err = "no frame yet"; return false; }
        out = m_real;
        return true;
    }

private:
    using SrcView = pmvs::nvl::SrcView;
    using OutView = pmvs::nvl::OutView;
    std::unique_ptr<pmvs::nvl::Engine> m_eng;
    pmvs::nvl::NvlBackend<int> m_be;
    pmvs::Grid m_grid;
    const I420* m_src = nullptr;
    std::deque<I420> m_store;   // the outputs of one push (a deque: what alloc filled stays where it is)
    std::vector<I420> m_gen;
    I420 m_real;
    bool m_have = false;
    int m_k = 1; bool m_less = false; pm::grain::Finished m_out{ 0, 0, pm::grain::ShownAs::Films() };
    int64_t m_s = 0;
    std::string m_desc;
};
#endif

} // namespace

pm::grain::Wish GrainWish(double fps, std::function<void(const std::string&)> log, std::function<void(const std::string&)> detail)
{
    pm::grain::Wish w = pm::grain::OfFilm(pmvs::LoadPortableSettings().grain, fps, std::move(log), std::move(detail)); w.anyFilm = true; return w;
}

pm::live::Facts PlanFacts(const std::string& engine, int w, int h, int outW, int outH, double fps, int smoother, double hz)
{
    static constexpr const char* kIds[][2] = { { "gpu", "portable-vulkan" }, { "cpu", "portable-cpu" }, { "nvl", "nvidia" } };   // the others have one name everywhere
    const char* id = engine.c_str();
    for (const auto& n : kIds) if (engine == n[0]) id = n[1];
    pm::live::Facts f = pm::live::EngineFacts(id, unsigned(w), unsigned(h), unsigned(outW), unsigned(outH), fps, smoother >= 2 ? smoother : 1);
    f.outFps = smoother == PM_SMOOTHER_AUTO ? hz : std::min(f.outFps, hz);   // Auto: every refresh has its own moment
    return f;
}

bool MlInstalled()
{
    return !MlDir().empty();
}

bool AppleAvailable(std::string* why)
{
#if defined(__APPLE__) && defined(PMC_HAVE_APPLE)
    const bool ok = pmvs::apple::Probe().AnyInterpolation();
    if (why) *why = ok ? "VideoToolbox frame interpolation" : "no VideoToolbox frame interpolation on this macOS";
    return ok;
#else
    if (why) *why = "not a macOS build";
    return false;
#endif
}

bool NvlAvailable(std::string* why)
{
#ifdef PMC_HAVE_NVL
    const auto& g = pmvs::nvl::ProbeGated(-1, pmvs::ReadSetting("NvidiaVfxRuntime"), NvlLog);
    const bool ok = g.driver && g.runtime && (g.caps.vfg || g.caps.vsr || g.caps.nvof);
    if (why) *why = ok ? "NVIDIA Video Effects" : !g.driver ? g.why : !g.runtime ? g.runtimeWhy : "no NVIDIA effect runs on this GPU";
    return ok;
#else
    if (why) *why = "not in this build (Linux with the nvidia backend)";
    return false;
#endif
}

namespace {
std::unique_ptr<HostEngine> OpenHost(const std::string& name, const EngineRequest& r, std::string& why)
{
#ifdef PMC_HAVE_NVL
    if (name == "nvl") { auto e = std::make_unique<NvlEngine>(); if (e->Open(r, why)) return e; return nullptr; }
#endif
    if (name == "cpu") { auto e = std::make_unique<CpuEngine>(); if (e->Open(r, why)) return e; return nullptr; }
    if (name == "ml") { auto e = std::make_unique<MlEngine>(); if (e->Open(r, why)) return e; return nullptr; }
#if defined(__APPLE__) && defined(PMC_HAVE_APPLE)
    if (name == "apple") { auto e = std::make_unique<AppleEngine>(); if (e->Open(r, why)) return e; return nullptr; }
#endif
    why = name + ": not in this build";
    return nullptr;
}
} // namespace

int (*const ScreenFollows)(int) = pmvs::VrrActive;
std::unique_ptr<HostEngine> OpenHostEngine(const std::string& name, const EngineRequest& r, std::string& why)
{
    if (pm::EnginesAway::Is(name)) { why = "a call of it has not come back yet"; return nullptr; }
    auto e = OpenHost(name, r, why);
    if (e) std::fprintf(stderr, "pushmpc-capture: HUD Lock: %s\n", pmvs::hudlock::ModeName(HudMode(r)));   // the one line at open
    return e ? Bounded(name, std::move(e), r.srcFps) : nullptr;
}

namespace {
class BoundedHostEngine final : public HostEngine {
public:
    BoundedHostEngine(const std::string& name, std::unique_ptr<HostEngine> e, double srcFps, double mostMs)
        : m_desc(e->Describe()), m_steps(e->Steps()), m_less(e->Less()), m_enhances(e->EnhancesReal()), m_finished(e->Finished()), m_time(std::make_shared<pm::step::CallTime>(srcFps, mostMs)),
          m_calls(std::move(e), pm::step::BoundBy({ name }, m_time, [name](const std::string& call, bool) { std::fprintf(stderr, "pushmpc-capture: the engine %s does not answer: %s\n", name.c_str(), call.c_str()); })) {}   // whoever watches hears it of ChangeOver
    std::string Describe() const override { return m_desc; }
    int Steps() const override { return m_steps; }
    bool Less() const override { return m_less; }
    bool EnhancesReal() const override { return m_enhances; }
    pm::grain::Finished Finished() const override { return m_finished; }
    std::optional<pm::PortableAsk> Plan(const std::string& preset, int vrr) const override
    {
        return m_calls.Do("plan", [=](HostEngine& e, Has& h) { h.plan = e.Plan(preset, vrr); }) ? m_calls.Has().plan : std::nullopt;
    }
    void Lends(std::shared_ptr<const I420> next) override { m_next = std::move(next); }
    bool Stands() const override { return m_calls.Away(); }
    bool Push(const I420& f, bool contiguous, std::string& err) override { return Do("push", std::const_pointer_cast<I420>(std::exchange(m_next, nullptr)), err, [&f, contiguous](HostEngine& e, Has& h) { h.ok = e.Push(f, contiguous, h.err); }); }
    bool Render(float t, I420& out, std::string& err) override { return Out("make a picture", true, out, err, [t](HostEngine& e, I420& to, std::string& no) { return e.Render(t, to, no); }); }
    bool RenderReal(I420& out, std::string& err) override { return Out("hand out a picture", false, out, err, [](HostEngine& e, I420& to, std::string& no) { return e.RenderReal(to, no); }); }
private:
    struct Has { bool ok = false; std::string err; std::optional<pm::PortableAsk> plan; };
    bool Do(const char* what, std::shared_ptr<void> its, std::string& err, std::function<void(HostEngine&, Has&)> call)
    {
        if (!m_calls.Do(what, [call = std::move(call)](HostEngine& e, Has& h) { h.ok = false; h.err.clear(); call(e, h); }, 0, std::move(its))) { err = "the engine stands (" + m_calls.Why() + ")"; return false; }
        if (!m_calls.Has().err.empty()) err = m_calls.Has().err;
        return m_calls.Has().ok;
    }
    template <class Make> bool Out(const char* what, bool made, I420& out, std::string& err, Make make)   // into a picture of this one's own, which the caller gets for its last one: nothing is copied
    {
        if (!Do(what, m_made, err, [make, to = m_made.get()](HostEngine& e, Has& h) { h.ok = make(e, *to, h.err); })) return false;
        std::swap(out, *m_made); m_time->Gave(made);
        return true;
    }
    const std::string m_desc; const int m_steps; const bool m_less, m_enhances; const pm::grain::Finished m_finished; const std::shared_ptr<pm::step::CallTime> m_time;
    std::shared_ptr<const I420> m_next; std::shared_ptr<I420> m_made = std::make_shared<I420>(); mutable pm::BoundedCalls<HostEngine, Has> m_calls;
};
}  // namespace
std::unique_ptr<HostEngine> Bounded(const std::string& name, std::unique_ptr<HostEngine> e, double srcFps, double mostMs) { return std::make_unique<BoundedHostEngine>(name, std::move(e), srcFps, mostMs); }

// ------------------------------------------------------------------------------------------------ the pipeline
namespace {
struct NoEngine final : HostEngine {   // nothing is made: to the pipeline as one that stands
    std::string Describe() const override { return "the captured pictures as they came"; }
    pm::grain::Finished Finished() const override { return kAsCaptured; }
    bool Stands() const override { return true; }
    bool Push(const I420&, bool, std::string& err) override { err = "no engine"; return false; }
    bool Render(float, I420&, std::string& err) override { err = "no engine"; return false; }
};
}  // namespace
std::unique_ptr<HostPipeline> CapturedPictures() { return std::make_unique<HostPipeline>(std::make_unique<NoEngine>()); }
void HostPipeline::StandIn()
{
    if (!m_eng->Finished().light.film() && !m_grain.notBack().empty()) m_grain.putBack(nullptr, "the engine that showed it as HDR does not answer");   // the captured pictures are in the film's own light, but what they lost was not counted for them
    m_eng = std::make_unique<NoEngine>();
}
void HostPipeline::GiveBack(I420& pic, int64_t at)
{
    if (auto* const lays = m_grain.lays()) lays->over({ pic.y.data(), size_t(pic.w) * size_t(pic.bps()) }, uint32_t(pic.w), uint32_t(pic.h), pm::grain::StorageOf(uint32_t(pic.bits)), at);
}
const I420* HostPipeline::AsShown(const Entry& a)
{
    if (!m_grain.lays()) return &a.pic;
    if (m_shownIdx != a.idx) { m_shown = a.pic; GiveBack(m_shown, AtOf(a.idx)); m_shownIdx = a.idx; }
    return &m_shown;
}
void HostPipeline::Add(uint64_t idx, bool discontinuity, I420&& pic)
{
    Entry e;
    e.idx = idx; e.disc = discontinuity; e.pic = std::move(pic);
    if (m_grain.later()) {   // with this one the grain of the one before can go, unless the engine has that already
        const auto row = [](const I420& p) { return size_t(p.w) * size_t(p.bps()); }; const bool anew = discontinuity || m_q.empty();
        const auto before = m_grain.next({ { e.pic.y.data(), row(e.pic), uint32_t(e.pic.w), uint32_t(e.pic.h) }, anew }); pm::grain::Back back;
        if (before == pm::grain::Front::Before::Cleaned && !anew && !(m_pushed && m_pb == m_q.back().idx) && m_grain.cleaned({ m_q.back().pic.y.data(), row(m_q.back().pic) })) { ++m_cleaned; back = m_grain.back(); }
        if (auto* const lays = m_grain.lays(); lays && !m_q.empty()) lays->film(AtOf(m_q.back().idx), back);
    }
    m_q.push_back(std::move(e));
    while (m_q.size() > 6) m_q.pop_front();
}

HostPipeline::HostPipeline(std::unique_ptr<HostEngine> e, const EngineRequest& r, std::function<void(const std::string&)> log) : m_eng(std::move(e))
{
    pm::grain::Finished shown = m_eng->Finished(); if (!shown.w) shown.w = r.w, shown.h = r.h;
    pmvs::gpu::OpenGrainFront(m_grain, uint32_t(r.w), uint32_t(r.h), pm::grain::StorageOf(uint32_t(r.bits)), shown, Grain(r, std::move(log)));
}

std::vector<uint64_t> HostPipeline::Frames() const
{
    std::vector<uint64_t> f;
    for (auto& e : m_q) f.push_back(e.idx);
    return f;
}

std::vector<uint64_t> HostPipeline::Discontinuities() const
{
    std::vector<uint64_t> f;
    for (auto& e : m_q) if (e.disc) f.push_back(e.idx);
    return f;
}

HostPipeline::Entry* HostPipeline::Find(uint64_t idx)
{
    for (auto& e : m_q) if (e.idx == idx) return &e;
    return nullptr;
}

// the newest pushed frame is b of the engine's pair; a push is contiguous when it follows the last pushed frame in order
bool HostPipeline::Real(Entry& a, std::string& err)
{
    if (m_realIdx == a.idx) return true;
    if (!(m_pushed && m_pb == a.idx)) {
        bool contiguous = false;
        if (m_pushed && !a.disc)
            for (size_t i = 1; i < m_q.size(); ++i) if (&m_q[i] == &a) { contiguous = m_q[i - 1].idx == m_pb; break; }
        if (!Push(a, contiguous, err)) return false;
        m_havePair = contiguous; m_pa = m_pb; m_pb = a.idx; m_pushed = true;
        m_haveOut = false;
    }
    if (!m_eng->RenderReal(m_real, err)) return false;
    GiveBack(m_real, AtOf(a.idx));
    m_realIdx = a.idx;
    return true;
}

const I420* HostPipeline::Get(const Pick& p, std::string& err)
{
    if (!m_eng->Stands()) if (const I420* made = Made(p, err); made || !m_eng->Stands()) return made;
    if (Entry* a = Find(m_haveOut ? std::max(p.a, m_ob) : p.a)) return AsShown(*a);
    err = "frame gone"; return nullptr;
}
const I420* HostPipeline::Made(const Pick& p, std::string& err)
{
    Entry* a = Find(p.a);
    if (!a) { err = "frame gone"; return nullptr; }
    const bool enh = m_eng->EnhancesReal();
    if (!p.generated()) {
        if (!enh) return AsShown(*a);
        if (m_pushed && a->idx < m_pb) return AsShown(*a);   // behind the engine (after a jump back): the captured picture
        return Real(*a, err) ? &m_real : nullptr;
    }
    Entry* b = Find(p.b);
    if (!b) return enh ? (Real(*a, err) ? &m_real : nullptr) : AsShown(*a);
    if (m_haveOut && m_oa == p.a && m_ob == p.b && m_ot == p.t) return &m_out;
    // the engine's pair must be (a, b): the next pair in order needs one push, any other two
    if (!(m_havePair && m_pa == p.a && m_pb == p.b)) {
        if (!(m_pushed && m_pb == p.a)) {
            if (!Push(*a, false, err)) return nullptr;
        }
        if (!Push(*b, true, err)) return nullptr;
        m_havePair = true; m_pushed = true; m_pa = p.a; m_pb = p.b;
        m_haveOut = false;
        m_realIdx = ~0ull;
    }
    if (!m_eng->Render(p.t, m_out, err)) return nullptr;
    GiveBack(m_out, pm::grain::TimeBetween(AtOf(p.a), AtOf(p.b), p.t));
    m_haveOut = true; m_oa = p.a; m_ob = p.b; m_ot = p.t;
    ++m_generated;
    return &m_out;
}

} // namespace pmc
