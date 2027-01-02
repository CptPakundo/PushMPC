// NvlBackend (Windows on Arm: NVIDIA RTX Spark / N1X): the CUDA + Video Effects engine (engines/nvidia-linux,
// the same engine the VapourSynth route runs on Linux) behind pmeng, for frames in host memory. NVIDIA VFG (or NVIDIA
// optical flow + our warp where VFG does not run), RTX VSR and the cut guard, decided by the same Auto (nvl_auto.h
// Decide) with the same settings (HKCU\Software\PushMPC, as every Windows route) and the filter's options on top.
// pushcore has no Windows ARM64 build (Veyra's DLLs are x64 only), so this is the NVIDIA engine of the ARM64 module.
//
// The runtime: NVIDIA's win_arm64 nvidia-vfx wheel (scripts/nvidia-vfx-pin.json), installed by Setup with
// the component row nvidia-vfx, into %LOCALAPPDATA%\PushMPC\runtime\nvidia-vfx (option
// runtime_dir / PUSHMPC_NVVFX_DIR override it). Without an NVIDIA driver, GPU or runtime, open() fails with the reason and
// Auto goes on to the portable GPU engine, then the CPU engine.
//
// The filter cannot change the CPU format: the output keeps the input's (8-bit in, 8-bit out; 10-bit in, 10-bit out);
// RTX Video HDR (SDR -> HDR) therefore runs only on 10-bit input. The size may change (RTX VSR).
#include "../../../base/env.h"   // the one environment reader
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <vector>
#include "engine.h"
#include "file_pace.h"   // GrainWish
#include "film_seen.h"
#include "nvl_cutguard.h"
#include "nvl_engine.h"
#include "nvl_host.h"   // HereCosts, the one engine
#include "nvl_settings.h"

namespace pme {
namespace {

using namespace pmvs;
using namespace pmvs::nvl;

bool Ten(uint32_t f) { return f == PMENG_FMT_P010 || f == PMENG_FMT_YUV420P10; }
bool Semi(uint32_t f) { return f == PMENG_FMT_NV12 || f == PMENG_FMT_P010; }

// once per process (a driver probe loads nvcuda.dll and the runtime's file list)
const GpuInfo& Probe(const std::string& runtimeDir)
{
    static std::mutex m;
    static bool done = false;
    static GpuInfo g;
    std::lock_guard<std::mutex> lk(m);
    if (done) return g;
    done = true;
    g = ProbeGpu(-1, runtimeDir);
    if (g.driver) {
        char b[512];
        std::snprintf(b, sizeof(b), "nvidia (Windows on Arm): %s (SM %d.%d, %s, %zu MB), driver %d.%d; runtime %s%s", g.name.c_str(), g.major, g.minor, g.arch.label,
                      g.memBytes >> 20, g.driverVersion / 1000, (g.driverVersion % 1000) / 10, g.runtimeDir.c_str(), g.runtime ? "" : (" MISSING (" + g.runtimeWhy + ")").c_str());
        Log(b);
        // RTX 30's VFG compatibility needs its out-of-process self-test, which this build does not carry (no RTX 30 on
        // Windows on Arm): forced on only by PUSHMPC_VFG_AMPERE=1
        if (g.arch.vfg == pm::gpu::kVfgPort) {
            const char* f = pm_env("PUSHMPC_VFG_AMPERE");
            if (f && !std::strcmp(f, "1")) { g.caps.vfg = true; g.caps.vfgWhy.clear(); }
        }
    } else {
        Log("nvidia (Windows on Arm): " + g.why);
    }
    return g;
}

struct Queued { pmeng_out_info info; int slot; };
class NvlPmeBackend : public QueuedBackend<Queued> {
public:
    int Route() const override { return pm::kRouteNvl; }
    std::optional<pm::grain::ShownAs> InFront() const override { return m_light; }
    bool Sees() const override { return true; }
    int Describe(pmeng_output& out) override { if (!m_seen.Asked()) return 0; m_seen.Side(m_out, m_madeHdr); out = m_out; return 1; }
    Watched Film() override { return m_film.Film(); }
    NvlPmeBackend() : QueuedBackend("nvidia") {}
    ~NvlPmeBackend() override
    {
        Warm& w = W();
        std::lock_guard<std::mutex> lk(w.lock);
        w.Release(m_token, failed);
    }

