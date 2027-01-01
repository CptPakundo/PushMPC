// SPDX-License-Identifier: GPL-3.0-or-later
// libpushmpc_engine_apple.dylib: the apple engine (engines/apple: VideoToolbox VTFrameProcessor frame
// interpolation / frame-rate conversion, Metal) behind pmeng, for software frames (Plex for Mac, Homebrew mpv without
// a Vulkan device). An engine module of its own (pmeng_module.cpp is in it, PME_SIDECAR), so the engine itself keeps loading
// on macOS 11 (Plex's minimum) while this part needs macOS 13.3 to load and VTFrameProcessor (macOS 15.4+) to run: the engine
// and VLC for Mac load it from their own folder (pmeng_load.h); Configure's self-test decides on this Mac (a Mac or VM
// that lists an effect but cannot run it fails here, and Auto moves on to the Vulkan engine, then the CPU engine).
#import <CoreVideo/CoreVideo.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <string>
#include <vector>
#include "../../../engines/portable/hud_planes.h"   // HUD Lock's setting (first path to the rule)
#include "apple_bounded.h"
#include "../../../base/clock.h"
#include "../../../logic/auto/step/failed.h"   // the engine that failed in the film
#include "engine.h"
#include "file_pace.h"   // GrainWish
#include "seen_backend.h"   // SeeingOf
#include "yuv_io.h"
#include "../../../platform/store/cost_file.h"
#include "../../../engines/portable/held_dedup.h"   // held frames: PushFPS's duplicate test on the quarter-size luma

namespace {

using namespace pmvs;
namespace yuv = pme::yuv;

std::string O(const pme::Options& o, const char* k, const std::string& def = std::string())
{
    auto it = o.find(k);
    return it == o.end() || it->second.empty() ? def : it->second;
}
struct AppleItem { pmeng_out_info info; size_t buf; };   // the outputs queued; buf: m_bufs index (0: the last real frame)

class AppleBackend : public pme::QueuedBackend<AppleItem> {
public:
    AppleBackend() : QueuedBackend("apple engine") {}
    int Route() const override { return pm::kRouteMpvApple; }
    std::optional<pm::grain::ShownAs> InFront() const override { return pm::grain::ShownAs::Films(); }
    pme::Watched Film() override { return m_film.Film(); }
    bool Takes(int most) override { return m_film.Takes(most); }
    bool Init(const pmeng_stream& st, const pme::Options& o, pmeng_output& out, std::string& why)
    {
        m_fmt = st.fmt;
        if (!yuv::Supported(m_fmt)) {
            why = "the apple engine takes YUV 4:2:0 8 / 10 bit (planar, NV12, P010)";
            return false;
        }
        const apple::Caps& caps = apple::Probe();
        if (!caps.AnyInterpolation()) { why = "no VideoToolbox interpolator on this Mac: " + caps.detail; return false; }
        m_w = int(st.width); m_h = int(st.height); m_bits = yuv::Ten(m_fmt) ? 10 : 8;
        const PortableSettings s = pme::SettingsOf(o, pm::kRouteMpvApple);
        const double srcFps = st.fps_num > 0 && st.fps_den > 0 ? double(st.fps_num) / st.fps_den : 23.976;
        const double displayHz = pm::ReadNumber(std::string_view(O(o, "display_fps")));
        m_film.Planned(s.preset, srcFps, displayHz, s.smoother == PM_SMOOTHER_AUTO);
        const apple::AppleK ak = apple::DecideAppleK(s.smoother, srcFps, displayHz);
        if (ak.k <= 1) { why = "x1: nothing for the apple engine to do"; return false; }
        apple::Config c;
        const pm::GrainMs front{ .ms = pm::ReadNumber(std::string_view(O(o, "grain_ms"))), .back = { .ms = pm::ReadNumber(std::string_view(O(o, "grain_back_ms"))) } };   // a host's own removal (pmeng.h own_pictures)
        c.width = m_w; c.height = m_h; c.bits = m_bits; c.k = ak.k; c.srcFps = srcFps; c.preset = s.preset; c.beside = [front, wish = pme::GrainWish(s, o, srcFps), film = pmvs::gpu::Size{ m_w, m_h }, seen = pm::ReadNumber(std::string_view(O(o, "seen_ms"))), s, srcFps, k = c.k](int w, int h) {
            return front.ms > 0 || seen > 0 ? front.Of(k) + seen * k : pmvs::gpu::AroundFilm(wish, film, pme::SeeingOf(s, pm::vision::FilmOf(s.vision, {}), w, h, srcFps)).Of(k); };
        c.sr = "off";   // pmeng outputs keep the source size (mpv scales)
        c.fi = O(o, "apple_fi", "auto");
        // the temporal noise filter: the real frames come back through Write (vf_pushmpc writes subframe 0 too)
        c.denoise = s.noiseFilter; c.denoiseStrength = s.noiseStrength;
        { const pm::FilmColour f = pme::ExpectedOf(st, m_bits); c.colour.matrix = f.matrix; c.colour.transfer = f.transfer; c.colour.primaries = f.primaries; }
        c.colour.fullRange = st.range == 2;   // AVCOL_RANGE_JPEG
        c.hudLock = pmvs::hudlock::FromTri(s.hudLock);   // HUD Lock: auto | on | off (default Auto)
        c.areas = s.areas;
        m_col = c.colour;
        m_eng.log = [](const std::string& m) { pme::Log("apple: " + m); };
        std::string info;
        if (!m_eng.Configure(c, why, info)) { why = "apple engine: " + why; return false; }
        pme::Log("apple: " + pmvs::hudlock::Line(c.hudLock, c.areas));
        m_k = std::max(1, m_eng.K());
        m_dedup = m_k > 1 && s.dedup != 0;   // held frames (Dedup=0 / dedup=no: off)
        m_bufs.clear(); Bufs(size_t(m_k));   // [0] the real frame, [1..k-1] the generated ones
        m_in.Resize(m_w, m_h, m_bits);
        out.mem = PMENG_MEM_CPU; out.fmt = m_fmt; out.width = st.width; out.height = st.height;
        out.multiplier = uint32_t(m_k);
        out.range = st.range; out.matrix = st.matrix; out.primaries = st.primaries; out.transfer = st.transfer;
        out.keep_dynamic_hdr = 1;
        std::snprintf(out.engine, sizeof(out.engine), "apple");
        std::snprintf(out.description, sizeof(out.description), "VideoToolbox on %s (%s), %dx%d %d-bit; %s; %s",
                      caps.chip.c_str(), caps.os.c_str(), m_w, m_h, m_bits, info.c_str(), ak.why.c_str());
        return true;
    }

