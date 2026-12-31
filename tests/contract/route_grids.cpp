// Modules "nvl" and "portable": the golden decision tables (change detectors, as module "plan" for the Windows Decide) of
// the two Auto rules outside the Windows filter, over one fixed documented grid each, so the rounds that fold them into
// the one plan show every changed decision. Decisions only (multiplier, quality, method, upscaler level / style / size,
// flags), never costs, budgets or "why" text. Pure: no GPU, no window, no registry.
// The committed references are digests: nvl by GPU / fps, portable by setting / fps / Hz.
//   nvl      pmvs::nvl::Decide (engines/nvidia-linux/nvl_auto.h: the one plan with this engine's facts), the Linux NVIDIA backend: GPU class x source
//            fps x display Hz x source height x VRR x preset x HDR case, plus a settings sub-grid. The cost input is the
//            card factor of the GPU row (CardFactor of its name), as the engine feeds it.
//   portable pm::DecidePortable (logic/auto/portable_k.h), the CPU / Vulkan engines' multiplier: source fps x display Hz
//            x source height x (motion ms, generated-frame ms) x VRR (1 on, 0 off, -1 unknown) x GPU engine, plus the
//            fixed and off settings.
//   pmml     the same plan for an engine that runs in several ways (PortableFacts.from, candidates.h) under the types data's "fg.candidate" ranks row (rank, minK, share):
//            candidate set x cost scale x source fps x wanted multiplier. Candidates: PushFlow fast / balanced / quality
//            per t and flow once, the int8 qnn-split rows, VFG-EMA vfg540 / vfg448 / vfg384 (equal rank); costs are fixed
//            synthetic medians (kPmml), scaled. Decisions only: which, multiplier; what the engines ask it: ml_choice.cpp.
// Grid axes shared by all: source fps 23.976 24 25 29.97 30 50 59.94 60; display Hz 0 (unknown) 60 119.88 120 144 165 240;
// source height 480 720 1080 1440 2160 (16:9 width).
#include "logic_test.h"
#include "../../engines/apple/apple_convert.h"
#include "../../engines/nvidia-linux/nvl_settings.h"
#include "../../platform/store/own_root.h"
#include "../../routes/vapoursynth/src/backend.h"
#include "../../routes/vapoursynth/src/platform.h"   // ToPortable: the portable routes' view of the settings (K6)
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
    nvl::Caps c; c.family = nvl::ArchOf(g.major, g.minor, g.name).family;
    c.vsr = c.hdr = pm::Rtx(c.family); c.vfg = g.vfg; c.nvof = g.nvof; c.vfgWhy = g.vfg ? "" : "not on this GPU";
    return c;
}
std::string NvlLine(const std::string& id, const nvl::Plan& r)
{
    char b[200];
    std::snprintf(b, sizeof b, "%s,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d\n", id.c_str(), r.k, r.k >= 2 ? r.vfgQuality : -1, int(r.nvof), int(r.interpElsewhere),
                  int(r.vsr), r.vsrLevel, r.vsrStyle, r.vsrQuality, r.outW, r.outH, int(r.hdr), r.hudLock);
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
    std::string t = "id,k,fgQuality,nvof,interpElsewhere,vsr,vsrLevel,vsrStyle,vsrQuality,outW,outH,rtxHdr,hudLock\n";
    auto row = [&](const NvlGpu& g, double fps, double hz, int h, bool vrr, int preset, int hdrCase, const NvlVar* v) {
        nvl::Settings s; s.preset = preset ? "smoothness" : "visuals";
        if (v) v->apply(s);
        nvl::Source src; src.w = Width(h); src.h = h; src.fps = fps; src.hdr = hdrCase == 2; src.tenBit = src.hdr;
        nvl::Display d; d.refreshHz = hz; d.vrr = vrr; d.ReadHdr(hdrCase == 1 ? 1 : -1);
        const nvl::Caps caps = NvlCaps(g);
        nvl::Costs c = nvl::CardCosts(g.name, nvl::ArchOf(g.major, g.minor, g.name));
        const char* hc[] = { "sdr", "sdr>hdr", "hdr>sdr" };
        t += NvlLine(std::string(g.id) + "/" + Num(fps) + "/" + Num(hz) + "/" + std::to_string(h) + (vrr ? "/vrr1/" : "/vrr0/") + (preset ? "smo/" : "vis/") +
                     hc[hdrCase] + (v ? std::string("/") + v->id : ""), nvl::Decide(s, src, d, caps, c));
    };
    for (const auto& g : kNvlGpus) for (double fps : kFps) for (double hz : kHz) for (int h : kHeights) for (int vrr = 0; vrr < 2; ++vrr)
        for (int p : { 0, 2 }) for (int hc = 0; hc < 3; ++hc) row(g, fps, hz, h, vrr, p, hc, nullptr);
    for (const auto& v : kNvlVars) for (const auto& g : kNvlGpus) for (double fps : { 23.976, 59.94 }) for (double hz : { 60.0, 240.0 }) for (int h : { 1080, 2160 })
        row(g, fps, hz, h, false, 0, 0, &v);
    logic_test::Golden(lt_counts_, t, __FILE__, "nvl_grid", "PM_NVL_GRID_REF", __LINE__, 2);
    {   // F04-31: a pinned SDR to HDR On stands where the host cannot tell the output, and goes off where it was told SDR
        {   // a pinned multiplier: the plan's line says why it is lower
            nvl::Settings pin; pin.fgMethod = 1; pin.smoother = 16; nvl::Caps flow; flow.nvof = true; flow.family = pm::kGtx; nvl::Costs k; k.card = 1;
            const nvl::Plan cut = nvl::Decide(pin, {}, {}, flow, k); pin.smoother = 4; const nvl::Plan kept = nvl::Decide(pin, {}, {}, flow, k);
            CHECK_MSG(cut.k == 8 && cut.why.find("stopped at: 16x asked; 8x, the most ") != std::string::npos, "a pinned multiplier the method cannot make: the plan says asked and made: %s", cut.why.c_str());
            CHECK_MSG(kept.k == 4 && kept.why.find("stopped at: your setting") != std::string::npos, "a pin it makes: your setting: %s", kept.why.c_str());
        }
        {   // a plan that changes nothing leaves the engine closed: one answer for every host
            nvl::Plan p; CHECK(!p.Works()); p.k = 2; CHECK(p.Works()); p.k = 1; p.vsr = true; CHECK(p.Works()); p.vsr = false; p.hdr = true; CHECK(p.Works());
        }
        nvl::Settings on; on.sdrToHdr = 1; nvl::Display told, un; told.refreshHz = un.refreshHz = 60; told.ReadHdr(0); un.ReadHdr(-1); nvl::Costs c; c.card = 1;
        CHECK(nvl::Decide(on, {}, un, NvlCaps(kNvlGpus[0]), c).hdr && !nvl::Decide(on, {}, told, NvlCaps(kNvlGpus[0]), c).hdr);
        {   // what HDR takes, for who takes grain out in front of this engine: only where it runs, and as much as the plan puts for it
            nvl::Settings s = on; s.smoother = PM_SMOOTHER_OFF; s.sharper = -1; nvl::Settings off = s; off.sdrToHdr = -1; const nvl::Caps caps = NvlCaps(kNvlGpus[0]); const auto is = nvl::HdrMs(s, {}, un, caps, c);
            const double plan = nvl::Decide(s, {}, un, caps, c).predictedMs - nvl::Decide(off, {}, un, caps, c).predictedMs; CHECK_MSG(is && *is > 0 && std::abs(*is - plan) < 1e-6 && !nvl::HdrMs(s, {}, told, caps, c) && !nvl::HdrMs(off, {}, un, caps, c), "%.3f ms, the plan puts %.3f", is.value_or(0), plan);
        }
    }
    // the Linux GPU rows (schema/gpu.json archs through ArchOf): every rule of the engine's former classes, family, card factor of a card
    // the name table does not know, label, NVIDIA's frame generation; SM 7.5 by name (GTX 16 or RTX 20, a Quadro RTX 4000 is no RTX 40).
    // Every row that can run it is of a family whose VFG is NVIDIA's own (caps.h NativeVfg), so DirectML VFG's ceiling never reaches this
    // engine: a card of no known family has no VFG here
    struct ArchCase { int major, minor; const char* name; uint32_t family; double card; const char* label; pm::gpu::ArchVfg vfg = pm::gpu::kVfgNone; };
    const ArchCase kArchCases[] = { { 12, 0, "RTX 5090", pm::kRtx50, 2.0, "RTX 50 / Blackwell", pm::gpu::kVfgNative }, { 11, 0, "Thor", pm::kRtx40, 1.5, "data centre", pm::gpu::kVfgNative },
        { 10, 0, "B200", pm::kRtx40, 1.5, "data centre", pm::gpu::kVfgNative }, { 9, 0, "H100", pm::kRtx40, 1.5, "data centre", pm::gpu::kVfgNative }, { 8, 9, "RTX 4070", pm::kRtx40, 2.0, "RTX 40 / Ada", pm::gpu::kVfgNative },
        { 8, 6, "RTX 3060", pm::kRtx30, 3.5, "RTX 30 / Ampere", pm::gpu::kVfgPort }, { 8, 0, "A100", pm::kRtx40, 1.5, "data centre" }, { 8, 7, "Orin", pm::kRtx40, 1.5, "data centre" },
        { 7, 5, "GeForce GTX 1660 SUPER", pm::kGtx, 5.0, "GTX 16 / Turing without tensor cores" }, { 7, 5, "Quadro RTX 4000", pm::kRtx20, 5.0, "RTX 20 / Turing" },
        { 6, 1, "GeForce GTX 1080", pm::kFamUnknown, 5.0, "older NVIDIA" }, { 0, 0, "", pm::kFamUnknown, 5.0, "no NVIDIA GPU" } };
    for (const ArchCase& e : kArchCases) {
        const pm::gpu::Arch a = nvl::ArchOf(e.major, e.minor, e.name);
        logic_test::Report(lt_counts_, a.family == e.family && pm::CardFactor(L"", a.family, a.card) == e.card && std::string(a.label) == e.label
            && a.vfg == e.vfg && (!a.vfg || pm::NativeVfg(a.family)), "the Linux GPU row",
                           __FILE__, __LINE__, e.name);
    }
}

