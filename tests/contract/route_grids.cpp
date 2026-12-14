// Modules "nvl" and "portable": the golden decision tables (change detectors, as module "plan" for the Windows Decide) of
// the two Auto rules outside the Windows filter, over one fixed documented grid each, so the rounds that fold them into
// the one plan show every changed decision. Decisions only (multiplier, quality, method, upscaler level / style / size,
// flags), never costs, budgets or "why" text. Pure: no GPU, no window, no registry.
// The committed references are digests: nvl by GPU / fps, portable by setting / fps / Hz.
//   nvl      pmvs::nvl::Decide (vsplugin/engines/nvidia-linux/nvl_auto.h), the Linux NVIDIA backend: GPU class x source
//            fps x display Hz x source height x VRR x preset x HDR case, plus a settings sub-grid. The cost input is the
//            card factor of the GPU row (CardFactor of its name), as the engine feeds it.
//   portable pm::DecidePortable (logic/auto/portable_k.h), the CPU / Vulkan engines' multiplier: source fps x display Hz
//            x source height x (motion ms, generated-frame ms) x VRR (1 on, 0 off, -1 unknown) x GPU engine, plus the
//            fixed and off settings.
//   pmml     pmml::choose() (pmml/src/autobench.cpp), the ML engines' pick from measured candidate costs: candidate set x cost
//            scale x source fps x wanted multiplier, at the callers' default share. Candidates: PushFlow fast / balanced / quality
//            per t and flow once, the int8 qnn-split rows, VFG-EMA vfg540 / vfg448 / vfg384 (equal rank); costs are fixed
//            synthetic medians (kPmml), scaled. Decisions only: ok, candidate key, multiplier.
// Grid axes shared by all: source fps 23.976 24 25 29.97 30 50 59.94 60; display Hz 0 (unknown) 60 119.88 120 144 165 240;
// source height 480 720 1080 1440 2160 (16:9 width).
#include "logic_test.h"
#include "../../vsplugin/engines/nvidia-linux/nvl_auto.h"
#include "../../vsplugin/src/backend.h"
#include "pmml/autobench.h"

namespace {
const double kFps[] = { 23.976, 24, 25, 29.97, 30, 50, 59.94, 60 };
const double kHz[] = { 0, 60, 119.88, 120, 144, 165, 240 };
const int kHeights[] = { 480, 720, 1080, 1440, 2160 };
int Width(int h) { return (h * 16 / 9 + 1) & ~1; }
std::string Num(double v) { char b[32]; std::snprintf(b, sizeof b, "%g", v); return b; }

namespace nvl = pmvs::nvl;
struct NvlGpu { const char* id; const char* name; int major, minor; bool vfg, nvof; };
// the engine's capability probe per class: VSR / RTX Video HDR where VsrCapable; VFG native from Ada, Ampere through the
// compat port (self-test passed); NVOFA on Turing and newer
const NvlGpu kNvlGpus[] = { { "rtx50", "RTX 5090", 12, 0, true, true }, { "rtx40", "RTX 4070", 8, 9, true, true },
    { "rtx30", "RTX 3060", 8, 6, true, true }, { "rtx20", "RTX 2080", 7, 5, false, true }, { "gtx16", "GTX 1660 Ti", 7, 5, false, true } };
nvl::Caps NvlCaps(const NvlGpu& g)
{
    nvl::Caps c; c.gpu = nvl::ClassOf(g.major, g.minor, g.name);
    c.vsr = c.hdr = nvl::VsrCapable(c.gpu); c.vfg = g.vfg; c.nvof = g.nvof; c.vfgWhy = g.vfg ? "" : "not on this GPU";
    return c;
}
std::string NvlLine(const std::string& id, const nvl::Plan& r)
{
    char b[200];
    std::snprintf(b, sizeof b, "%s,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d\n", id.c_str(), r.k, r.k >= 2 ? r.vfgQuality : -1, int(r.nvof), int(r.interpElsewhere),
                  int(r.vsr), r.vsrLevel, r.vsrStyle, r.vsrQuality, r.outW, r.outH, int(r.hdr), int(r.guardFlow), r.hudLock);
    return b;
}
struct NvlVar { const char* id; void (*apply)(nvl::Settings&); };
const NvlVar kNvlVars[] = { { "smoother1", [](nvl::Settings& s) { s.smoother = 1; } }, { "smoother4", [](nvl::Settings& s) { s.smoother = 4; } },
    { "sharperOff", [](nvl::Settings& s) { s.sharper = -1; } }, { "sharper2", [](nvl::Settings& s) { s.sharper = 2; } },
    { "fgLow", [](nvl::Settings& s) { s.fgQuality = 0; } }, { "fgHigh", [](nvl::Settings& s) { s.fgQuality = 2; } },
    { "fgVfg", [](nvl::Settings& s) { s.fgMethod = 0; } }, { "fgNvof", [](nvl::Settings& s) { s.fgMethod = 1; } },
    { "hdrOn", [](nvl::Settings& s) { s.sdrToHdr = 1; } }, { "hdrOff", [](nvl::Settings& s) { s.sdrToHdr = -1; } },
    { "styleStd", [](nvl::Settings& s) { s.vsrStyle = 0; } }, { "styleStream", [](nvl::Settings& s) { s.vsrStyle = 2; } },
    { "target1440", [](nvl::Settings& s) { s.targetH = 1440; } } };
}  // namespace