    int Submit(const pmeng_image& src, int64_t pts, uint32_t flags) override
    {
        if (!m_q.empty()) return PMENG_BUSY;
        if (!Fits(src, "input")) return PMENG_ERROR;
        apple::PlanarView v; v.width = m_w; v.height = m_h; v.bits = m_bits;
        if (yuv::Semi(m_fmt)) { yuv::ToPlanar(src, m_fmt, m_in); yuv::PointAt(m_in, v); } else yuv::PointAt(src, v);
        const bool contiguous = !(flags & PMENG_SUBMIT_DISCONTINUITY) && m_seq > 0;
        if (!contiguous) { m_pending.clear(); m_still = false; m_haveDistinct = false; }
        const uint64_t s = m_seq;
        // held frames (as cpu_backend.cpp, eagerly): a repeat of the last distinct frame is not processed; the next
        // distinct frame's one pair makes the whole held span (VTFrameRateConversion takes any phase); a run longer than
        // the lookahead is a still (shown as it is, only its last interval moves)
        if (m_dedup) {
            held::QuarterLuma(v.data[0], v.stride[0], m_w, m_h, m_bits > 8 ? 2 : 1, m_bits > 8 ? m_bits - 8 : 0, m_curQ);
            if (contiguous && m_haveDistinct && held::QuarterDuplicate(m_lastQ, m_curQ, m_w, m_h)) {
                ++m_seq;
                ++m_dups;
                m_pending.push_back(s);
                if (!m_still && m_pending.size() > size_t(held::kLookahead)) m_still = true;
                if (m_still) { for (uint64_t p : m_pending) HoldPosition(p); m_pending.clear(); }
                return PMENG_OK;
            }
            std::swap(m_lastQ, m_curQ);
            m_haveDistinct = true;
        }
        const int g = m_still ? 1 : int(m_pending.size()) + 1;   // source intervals from the last distinct frame
        Bufs(size_t(g * m_k));
        std::vector<apple::PlanarOut> gen;
        for (int j = 1; j < g * m_k; ++j) gen.push_back(Out(size_t(j)));
        if (g > 1) m_eng.SetSpan(g);
        bool havePair = false;
        m_eng.Limit(m_film.Most(m_k));   // a late film: fewer different ones, the outputs keep their number
        if (!m_eng.Process(v, m_col, pts * 10, contiguous, gen, Out(0), havePair, err)) { err = "apple engine: " + err; return PMENG_ERROR; }
        if (havePair) {
            // position p's outputs (its in-betweens, then p itself) from buffer (p - 1 - d0) k + j: phase j / (g k) of the span
            const uint64_t d0 = s - uint64_t(g);
            for (uint64_t p = d0 + 1; p <= s; ++p) {
                for (int j = 1; j < m_k; ++j) m_q.push_back({ pme::OutOf(p, uint32_t(j), m_k, 1), size_t(p - 1 - d0) * size_t(m_k) + size_t(j) });
                if (p < s) m_q.push_back({ pme::OutOf(p, 0, m_k, 1), size_t(p - d0) * size_t(m_k) });
            }
            if (m_eng.LastPairWasCut()) ++m_cuts;
        }
        m_q.push_back({ pme::OutOf(s, 0, m_k, 0), 0 });
        m_pending.clear();
        m_still = false;
        ++m_seq;
        return PMENG_OK;
    }
    int Finish() override
    {
        for (uint64_t p : m_pending) HoldPosition(p);   // the end of the stream: what waited for a next drawing, as it is
        m_pending.clear();
        return PMENG_OK;
    }
    int Write(const pmeng_image& dst) override
    {
        AppleItem it;
        if (!Take(dst, it)) return PMENG_ERROR;
        yuv::FromPlanar(m_bufs[it.buf], m_fmt, dst);
        ++m_written;
        if (it.buf) ++m_generated;
        return PMENG_OK;
    }
    int Flush() override { m_q.clear(); m_eng.Forget(); m_pending.clear(); m_still = false; m_haveDistinct = false; return PMENG_OK; }
    std::string Stats() override
    {
        const auto& s = m_eng.Stat();
        char b[560];
        std::snprintf(b, sizeof(b), "apple: %llu sources (%llu repeats, Dedup %s), %llu outputs (%llu generated), %llu scene cuts; %llu VideoToolbox calls (%llu errors), %.2f ms a pair; "
                      "HUD Lock state %u (locked %u max %u, moving %u; %llu composed); %s",
                      (unsigned long long)m_seq, (unsigned long long)m_dups, m_dedup ? "on" : "off", (unsigned long long)m_written, (unsigned long long)m_generated, (unsigned long long)m_cuts,
                      (unsigned long long)s.vtCalls, (unsigned long long)s.vtErrors, s.pairMs, s.hudState, s.hudLocked, s.hudMaxLocked, s.hudMoving, (unsigned long long)s.hudComposed,
                      m_eng.Describe().c_str());
        return b;
    }

private:
    // a held position (a still): all its outputs show the last distinct picture (m_bufs[0], the last real frame written)
    void HoldPosition(uint64_t p)
    {
        for (int j = 1; j < m_k; ++j) m_q.push_back({ pme::OutOf(p, uint32_t(j), m_k, pme::kHeld), 0 });
        m_q.push_back({ pme::OutOf(p, 0, m_k, pme::kHeld), 0 });
    }
    // n output buffers ([0] the real frame, [1..n-1] generated): a held span needs up to (lookahead + 1) k
    void Bufs(size_t n)
    {
        for (size_t i = m_bufs.size(); i < n; ++i) m_bufs.emplace_back().Resize(m_w, m_h, m_bits);
    }
    apple::PlanarOut Out(size_t i)
    {
        apple::PlanarOut o;
        yuv::PointAt(m_bufs[i], o);
        return o;
    }

