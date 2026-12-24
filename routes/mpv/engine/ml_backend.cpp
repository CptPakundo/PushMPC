// MlBackend: PushFlow (RIFE) on the GPU through pmml (ONNX Runtime with the card's EP: TensorRT-RTX, OpenVINO,
// MIGraphX, WebGPU; or ncnn on Vulkan) behind pmeng, for frames in host memory: the native hook in distro mpv and the
// libmpv players, and Plex. Its own module, libpushmpc_engine_ml.so (pmml and ncnn linked in, ONNX Runtime loaded at
// run time from the pmml runtime folder setup.sh installs), which libpushmpc_engine.so loads next to itself.
//
// Auto: engines/ml/ml_choice.h, the same for every player: what the runtime offers on this PC, each way with what it cost here, and the one search picks the way and the
// multiplier. Nothing is measured at the open. The output keeps the stream's format; real frames pass unchanged; a hard cut shows the nearer real frame (RIFE has no
// cut awareness).
#include "../../../engines/portable/hud_planes.h"   // HUD Lock (first path to the rule: it sets how it compiles)
#include "../../../logic/settings/settings_abi.h"   // PM_SMOOTHER_OFF
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <string>
#include <vector>
#include <sys/stat.h>
#include "engine.h"
#include "ml_open.h"
#include "file_pace.h"
#include "../../../logic/picture/cut.h"   // SmallPictureCut
#include "../../../logic/picture/out_yuv.h"   // LumaShareOf
#include "../../../engine/include/pushmpc/pm_data_root.h"   // pm::MlRuntimeDirA, pm::DataRoots
#include "backend.h"
#include "yuv_io.h"
#include "pmml/pmml.h"

extern char** environ;

namespace pme {
namespace {

using namespace pmvs;

bool Present(const std::string& dir)
{
    if (dir.empty()) return false;
    struct stat sb{};
    return stat((dir + "/graphs/synth-yuv.onnx").c_str(), &sb) == 0;
}

// where pmml lives: the ml_runtime option, else pm::MlRuntimeFolder's one order (a folder holding pmml's graphs)
std::string RuntimeDir(const Options& o)
{
    const std::string d = Opt(o, "ml_runtime");
    return d.empty() ? pm::MlRuntimeDirA(pm::GraphMarks(), LoadPortableSettings().runtime) : d;
}

class MlBackend : public EngineBackend {
public:
    int Route() const override { return pm::kRouteMpvMl; }
    Watched Film() override { return m_pace.Film(); }
    explicit MlBackend(const Options& o) : m_pace(o) {}
    bool Init(const pmeng_stream& st, const Options& o, pmeng_output& out, std::string& why)
    {
        if (!yuv::Supported(st.fmt)) { why = "the ml engine takes YUV 4:2:0 8 / 10 bit (planar, NV12, P010)"; return false; }
        if ((st.width & 1) || (st.height & 1)) { why = "the ml engine needs an even picture size"; return false; }
        m_fmt = st.fmt; m_w = int(st.width); m_h = int(st.height); m_bits = yuv::Ten(st.fmt) ? 10 : 8;
        const std::string rt = RuntimeDir(o);
        if (!Present(rt)) { why = "the pmml runtime is not installed (setup.sh installs it; graphs/synth-yuv.onnx in '" + rt + "')"; return false; }
        const PortableSettings ps = PortableSettingsWith([&](const char* n) { return Opt(o, n); });
        if (ps.smoother == PM_SMOOTHER_OFF) { why = "Frame generation is off"; return false; }
        const double fps = st.fps_num > 0 && st.fps_den > 0 ? double(st.fps_num) / st.fps_den : 23.976;
        const double displayHz = OptNumber(o, "display_fps");
        pmml::Options po;
        po.runtimeDir = rt; po.modelsDir = Opt(o, "ml_models", rt + "/models"); po.graphsDir = rt + "/graphs";
        po.ncnnModelsDir = rt + "/ncnn-models"; po.cacheDir = rt;
        po.width = m_w; po.height = m_h;
        const int matrix = st.matrix > 0 && st.matrix != 2 ? st.matrix : (m_w < 1024 && m_h < 600 ? 6 : m_bits > 8 && m_w >= 3200 ? 9 : 1);
        const pm::LumaShare share = pm::LumaShareOf(matrix);
        po.colour = st.range == 2 ? pmml::Colour::full(m_bits, share.r, share.b) : pmml::Colour::limited(m_bits, share.r, share.b);

        MlRun got = MlOpen(MlAsk(ps, o, fps, displayHz, m_w, m_h, pm::kRouteMpvMl), po, m_pace);
        if (!got.on) { why = got.why; return false; }
        m_interp = std::move(got.on); m_flowOnce = got.flowOnce; m_k = got.k;
        Log("ml: " + got.why);
        Log("ml: " + m_interp->describe() + (m_flowOnce ? "; flow once" : "; network per timestep"));
        Log("ml: held-pair bypass: <= " + std::to_string(pmvs::kHeldPairMaxCodes) + " code on every sample (the nearer real frame, no generator)");
        // HUD Lock (hud_lock=auto|on|off, the setting HudLock; default Auto) on the 16-bit planes pmml takes and gives
        m_hudMode = pmvs::hudlock::FromTri(ps.hudLock);
        m_hud.Configure(m_hudMode, unsigned(m_bits), st.range != 2, ps.areas.boxes);   // AVCOL_RANGE_JPEG = full
        Log(pmvs::hudlock::Line(m_hudMode, ps.areas));
        for (int i = 0; i < 2; ++i) m_pic[i].Resize(m_w, m_h, 16);
        m_out.Resize(m_w, m_h, 16);
        m_tmp.Resize(m_w, m_h, m_bits);

        out.mem = PMENG_MEM_CPU; out.fmt = m_fmt; out.width = st.width; out.height = st.height;
        out.multiplier = uint32_t(m_k);
        out.range = st.range; out.matrix = st.matrix; out.primaries = st.primaries; out.transfer = st.transfer;
        out.keep_dynamic_hdr = 1;
        std::snprintf(out.engine, sizeof(out.engine), "ml");
        std::snprintf(out.description, sizeof(out.description), "%s through pmml: %s, %s tier%s, x%d; %s", pmml::isVfgTier(got.tier) ? pmvs::kVfgEmaName : "PushFlow (RIFE)",
                      m_interp->describe().c_str(), got.tier.c_str(),
                      m_flowOnce ? ", flow once" : "", m_k, got.why.c_str());
        return true;
    }

