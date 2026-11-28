// hud_harness: HUD Lock's fidelity runs for the CPU engines, the CLI and the output lines of pushcore_gpu_harness's
// HUD runs (pushmpc/tools/pushcore_gpu_harness.cpp), so tests/hud-lock-run-engine.sh drives any engine the same way and
// tests/hud-lock-score.py scores the dumps unchanged.
//   hud_harness --scene S --hudlock 0|1|2 --multiplier M --fine K --frames N --dump D --out DIR --engine cpu|ml|apple
//               [--size WxH (448x256)] [--threads T] [--bench]
//               ml: [--ml-runtime DIR] [--ml-models DIR] [--ml-graphs DIR] [--ml-backend ort:core:cpu:0] [--ml-tier fast]
//                   [--ml-repair 0|1 (1: the held-drawing repair path, as the VapourSynth route runs by default)]
// The scene (pushmpc/hud_scene.h) at continuous time: source frame i shows time i / K (K = --fine). Colour path: the
// scene's R'G'B' -> RgbToI420 (BT.709 limited 4:2:0, 8-bit) -> the engine -> Yuv420ToRgba. --multiplier 1 is the
// ground truth (no engine: the same colour path at K times the rate). The engine runs the route's own code: the CPU
// engine through PortableBackend (portable_backend.h), PushFlow through MlBackend (ml_backend.h), VideoToolbox through
// apple::Engine::Process.
// Files in DIR: mask.raw, dump.raw (every output of source frame >= D; the format of hud_scene.h). Lines:
//   HUDSCENE ...                 the scene (pushcore's wording)
//   ENGINE ran: <name> (...)     the engine that made the generated frames ("none (...)" when it did not run: a
//                                fallback or no interpolation is not a test of that engine)
//   HUD LOCK asked .. state N .. locked pixels last L max X, moving M; ...  (--hudlock 1 / 2)
//   TIMING ...                   the engine's own time and HUD Lock's (this runner's CPU; fidelity runs never decide speed)
//   DUMP n outputs of source >= D in dump.raw
//   PASS / FAIL                  the outputs' count and order
// --bench: no dump; the scene at --size run twice (HUD Lock off, then on) and HUD LOCK COST printed: the lock's time per
// real frame and per generated frame against the engine's own (Battery Light's numbers).
#include "hud_planes.h"   // first: it sets how the rule compiles
#if defined(__clang__)   // the scenes' numbers as on every other compiler (no contraction; gpu_hud_harness does the same)
#pragma float_control(push)
#pragma clang fp contract(off)
#endif
#include "pushmpc/hud_scene.h"
#if defined(__clang__)
#pragma float_control(pop)
#endif
#include "portable_backend.h"
#include "schedule.h"
#ifdef HUD_HARNESS_ML
#include "ml_backend.h"
#endif
#ifdef HUD_HARNESS_APPLE
#include "apple_engine.h"
#endif
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

using namespace pmvs;
namespace hud = pushmpc::hud;
namespace scn = pushmpc::hud::scene;

