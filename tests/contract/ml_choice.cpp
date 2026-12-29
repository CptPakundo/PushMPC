// Module "ml_choice": contract of engines/ml/ml_choice.h, the one choice of network, runtime and count for every player that runs PushFlow through pmml: what this PC
// measured decides, the preset's ranks say which way is better, a way nobody measured counts by the search's one rule (pick.h Counts), VFG-EMA only after its gate.
// Devices, figures and the gate's word are made up: no runtime, no GPU, no disk.
#include "logic_test.h"
#include "engines/ml/ml_choice.h"
#include "logic/auto/policy_builtin.h"

namespace {
using namespace pmvs;
using pm::measure::StoredCosts;
constexpr double kFilm = 23.976;
pmml::DeviceInfo On(const char* key, const char* name, uint32_t vendor, const char* type = "GPU") { pmml::DeviceInfo d; pmml::Backend::parse(key, &d.backend); d.name = name; d.vendorId = vendor; d.type = type; d.driver = "610.1"; return d; }
const pmml::DeviceInfo kTrt = On("ort:core:trt-rtx:0", "NVIDIA GeForce RTX 5090", 0x10DE), kWeb = On("ort:core:webgpu:0", "NVIDIA GeForce RTX 5090", 0x10DE), kCpu = On("ort:core:cpu:0", "ONNX Runtime CPU", 0, "CPU"),
                       kNpu = On("ort:core:qnn:0", "Qualcomm Hexagon", 0x4D4F, "NPU"), kNpuGpu = On("ort:core:qnn-gpu:0", "Qualcomm Adreno", 0x4D4F);
struct Cost { const pmml::DeviceInfo* on; const char* tier; bool once; double pair, picture; };
// what films here measured, the way ml_times.h keeps it
StoredCosts Films(const std::vector<Cost>& of, int w = 1920, int h = 1080)
{
    StoredCosts s;
    for (const Cost& c : of) {
        pmml::Candidate x; x.backend = c.on->backend; x.tier = c.tier; x.flowOnce = c.once; const auto k = ml::KeyOf(*c.on, x, w, h);
        for (const auto& [e, ms] : { std::pair{ pm::measure::element::Flow, c.pair }, { pm::measure::element::FgNext, c.picture } }) { pm::measure::Figure f; f.at = 1; f.ms = ms; f.pictures = 240; f.driver = k.driver; s.put(k.row(e), f, pm::measure::kWatched); }
    }
    return s;
}
ml::Ask Asks(double fps = kFilm, double hz = 240, int smoother = 0, const std::string& preset = "", pm::RouteId route = pm::kRouteVsMl) { return { { pm::PortableFacts{ smoother, fps, hz, 1080, 1, true, 0 }, preset, route }, 1920, 1080 }; }
pmml::ProbeResult Gate(const pmml::DeviceInfo& on, const char* tier, bool ok, const char* variant = "default") { pmml::ProbeResult r; r.candidate.backend = on.backend; r.candidate.tier = tier; r.candidate.variant = variant; r.ok = ok; return r; }
struct Got { std::string way; int k; std::string why; };
Got Run(const ml::Ask& a, const ml::Here& here, const StoredCosts& s)
{
    Got g; const std::vector<ml::Way> ways = ml::Ways(a, here, s, g.why); const ml::Choice c = ml::Choose(a, ways);
    g.way = c.way < 0 ? "" : ways[size_t(c.way)].runs.key(); g.k = c.plan.k; if (g.why.empty()) g.why = c.plan.why;
    return g;
}
std::string Text(const Got& g) { return g.way + " x" + std::to_string(g.k); }
}  // namespace