LOGIC_MODULE(portable) {
    std::string t = "id,k\n";
    struct Cost { const char* id; double me, gen; };
    const Cost kCosts[] = { { "c2+1", 2, 1 }, { "c6+3", 6, 3 }, { "c15+8", 15, 8 } };   // motion ms + ms per generated frame
    auto row = [&](int smoother, double fps, double hz, int h, const Cost& c, int vrr, bool gpu) {
        const pm::PortablePlan r = pm::DecidePortable({ { smoother, fps, hz, h, vrr, gpu, -1, false, c.me, c.gen }, pm::policy::Current().def, pm::kRouteVsPortable });   // the routes' entry, the default preset
        t += "s" + std::to_string(smoother) + "/" + Num(fps) + "/" + Num(hz) + "/" + std::to_string(h) + "/" + c.id + "/vrr" + std::to_string(vrr) +
             (gpu ? "/gpu," : "/cpu,") + std::to_string(r.k) + "\n";
    };
    for (double fps : kFps) for (double hz : kHz) for (int h : kHeights) for (const auto& c : kCosts) for (int vrr : { 1, 0, -1 }) for (int gpu = 0; gpu < 2; ++gpu)
        row(0, fps, hz, h, c, vrr, gpu);
    for (int sm : { 1, 4, 20 }) for (double fps : { 23.976, 59.94 }) for (int gpu = 0; gpu < 2; ++gpu) row(sm, fps, 240, 2160, kCosts[2], -1, gpu);
    logic_test::Golden(lt_counts_, t, __FILE__, "portable_grid", "PM_PORTABLE_GRID_REF", __LINE__, 3);
    // PortablePace: a file that switches between 24p and 30p at 120 Hz (24 x 5 = 30 x 4). Per row the last count of each part, the plans taken after the
    // open, and what the host makes room for: a pinned count, one cadence, or no room for the larger count keep the open's. next: the first pair at each
    // part's own distance: Auto keeps its on-screen rate there before the cadence is sustained (SourcePace::Held), and a file wholly off its tag has it from the start
    const struct { const char* id; int smoother; double tag; std::vector<double> fps; int most; std::vector<int> k; int moves, room; std::vector<int> next; } paces[] = {
        { "24p, 30p, 24p", 0, 24, { 24, 30, 24 }, 16, { 5, 4, 5 }, 1, 6, { 5, 4, 5 } }, { "30p, 24p, 30p", 0, 30, { 30, 24, 30 }, 16, { 4, 5, 4 }, 1, 5, { 4, 5, 4 } },
        { "no room for x5", 0, 30, { 30, 24, 30 }, 4, { 4, 4, 4 }, 0, 5, { 4, 4, 4 } }, { "pinned x5", 5, 24, { 24, 30, 24 }, 16, { 5, 5, 5 }, 0, 5, { 5, 5, 5 } },
        { "tagged 30p, all 24p", 0, 30, { 24, 24 }, 16, { 5, 5 }, 1, 5, { 5, 5 } },
        { "pure 24p", 0, 24, { 24, 24 }, 16, { 5, 5 }, 0, 6, { 5, 5 } }, { "pure 30p", 0, 30, { 30, 30 }, 16, { 4, 4 }, 0, 5, { 4, 4 } }, { "24p and 50p share no rate", 0, 24, { 24, 50 }, 16, { 5, 5 }, 0, 6, { 5, 5 } } };
    for (const pm::RouteId route : { pm::kRouteMpvVulkan, pm::kRouteMpvCpu, pm::kRouteMpvMl, pm::kRouteMpvMlModule, pm::kRouteVlcPortable, pm::kRouteKodiPortable }) for (const auto& w : paces) {   // every host's route
        pm::PortablePace pace; pm::PortableFacts f{ w.smoother, w.tag, 120, 1080, 1, true, 0, false, 2, 1 }; f.most = w.most;
        pace.Open({ f, pm::policy::Current().def, route });
        const int room = pace.Most(); std::vector<int> got, next; int moves = 0; double at = 0;
        for (const double fps : w.fps) { int k = 0; for (int i = 0; i < 110; ++i, at += 1000.0 / fps) { const auto c = pace.Pair(std::llround(at) * 10000, at == 0); k = c.k; moves += c.moved; if (i == 1) next.push_back(k); } got.push_back(k); }
        const bool ok = got == w.k && next == w.next && moves == w.moves && room == w.room;
        if (!ok) { std::printf("  portable pace, route %d, %s: room %d, %d plans, counts", int(route), w.id, room, moves); for (int k : got) std::printf(" %d", k); std::printf(", first"); for (int k : next) std::printf(" %d", k); std::printf("\n"); }
        CHECK(ok);
    }
    {   // film grain removal beside an engine takes its room from the added pictures where both are the same one's work: the processor's from its own engine, the card's from the card's
        const auto count = [](bool gpu, pm::GrainMs grain) { pm::PortableFacts f{ 0, 24, 240, 480, 1, gpu, 0, false, 10, 5 }; f.grain = grain; return pm::DecidePortable({ f, pm::policy::Current().def, pm::kRouteMpvCpu }).k; };   // 35.4 ms: x6
        const int cpu = count(false, {}), gpu = count(true, {}), one = count(false, { 15, 1, true }), none = count(false, { 25, 1, true }), card = count(true, { 15, 1, false });
        CHECK_MSG(cpu == 6 && gpu == 6 && one == 3 && none == 1 && card == 3 && count(true, { 15, 1, true }) == 6 && count(false, { 40, 1, true }) == 1, "x%d and x%d without it, x%d and x%d on the processor, x%d on the card", cpu, gpu, one, none, card);
    }
    // K5-K8, one row per route of the schema (the generated table: a new route is covered with no new line). Each takes Enable (nothing
    // of ours runs while PushMPC is off) and the Auto preset. A stored Off reaches a portable route through the one reader and its view
    // (pmvs::ToPortable): Off plans Off with neither display probe nor calibration; on, each runs once; Smoother Off: no calibration.
    // f05, where a route reads the user's preset: k6low (the visuals bytes at share 0.3) is a FILE in a data
    // folder of this test's own, its id stands in the store, and the one reader (platform/store StoredSettings: it binds the files) hands it
    // to the planner kPlans names for the route: that planner's frame budget is the file's share. A route in no row here is a fail, but for
    // an output (vlc_gl): it shows what others made, so it plans nothing and takes neither the preset nor a number of frames
    using PS = const pm::Settings&;
    constexpr double kFilm = 23.976;
    struct Plans { double (*budget)(PS, pm::RouteId); std::vector<std::string> routes; };
    const Plans kPlans[] = {
        { [](PS s, pm::RouteId r) { return pm::Decide<pm::NoText>(pm::ForRoute(s, r), pm::Source{}, pm::Display{}, pm::Costs{}).budgetMs; }, { "dshow", "pc_mpv", "pc_vs", "pc_bridge_fg", "pc_bridge_sr", "pc_kodi" } },
        { [](PS s, pm::RouteId) { return nvl::Decide(nvl::ToNvl(s), {}, {}, {}, {}).budgetMs; }, { "nvl", "mpv_nvl", "kodi_nvl" } },
        { [](PS s, pm::RouteId r) { return pm::DecidePortable({ { 0, kFilm, 240, 1080, 1, false, -1, false, 6, 3 }, pmvs::ToPortable(s).preset, r }).budgetMs; }, { "vs_portable", "mpv_vulkan", "mpv_cpu", "vlc_portable", "capture", "kodi_portable", "vs_ml", "mpv_ml", "mpv_ml_module" } },
        { [](PS s, pm::RouteId) { return pmvs::apple::FrameBudgetMs(kFilm, pmvs::ToPortable(s).preset); }, { "vs_apple", "mpv_apple" } } };
    {   // film grain removal on the same card takes its room from the added pictures, on every engine without the Windows core; a cost nobody knows (0) changes nothing
        pm::PortableFacts f{ 0, kFilm, 240, 1080, 1, true, 0, false, 3, 2 }; const auto count = [&](double ms) { f.grain.ms = ms; return pm::DecidePortable({ f, pm::policy::Current().def, pm::kRouteVsPortable }); };
        const pm::PortablePlan none = count(0), some = count(25), all = count(33); CHECK_MSG(none.k > some.k && some.k > 1 && all.k == 1 && some.costMs + 25 <= some.budgetMs, "x%d without it, x%d beside 25 ms, x%d beside 33", none.k, some.k, all.k);
        CHECK(pm::PortableFactsFor(true, 0, kFilm, 240, 1080, 1, true, 0, [] { pm::PortableCosts c{ 3, 2 }; c.grain.ms = 12; return c; }, [](int) { return 1; }).grain.ms == 12);
        nvl::Settings s; s.sharper = -1; nvl::Source src; nvl::Display d; d.refreshHz = 240; d.vrr = true; nvl::Caps caps; caps.nvof = true; const nvl::Plan without = nvl::Decide(s, src, d, caps, {}); s.grain.ms = 31; const nvl::Plan with = nvl::Decide(s, src, d, caps, {});
        CHECK_MSG(without.k > with.k && std::fabs(with.predictedMs) <= with.budgetMs, "NVIDIA's: x%d without it, x%d beside 31 ms, %.2f of %.2f", without.k, with.k, with.predictedMs, with.budgetMs);
    }
    const pm::PortableFacts on{ 0, 23.976, 240, 1080, 1, false, -1, false, 6, 3 };   // what each route's plan below sees when on
    const auto kOf = [&](int smoother, const std::string& preset) { pm::PortableFacts f = on; f.smoother = smoother; return pm::DecidePortable({ f, preset, pm::kRouteVsPortable }).k; }; const std::string def = pm::policy::Current().def; const int seeded = kOf(0, def);
    std::string k6; for (auto& b : pm::policy::builtin::kFiles) if (std::string(b.id) == "visuals") k6 = b.bytes;
    const auto mine = [](std::string b, const std::string& id) { return b.replace(b.find("\"id\": \"visuals\""), 15, "\"id\": \"" + id + "\"").replace(b.find("\"readOnly\": true"), 16, "\"readOnly\": false"); };
    std::string own = mine(k6, "own"); own.insert(own.rfind('}'), ", \"orders\": [{\"type\": \"fg.method\", \"order\": [\"push.flow\", \"nvidia.vfg\"]}]\n");   // F8-2: an own order naming no row of this host
    const std::string share = "{\"name\": \"share\", \"value\": "; k6.insert(k6.rfind('}'), ", \"numbers\": [" + share + "0.3}]\n");
    // the ML engines' candidates: the smaller of the preset's share and its rank row's; k6rank's own row (0.9 of its 0.95) counts past the shipped 0.8, and k6heir, based on it, takes that row
    const auto wide = [&](const char* id) { std::string b = mine(k6, id); return b.replace(b.find(share) + share.size(), 3, "0.95"); };
    std::string ranked = wide("k6rank"), heir = wide("k6heir"); ranked.insert(ranked.rfind('}'), ", \"ranks\": [{\"type\": \"fg.candidate\", \"share\": 0.9, \"classes\": [{\"class\": \"rest\", \"rank\": 1}]}]\n");
    const std::string stands = "\"basedOn\": \"visuals\""; heir.replace(heir.find(stands), stands.size(), "\"basedOn\": \"k6rank\"");
    std::optional<pm::test::OwnRoot> root(std::in_place, L"routes");
    const std::filesystem::path user = std::filesystem::path(root->data) / "policy" / "user"; std::filesystem::create_directories(user);
    for (const auto& [id, bytes] : { std::pair<std::string, std::string>{ "k6low", mine(k6, "k6low") }, { "own", own }, { "k6rank", ranked }, { "k6heir", heir } }) std::ofstream(user / (id + ".json"), std::ios::binary) << bytes;
    CHECK(pm::test::OwnRoot::Holds(L"routes") && pm::UpdateSettings([](pm::Settings& s) { s.preset = "k6low"; }) == pm::StoreSave::Ok);
    CHECK_EQ(pm::policy::Current().report, std::string("ok"));
    CHECK(kOf(0, "k6low") < seeded && kOf(0, "own") == seeded && kOf(4, "own") == kOf(4, def));   // k6low's own limits (K5-1); "own" plans the host's row as the shipped order
    for (const auto& [id, of] : { std::pair<const char*, double>{ "k6rank", 0.9 }, { "k6heir", 0.9 }, { "k6low", 0.3 }, { "", 0.8 } }) {   // a way that costs a little less, and a little more
        for (const double by : { 0.99, 1.01 }) { pm::PortableFacts f = on; f.displayHz = 2 * kFilm; f.showMs = 0; f.from = { { { { "tier", "fast" }, { "once", "false" }, { "ep", "x" } }, true, { 0, by * of * 1000 / kFilm } } }; CHECK_EQ(pm::DecidePortable({ f, id, pm::kRouteVsMl }).k, by < 1 ? 2 : 1); }
    }
    struct Probe { int calls = 0; int operator()(int) { ++calls; return 1; } };
    struct Costs { int calls = 0; pm::PortableCosts operator()() { ++calls; return { 6, 3 }; } };
    for (int r = 0; r < pm::kRouteCount; ++r) {
        const char* id = pm::kRoutes[r].id;
        const auto takes = [&](int row) { return (pm::settings::kTable[row].routes >> r & 1u) != 0; };
        logic_test::Report(lt_counts_, takes(pm::settings::kRow_enable), "takes Enable", __FILE__, __LINE__, id);
        const auto gate = [&](const wchar_t* row, const char* word) { return pm::stored::Enabled([&](pm::RouteId q) { return pm::stored::Read([&](const char* k) { return pm::stored::Value{
            std::string(k) == pm::settings::kTable[pm::settings::kRow_enable].key ? row : L"" }; }, pm::settings::kTable, pm::stored::kIni, q); }, [&](const char* n) { return std::string(n) == pm::settings::kTable[pm::settings::kRow_enable].option ? word : ""; }, pm::RouteId(r)); };
        logic_test::Report(lt_counts_, !gate(L"0", "") && gate(L"1", "") && !gate(L"1", "0"), "the one Enable gate", __FILE__, __LINE__, id);   // ruling K8-1 (F35)
        if (r == pm::kRouteVlcGl) { logic_test::Report(lt_counts_, !takes(pm::settings::kRow_preset) && !takes(pm::settings::kRow_smoother), "an output plans nothing", __FILE__, __LINE__, id); continue; }
        const Plans* by = nullptr; for (const Plans& x : kPlans) if (std::find(x.routes.begin(), x.routes.end(), id) != x.routes.end()) by = &x;
        const double budget = by ? by->budget(pm::store::StoredSettings(pm::RouteId(r)), pm::RouteId(r)) : 0;
        logic_test::Report(lt_counts_, takes(pm::settings::kRow_preset) && std::fabs(budget - 0.3 * 1000 / kFilm) < 1e-6, "plans under the user's preset file", __FILE__, __LINE__, std::string(id) + ": " + Num(budget) + " ms");
        if (by != &kPlans[2]) continue;   // the portable planner's routes
        const auto stored = [&](const wchar_t* enable) { return pmvs::ToPortable(pm::stored::Read([&](const char* k) { const std::string n = k; return pm::stored::Value{
            n == pm::settings::kTable[pm::settings::kRow_enable].key ? enable : L"" }; }, pm::settings::kTable, pm::stored::kIni, pm::RouteId(r))); };
        const auto plan = [r](const pmvs::PortableSettings& s, Costs& c, Probe& p) { return pm::DecidePortable({ pm::PortableFactsFor(s.enable, 0, 23.976, 240, 1080, 1, false, -1, c, p), s.preset, pm::RouteId(r) }); };
        Probe offP, onP; Costs offC, onC, smOffC;
        const pm::PortablePlan p = plan(stored(L"0"), offC, offP); plan(stored(L"1"), onC, onP);
        pm::PortableFactsFor(true, PM_SMOOTHER_OFF, 23.976, 240, 1080, 1, false, -1, smOffC, Probe{});
        logic_test::Report(lt_counts_, p.mode == pm::PortablePlan::Off && p.k == 1 && p.costMs == 0 && p.budgetMs == 0 && p.why == "PushMPC is off (Enable = 0)"
            && offC.calls + offP.calls + smOffC.calls == 0 && onC.calls == 1 && onP.calls == 1, "Off plans Off and runs nothing", __FILE__, __LINE__, id);
    }
    root.reset(); pm::policy::Install(pm::policy::Build({}));
}