    int Submit(const pmeng_image& src, int64_t ptsUs, uint32_t flags) override
    {
        if (!m_q.empty()) return PMENG_BUSY;
        if (src.mem != PMENG_MEM_CPU || src.fmt != m_fmt) { err = "ml: unexpected input memory / format"; return PMENG_ERROR; }
        const auto [k, moved] = m_pace.Pair(ptsUs * 10, (flags & PMENG_SUBMIT_DISCONTINUITY) != 0);   // the count of the pair ending here
        if (moved) Log("ml: " + m_pace.plan.why);
        const int cur = int(m_seq & 1), prev = cur ^ 1;
        // the frame as 16-bit samples (pmml's layout)
        yuv::ToPlanar(src, m_fmt, m_tmp);
        Widen(m_tmp, m_pic[cur]);
        const bool contiguous = !(flags & PMENG_SUBMIT_DISCONTINUITY) && m_seq > 0;
        // HUD Lock learns from A -> B before any frame between them goes out (no A, or a flush since: start over)
        if (m_hud.On()) {
            const bool reset = !contiguous || m_hudReset;
            m_hud.Real(HudIn(m_pic[cur]), HudIn(m_pic[reset ? cur : prev]), m_w, m_h, reset);
            m_hudReset = false;
        }
        m_cut = m_held = false;
        if (contiguous) {
            m_cut = pm::cut::SmallPictureCut(Words(m_pic[prev], 0), Words(m_pic[cur], 0), m_w, m_h, m_bits);
            if (m_cut) ++m_cuts;
            else if (Held(m_pic[prev], m_pic[cur])) { m_held = true; ++m_heldPairs; }   // a held drawing: the cut branch, never the generator (backend.h HeldPair)
            else if (k > 1) {
                pmml::Frame A, B;
                for (int i = 0; i < 3; ++i) {
                    A.plane[i] = Words(m_pic[prev], i); B.plane[i] = Words(m_pic[cur], i);
                    A.stride[i] = B.stride[i] = i ? m_w / 2 : m_w;
                }
                if (!m_interp->setPair(A, B, m_flowOnce ? std::max(1, k - 1) : 1, &err)) return PMENG_ERROR;
            }
            for (int j = 1; j < k; ++j) m_q.push_back(OutOf(m_seq, uint32_t(j), k, 1));
        }
        m_q.push_back(OutOf(m_seq, 0, k, 0));
        ++m_seq;
        return PMENG_OK;
    }
    int Peek(pmeng_out_info& info, uint32_t) override
    {
        if (m_q.empty()) return 0;
        info = m_q.front();
        return 1;
    }
    int Write(const pmeng_image& dst) override
    {
        if (m_q.empty()) { err = "write without an output"; return PMENG_ERROR; }
        const pmeng_out_info oi = m_q.front();
        m_q.pop_front();
        if (dst.mem != PMENG_MEM_CPU || dst.fmt != m_fmt) { err = "ml: unexpected output memory / format"; return PMENG_ERROR; }
        const int cur = int((m_seq - 1) & 1), prev = cur ^ 1;
        const float t = float(oi.subframe) / float(oi.multiplier);
        const yuv::Planes* pic = &m_pic[cur];
        if (oi.subframe > 0 && (m_cut || m_held)) pic = t < 0.5f ? &m_pic[prev] : &m_pic[cur];   // never morph a cut or a held drawing
        else if (oi.subframe > 0) {
            pmml::OutFrame O;
            for (int i = 0; i < 3; ++i) { O.plane[i] = Words(m_out, i); O.stride[i] = i ? m_w / 2 : m_w; }
            if (!m_interp->render(t, O, &err)) return PMENG_ERROR;
            pic = &m_out;
            ++m_generated;
        }
        // HUD Lock: the generated frame (a cut's held frame as a copy: the real frames stay as they are) from A
        if (oi.subframe > 0 && m_hud.Composing()) {
            if (pic != &m_out) { for (int i = 0; i < 3; ++i) m_out.p[i] = pic->p[i]; pic = &m_out; }
            m_hud.Compose(HudOut(m_out), HudIn(m_pic[prev]));
        }
        const uint8_t* planes[3] = { pic->p[0].data(), pic->p[1].data(), pic->p[2].data() };
        // 16-bit words holding `m_bits` samples
        yuv::FromPlanes(planes, pic->stride, m_bits, m_w, m_h, m_fmt, dst, 1);
        ++m_written;
        return PMENG_OK;
    }
    int Skip() override { if (!m_q.empty()) m_q.pop_front(); return PMENG_OK; }
    uint32_t Pending() override { return uint32_t(m_q.size()); }
    int Flush() override { m_q.clear(); m_cut = m_held = false; m_hudReset = true; return PMENG_OK; }
    std::string Stats() override
    {
        char b[384];
        const auto s = m_interp->stats();
        const auto& h = m_hud.Stat();
        std::snprintf(b, sizeof(b), "ml: %llu sources, %llu outputs (%llu generated), %llu cuts held; network %.1f ms, rebuild %.1f ms; HUD Lock %s state %u (locked %u max %u, moving %u; %llu composed)",
                      (unsigned long long)m_seq, (unsigned long long)m_written, (unsigned long long)m_generated, (unsigned long long)m_cuts, s.netMs, s.synthMs,
                      pmvs::hudlock::ModeName(m_hudMode), h.state, h.locked, h.maxLocked, h.moving, (unsigned long long)h.composed);
        return std::string(b) + "; " + std::to_string(m_heldPairs) + " held pairs";
    }

private:
    pmvs::hudlock::Planes<uint16_t> HudIn(const yuv::Planes& p) const { return pmvs::hudlock::Packed(Words(p, 0), Words(p, 1), Words(p, 2), m_w, m_w / 2); }
    pmvs::hudlock::OutPlanes<uint16_t> HudOut(yuv::Planes& p) const { return pmvs::hudlock::PackedOut(Words(p, 0), Words(p, 1), Words(p, 2), m_w, m_w / 2); }
    static uint16_t* Words(yuv::Planes& p, int i) { return reinterpret_cast<uint16_t*>(p.p[i].data()); }
    static const uint16_t* Words(const yuv::Planes& p, int i) { return reinterpret_cast<const uint16_t*>(p.p[i].data()); }
    void Widen(const yuv::Planes& s, yuv::Planes& d) const
    {
        for (int i = 0; i < 3; ++i) {
            const size_t n = d.p[i].size() / 2;
            uint16_t* o = Words(d, i);
            if (s.bits > 8) std::memcpy(o, s.p[i].data(), n * 2);
            else for (size_t x = 0; x < n; ++x) o[x] = s.p[i][x];
        }
    }
    // backend.h HeldPair on the 16-bit words (the planes are byte vectors: size / 2 samples, no row padding: yuv_io.h Resize)
    static bool Held(const yuv::Planes& a, const yuv::Planes& b)
    {
        const uint16_t* const pa[3] = { Words(a, 0), Words(a, 1), Words(a, 2) };
        const uint16_t* const pb[3] = { Words(b, 0), Words(b, 1), Words(b, 2) };
        const size_t n[3] = { b.p[0].size() / 2, b.p[1].size() / 2, b.p[2].size() / 2 };
        return pmvs::HeldPair(pa, pb, n);
    }