namespace {

struct Opts {
    std::string scene = "logo", out = ".", engine = "cpu";
    int hudlock = 0, multiplier = 2, fine = 1, frames = 84, threads = 0;
    int64_t dump = -1;
    uint32_t W = 448, H = 256;
    bool bench = false;
    std::string mlRuntime, mlModels, mlGraphs, mlBackend = "ort:core:cpu:0", mlTier = "fast";
    int mlRepair = 1;
};

struct Pic { std::vector<uint8_t> y, u, v; };   // 8-bit I420
struct OutFrame { uint32_t source = 0, sub = 0; bool generated = false; Pic pic; };
struct HudNumbers { unsigned state = 0, locked = 0, maxLocked = 0, moving = 0; uint64_t composed = 0; double updateMs = 0, composeMs = 0; };
struct Timing { double motionMs = 0, genMs = 0; uint64_t generated = 0; std::string what; };

double Now() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

class Engine {
public:
    virtual ~Engine() = default;
    virtual bool Open(const Opts& o, std::string& err) = 0;
    // source frame s (s = 0, 1, ...); finished outputs appended in presentation order
    virtual bool Push(int64_t s, const Pic& f, std::vector<OutFrame>& outs, std::string& err) = 0;
    virtual bool Finish(int64_t n, std::vector<OutFrame>& outs, std::string& err) { (void)n; (void)outs; (void)err; return true; }
    virtual std::string Ran() const = 0;   // "cpu (...)" when the engine made the generated frames, else "none (...)"
    virtual HudNumbers Hud() const = 0;
    virtual Timing Time() const = 0;
};

// ------------------------------------------------------------------------------------------------ Backend<int> routes
// an output handle pool for PortableBackend / MlBackend (Frame = int)
struct Pool {
    uint32_t W = 0, H = 0;
    int next = 1;
    std::map<int, Pic> pics;
    int Alloc(portable::YuvOut& o)
    {
        const int h = next++;
        Pic& p = pics[h];
        p.y.assign(size_t(W) * H, 0); p.u.assign(size_t(W / 2) * (H / 2), 128); p.v.assign(p.u.size(), 128);
        o.data[0] = p.y.data(); o.data[1] = p.u.data(); o.data[2] = p.v.data();
        o.stride[0] = ptrdiff_t(W); o.stride[1] = o.stride[2] = ptrdiff_t(W / 2);
        return h;
    }
};
template <class B> bool Drain(B& be, Pool& pool, const Grid& grid, std::vector<OutFrame>& outs, std::string& err)
{
    std::vector<Out<int>> got;
    if (!be.Poll(0, got, err)) return false;
    for (const auto& q : got) {
        const int64_t idx = grid.Index(q.pts);
        OutFrame f;
        f.generated = q.generated;
        // generated frame j of the pair (s - 1, s) sits at (s - 1) k + j; real frame s at s k (pushcore's labels: source s)
        if (q.generated) { f.source = uint32_t(idx / grid.k + 1); f.sub = uint32_t(idx % grid.k); }
        else { f.source = uint32_t(idx / grid.k); f.sub = 0; }
        auto it = pool.pics.find(q.frame);
        if (it == pool.pics.end()) { err = "an output handle went missing"; return false; }
        f.pic = std::move(it->second);
        pool.pics.erase(it);
        outs.push_back(std::move(f));
    }
    return true;
}

class CpuEngine : public Engine {
public:
    bool Open(const Opts& o, std::string& err) override
    {
        m_pool.W = o.W; m_pool.H = o.H;
        portable::Config c; c.width = int(o.W); c.height = int(o.H); c.bits = 8; c.threads = o.threads; c.quality = 1; c.hudLock = o.hudlock;
        if (!m_be.engine.Configure(c, err)) return false;
        m_grid.k = o.multiplier; m_grid.srcDur100ns = 1e7 / 30.0;
        m_be.grid = m_grid;
        m_be.dedup = false;   // the scenes never repeat a frame (startmove's still part is not a repeat: Dedup off as in pushcore's run)
        m_be.source = [this](int64_t, portable::YuvView& v) {
            v.width = int(m_pool.W); v.height = int(m_pool.H); v.bits = 8;
            v.data[0] = m_src->y.data(); v.data[1] = m_src->u.data(); v.data[2] = m_src->v.data();
            v.stride[0] = ptrdiff_t(m_pool.W); v.stride[1] = v.stride[2] = ptrdiff_t(m_pool.W / 2);
            return true;
        };
        m_be.alloc = [this](portable::YuvOut& out, int& f) { f = m_pool.Alloc(out); return true; };
        m_be.release = [this](int f) { m_pool.pics.erase(f); };
        return true;
    }
    bool Push(int64_t s, const Pic& f, std::vector<OutFrame>& outs, std::string& err) override
    {
        m_src = &f;
        if (!m_be.Submit(s, m_grid.Pts(s), s == 0, err)) return false;
        const auto h = m_be.engine.Hud();
        m_maxLocked = std::max(m_maxLocked, h.locked);
        return Drain(m_be, m_pool, m_grid, outs, err);
    }
    std::string Ran() const override
    {
        const auto& st = m_be.engine.Stat();
        if (st.generated == 0) return "none (the CPU engine made no generated frame)";
        return "cpu (PushFPS portable engine through PortableBackend, " + std::to_string(m_be.engine.Threads()) + " threads, x" + std::to_string(m_grid.k) + ")";
    }
    HudNumbers Hud() const override
    {
        const auto h = m_be.engine.Hud();
        return { h.state, h.locked, std::max(m_maxLocked, h.maxLocked), h.moving, h.composed, h.updateMs, h.composeMs };
    }
    Timing Time() const override
    {
        const auto& st = m_be.engine.Stat();
        return { st.meMs, st.genMs, st.generated, "motion (both ways) per pair, interpolation per generated frame (HUD compose included)" };
    }

private:
    portable::PortableBackend<int> m_be;
    Pool m_pool;
    Grid m_grid;
    const Pic* m_src = nullptr;
    unsigned m_maxLocked = 0;
};

#ifdef HUD_HARNESS_ML
class MlEngine : public Engine {
public:
    bool Open(const Opts& o, std::string& err) override
    {
        m_pool.W = o.W; m_pool.H = o.H;
        pmml::Options po;
        po.runtimeDir = o.mlRuntime; po.modelsDir = o.mlModels.empty() ? o.mlRuntime + "/models" : o.mlModels;
        po.graphsDir = o.mlGraphs.empty() ? o.mlRuntime + "/graphs" : o.mlGraphs; po.cacheDir = o.mlRuntime;
        po.width = int(o.W); po.height = int(o.H); po.tier = o.mlTier;
        po.colour = pmml::Colour::limited(8);
        if (!pmml::Backend::parse(o.mlBackend, &po.backend)) { err = "bad --ml-backend " + o.mlBackend; return false; }
        m_be.interp = pmml::Interpolator::create(po, &err);
        if (!m_be.interp) return false;
        m_desc = m_be.interp->describe();
        m_grid.k = o.multiplier; m_grid.srcDur100ns = 1e7 / 30.0;
        m_be.grid = m_grid; m_be.bits = 8; m_be.flowOnce = o.multiplier > 2; m_be.hudLock = o.hudlock;
        m_be.regionRepair = o.mlRepair != 0 && o.multiplier > 1;
        m_be.frames = o.frames;
        m_repair = m_be.regionRepair;
        m_be.source = [this](int64_t, portable::YuvView& v) {
            v.width = int(m_pool.W); v.height = int(m_pool.H); v.bits = 8;
            v.data[0] = m_src->y.data(); v.data[1] = m_src->u.data(); v.data[2] = m_src->v.data();
            v.stride[0] = ptrdiff_t(m_pool.W); v.stride[1] = v.stride[2] = ptrdiff_t(m_pool.W / 2);
            return true;
        };
        m_be.alloc = [this](portable::YuvOut& out, int& f) { f = m_pool.Alloc(out); return true; };
        m_be.release = [this](int f) { m_pool.pics.erase(f); };
        return true;
    }
    bool Push(int64_t s, const Pic& f, std::vector<OutFrame>& outs, std::string& err) override
    {
        m_src = &f;
        const double t0 = Now();
        if (!m_be.Submit(s, m_grid.Pts(s), s == 0, err)) return false;
        if (s > 0) { const double ms = Now() - t0; m_pairMs = m_pairs++ ? m_pairMs * 0.9 + ms * 0.1 : ms; }
        m_maxLocked = std::max(m_maxLocked, m_be.HudStat().locked);
        return Drain(m_be, m_pool, m_grid, outs, err);
    }
    bool Finish(int64_t n, std::vector<OutFrame>& outs, std::string& err) override
    {
        return m_be.End(n, err) && Drain(m_be, m_pool, m_grid, outs, err);
    }
    std::string Ran() const override
    {
        if (m_be.generated == 0) return "none (pmml made no generated frame)";
        return "ml (PushFlow through pmml: " + m_desc + ", MlBackend" + (m_repair ? " with the held-drawing repair path" : "") + ", x" + std::to_string(m_grid.k) + ")";
    }
    HudNumbers Hud() const override
    {
        const auto& h = m_be.HudStat();
        return { h.state, h.locked, std::max(m_maxLocked, h.maxLocked), h.moving, h.composed, h.updateMs, h.composeMs };
    }
    Timing Time() const override
    {
        const double perGen = m_grid.k > 1 ? m_pairMs / double(m_grid.k - 1) : 0;
        return { 0, perGen, m_be.generated, "PushFlow per generated frame (a pair's network and renders / (k - 1), HUD Lock included)" };
    }

private:
    ml::MlBackend<int> m_be;
    Pool m_pool;
    Grid m_grid;
    const Pic* m_src = nullptr;
    std::string m_desc;
    bool m_repair = false;
    unsigned m_maxLocked = 0;
    double m_pairMs = 0; uint64_t m_pairs = 0;
};
#endif

#ifdef HUD_HARNESS_APPLE
class AppleEngine : public Engine {
public:
    bool Open(const Opts& o, std::string& err) override
    {
        m_W = o.W; m_H = o.H; m_k = o.multiplier;
        const auto& caps = apple::Probe();
        m_probe = caps.detail;
        if (!caps.AnyInterpolation()) { err = "no VideoToolbox frame interpolation on this Mac: " + caps.detail; return false; }
        apple::Config c;
        c.width = int(o.W); c.height = int(o.H); c.bits = 8; c.k = o.multiplier; c.sr = "off"; c.srcFps = 30.0; c.hudLock = o.hudlock;
        std::string info;
        if (!m_e.Configure(c, err, info)) return false;
        m_info = info;
        m_k = m_e.K();
        return true;
    }
    bool Push(int64_t s, const Pic& f, std::vector<OutFrame>& outs, std::string& err) override
    {
        apple::PlanarView v; v.width = int(m_W); v.height = int(m_H); v.bits = 8;
        v.data[0] = f.y.data(); v.data[1] = f.u.data(); v.data[2] = f.v.data();
        v.stride[0] = ptrdiff_t(m_W); v.stride[1] = v.stride[2] = ptrdiff_t(m_W / 2);
        std::vector<Pic> gen(size_t(std::max(0, m_k - 1)));
        std::vector<apple::PlanarOut> go(gen.size());
        for (size_t i = 0; i < gen.size(); ++i) {
            gen[i].y.assign(size_t(m_W) * m_H, 0); gen[i].u.assign(size_t(m_W / 2) * (m_H / 2), 128); gen[i].v.assign(gen[i].u.size(), 128);
            go[i].data[0] = gen[i].y.data(); go[i].data[1] = gen[i].u.data(); go[i].data[2] = gen[i].v.data();
            go[i].stride[0] = ptrdiff_t(m_W); go[i].stride[1] = go[i].stride[2] = ptrdiff_t(m_W / 2);
        }
        Pic cur; cur.y.assign(size_t(m_W) * m_H, 0); cur.u.assign(size_t(m_W / 2) * (m_H / 2), 128); cur.v.assign(cur.u.size(), 128);
        apple::PlanarOut co; co.data[0] = cur.y.data(); co.data[1] = cur.u.data(); co.data[2] = cur.v.data();
        co.stride[0] = ptrdiff_t(m_W); co.stride[1] = co.stride[2] = ptrdiff_t(m_W / 2);
        apple::Colour col;   // BT.709 limited
        bool havePair = false;
        if (!m_e.Process(v, col, s * 333333, s > 0, go, co, havePair, err)) return false;
        const auto& st = m_e.Stat();
        m_maxLocked = std::max(m_maxLocked, st.hudLocked);
        if (havePair)
            for (size_t i = 0; i < gen.size(); ++i) { OutFrame g; g.source = uint32_t(s); g.sub = uint32_t(i + 1); g.generated = true; g.pic = std::move(gen[i]); outs.push_back(std::move(g)); }
        OutFrame r; r.source = uint32_t(s); r.sub = 0; r.generated = false; r.pic = std::move(cur); outs.push_back(std::move(r));
        return true;
    }
    std::string Ran() const override
    {
        const auto& st = m_e.Stat();
        // VideoToolbox interpolation ran only when it made phases (a slot that repeats a real frame is not interpolation)
        if (st.generated == 0 || st.fiErrors > 0) return "none (VideoToolbox interpolation did not run: " + std::to_string(st.generated) + " interpolated phases, " + std::to_string(st.fiErrors) + " errors; " + m_info + ")";
        return "apple (VideoToolbox: " + m_info + ")";
    }
    HudNumbers Hud() const override
    {
        const auto& s = m_e.Stat();
        return { s.hudState, s.hudLocked, std::max(m_maxLocked, s.hudMaxLocked), s.hudMoving, s.hudComposed, s.hudUpdateMs, s.hudComposeMs };
    }
    Timing Time() const override
    {
        const auto& s = m_e.Stat();
        return { 0, m_k > 1 ? s.pairMs / double(m_k - 1) : 0, s.generated, "VideoToolbox per generated frame (a pair / (k - 1), HUD Lock included)" };
    }

private:
    apple::Engine m_e;
    uint32_t m_W = 0, m_H = 0;
    int m_k = 2;
    std::string m_info, m_probe;
    unsigned m_maxLocked = 0;
};
#endif

std::unique_ptr<Engine> MakeEngine(const std::string& name)
{
    if (name == "cpu") return std::make_unique<CpuEngine>();
#ifdef HUD_HARNESS_ML
    if (name == "ml") return std::make_unique<MlEngine>();
#endif
#ifdef HUD_HARNESS_APPLE
    if (name == "apple") return std::make_unique<AppleEngine>();
#endif
    return nullptr;
}

Pic MakePic(const scn::HudScene& s, double t)
{
    std::vector<uint8_t> rgb;
    s.rgb(t, rgb);
    Pic p;
    scn::RgbToI420(rgb, s.W, s.H, p.y, p.u, p.v);
    return p;
}

bool Parse(int argc, char** argv, Opts& o, std::string& err)
{
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto val = [&]() -> std::string { if (i + 1 >= argc) { err = a + " needs a value"; return std::string(); } return argv[++i]; };
        if (a == "--scene") o.scene = val();
        else if (a == "--hudlock") o.hudlock = std::atoi(val().c_str());
        else if (a == "--multiplier") o.multiplier = std::max(1, std::atoi(val().c_str()));
        else if (a == "--fine") o.fine = std::clamp(std::atoi(val().c_str()), 1, 16);
        else if (a == "--frames") o.frames = std::max(1, std::atoi(val().c_str()));
        else if (a == "--dump") o.dump = std::atoll(val().c_str());
        else if (a == "--out") o.out = val();
        else if (a == "--engine") o.engine = val();
        else if (a == "--threads") o.threads = std::atoi(val().c_str());
        else if (a == "--size") { const std::string v = val(); unsigned w = 0, h = 0; if (std::sscanf(v.c_str(), "%ux%u", &w, &h) != 2 || w < 64 || h < 64) { err = "--size WxH"; return false; } o.W = w & ~1u; o.H = h & ~1u; }
        else if (a == "--bench") o.bench = true;
        else if (a == "--ml-runtime") o.mlRuntime = val();
        else if (a == "--ml-models") o.mlModels = val();
        else if (a == "--ml-graphs") o.mlGraphs = val();
        else if (a == "--ml-backend") o.mlBackend = val();
        else if (a == "--ml-tier") o.mlTier = val();
        else if (a == "--ml-repair") o.mlRepair = std::atoi(val().c_str());
        else { err = "unknown option " + a; return false; }
        if (!err.empty()) return false;
    }
    if (o.hudlock < 0 || o.hudlock > 2) { err = "--hudlock 0|1|2"; return false; }
    return true;
}