    bool Init(const pmeng_stream& st, const Options& o, pmeng_output& out, bool explicitChoice, std::string& why)
    {
        m_fmt = st.fmt;
        if (m_fmt != PMENG_FMT_YUV420P && m_fmt != PMENG_FMT_YUV420P10 && m_fmt != PMENG_FMT_NV12 && m_fmt != PMENG_FMT_P010) {
            why = "the NVIDIA engine takes YUV 4:2:0 8 / 10 bit (planar, NV12, P010)";
            return false;
        }
        const GpuInfo& g = Probe(Opt(o, "runtime_dir"));
        if (!g.driver) { why = g.why; return false; }
        if (!g.runtime) { why = g.runtimeWhy; return false; }
        if (!g.caps.vsr && !g.caps.vfg && !g.caps.nvof) { why = std::string(g.arch.label) + ": nothing of the Video Effects runtime runs on " + g.name; return false; }
        m_w = int(st.width); m_h = int(st.height); m_bits = Ten(m_fmt) ? 10 : 8;

        Settings s = ToNvl(SettingsWith([&](const std::string& k) { return Opt(o, LowerAscii(k).c_str()); }));   // the hosts' one option list (mpv lower-cases keys)
        if (m_bits == 8) s.sdrToHdr = -1;   // an HDR output needs 10 bits, and the filter keeps the CPU format
        m_seen.Open(st, o, pm::RouteId(Route())); if (m_seen.On()) s.seen = m_seen.Film().wish;

        m_colour.bits = m_bits;
        m_colour.full = st.range == 2;
        const bool hdr = st.transfer == 16 || st.transfer == 18;
        m_colour.matrix = ExpectedOf(st, m_bits).matrix;   // until the first picture says it
        Source src; src.w = m_w; src.h = m_h;
        src.fps = st.fps_num > 0 && st.fps_den > 0 ? double(st.fps_num) / st.fps_den : 23.976;
        src.hdr = hdr; src.tenBit = m_bits > 8;
        Display d; d.refreshHz = OptNumber(o, "display_fps"); m_film.Planned(s.preset, src.fps, d.refreshHz, s.smoother == PM_SMOOTHER_AUTO); d.ReadHdr(std::atoi(Opt(o, "display_hdr", "-1").c_str()));
        const Costs c = HereCosts(g, src, s.targetH);
        std::optional<double> hdrMs; Plan plan = DecideBehindGrain(s, src, d, g.caps, c, hdrMs, [&](pm::Extent shown, std::optional<double> hdrTakes) {
            return pmvs::gpu::GrainBeside(GrainWish(SettingsOf(o, pm::RouteId(Route())), o, src.fps), { m_w, m_h }, { int(shown.w), int(shown.h), ShownIn(hdrTakes, SeenMs(s, src, g.caps, c, CardCosts(c)).ms) }); });
        Log("nvidia: Auto: " + plan.why);
        // Auto: this engine only when it generates frames (else the portable GPU engine does more for smoothness);
        // backend=nvidia: also for upscaling alone
        if (plan.k < 2 && !explicitChoice) { why = "no frame generation here (" + plan.why + ")"; return false; }
        if (!plan.Works()) { why = "nothing to do (" + plan.why + ")"; return false; }

        EngineConfig cfg;
        cfg.srcW = m_w; cfg.srcH = m_h; cfg.bits = m_bits; cfg.srcHdr = src.hdr; cfg.light = m_seen.Film().light; cfg.plan = plan; cfg.hdrPeak = float(s.hdrPeak);
        cfg.ampere = plan.k >= 2 && !plan.nvof && g.arch.vfg == pm::gpu::kVfgPort;
        Warm& w = W();
        std::lock_guard<std::mutex> lk(w.lock);
        const uint64_t token = w.Take(g, cfg, explicitChoice, Log, why);
        if (!token) { why = "nvidia engine: " + why; return false; }
        m_engine = w.engine; m_token = token; m_plan = plan; TellSeen();
        const Plan& ep = m_engine->Config().plan;
        m_k = std::max(1, ep.k);
        m_ow = ep.vsr ? ep.outW : m_w; m_oh = ep.vsr ? ep.outH : m_h;
        m_outHdr = m_engine->OutHdr(); m_madeHdr = m_outHdr && !hdr; m_light = ShownIn(m_madeHdr ? hdrMs : std::nullopt, plan.seen.On() ? plan.seenMs : 0);
        m_guard.Configure(m_w, m_h);
        if (Semi(m_fmt)) {
            const size_t bps = m_bits > 8 ? 2 : 1;
            m_sy = size_t(m_w) * bps; m_sc = size_t((m_w + 1) / 2) * bps;
            for (int i = 0; i < 3; ++i) m_p[i].resize((i ? m_sc : m_sy) * size_t(i ? (m_h + 1) / 2 : m_h));
        }
        out.mem = PMENG_MEM_CPU; out.fmt = m_fmt; out.width = uint32_t(m_ow); out.height = uint32_t(m_oh);
        out.multiplier = uint32_t(m_k);
        out.range = 1;   // limited (AVCOL_RANGE_MPEG)
        out.matrix = m_outHdr ? 9 : 1; out.primaries = m_outHdr ? 9 : 1; out.transfer = hdr ? st.transfer : m_outHdr ? 16 : 1;   // an HDR film keeps its own, PQ or HLG (nvl_engine.h srcHdr); what RTX Video HDR makes is PQ
        out.hdr_output = m_outHdr ? 1 : 0;
        out.keep_dynamic_hdr = m_outHdr && !src.hdr ? 0u : 1u;
        if (ep.hdr) { out.mastering_peak_nits = float(s.hdrPeak); out.max_cll_nits = float(s.hdrPeak); }
        std::snprintf(out.engine, sizeof(out.engine), "nvidia");
        std::snprintf(out.description, sizeof(out.description), "NVIDIA Video Effects on %s (CUDA, frames in host memory): %s", g.name.c_str(), m_engine->Describe().c_str());
        if (m_seen.Asked()) m_seen.Side(out, m_madeHdr);
        m_out = out;
        return true;
    }