    std::unique_ptr<pmml::Interpolator> m_interp;
    FilePace m_pace;
    uint32_t m_fmt = 0;
    int m_w = 0, m_h = 0, m_bits = 8, m_k = 2;
    bool m_flowOnce = false, m_cut = false, m_held = false;
    uint64_t m_seq = 0, m_written = 0, m_generated = 0, m_cuts = 0, m_heldPairs = 0;
    yuv::Planes m_pic[2], m_out, m_tmp;
    std::deque<pmeng_out_info> m_q;
    pmvs::hudlock::PlaneLock m_hud;
    int m_hudMode = 2;
    bool m_hudReset = true;
};

} // namespace

Backend* OpenSidecar(const pmeng_stream& st, const Options& o, pmeng_output& out, std::string& why)
{
    auto* b = new MlBackend(o);
    if (!b->Init(st, o, out, why)) { delete b; return nullptr; }
    return b;
}

Backend* OpenSidecarDevice(const pmeng_device&, const pmeng_stream&, const Options&, pmeng_output&, std::string& why)
{
    why = "PushFlow takes frames in host memory";
    return nullptr;
}

const char* SideEngine() { return "ml"; }
bool ProbeSidecar(const Options& o, std::string& why)
{
    const std::string rt = RuntimeDir(o);
    if (!Present(rt)) { why = "the pmml runtime is not installed"; return false; }
    why = "pmml runtime in " + rt;
    return true;
}
// the way that would win if every one nobody measured cost as little as it could, until the plan stands on figures of this PC
std::vector<TrialKey> TrialsOf(const pm::measure::TrialFilm& f, const RowsKnown& known)
{
    const PortableSettings ps = LoadPortableSettings(); const std::string rt = RuntimeDir({}); std::string why;
    const pmvs::ml::Ask ask = MlAsk(ps, {}, double(f.fpsNum) / f.fpsDen, 0, f.w, f.h, pm::kRouteMpvMl);
    const std::vector<pmvs::ml::Way> ways = pmvs::ml::Ways(ask, pmvs::ml::Look(rt, f.w, f.h), pm::cost_file::Load(), why);
    const auto rows = [&](const pmvs::ml::Way& w) { const auto k = pmvs::ml::KeyOf(w.on, w.runs, f.w, f.h); return std::pair{ std::vector{ k.row(pm::measure::element::Flow), k.row(pm::measure::element::FgNext) }, k.driver }; };
    const int at = pmvs::ml::NextTrial(ask, ways, [&](const pmvs::ml::Way& w) { const auto r = rows(w); return known(r.first, r.second); });
    if (at < 0) return {};
    const pmvs::ml::Way& w = ways[size_t(at)]; const std::vector<pm::measure::CostKey> of = rows(w).first; const std::string driver = rows(w).second; constexpr int kOnce = 3;   // the fewest pictures the network runs once for
    return { { w.runs.key(), "ml_backend=" + w.runs.backend.key() + "\nml_tier=" + w.runs.tier + "\nml_flow_once=" + (w.runs.flowOnce ? "on" : "off") + "\nsmoother=" + std::to_string(w.runs.flowOnce ? kOnce : 2) + "\n", driver, [of] { return of; } } };
}

} // namespace pme