    apple::Engine m_eng;
    apple::Colour m_col;
    int m_w = 0, m_h = 0, m_bits = 8, m_k = 1;
    pme::PlannedFilm m_film;   // what the late rule asks
    uint64_t m_seq = 0, m_written = 0, m_generated = 0, m_cuts = 0;
    std::vector<yuv::Planes> m_bufs;
    yuv::Planes m_in;
    // held frames: Dedup on, a still, the repeats waiting for the next distinct frame, quarter-size luma (last distinct, new)
    bool m_dedup = false, m_still = false, m_haveDistinct = false;
    uint64_t m_dups = 0;
    std::deque<uint64_t> m_pending;
    std::vector<uint8_t> m_lastQ, m_curQ;
};

} // namespace

namespace pme {

Backend* OpenSidecar(const pmeng_stream& st, const Options& o, pmeng_output& out, std::string& why)
{
    auto* b = new AppleBackend();
    if (!b->Init(st, o, out, why)) { delete b; return nullptr; }
    return b;
}
Backend* OpenSidecarDevice(const pmeng_device&, const pmeng_stream&, const Options&, pmeng_output&, std::string& why)
{
    why = "the apple engine takes frames in host memory";
    return nullptr;
}
const char* SideEngine() { return "apple"; }
// whatever its open takes at that size: which methods run is settled there (Engine::Configure), so the rows are those a film of that size left behind
std::vector<TrialKey> TrialsOf(const pm::measure::TrialFilm& f, const RowsKnown& known)
{
    TrialKey k; k.name = "its own plan"; k.driver = pmvs::apple::Probe().os;
    k.rows = [w = f.w, h = f.h] { std::vector<pm::measure::CostKey> of; pm::cost_file::Load().each([&](const pm::measure::CostKey& at, const pm::measure::Known& v) { if (v && at.engine == SideEngine() && at.inW == w && at.inH == h) of.push_back(at); }); return of; };
    const std::vector<pm::measure::CostKey> of = k.rows();
    return !of.empty() && known(of, k.driver) ? std::vector<TrialKey>{} : std::vector<TrialKey>{ k };
}
bool ProbeSidecar(const Options&, std::string& why)
{
    const pmvs::apple::Caps& caps = pmvs::apple::Probe();
    why = caps.detail;
    return caps.AnyInterpolation();
}

} // namespace pme

