// MlBackend (G15, Windows on Arm and any build with pmml): PushFlow (RIFE) through pmml behind pmeng, for frames in host
// memory. pmml runs the network on the best ONNX Runtime EP of this machine: on Snapdragon the QNN EP (the Hexagon NPU,
// "qnn", or the Adreno GPU, "qnn-gpu"), elsewhere what the runtime folder offers (routes/vapoursynth/src/ml_vs.cpp, the same rules).
// Auto: engines/ml/ml_choice.h, the same for every player: what the runtime offers on this PC, each way with what it cost here, and the one search picks the way and the
// multiplier. Nothing is measured at the open.
// The output keeps the input's format and size; real frames are copied unchanged. A hard cut shows the nearer real frame
// (logic/picture/cut.h SmallPictureCut: RIFE has no cut awareness of its own).
// Where pmml lives: option ml_runtime, else the MlRuntime setting, else PMML_RUNTIME, else %LOCALAPPDATA%\PushMPC\pmml
// (Setup: ort\core, eps\qnn, graphs\, models\).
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
#include "engine.h"
#include "file_pace.h"
#include "ml_backend.h"        // Planes16, SmallPictureCut
#include "ml_open.h"
#include "../../../logic/picture/out_yuv.h"   // LumaShareOf
#include "../../../engine/include/pushmpc/pm_data_root.h"   // pm::MlRuntimeDirA, pm::DataRoots
#include "backend.h"
#include "pmml/pmml.h"

namespace pme {
namespace {

using pmvs::ml::Planes16;

bool Is10(uint32_t f) { return f == PMENG_FMT_YUV420P10 || f == PMENG_FMT_P010; }
bool IsSemi(uint32_t f) { return f == PMENG_FMT_NV12 || f == PMENG_FMT_P010; }

bool FileThere(const std::string& p) { if (FILE* f = pm::stored::Open(p, "rb")) { std::fclose(f); return true; } return false; }
bool RuntimePresent(const std::string& d) { return !d.empty() && FileThere(d + "/graphs/synth-yuv.onnx"); }

// the ml_runtime option, else pm::MlRuntimeFolder's one order (a folder holding pmml's graphs; stored = the MlRuntime row)
std::string RuntimeDir(const Options& o, const std::string& stored)
{
    const std::string d = Opt(o, "ml_runtime");
    return d.empty() ? pm::MlRuntimeDirA(pm::GraphMarks(), stored) : d;
}

class MlBackend : public EngineBackend {
public:
    int Route() const override { return pm::kRouteMpvMlModule; }
    Watched Film() override { return m_pace.Film(); }
    explicit MlBackend(const Options& o) : m_pace(o) {}
    bool Init(const pmeng_stream& st, const Options& o, pmeng_output& out, std::string& why)
    {
        m_fmt = st.fmt;
        if (m_fmt != PMENG_FMT_YUV420P && m_fmt != PMENG_FMT_YUV420P10 && m_fmt != PMENG_FMT_NV12 && m_fmt != PMENG_FMT_P010) {
            why = "the ml engine takes YUV 4:2:0 8 / 10 bit (planar, NV12, P010)";
            return false;
        }
        m_w = int(st.width); m_h = int(st.height);
        if ((m_w & 1) || (m_h & 1)) { why = "the ml engine needs an even size"; return false; }
        m_bits = Is10(m_fmt) ? 10 : 8;
        const pmvs::PortableSettings s = pmvs::PortableSettingsWith([&](const char* n) { return Opt(o, n); }, pm::kRouteMpvMlModule);   // smoother: the options alone (the stored ones are the filter's)
        const std::string rt = RuntimeDir(o, s.runtime);
        if (!RuntimePresent(rt)) { why = "no pmml runtime (graphs\\synth-yuv.onnx) in '" + rt + "'"; return false; }

        const double srcFps = st.fps_num > 0 && st.fps_den > 0 ? double(st.fps_num) / st.fps_den : 23.976;
        const double displayHz = OptNumber(o, "display_fps");
        pmml::Options po;
        po.runtimeDir = rt;
        // PushFlow's models: option ml_models, else <runtime>\models, else the MlModels setting (Windows Setup points it at
        // the installed runtime's PushFlow models, runtime\runtime\experimental\pushflow\models, instead of a second copy)
        po.modelsDir = Opt(o, "ml_models");
        if (po.modelsDir.empty()) po.modelsDir = rt + "/models";
        if (Opt(o, "ml_models").empty() && !FileThere(po.modelsDir + "/pushflow-fast.onnx") && !s.models.empty()) po.modelsDir = s.models;
        po.graphsDir = rt + "/graphs";
        po.ncnnModelsDir = rt + "/ncnn-models";
        po.cacheDir = rt;
        po.width = m_w; po.height = m_h;
        const pm::LumaShare share = pm::LumaShareOf(int(st.matrix));
        po.colour = st.range == 2 ? pmml::Colour::full(m_bits, share.r, share.b) : pmml::Colour::limited(m_bits, share.r, share.b);   // AVColorRange 2 = full

        MlRun got = MlOpen(MlAsk(s, o, srcFps, displayHz, m_w, m_h, pm::kRouteMpvMlModule), po, m_pace);
        if (!got.on) { why = got.why; return false; }
        m_interp = std::move(got.on); m_flowOnce = got.flowOnce; m_k = got.k;
        m_cur.w = m_prev.w = m_out.w = m_w; m_cur.h = m_prev.h = m_out.h = m_h;
        for (int i = 0; i < 3; ++i) {
            const size_t n = i ? size_t(m_w / 2) * (m_h / 2) : size_t(m_w) * m_h;
            m_cur.p[i].resize(n); m_prev.p[i].resize(n); m_out.p[i].resize(n);
        }
        out.mem = PMENG_MEM_CPU;
        out.fmt = m_fmt;
        out.width = st.width; out.height = st.height;
        out.multiplier = uint32_t(m_k);
        out.range = st.range; out.matrix = st.matrix; out.primaries = st.primaries; out.transfer = st.transfer;
        out.keep_dynamic_hdr = 1;
        std::snprintf(out.engine, sizeof(out.engine), "ml");
        std::snprintf(out.description, sizeof(out.description), "%s through pmml: %s, tier %s, %s, x%d, %dx%d %d-bit; %s", pmml::isVfgTier(got.tier) ? pmvs::kVfgEmaName : "PushFlow",
                      m_interp->describe().c_str(), got.tier.c_str(), m_flowOnce ? "flow once" : "network per timestep", m_k, m_w, m_h, m_bits, got.why.c_str());
        Log(std::string("ml: ") + out.description);
        Log("ml: held-pair bypass: <= " + std::to_string(pmvs::kHeldPairMaxCodes) + " code on every sample (the nearer real frame, no generator)");
        // HUD Lock (hud_lock=auto|on|off, the setting HudLock; default Auto) on the 16-bit planes pmml takes and gives
        m_hudMode = pmvs::hudlock::FromTri(s.hudLock);
        m_hud.Configure(m_hudMode, unsigned(m_bits), st.range != 2, s.areas.boxes);   // AVCOL_RANGE_JPEG = full
        Log(pmvs::hudlock::Line(m_hudMode, s.areas));
        return true;
    }