// the NVIDIA engine on Linux: what a film of its plan writes is what its next plan counts with, each method: twice as slow here, twice the ms in the plan
LOGIC_MODULE(nvl_costs) {
    const std::string card = "NVIDIA GeForce RTX 4070"; const nvl::Costs first = nvl::CardCosts(card, nvl::ArchOf(8, 9, card));
    nvl::Caps vfg; vfg.family = pm::kRtx40; vfg.vsr = vfg.hdr = vfg.vfg = true; nvl::Caps flow = vfg; flow.vfg = false; flow.nvof = true;
    nvl::Source film; film.fps = 6; nvl::Display hdr;   // so slow a film that the dearer plan is the same one
    hdr.refreshHz = 120; hdr.ReadHdr(1); hdr.fullscreen = true;
    for (const nvl::Caps& caps : { vfg, flow }) {
        nvl::Settings s; s.sharper = 3; s.smoother = 2; const nvl::Plan p = nvl::Decide(s, film, hdr, caps, first); int rows = 0;
        CHECK(p.k == 2 && p.vsr && p.hdr && p.nvof == caps.nvof);
        for (const auto& r : nvl::RowsOf(card, "570", p, film.w, film.h, s.targetH)) {
            nvl::Costs c = first; c.who = { card, "570", nvl::kEngine }; pm::Costs prior(first.first); pm::measure::Figure f; f.at = 1; f.pictures = 240; f.driver = "570"; double was = 0;
            for (const auto& slot : pm::learned::Slots(prior)) if (slot.is(r.at)) was = slot.unit(prior, r.at) * (slot.name == L"Hdr4kMs" ? prior.hdr4k : 1.0);   // what the first estimate says of this row
            if (!r.at.outW) { ++rows; continue; }   // the optical flow: ms as they are (HereCosts)
            f.ms = 2 * was; c.here.put(r.at, f, pm::measure::kWatched); const double more = nvl::Decide(s, film, hdr, caps, c).predictedMs - p.predictedMs;
            CHECK_MSG(was > 0 && std::fabs(more / was - 1) < 0.01, "%s: %.2f ms more in the plan, %.2f in the film", (r.at.method + " " + r.at.level).c_str(), more, was); ++rows;
        }
        CHECK(rows == (caps.nvof ? 4 : 3));
    }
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
        std::vector<pm::Candidate> from;
        for (const auto& r : kPmml) from.push_back({ { { "tier", r.tier }, { "once", r.once ? "true" : "false" }, { "ep", r.ep } }, set.has(r),
                                                     r.once ? pm::RowCost{ (r.pack + r.net) * s, r.synth * s } : pm::RowCost{ r.pack * s, (r.net + r.synth) * s } });
        for (double fps : kFps) for (int k : { 1, 2, 3, 4, 5, 6, 8 }) {
            pm::PortableFacts f{ 0, fps, fps * std::max(2, k), 1080, 1, true, 0 }; f.from = from; const pm::PortablePlan c = pm::DecidePortable({ f, "", pm::kRouteVsMl });   // the default preset's ranks
            const Row* r = c.candidate >= 0 ? &kPmml[c.candidate] : nullptr;
            t += std::string(set.id) + "/" + Num(s) + "/" + Num(fps) + "/" + std::to_string(k) + "," + std::to_string(int(r != nullptr)) + "," + (r ? "ort:core:" + std::string(r->ep) + ":0|" + r->tier + "|" + (r->once ? "once" : "pert") : "-") + "," + std::to_string(c.k) + "\n";
        }
    }
    logic_test::Golden(lt_counts_, t, __FILE__, "pmml_grid", "PM_PMML_GRID_REF", __LINE__, 2);
}