// ---- CVPixelBuffers in and out (VLC's VideoToolbox pictures, zero copy): a plain C interface, so the VLC module needs
// no C++ type from here. Opaque handle; every call is guarded by the caller's own checks of the buffers.
namespace {
struct CvpxEngine {
    apple::BoundedEngine eng{ [this](const std::string& why) { failed.Note(kFilm, 0, kEngine, why); } };   // a call of it has not come back: it never works again, and the caller hears that (pme_apple_cvpx_process)
    apple::Colour col;
    int k = 1;
    std::string info;
    pme::PlannedFilm film; bool ours = false;            // whether the film keeps up, where the caller tells of it (pme_apple_cvpx_film)
    int64_t clock = 0, told = 0, last = 0, seq = 0;      // its clock when it last did and ours then, 100 ns; the last buffer's time; the buffers
    int64_t Now() const { return clock + pm::Mono100ns() - told; }
    // it failed: asked for nothing until the film's next break, and after the second time not again (failed.h). One engine is one film's
    pm::step::FailedEngines<int> failed; bool rests = false;
    bool Over() { std::string why; return failed.Out(kFilm, 0, kEngine, why); }
    static constexpr const char *kFilm = "the film", *kEngine = "the engine";
};
void SetC(char* d, size_t n, const std::string& s) { if (d && n) std::snprintf(d, n, "%s", s.c_str()); }
} // namespace