// one run: the scene through the engine (or the ground truth), dumped; returns the process exit code
int Run(const Opts& o, bool quiet, HudNumbers* hudOut = nullptr, Timing* timeOut = nullptr)
{
    scn::HudScene sc;
    if (!sc.set(o.scene)) { std::printf("unknown scene %s\n", o.scene.c_str()); return 2; }
    sc.W = o.W; sc.H = o.H;
    std::error_code ec;
    std::filesystem::create_directories(o.out, ec);
    const std::string dir = o.out + "/";
    if (!quiet) {
        const auto m = sc.mask();
        size_t n = 0; for (uint8_t b : m) n += b;
        scn::WriteMask(dir + "mask.raw", sc);
        std::printf("HUDSCENE %s %ux%u at %d fps (time step 1/%d frame), pan %.2f,%.2f px a frame from frame %.0f, overlay pixels %zu\n",
                    sc.name.c_str(), sc.W, sc.H, 30 * o.fine, o.fine, sc.vx, sc.vy, sc.t0, n);
    }
    scn::DumpWriter dump;
    if (o.dump >= 0 && !dump.Open(dir + "dump.raw", sc.W, sc.H)) { std::printf("cannot write %sdump.raw\n", dir.c_str()); return 2; }
    uint64_t dumped = 0, real = 0, generated = 0, orderErrors = 0;
    std::vector<uint8_t> rgba;
    int64_t lastIndex = -1;
    auto put = [&](const OutFrame& f, int k) {
        const int64_t index = f.generated ? int64_t(f.source - 1) * k + f.sub : int64_t(f.source) * k;
        if (index <= lastIndex) ++orderErrors;
        lastIndex = index;
        (f.generated ? generated : real)++;
        if (o.dump >= 0 && int64_t(f.source) >= o.dump) {
            scn::Yuv420ToRgba<uint8_t>(f.pic.y.data(), sc.W, f.pic.u.data(), f.pic.v.data(), sc.W / 2, sc.W, sc.H, 8, rgba);
            dump.Put(f.source, f.sub, f.generated, rgba);
            ++dumped;
        }
    };
    bool ok = true;
    std::string ran, err;
    std::unique_ptr<Engine> eng;
    if (o.multiplier <= 1) {   // the ground truth: the colour path only
        ran = "none (ground truth: no frame generation)";
        for (int i = 0; i < o.frames; ++i) {
            OutFrame f; f.source = uint32_t(i); f.pic = MakePic(sc, double(i) / double(o.fine));
            put(f, 1);
        }
    } else {
        eng = MakeEngine(o.engine);
        if (!eng) { std::printf("ENGINE ran: none (%s is not in this build)\nFAIL\n", o.engine.c_str()); return 3; }
        if (!eng->Open(o, err)) { std::printf("ENGINE ran: none (%s could not open: %s)\nFAIL\n", o.engine.c_str(), err.c_str()); return 3; }
        std::vector<OutFrame> outs;
        for (int i = 0; i < o.frames && ok; ++i) {
            const Pic f = MakePic(sc, double(i) / double(o.fine));
            outs.clear();
            if (!eng->Push(i, f, outs, err)) { std::printf("SUBMIT FAILED at source %d: %s\n", i, err.c_str()); ok = false; break; }
            for (const auto& q : outs) put(q, o.multiplier);
        }
        outs.clear();
        if (ok && !eng->Finish(o.frames, outs, err)) { std::printf("FINISH FAILED: %s\n", err.c_str()); ok = false; }
        for (const auto& q : outs) put(q, o.multiplier);
        ran = eng->Ran();
    }
    const uint64_t wantReal = uint64_t(o.frames), wantGen = o.multiplier > 1 ? uint64_t(o.frames - 1) * uint64_t(o.multiplier - 1) : 0;
    if (!quiet) {
        std::printf("ENGINE ran: %s\n", ran.c_str());
        if (eng && o.hudlock) {
            const auto h = eng->Hud();
            std::printf("HUD LOCK asked %d state %u (0 off, 1 composing, 4 Auto: counting, not composing); locked pixels last %u max %u, moving %u; "
                        "composed %llu of %llu generated frames; update %.3f ms per real frame, compose %.3f ms per composed frame\n",
                        o.hudlock, h.state, h.locked, h.maxLocked, h.moving, (unsigned long long)h.composed, (unsigned long long)generated, h.updateMs, h.composeMs);
        }
        if (eng) {
            const auto t = eng->Time();
            const auto h = eng->Hud();
            std::printf("TIMING %ux%u engine %s: %s: motion %.3f ms, generated frame %.3f ms (%llu); HUD Lock update %.3f ms per real frame, compose %.3f ms per composed frame\n",
                        sc.W, sc.H, o.engine.c_str(), t.what.c_str(), t.motionMs, t.genMs, (unsigned long long)t.generated, h.updateMs, h.composeMs);
        }
        if (o.dump >= 0) std::printf("DUMP %llu outputs of source >= %lld in dump.raw\n", (unsigned long long)dumped, (long long)o.dump);
        std::printf("RESULT outputs %llu: real %llu (want %llu), generated %llu (want %llu), order errors %llu\n", (unsigned long long)(real + generated),
                    (unsigned long long)real, (unsigned long long)wantReal, (unsigned long long)generated, (unsigned long long)wantGen, (unsigned long long)orderErrors);
    }
    if (hudOut && eng) *hudOut = eng->Hud();
    if (timeOut && eng) *timeOut = eng->Time();
    const bool pass = ok && real == wantReal && generated == wantGen && orderErrors == 0;
    if (!quiet) std::printf("%s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 1;
}

// Battery Light's numbers: the same frames with HUD Lock off and on (On: it composes once the logo locks)
int Bench(Opts o)
{
    o.dump = -1;
    if (o.multiplier < 2) o.multiplier = 2;
    if (o.frames < 80) o.frames = 80;   // the logo locks after about 49 frames: the compose has to run
    o.scene = "logo";
    HudNumbers h0, h1; Timing t0, t1;
    o.hudlock = 0;
    const double a = Now();
    const int r0 = Run(o, true, &h0, &t0);
    const double offMs = Now() - a;
    o.hudlock = 1;
    const double b = Now();
    const int r1 = Run(o, true, &h1, &t1);
    const double onMs = Now() - b;
    if (r0 || r1) { std::printf("HUD LOCK COST %ux%u engine %s: the run failed (%d, %d)\n", o.W, o.H, o.engine.c_str(), r0, r1); return 1; }
    const int k = o.multiplier;
    const double enginePerReal = t0.motionMs + double(k - 1) * t0.genMs;      // the engine's own work per real frame (lock off)
    const double lockPerReal = h1.updateMs + double(k - 1) * h1.composeMs;     // the lock's (composing: the worst case)
    std::printf("HUD LOCK COST %ux%u engine %s x%d: update %.3f ms per real frame, compose %.3f ms per generated frame (%llu composed); "
                "engine (lock off): motion %.3f ms per pair, generated frame %.3f ms; lock per real frame %.3f ms = %.1f %% of the engine's %.3f ms; "
                "whole run %.0f ms off, %.0f ms on (scene rendering included); locked pixels max %u\n",
                o.W, o.H, o.engine.c_str(), k, h1.updateMs, h1.composeMs, (unsigned long long)h1.composed, t0.motionMs, t0.genMs, lockPerReal,
                enginePerReal > 0 ? 100.0 * lockPerReal / enginePerReal : 0.0, enginePerReal, offMs, onMs, h1.maxLocked);
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    Opts o;
    std::string err;
    if (!Parse(argc, argv, o, err)) {
        std::printf("%s\nusage: hud_harness --scene S --hudlock 0|1|2 --multiplier M --fine K --frames N --dump D --out DIR --engine cpu|ml|apple "
                    "[--size WxH] [--threads T] [--bench] [--ml-runtime DIR --ml-models DIR --ml-graphs DIR --ml-backend B --ml-tier T --ml-repair 0|1]\n", err.c_str());
        return 2;
    }
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    return o.bench ? Bench(o) : Run(o, false);
}