LOGIC_MODULE(nvl) {
    std::string t = "id,k,fgQuality,nvof,interpElsewhere,vsr,vsrLevel,vsrStyle,vsrQuality,outW,outH,rtxHdr,guardFlow,hudLock\n";
    auto row = [&](const NvlGpu& g, double fps, double hz, int h, bool vrr, int preset, int hdrCase, const NvlVar* v) {
        nvl::Settings s; s.preset = preset;
        if (v) v->apply(s);
        nvl::Source src; src.w = Width(h); src.h = h; src.fps = fps; src.hdr = hdrCase == 2; src.tenBit = src.hdr;
        nvl::Display d; d.refreshHz = hz; d.vrr = vrr; d.hdr = hdrCase == 1;
        const nvl::Caps caps = NvlCaps(g);
        nvl::Costs c; c.card = nvl::CardFactor(g.name, caps.gpu);
        const char* hc[] = { "sdr", "sdr>hdr", "hdr>sdr" };
        t += NvlLine(std::string(g.id) + "/" + Num(fps) + "/" + Num(hz) + "/" + std::to_string(h) + (vrr ? "/vrr1/" : "/vrr0/") + (preset ? "smo/" : "vis/") +
                     hc[hdrCase] + (v ? std::string("/") + v->id : ""), nvl::Decide(s, src, d, caps, c));
    };
    for (const auto& g : kNvlGpus) for (double fps : kFps) for (double hz : kHz) for (int h : kHeights) for (int vrr = 0; vrr < 2; ++vrr)
        for (int p : { 0, 2 }) for (int hc = 0; hc < 3; ++hc) row(g, fps, hz, h, vrr, p, hc, nullptr);
    for (const auto& v : kNvlVars) for (const auto& g : kNvlGpus) for (double fps : { 23.976, 59.94 }) for (double hz : { 60.0, 240.0 }) for (int h : { 1080, 2160 })
        row(g, fps, hz, h, false, 0, 0, &v);
    logic_test::Golden(lt_counts_, t, __FILE__, "nvl_grid", "PM_NVL_GRID_REF", __LINE__, 2);
}

LOGIC_MODULE(portable) {
    std::string t = "id,k\n";
    struct Cost { const char* id; double me, gen; };
    const Cost kCosts[] = { { "c2+1", 2, 1 }, { "c6+3", 6, 3 }, { "c15+8", 15, 8 } };   // motion ms + ms per generated frame
    const pm::policy::PortableLimits& lim = pm::policy::PortableLimitsOf(pm::policy::Default());   // the default preset's data
    auto row = [&](int smoother, double fps, double hz, int h, const Cost& c, int vrr, bool gpu) {
        const pm::PortablePlan r = pm::DecidePortable({ smoother, fps, hz, h, vrr, gpu, -1, false, c.me, c.gen });   // the routes' entry
        t += "s" + std::to_string(smoother) + "/" + Num(fps) + "/" + Num(hz) + "/" + std::to_string(h) + "/" + c.id + "/vrr" + std::to_string(vrr) +
             (gpu ? "/gpu," : "/cpu,") + std::to_string(r.k) + "\n";
    };
    for (double fps : kFps) for (double hz : kHz) for (int h : kHeights) for (const auto& c : kCosts) for (int vrr : { 1, 0, -1 }) for (int gpu = 0; gpu < 2; ++gpu)
        row(0, fps, hz, h, c, vrr, gpu);
    for (int sm : { 1, 4, 20 }) for (double fps : { 23.976, 59.94 }) for (int gpu = 0; gpu < 2; ++gpu) row(sm, fps, 240, 2160, kCosts[2], -1, gpu);
    logic_test::Golden(lt_counts_, t, __FILE__, "portable_grid", "PM_PORTABLE_GRID_REF", __LINE__, 3);
    // K5: the limits are the preset's data, read by the decider: the built-in with a lower share plans a lower multiplier
    std::string vis; for (auto& b : pm::policy::builtin::kFiles) if (std::string(b.id) == "visuals") vis = b.bytes;
    const size_t at = vis.find("\"value\": 0.6");
    pm::policy::Policy low; std::string err;
    CHECK(at != std::string::npos && pm::policy::parsePolicy(vis.replace(at, 12, "\"value\": 0.3"), pm::policy::Current().types, low, err));
    const pm::PortableFacts lf{ 0, 23.976, 240, 1080, 1, false, -1, false, 6, 3 };
    const pm::PortablePlan seeded = pm::DecidePortable(lf, lim), lowShare = pm::DecidePortable(lf, low.portable);
    CHECK(lowShare.k < seeded.k);
    // Enable = 0: the Off plan, and neither the display probe nor the calibration runs (nothing runs while PushMPC is off); on, each
    // runs once; Smoother Off: no calibration
    struct Probe { int calls = 0; int operator()(int) { ++calls; return 1; } } off, on;
    struct Costs { int calls = 0; pm::PortableCosts operator()() { ++calls; return { 2, 1 }; } } offC, onC, smOffC;
    const pm::PortablePlan p = pm::DecidePortable(pm::PortableFactsFor(false, 0, 23.976, 240, 2160, 1, true, 0, offC, off));
    pm::PortableFactsFor(true, 0, 23.976, 240, 2160, 1, true, 0, onC, on);
    pm::PortableFactsFor(true, PM_SMOOTHER_OFF, 23.976, 240, 2160, 1, true, 0, smOffC, Probe{});
    CHECK_EQ(offC.calls, 0); CHECK_EQ(onC.calls, 1); CHECK_EQ(smOffC.calls, 0);
    CHECK_EQ(off.calls, 0); CHECK_EQ(on.calls, 1); CHECK(p.mode == pm::PortablePlan::Off); CHECK_EQ(p.k, 1);
    CHECK_EQ(p.costMs, 0.0); CHECK_EQ(p.budgetMs, 0.0); CHECK_EQ(p.why, std::string("PushMPC is off (Enable = 0)"));
}