// w, h, bits (8 / 10) of the stream; smoother 0 Auto, 2..8 fixed; colour as FFmpeg / H.273 codes. *k: the multiplier.
// NULL with the reason when VideoToolbox cannot run this stream here (the caller then uses its copy path)
extern "C" PMENG_EXPORT void* pme_apple_cvpx_open(int w, int h, int bits, int smoother, double fps, double hz, int fullRange,
                                                  int matrix, int transfer, int primaries, int* k, char* why, size_t whyn)
{
    const apple::Caps& caps = apple::Probe();
    if (!caps.AnyInterpolation()) { SetC(why, whyn, "no VideoToolbox interpolator on this Mac: " + caps.detail); return nullptr; }
    const apple::AppleK ak = apple::DecideAppleK(smoother, fps > 0 ? fps : 23.976, hz);
    if (ak.k <= 1) { SetC(why, whyn, "x1: nothing to do"); return nullptr; }
    auto* c = new CvpxEngine();
    apple::Config cfg;
    cfg.width = w; cfg.height = h; cfg.bits = bits; cfg.k = ak.k; cfg.srcFps = fps > 0 ? fps : 23.976; cfg.sr = "off";
    const PortableSettings s = pmvs::LoadPortableSettings();
    cfg.hudLock = pmvs::hudlock::FromTri(s.hudLock);   // HUD Lock: the setting (default Auto)
    cfg.areas = s.areas;
    c->film.Planned(s.preset, cfg.srcFps, hz, c->ours = smoother == PM_SMOOTHER_AUTO);
    // no denoise here: the caller (VLC) shows its own picture for the real frames, so denoised generated frames would
    // alternate with noisy real ones
    cfg.denoise = false;
    const pm::FilmColour film = pm::Completed({ matrix, primaries, transfer }, pm::kVlcTakes, w, h);   // VLC's outputs alone ask here
    c->col.matrix = film.matrix; c->col.transfer = film.transfer; c->col.primaries = film.primaries; c->col.fullRange = fullRange != 0;
    cfg.colour = c->col;
    std::string err;
    if (!c->eng.Configure(cfg, err, c->info)) { SetC(why, whyn, err); delete c; return nullptr; }
    c->k = std::max(1, c->eng.K());
    c->info = "VideoToolbox on " + caps.chip + " (" + caps.os + "), CVPixelBuffers in and out: " + c->info;
    if (k) *k = c->k;
    return c;
}
// one source buffer; gen receives up to maxGen retained buffers (the caller releases them), *ngen how many, *havePair
// whether they lie between the previous source and this one. 0 = ok, none among them where the engine failed before and rests; else err says what failed, and for how long
extern "C" PMENG_EXPORT int pme_apple_cvpx_process(void* h, void* pb, int64_t pts100ns, int contiguous, void** gen, int maxGen,
                                                   int* ngen, int* havePair, char* err, size_t errn)
{
    auto* c = static_cast<CvpxEngine*>(h);
    *ngen = 0; *havePair = 0;
    std::vector<void*> g;
    void* cur = nullptr;
    bool pair = false;
    std::string e;
    if (c->rests && !contiguous) c->rests = c->Over();
    if (c->rests) return 0;
    const bool plays = c->film.kept.Plays(); pm::step::PlayingFilm& film = c->film.kept.film; const int64_t from = pm::Mono100ns();
    if (plays && !contiguous) film.Seek(double(c->Now()) / 1e7);
    const bool ok = c->eng.ProcessBuffer(pb, c->col, pts100ns, contiguous != 0, c->film.Most(c->k), g, cur, pair, e);   // a late film: fewer different ones, the buffers keep their number
    if (plays) film.Worked(double(pm::Mono100ns() - from) / 1e4);
    if (plays && ok && pair) {   // each made one is due at its place between the two buffers, on the caller's clock
        const int64_t now = c->Now(), step = pts100ns - c->last;
        for (size_t i = 0; i < g.size(); ++i) { const int64_t due = c->last + step * int64_t(i + 1) / c->k; film.Handed({ .due = due, .ready = now, .handoff = now }, due, c->seq); }
        (void)film.Look(double(now) / 1e7, c->ours ? c->k : 1);
    }
    c->last = pts100ns; ++c->seq;
    if (!ok) {
        c->rests = true; c->failed.Note(c->kFilm, 0, c->kEngine, e);   // with what a call that stands noted itself: twice
        SetC(err, errn, e + (c->Over() ? ": the second time, the film goes on without added pictures" : ": no added pictures until the next seek")); return -1;
    }
    if (cur) CVPixelBufferRelease(static_cast<CVPixelBufferRef>(cur));   // the real frame: the caller shows its own picture
    for (size_t i = 0; i < g.size(); ++i) {
        if (int(i) < maxGen) gen[(*ngen)++] = g[i];
        else CVPixelBufferRelease(static_cast<CVPixelBufferRef>(g[i]));
    }
    *havePair = pair ? 1 : 0;
    return 0;
}
// the film somebody watches, told before each buffer: its playing speed, the time now on the caller's clock (which the buffers' times are on, 100 ns), and where a
// line about a late film goes. A caller that never tells (a transcode) has a film that is never late
extern "C" PMENG_EXPORT void pme_apple_cvpx_film(void* h, double speed, int64_t now100ns, void (*say)(void*, const char*), void* user)
{
    auto* c = static_cast<CvpxEngine*>(h);
    c->clock = now100ns; c->told = pm::Mono100ns();
    const double now = double(now100ns) / 1e7;
    if (const pme::Watched w = c->film.Film(); !c->film.kept.Plays() && w.hz > 0) c->film.kept.Play("", w.preset, w.fps, w.hz, w.vrr, now, [say, user](const std::string& line) { if (say) say(user, line.c_str()); });
    c->film.kept.Speed(speed, now);
}
extern "C" PMENG_EXPORT void pme_apple_cvpx_forget(void* h) { static_cast<CvpxEngine*>(h)->eng.Forget(); }
extern "C" PMENG_EXPORT const char* pme_apple_cvpx_describe(void* h) { return static_cast<CvpxEngine*>(h)->info.c_str(); }
extern "C" PMENG_EXPORT void pme_apple_cvpx_close(void* h) { delete static_cast<CvpxEngine*>(h); }