LOGIC_MODULE(ml_choice) {
    const ml::Here both{ { kCpu, kTrt, kWeb } };
    // the times decide between the runtimes, whatever order the runtime lists them in, in every player's route
    const StoredCosts web = Films({ { &kTrt, "fast", false, 4, 9 }, { &kWeb, "fast", false, 2, 3 }, { &kTrt, "balanced", false, 40, 40 }, { &kWeb, "balanced", false, 40, 40 }, { &kTrt, "quality", false, 60, 60 }, { &kWeb, "quality", false, 60, 60 },
                                    { &kTrt, "fast", true, 40, 40 }, { &kWeb, "fast", true, 40, 40 }, { &kTrt, "balanced", true, 40, 40 }, { &kWeb, "balanced", true, 40, 40 }, { &kTrt, "quality", true, 60, 60 }, { &kWeb, "quality", true, 60, 60 } });
    for (const pm::RouteId r : { pm::kRouteVsMl, pm::kRouteMpvMl, pm::kRouteMpvMlModule, pm::kRouteCapture }) for (const ml::Here& here : { both, ml::Here{ { kWeb, kTrt, kCpu } } }) CHECK_EQ(Text(Run(Asks(kFilm, 240, 0, "", r), here, web)), std::string("ort:core:webgpu:0|fast|pert x10"));
    // quality first where it fits at the most pictures; once for a pair only from three on; the user's own count, backend, tier and way
    const StoredCosts tiers = Films({ { &kTrt, "quality", false, 1, 11 }, { &kTrt, "quality", true, 11, 1 }, { &kTrt, "balanced", false, 1, 5 }, { &kTrt, "balanced", true, 5, 1 }, { &kTrt, "fast", false, 1, 3 }, { &kTrt, "fast", true, 3, 1 } });
    const ml::Here one{ { kTrt } };
    CHECK_EQ(Text(Run(Asks(kFilm, 120), one, tiers)), std::string("ort:core:trt-rtx:0|quality|once x5")); CHECK_EQ(Text(Run(Asks(kFilm, 48), one, tiers)), std::string("ort:core:trt-rtx:0|quality|pert x2"));
    CHECK_EQ(Text(Run(Asks(60, 240), one, Films({ { &kTrt, "quality", false, 1, 11 }, { &kTrt, "fast", false, 1, 3 }, { &kTrt, "quality", true, 90, 1 }, { &kTrt, "balanced", false, 90, 1 }, { &kTrt, "balanced", true, 90, 1 }, { &kTrt, "fast", true, 90, 1 } }))), std::string("ort:core:trt-rtx:0|fast|pert x4"));
    { ml::Ask a = Asks(kFilm, 120, 2); a.tier = "fast"; a.flowOnce = 0; CHECK_EQ(Text(Run(a, one, tiers)), std::string("ort:core:trt-rtx:0|fast|pert x2")); }
    { ml::Ask a = Asks(kFilm, 120, 2); a.backend = "webgpu"; CHECK(Run(a, both, tiers).way.starts_with("ort:core:webgpu:0|")); a.backend = "nonsense:"; CHECK(Run(a, both, tiers).way.empty()); }
    // the user's preset: its own ranks
    {
        std::string b; for (const auto& f : pm::policy::builtin::kFiles) if (std::string_view(f.id) == "visuals") b = f.bytes;
        b.replace(b.find("\"id\": \"visuals\""), 15, "\"id\": \"mine\""); b.replace(b.find("\"readOnly\": true"), 16, "\"readOnly\": false");
        b.insert(b.rfind('}'), ", \"ranks\": [{\"type\": \"fg.candidate\", \"share\": 0.8, \"classes\": [{\"class\": \"fast\", \"when\": {\"tier\": \"fast\", \"once\": false}, \"rank\": 9}, {\"class\": \"rest\", \"rank\": 1}]}]\n");
        pm::policy::Install(pm::policy::Build({ { "mine", b } }));
        CHECK(pm::policy::Current().report == "ok"); CHECK_EQ(Text(Run(Asks(kFilm, 48, 0, "mine"), one, tiers)), std::string("ort:core:trt-rtx:0|fast|pert x2"));
        pm::policy::Install(pm::policy::Build({}));
    }
    // nothing measured: PushFlow's first estimate on this card, in doubt above x2, and the line says so; a processor, an NPU or a card nobody named makes none on Auto
    {
        const Got card = Run(Asks(), { { On("ort:core:trt-rtx:0", "NVIDIA GeForce RTX 3060", 0x10DE) } }, StoredCosts()), known = Run(Asks(), one, tiers); CHECK(card.k >= 2 && card.why.find("a first estimate") != std::string::npos && known.why.find("a first estimate") == std::string::npos);
        for (const auto& d : { kCpu, kNpu, On("ort:migraphx:migraphx:0", "MIGraphX (ROCm)", 0) }) { const Got g = Run(Asks(), { { d } }, StoredCosts()); CHECK_MSG(g.way.empty() && g.k == 1 && g.why.find("not measured on this PC yet") != std::string::npos, "%s: %s", d.name.c_str(), g.why.c_str()); }
        CHECK_EQ(Run(Asks(kFilm, 240, 2), { { kNpu } }, StoredCosts()).k, 2);   // the user's own count runs
        // once measured, the NPU runs; its int8 network only where the float one does not fit
        CHECK(Run(Asks(), { { kNpu } }, Films({ { &kNpu, "fast", false, 1, 6 } })).way == "ort:core:qnn:0|fast|pert");
    }
    // VFG-EMA: above PushFlow where its gate passed and its cost here is known, the cheapest of its sizes; never without the gate, its weights, or where it is switched off
    {
        const StoredCosts s = Films({ { &kWeb, "quality", false, 1, 11 }, { &kWeb, "vfg540", false, 20, 5 }, { &kWeb, "vfg448", false, 12, 3 }, { &kWeb, "vfg384", false, 8, 2 } });
        const ml::Here passed{ { kWeb }, true, { Gate(kWeb, "vfg540", true), Gate(kWeb, "vfg448", true), Gate(kWeb, "vfg384", true) } }; const ml::Ask at2 = Asks(kFilm, 48);
        CHECK_EQ(Text(Run(at2, passed, s)), std::string("ort:core:webgpu:0|vfg384|pert x2"));
        ml::Here x = passed; x.gate[2].ok = false; CHECK_EQ(Text(Run(at2, x, s)), std::string("ort:core:webgpu:0|vfg448|pert x2"));
        x.gate[1].candidate.variant.clear(); CHECK_EQ(Text(Run(at2, x, s)), std::string("ort:core:webgpu:0|vfg540|pert x2")); x = passed; x.weights = false; CHECK_EQ(Text(Run(at2, x, s)), std::string("ort:core:webgpu:0|quality|pert x2"));
        for (const char* m : { "PushFlow", "" }) { ml::Ask a = at2; a.method = m; a.vfgOff = !*m; CHECK_EQ(Text(Run(a, passed, s)), std::string("ort:core:webgpu:0|quality|pert x2")); }
        CHECK(Run(at2, passed, Films({ { &kWeb, "quality", false, 1, 11 } })).way == "ort:core:webgpu:0|quality|pert");   // passed and never timed: no estimate of it exists
        ml::Ask pin = at2; pin.method = "VFG-EMA"; CHECK(Run(pin, { { kWeb }, true, {} }, s).why.find("correctness gate") != std::string::npos && Run(pin, passed, s).way == "ort:core:webgpu:0|vfg384|pert");
    }
    // graphs of another kind are other work: what films cost with the ones that ran on the processor counts no more once the others are there, their own does; with the old ones
    // on the disk it still does, and ncnn and VFG-EMA, which run without them, keep their figures
    {
        const auto films = [](const std::string& graphs, double picture) {
            StoredCosts s; pmml::Candidate c; c.backend = kTrt.backend; c.graphs = graphs;
            for (const char* tier : { "fast", "balanced", "quality" }) for (const bool once : { false, true }) { c.tier = tier; c.flowOnce = once; const auto k = ml::KeyOf(kTrt, c, 1920, 1080);
                for (const auto e : { pm::measure::element::Flow, pm::measure::element::FgNext }) { pm::measure::Figure f; f.at = 1; f.ms = e == pm::measure::element::Flow ? 85 : picture; f.pictures = 240; f.driver = k.driver; s.put(k.row(e), f, pm::measure::kWatched); } }
            return s;
        };
        ml::Here old = one, now = one; now.graphs = "f32"; const StoredCosts slow = films("", 560);
        CHECK(Run(Asks(kFilm, 48), old, slow).way.empty());
        const Got again = Run(Asks(kFilm, 48), now, slow); CHECK_MSG(again.k == 2 && again.way.starts_with("ort:core:trt-rtx:0|"), "%s: %s", Text(again).c_str(), again.why.c_str());
        CHECK(Run(Asks(kFilm, 48), now, films("f32", 560)).way.empty());
        std::string why, with, without; const pmml::DeviceInfo ncnn = On("ncnn:ncnn:vulkan:0", "NVIDIA GeForce RTX 5090", 0x10DE);
        for (const ml::Way& w : ml::Ways(Asks(), { { kTrt, ncnn }, true, { Gate(kTrt, "vfg540", true) }, "f32" }, StoredCosts(), why)) (w.runs.graphs == "f32" ? with : without) += " " + w.runs.key();
        CHECK_MSG(with.find("trt-rtx:0|fast") != std::string::npos && with.find("vfg") == std::string::npos && with.find("ncnn") == std::string::npos, "with:%s", with.c_str());
        CHECK_MSG(without.find("vfg540") != std::string::npos && without.find("ncnn") != std::string::npos, "without:%s", without.c_str());
    }
    // trials: first what could win, until the plan stands on figures of this PC; what was measured is not asked for again
    {
        StoredCosts s; const ml::Ask a = Asks(kFilm, 120); int n = 0; std::string why; std::vector<Cost> have; std::vector<std::string> asked;
        for (; n < 40; ++n) {
            s = Films(have); const std::vector<ml::Way> ways = ml::Ways(a, both, s, why);
            const int at = ml::NextTrial(a, ways, [](const ml::Way& w) { return w.measured; }); if (at < 0) break;
            const ml::Way& w = ways[size_t(at)]; asked.push_back(w.runs.key()); CHECK(std::count(asked.begin(), asked.end(), asked.back()) == 1);
            have.push_back({ w.runs.backend.ep == "cpu" ? &kCpu : w.runs.backend.ep == "webgpu" ? &kWeb : &kTrt, w.runs.tier == "fast" ? "fast" : w.runs.tier == "quality" ? "quality" : "balanced", w.runs.flowOnce, w.runs.backend.ep == "trt-rtx" ? 4.0 : 30.0, w.runs.backend.ep == "trt-rtx" ? 2.0 : 20.0 });
        }
        const Got g = Run(a, both, s); CHECK_MSG(n > 0 && n < int(ml::Ways(a, both, s, why).size()) && g.way == "ort:core:trt-rtx:0|quality|pert", "%d trials, then %s", n, Text(g).c_str());
    }
    // the anime upscaler: a model that is slow here gives way to the next, at the times of this device and no table's
    {
        StoredCosts s; const auto put = [&](const pmml::DeviceInfo& on, int model, double ms) { const auto k = ml::KeyOf(on, pm::learned::CardOf(pm::AnimeSrModel(model).id), 1920, 1080, 3840, 2160); pm::measure::Figure f; f.at = 1; f.ms = ms; f.pictures = 240; f.driver = k.driver; s.put(k.at, f, pm::measure::kWatched); };
        const pm::policy::Policy& p = pm::policy::OrderOf("visuals").policy; const auto pick = [&] { const ml::Upscales u = ml::UpscalesOn(both.devices, "", s); return pm::PickAnimeSr(p, 1920, 1080, 3840, 2160, 24, false, u.card, u.learned, -1).model; };
        const int first = pick(); put(kTrt, first, 60); const int second = pick(); CHECK(first >= 0 && second >= 0 && second != first);
        put(kWeb, first, 3); CHECK(ml::UpscalesOn(both.devices, "", s).on.backend.ep == "webgpu" && pick() == first && ml::UpscalesOn({ kCpu }, "", s).there == false && ml::UpscalesOn({ kCpu }, "cpu", s).there);
        double learned[pm::kAnimeSrModels]; std::fill(std::begin(learned), std::end(learned), -1.0);
        const int down = pm::AnimeSrStepDown(p, first, 1920, 1080, 3840, 2160, 24, 1.0, learned); CHECK(down >= 0); learned[down] = 100; CHECK(pm::AnimeSrStepDown(p, first, 1920, 1080, 3840, 2160, 24, 1.0, learned) != down);   // dearer here than what runs
    }
}