LOGIC_MODULE(pmml) {
    // ep, tier, flow once, pack / net / synth ms at scale 1 (list order matters: equal ranks keep the first unless cheaper)
    struct Row { const char* ep; const char* tier; bool once; double pack, net, synth; };
    const Row kPmml[] = { { "trt-rtx", "fast", false, 1, 4, 1 }, { "trt-rtx", "balanced", false, 1, 8, 1.5 }, { "trt-rtx", "quality", false, 1, 14, 2 },
        { "trt-rtx", "fast", true, 1, 4, 1 }, { "trt-rtx", "balanced", true, 1, 8, 1.5 }, { "trt-rtx", "quality", true, 1, 14, 2 },
        { "qnn-split", "balanced", false, 1, 5.6, 1.5 }, { "qnn-split", "quality", false, 1, 9.4, 2 },
        { "trt-rtx", "vfg540", false, 12, 3, 1 }, { "trt-rtx", "vfg448", false, 9, 2.5, 1 }, { "trt-rtx", "vfg384", false, 7, 2, 1 } };
    struct Set { const char* id; bool (*has)(const Row&); };
    const Set kSets[] = { { "all", [](const Row&) { return true; } }, { "novfg", [](const Row& r) { return !pmml::isVfgTier(r.tier); } },
        { "float", [](const Row& r) { return std::string(r.ep) != "qnn-split" && !pmml::isVfgTier(r.tier); } },
        { "low", [](const Row& r) { return std::string(r.ep) == "qnn-split" || std::string(r.tier) == "fast"; } },
        { "once", [](const Row& r) { return r.once; } } };   // per t failed: the 2x flow-once rule decides alone
    std::string t = "id,ok,key,k\n";
    for (const auto& set : kSets) for (double s : { 0.1, 0.2, 0.35, 0.5, 0.75, 1.0, 1.5, 2.0, 3.0 }) {
        std::vector<pmml::ProbeResult> rs;
        for (const auto& r : kPmml) {   // a row outside the set stays in as a failed probe (ok false), as the cache holds it
            pmml::ProbeResult p; p.candidate.backend.ep = r.ep; p.candidate.tier = r.tier; p.candidate.flowOnce = r.once;
            p.ok = set.has(r); p.packMs = r.pack * s; p.netMs = r.net * s; p.synthMs = r.synth * s;
            rs.push_back(p);
        }
        for (double fps : kFps) for (int k : { 1, 2, 3, 4, 5, 6, 8 }) {
            const pmml::Choice c = pmml::choose(rs, fps, k);
            t += std::string(set.id) + "/" + Num(s) + "/" + Num(fps) + "/" + std::to_string(k) + "," + std::to_string(int(c.ok)) + "," +
                 (c.ok ? c.candidate.key() : "-") + "," + std::to_string(c.multiplier) + "\n";
        }
    }
    logic_test::Golden(lt_counts_, t, __FILE__, "pmml_grid", "PM_PMML_GRID_REF", __LINE__, 2);
}