    int Submit(const pmeng_image& src, int64_t, uint32_t flags) override
    {
        const Turn turn(m_token); if (!turn.Mine(err)) return PMENG_ERROR;
        if (!Fits(src, "input")) return PMENG_ERROR;
        if (m_seen.Came(src)) { m_engine->See(m_seen.On() ? m_plan.seen : pm::vision::Wish{}, m_seen.Film().light); TellSeen(); }   // the film turned out to be another than the stream said
        if (m_engine->FreeSlots() < m_k) return PMENG_BUSY;
        SrcView v;
        v.width = m_w; v.height = m_h; v.bits = m_bits; v.fmt = m_colour;
        if (src.range == 2) v.fmt.full = true; else if (src.range == 1) v.fmt.full = false;
        if (src.matrix > 0 && src.matrix != 2) v.fmt.matrix = src.matrix;
        ToPlanar(src, v);
        const bool contiguous = !(flags & PMENG_SUBMIT_DISCONTINUITY) && m_seq > 0 && m_last == int64_t(m_seq) - 1;
        const bool gpuGuard = m_engine->HasGpuGuard();
        CutDecision cut;
        if (!gpuGuard)
            cut = m_guard.Push([&](int x, int y) -> uint32_t {
                const uint8_t* row = v.data[0] + v.stride[0] * y;
                const uint32_t c = v.bits > 8 ? reinterpret_cast<const uint16_t*>(row)[x] : row[x];
                return GuardLuma(c, v.bits, v.fmt.full);
            }, contiguous);
        const int parity = int(m_seq & 1);
        if (!m_engine->Upload(v, parity, err)) return PMENG_ERROR;
        const int k = m_film.Most(m_k);   // no more than a late film still takes
        if (!m_engine->HudPair(contiguous, err)) return PMENG_ERROR;   // HUD Lock: this real frame's update
        if (contiguous && k >= 2 && m_engine->HasFlow() && !m_engine->Flow(parity, err)) return PMENG_ERROR;
        if (gpuGuard && k >= 2 && !m_engine->Guard(parity, contiguous, err)) return PMENG_ERROR;
        if (contiguous && k >= 2) {
            if (cut.cut) ++m_cuts;
            if (gpuGuard) m_cuts = m_engine->GuardCuts();
            for (int j = 1; j < k; ++j) {
                const int slot = cut.cut ? m_engine->Emit(1 - parity, err) : m_engine->Generate(parity, j, k, j == 1, err);
                if (slot < 0) return PMENG_ERROR;
                if (!cut.cut) ++m_generated;
                m_q.push_back({ OutOf(m_seq, uint32_t(j), k, 1), slot });
            }
        }
        const int slot = m_engine->Emit(parity, err);
        if (slot < 0) return PMENG_ERROR;
        m_q.push_back({ OutOf(m_seq, 0, k, 0), slot });
        m_last = int64_t(m_seq);
        ++m_seq;
        return PMENG_OK;
    }
    int Peek(pmeng_out_info& info, uint32_t timeoutMs) override
    {
        const Turn turn(m_token); if (!turn.Mine(err)) return PMENG_ERROR;
        if (m_q.empty()) return 0;
        int st = m_engine->Query(m_q.front().slot);
        if (st == 0 && timeoutMs > 0) st = m_engine->Wait(m_q.front().slot, timeoutMs) ? 1 : m_engine->Query(m_q.front().slot);
        if (st < 0) { err = "nvidia: the GPU failed on a frame (CUDA error)"; return PMENG_ERROR; }
        if (st == 0) return 0;
        info = m_q.front().info;
        return 1;
    }
    int Write(const pmeng_image& dst) override
    {
        const Turn turn(m_token); if (!turn.Mine(err)) return PMENG_ERROR;
        if (m_q.empty()) { err = "write without an output"; return PMENG_ERROR; }
        const Queued q = m_q.front();
        m_q.pop_front();
        if (dst.mem != PMENG_MEM_CPU || dst.fmt != m_fmt) { m_engine->Release(q.slot); err = "nvidia: unexpected output memory / format"; return PMENG_ERROR; }
        FromView(m_engine->View(q.slot), dst);
        m_engine->Release(q.slot);
        ++m_written;
        return PMENG_OK;
    }
    int Flush() override
    {
        m_q.clear();
        m_guard.Reset();
        m_last = -1000000;
        const Turn turn(m_token); if (!turn.Mine(err)) return PMENG_ERROR;
        return m_engine->Drain(err) ? PMENG_OK : PMENG_ERROR;
    }
    std::string Stats() override
    {
        char b[320];
        std::snprintf(b, sizeof(b), "nvidia: %llu sources, %llu outputs (%llu generated), cut guard held %llu pairs (%s)", (unsigned long long)m_seq,
                      (unsigned long long)m_written, (unsigned long long)m_generated, (unsigned long long)m_cuts, m_engine && m_engine->HasGpuGuard() ? "GPU" : "CPU");
        const Turn turn(m_token); const std::string hud = turn.mine ? m_engine->HudStatsLine() : std::string();
        if (!hud.empty()) return std::string(b) + "; " + hud;
        return b;
    }

private:
    void TellSeen() { const SeenOut out = SeenOutOf(*m_engine, m_plan); m_seen.Went(out.words, out.lack); }
    void Unwanted(Queued& q) override { if (const Turn turn(m_token); turn.mine) m_engine->Release(q.slot); }
    // NV12 / P010 -> planar low-bit samples (the engine's SrcView); planar input as it is
    void ToPlanar(const pmeng_image& s, SrcView& v)
    {
        if (!Semi(m_fmt)) { for (int i = 0; i < 3; ++i) { v.data[i] = s.data[i]; v.stride[i] = s.linesize[i]; } return; }
        const int ch = (m_h + 1) / 2, cw = (m_w + 1) / 2;
        if (m_bits == 8) {
            for (int r = 0; r < m_h; ++r) std::memcpy(&m_p[0][r * m_sy], s.data[0] + r * s.linesize[0], m_sy);
            for (int r = 0; r < ch; ++r) {
                const uint8_t* q = s.data[1] + r * s.linesize[1];
                uint8_t* u = &m_p[1][r * m_sc]; uint8_t* vv = &m_p[2][r * m_sc];
                for (int x = 0; x < cw; ++x) { u[x] = q[2 * x]; vv[x] = q[2 * x + 1]; }
            }
        } else {
            for (int r = 0; r < m_h; ++r) {
                const uint16_t* q = reinterpret_cast<const uint16_t*>(s.data[0] + r * s.linesize[0]);
                uint16_t* y = reinterpret_cast<uint16_t*>(&m_p[0][r * m_sy]);
                for (int x = 0; x < m_w; ++x) y[x] = uint16_t(q[x] >> 6);
            }
            for (int r = 0; r < ch; ++r) {
                const uint16_t* q = reinterpret_cast<const uint16_t*>(s.data[1] + r * s.linesize[1]);
                uint16_t* u = reinterpret_cast<uint16_t*>(&m_p[1][r * m_sc]); uint16_t* vv = reinterpret_cast<uint16_t*>(&m_p[2][r * m_sc]);
                for (int x = 0; x < cw; ++x) { u[x] = uint16_t(q[2 * x] >> 6); vv[x] = uint16_t(q[2 * x + 1] >> 6); }
            }
        }
        for (int i = 0; i < 3; ++i) { v.data[i] = m_p[i].data(); v.stride[i] = ptrdiff_t(i ? m_sc : m_sy); }
    }
    // the engine's planar output (8 bits, or 10 in 16-bit LSB words) -> the caller's format and depth
    void FromView(const OutView& o, const pmeng_image& d) const
    {
        const int w = m_ow, h = m_oh, cw = (w + 1) / 2, ch = (h + 1) / 2;
        const bool in10 = o.bits > 8, out10 = m_bits > 8;
        auto sample = [&](int plane, int x, int y) -> uint32_t {
            const uint8_t* row = o.data[plane] + o.pitch[plane] * size_t(y);
            const uint32_t v = in10 ? reinterpret_cast<const uint16_t*>(row)[x] : row[x];
            if (in10 == out10) return v;
            return out10 ? v << 2 : std::min<uint32_t>(255, (v + 2) >> 2);
        };
        const int shift = Semi(m_fmt) && out10 ? 6 : 0;   // P010: MSB-aligned
        auto put = [&](uint8_t* row, int x, uint32_t v) { if (out10) reinterpret_cast<uint16_t*>(row)[x] = uint16_t(v << shift); else row[x] = uint8_t(v); };
        const size_t bps = out10 ? 2 : 1;
        if (in10 == out10 && shift == 0) {   // the same depth: rows as they are (luma; chroma too when planar)
            for (int y = 0; y < h; ++y) std::memcpy(d.data[0] + d.linesize[0] * y, o.data[0] + o.pitch[0] * size_t(y), size_t(w) * bps);
            if (!Semi(m_fmt)) {
                for (int i = 1; i < 3; ++i)
                    for (int y = 0; y < ch; ++y) std::memcpy(d.data[i] + d.linesize[i] * y, o.data[i] + o.pitch[i] * size_t(y), size_t(cw) * bps);
                return;
            }
        } else {
            for (int y = 0; y < h; ++y) { uint8_t* row = d.data[0] + d.linesize[0] * y; for (int x = 0; x < w; ++x) put(row, x, sample(0, x, y)); }
        }
        if (Semi(m_fmt)) {
            for (int y = 0; y < ch; ++y) {
                uint8_t* row = d.data[1] + d.linesize[1] * y;
                for (int x = 0; x < cw; ++x) { put(row, 2 * x, sample(1, x, y)); put(row, 2 * x + 1, sample(2, x, y)); }
            }
        } else {
            for (int i = 1; i < 3; ++i)
                for (int y = 0; y < ch; ++y) { uint8_t* row = d.data[i] + d.linesize[i] * y; for (int x = 0; x < cw; ++x) put(row, x, sample(i, x, y)); }
        }
    }

    std::shared_ptr<Engine> m_engine;
    uint64_t m_token = 0;
    CutGuard m_guard;
    InFormat m_colour;
    int m_w = 0, m_h = 0, m_ow = 0, m_oh = 0, m_bits = 8, m_k = 1;
    PlannedFilm m_film;   // what the late rule asks
    FilmSeen m_seen; Plan m_plan; pmeng_output m_out{}; bool m_madeHdr = false;   // m_plan: as it was planned; m_out: what the filter was told
    bool m_outHdr = false; pm::grain::ShownAs m_light = pm::grain::ShownAs::Films();
    uint64_t m_seq = 0, m_written = 0, m_generated = 0, m_cuts = 0;
    int64_t m_last = -1000000;
    size_t m_sy = 0, m_sc = 0;
    std::vector<uint8_t> m_p[3];
};

} // namespace

Backend* OpenNvl(const pmeng_stream& st, const Options& o, pmeng_output& out, bool explicitChoice, std::string& why)
{
    auto* b = new NvlPmeBackend();
    if (!b->Init(st, o, out, explicitChoice, why)) { delete b; return nullptr; }
    return b;
}

} // namespace pme