    int Submit(const pmeng_image& src, int64_t ptsUs, uint32_t flags) override
    {
        if (!m_q.empty()) return PMENG_BUSY;
        if (src.mem != PMENG_MEM_CPU || src.fmt != m_fmt) { err = "ml engine: unexpected input memory / format"; return PMENG_ERROR; }
        const auto [k, moved] = m_pace.Pair(ptsUs * 10, (flags & PMENG_SUBMIT_DISCONTINUITY) != 0);   // the count of the pair ending here
        if (moved) Log("ml: " + m_pace.plan.why);
        std::swap(m_prev, m_cur);
        In(src, m_cur);
        const bool contiguous = !(flags & PMENG_SUBMIT_DISCONTINUITY) && m_seq > m_from;
        // HUD Lock learns from A -> B before any frame between them goes out (no A: start over)
        if (m_hud.On()) m_hud.Real(HudIn(m_cur), HudIn(contiguous ? m_prev : m_cur), m_w & ~1, m_h & ~1, !contiguous);
        m_pairCut = m_pairHeld = false;
        if (contiguous) {
            m_pairCut = pm::cut::SmallPictureCut(m_prev.p[0].data(), m_cur.p[0].data(), m_prev.w, m_prev.h, m_bits);
            if (m_pairCut) ++m_cuts;
            else if (Held()) { m_pairHeld = true; ++m_held; }   // a held drawing: the cut branch, never the generator (backend.h HeldPair)
            else if (k > 1) {
                pmml::Frame A, B;
                for (int i = 0; i < 3; ++i) {
                    A.plane[i] = m_prev.p[i].data(); B.plane[i] = m_cur.p[i].data();
                    A.stride[i] = B.stride[i] = i ? m_w / 2 : m_w;
                }
                const auto t0 = std::chrono::steady_clock::now();
                std::string e;
                if (!m_interp->setPair(A, B, m_flowOnce ? std::max(1, k - 1) : 1, &e)) { err = "pmml: " + e; return PMENG_ERROR; }
                m_pairMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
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
        if (dst.mem != PMENG_MEM_CPU || dst.fmt != m_fmt) { err = "ml engine: unexpected output memory / format"; return PMENG_ERROR; }
        if (oi.subframe == 0) { OutPlanes(m_cur, dst); ++m_written; return PMENG_OK; }
        const float t = float(oi.subframe) / float(oi.multiplier);
        if (m_pairCut || m_pairHeld) {   // the nearer real frame; HUD Lock composes into a copy (the real frames stay as they are)
            const Planes16& held = t < 0.5f ? m_prev : m_cur;
            if (m_hud.Composing()) { for (int i = 0; i < 3; ++i) m_out.p[i] = held.p[i]; m_hud.Compose(HudOut(m_out), HudIn(m_prev)); OutPlanes(m_out, dst); }
            else OutPlanes(held, dst);
            ++m_written; ++m_generated; return PMENG_OK;
        }
        pmml::OutFrame O;
        for (int i = 0; i < 3; ++i) { O.plane[i] = m_out.p[i].data(); O.stride[i] = i ? m_w / 2 : m_w; }
        const auto t0 = std::chrono::steady_clock::now();
        std::string e;
        if (!m_interp->render(t, O, &e)) { err = "pmml: " + e; return PMENG_ERROR; }
        m_renderMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        m_hud.Compose(HudOut(m_out), HudIn(m_prev));   // HUD Lock: the locked pixels from A (nothing when not composing)
        OutPlanes(m_out, dst);
        ++m_written; ++m_generated;
        return PMENG_OK;
    }
    int Skip() override { if (!m_q.empty()) m_q.pop_front(); return PMENG_OK; }
    uint32_t Pending() override { return uint32_t(m_q.size()); }
    int Flush() override { m_q.clear(); m_from = m_seq; m_pairCut = m_pairHeld = false; return PMENG_OK; }
    std::string Stats() override
    {
        char b[448];
        const auto s = m_interp->stats();
        const auto& h = m_hud.Stat();
        std::snprintf(b, sizeof(b), "ml: %llu sources, %llu outputs (%llu generated), %llu scene cuts; pair %.2f ms (network %.2f), each generated frame %.2f ms; %llu network runs; "
                      "HUD Lock %s state %u (locked %u max %u, moving %u; %llu composed)",
                      (unsigned long long)m_seq, (unsigned long long)m_written, (unsigned long long)m_generated, (unsigned long long)m_cuts, m_pairMs, s.netMs, m_renderMs,
                      (unsigned long long)s.networkRuns, pmvs::hudlock::ModeName(m_hudMode), h.state, h.locked, h.maxLocked, h.moving, (unsigned long long)h.composed);
        return std::string(b) + "; " + std::to_string(m_held) + " held pairs";
    }

private:
    bool Held() const
    {
        const uint16_t* const a[3] = { m_prev.p[0].data(), m_prev.p[1].data(), m_prev.p[2].data() };
        const uint16_t* const b[3] = { m_cur.p[0].data(), m_cur.p[1].data(), m_cur.p[2].data() };
        const size_t n[3] = { m_cur.p[0].size(), m_cur.p[1].size(), m_cur.p[2].size() };
        return pmvs::HeldPair(a, b, n);
    }
    pmvs::hudlock::Planes<uint16_t> HudIn(const Planes16& p) const { return pmvs::hudlock::Packed(p.p[0].data(), p.p[1].data(), p.p[2].data(), m_w, m_w / 2); }
    pmvs::hudlock::OutPlanes<uint16_t> HudOut(Planes16& p) const { return pmvs::hudlock::PackedOut(p.p[0].data(), p.p[1].data(), p.p[2].data(), m_w, m_w / 2); }
    // the caller's format -> 16-bit planes (codes 0 .. (1 << bits) - 1; P010's MSB alignment removed)
    void In(const pmeng_image& s, Planes16& p) const
    {
        const int cw = m_w / 2, ch = m_h / 2;
        for (int y = 0; y < m_h; ++y) {
            const uint8_t* row = s.data[0] + s.linesize[0] * y;
            uint16_t* d = &p.p[0][size_t(y) * m_w];
            if (m_bits == 8) for (int x = 0; x < m_w; ++x) d[x] = row[x];
            else if (IsSemi(m_fmt)) { const uint16_t* r = reinterpret_cast<const uint16_t*>(row); for (int x = 0; x < m_w; ++x) d[x] = uint16_t(r[x] >> 6); }
            else std::memcpy(d, row, size_t(m_w) * 2);
        }
        for (int y = 0; y < ch; ++y) {
            uint16_t* u = &p.p[1][size_t(y) * cw]; uint16_t* v = &p.p[2][size_t(y) * cw];
            if (IsSemi(m_fmt)) {
                const uint8_t* row = s.data[1] + s.linesize[1] * y;
                if (m_bits == 8) for (int x = 0; x < cw; ++x) { u[x] = row[2 * x]; v[x] = row[2 * x + 1]; }
                else { const uint16_t* r = reinterpret_cast<const uint16_t*>(row); for (int x = 0; x < cw; ++x) { u[x] = uint16_t(r[2 * x] >> 6); v[x] = uint16_t(r[2 * x + 1] >> 6); } }
            } else {
                const uint8_t* ru = s.data[1] + s.linesize[1] * y; const uint8_t* rv = s.data[2] + s.linesize[2] * y;
                if (m_bits == 8) for (int x = 0; x < cw; ++x) { u[x] = ru[x]; v[x] = rv[x]; }
                else { std::memcpy(u, ru, size_t(cw) * 2); std::memcpy(v, rv, size_t(cw) * 2); }
            }
        }
    }
    // 16-bit planes -> the caller's format
    void OutPlanes(const Planes16& p, const pmeng_image& d) const
    {
        const int cw = m_w / 2, ch = m_h / 2;
        for (int y = 0; y < m_h; ++y) {
            uint8_t* row = d.data[0] + d.linesize[0] * y;
            const uint16_t* s = &p.p[0][size_t(y) * m_w];
            if (m_bits == 8) for (int x = 0; x < m_w; ++x) row[x] = uint8_t(std::min<uint16_t>(s[x], 255));
            else if (IsSemi(m_fmt)) { uint16_t* r = reinterpret_cast<uint16_t*>(row); for (int x = 0; x < m_w; ++x) r[x] = uint16_t(s[x] << 6); }
            else std::memcpy(row, s, size_t(m_w) * 2);
        }
        for (int y = 0; y < ch; ++y) {
            const uint16_t* u = &p.p[1][size_t(y) * cw]; const uint16_t* v = &p.p[2][size_t(y) * cw];
            if (IsSemi(m_fmt)) {
                uint8_t* row = d.data[1] + d.linesize[1] * y;
                if (m_bits == 8) for (int x = 0; x < cw; ++x) { row[2 * x] = uint8_t(std::min<uint16_t>(u[x], 255)); row[2 * x + 1] = uint8_t(std::min<uint16_t>(v[x], 255)); }
                else { uint16_t* r = reinterpret_cast<uint16_t*>(row); for (int x = 0; x < cw; ++x) { r[2 * x] = uint16_t(u[x] << 6); r[2 * x + 1] = uint16_t(v[x] << 6); } }
            } else {
                uint8_t* ru = d.data[1] + d.linesize[1] * y; uint8_t* rv = d.data[2] + d.linesize[2] * y;
                if (m_bits == 8) for (int x = 0; x < cw; ++x) { ru[x] = uint8_t(std::min<uint16_t>(u[x], 255)); rv[x] = uint8_t(std::min<uint16_t>(v[x], 255)); }
                else { std::memcpy(ru, u, size_t(cw) * 2); std::memcpy(rv, v, size_t(cw) * 2); }
            }
        }
    }

    std::unique_ptr<pmml::Interpolator> m_interp;
    FilePace m_pace;
    uint32_t m_fmt = 0;
    int m_w = 0, m_h = 0, m_bits = 8, m_k = 2;
    bool m_flowOnce = false, m_pairCut = false, m_pairHeld = false;
    uint64_t m_seq = 0, m_from = 0, m_written = 0, m_generated = 0, m_cuts = 0, m_held = 0;   // m_seq: since the open (pmeng.h source); m_from: the first behind the last flush
    double m_pairMs = 0, m_renderMs = 0;
    Planes16 m_prev, m_cur, m_out;
    std::deque<pmeng_out_info> m_q;
    pmvs::hudlock::PlaneLock m_hud;
    int m_hudMode = 2;
};

} // namespace

Backend* OpenMl(const pmeng_stream& st, const Options& o, pmeng_output& out, std::string& why)
{
    auto* b = new MlBackend(o);
    if (!b->Init(st, o, out, why)) { delete b; return nullptr; }
    return b;
}

} // namespace pme
