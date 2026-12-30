// engines/ml/ml_choice.h - which network, on which runtime and how often PushFlow outside the Windows core runs, for every player that makes its pictures through pmml:
// what the runtime folder offers on this PC, each way with its cost from the one store (platform/store/cost_file.h; where nothing was measured the card's first
// estimate, in doubt), asked of the one search (logic/auto/portable_k.h). No order of runtimes and no measuring of its own: a film (ml_times.h) and the runner's
// trials (Trials) put the figures in. VFG-EMA runs only where pmml_cli's correctness gate has passed on this PC: the gate's word is read, never its times.
// Contract: tests/contract/ml_choice.cpp
#pragma once
#include <algorithm>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "../../logic/auto/portable_k.h"
#include "../../platform/store/cost_file.h"
#include "ml_times.h"
#include "vfg_words.h"   // IsVfgEmaMethod, VfgEmaInAuto, VfgEmaLabel, PinBackendMatches
#include "pmml/autobench.h"
#include "pmml/vfg_ema.h"

namespace pmvs::ml {

// what a player's stream asks: its facts for the plan, the picture, and what the user fixed ("" and -1: Auto's)
struct Ask {
    pm::PortableAsk plan;
    int w = 0, h = 0;
    std::string backend, tier; int flowOnce = -1;   // ml_backend, ml_tier, ml_flow_once
    std::string method;                             // fg_method: a VFG word pins VFG-EMA, PushFlow keeps it out
    bool vfgOff = false, vfgOnly = false;           // switched off by its unlock; it alone (a Mac asks for it ahead of VideoToolbox)
};
// what is there: the devices the runtime lists, whether VFG-EMA's weights were found, pmml_cli's results at this size, for the gate's word alone, and which kind of
// PushFlow's graphs
struct Here { std::vector<pmml::DeviceInfo> devices; bool weights = false; std::vector<pmml::ProbeResult> gate; std::string graphs; };
struct Way { pmml::Candidate runs; pmml::DeviceInfo on; pm::Candidate as; bool measured = false; };

inline pm::RowCost Unknown() { pm::RowCost c{ pm::PortableCosts::kNeverFits, pm::PortableCosts::kNeverFits }; c.off = pm::measure::kCostBand; return c; }
// the first estimate: PushFlow's own on this card (first_costs.json), whatever runtime takes it there; none for a processor, an NPU, a card nobody named and VFG-EMA
inline pm::RowCost FirstCost(const pmml::DeviceInfo& on, const pmml::Candidate& c, int w, int h)
{
    static constexpr const char* kTiers[] = { "fast", "balanced", "quality" };
    const int t = int(std::find(std::begin(kTiers), std::end(kTiers), c.tier) - std::begin(kTiers));
    const std::wstring name(on.name.begin(), on.name.end()); const uint32_t family = pm::FamilyOf(on.vendorId, name);
    if (t == int(std::size(kTiers)) || on.type != "GPU" || !on.vendorId || family == pm::kFamUnknown || family == pm::kOtherGpu) return Unknown();
    const pm::Costs card(pm::FirstCostsOf(name, family)); const double pix = pm::Pix(uint32_t(w), uint32_t(h));
    const int at = c.flowOnce ? pm::kPushFlowOnceAbove + 1 : 2;   // the count from where the estimates run it that way
    const double pictures = pm::FgPrior(card, pm::FgMethod::PushFlow, t, at, pix), each = pm::FgPrior(card, pm::FgMethod::PushFlow, t, at + 1, pix) - pictures;
    pm::RowCost r{ pictures - (at - 1) * each, each }; r.off = card.off[size_t(pm::costs::Id::PfFirst)];
    return r;
}
// a way's cost: this PC's figures of a pair and of a made picture, both or none (a driver's or not: the store says what still counts)
inline bool Measured(const pm::measure::StoredCosts& s, const pmml::DeviceInfo& on, const pmml::Candidate& c, int w, int h, pm::RowCost& to)
{
    const pm::measure::EngineKey k = KeyOf(on, c, w, h);
    const auto pair = s.of(k.row(pm::measure::element::Flow), k.driver, {}), each = s.of(k.row(pm::measure::element::FgNext), k.driver, {});
    if (pair && each) to = { pair.ms, each.ms };
    return pair && each;
}

// the ways there are for this ask; why: where there is none, what stands against it
inline std::vector<Way> Ways(const Ask& a, const Here& here, const pm::measure::StoredCosts& store, std::string& why)
{
    pmml::Backend asked; std::vector<Way> ways; why.clear();
    if (!a.backend.empty() && !pmml::Backend::parse(a.backend, &asked)) { why = "ml_backend '" + a.backend + "' is not a pmml backend"; return ways; }
    const bool vfgPinned = !a.vfgOff && (IsVfgEmaMethod(a.method) || pmml::isVfgTier(a.tier)), vfg = vfgPinned || (!a.vfgOff && here.weights && VfgEmaInAuto(a.method));
    if (a.vfgOff && (a.vfgOnly || pmml::isVfgTier(a.tier))) { why = std::string(kVfgEmaName) + " is switched off (PUSHMPC_DISABLE_DMLVFG / DmlVfg = 0)"; return ways; }
    const auto add = [&](const pmml::DeviceInfo& on, const pmml::Candidate& c) {
        Way x{ c, on, { { { "tier", c.tier }, { "once", c.flowOnce ? "true" : "false" }, { "ep", on.backend.ep } }, true, {} } };
        if (c.backend.runtime == "ort" && !pmml::isVfgTier(c.tier)) x.runs.graphs = here.graphs;   // ncnn and VFG-EMA run without those graphs
        x.measured = Measured(store, on, x.runs, a.w, a.h, x.as.cost); if (!x.measured) x.as.cost = FirstCost(on, x.runs, a.w, a.h);
        x.as.cost.cpu = on.type == "CPU";
        ways.push_back(std::move(x));
    };
    bool gated = false;
    for (pmml::Candidate& c : pmml::candidatesFor(here.devices, vfg)) {
        if (!a.backend.empty() && !PinBackendMatches(a.backend, asked, c.backend, 0)) continue;
        if (!a.tier.empty() && c.tier != a.tier) continue;
        if (a.flowOnce >= 0 && !pmml::isVfgTier(c.tier) && c.flowOnce != (a.flowOnce != 0)) continue;
        if (pmml::isVfgTier(c.tier)) {
            const auto passed = std::find_if(here.gate.begin(), here.gate.end(), [&](const pmml::ProbeResult& r) { return r.candidate.key() == c.key() && VfgGatePassed(r); });
            if (passed == here.gate.end()) { gated = true; continue; }
            c.variant = passed->candidate.variant;
        } else if (vfgPinned || a.vfgOnly) continue;
        const auto on = std::find_if(here.devices.begin(), here.devices.end(), [&](const pmml::DeviceInfo& d) { return d.backend.key() == c.backend.key() || (c.backend.ep == "qnn-split" && d.backend.ep == "qnn"); });
        if (on != here.devices.end()) add(*on, c);
    }
    // the user's own backend or tier that nothing above lists (a tier no Auto takes there): as asked, at a cost nobody knows
    if (ways.empty() && !vfgPinned && !a.vfgOnly && !a.backend.empty()) {
        pmml::DeviceInfo on; on.backend = asked; for (const auto& d : here.devices) if (d.backend.key() == asked.key()) on = d;
        for (const bool once : { false, true }) if (a.flowOnce < 0 || once == (a.flowOnce != 0)) { pmml::Candidate c; c.backend = asked; c.tier = a.tier.empty() ? "balanced" : a.tier; c.flowOnce = once; add(on, c); }
    }
    if (ways.empty()) why = vfgPinned || a.vfgOnly ? std::string(kVfgEmaName) + (gated ? ": no way it could run here has passed its correctness gate at " : ": nothing here can run it at ") + std::to_string(a.w) + "x" + std::to_string(a.h) + (here.weights ? "" : " (and its weights were not found)")
                                                    : std::string("pmml lists nothing here that runs PushFlow");
    return ways;
}

struct Choice { int way = -1; pm::PortablePlan plan; };   // way: of the ways given; -1: the plan makes no added pictures
inline Choice Choose(const Ask& a, const std::vector<Way>& ways)
{
    pm::PortableAsk ask = a.plan; for (const Way& w : ways) ask.facts.from.push_back(w.as);
    if (ways.empty()) return {};
    Choice c; c.plan = pm::DecidePortable(ask); c.way = c.plan.k > 1 ? c.plan.candidate : -1;
    return c;
}

inline Here Look(const std::string& runtimeDir, int w, int h, const std::string& weights = {})
{
    Here x; std::string log; x.devices = pmml::listDevices(runtimeDir, &log);
    x.weights = !weights.empty() || !pmml::vfgEmaFindWeights(runtimeDir).empty();
    x.gate = pmml::cachedResults(runtimeDir + "/pmml-autobench.json", w, h);
    x.graphs = pmml::flowGraphKind(runtimeDir + "/graphs");
    return x;
}
// The interpolator that runs for a stream, its way and plan; none: why. One that does not start is left out and the next best is asked for; what the user fixed is not.
// make: the interpolator of a way (a test's own); pace: takes the plan (PortablePace), the way that runs alone in it from then on
struct Opened { std::unique_ptr<pmml::Interpolator> on; Way way; std::string why; bool none = false; };   // none: the plan itself makes no added pictures
inline Opened Open(const Ask& a, const Here& here, pmml::Options o, pm::PortablePace& pace, const std::function<void(const std::string&)>& log)
{
    Opened r; std::vector<Way> ways = Ways(a, here, pm::cost_file::Load(), r.why);
    while (!ways.empty()) {
        pm::PortableAsk ask = a.plan; for (const Way& w : ways) ask.facts.from.push_back(w.as);
        const int at = pace.OpenOne(std::move(ask));
        if (at < 0) { r.why = pace.plan.why; r.none = true; return r; }
        r.way = ways[size_t(at)]; o.backend = r.way.runs.backend; o.tier = r.way.runs.tier; o.vfgVariant = r.way.runs.variant;
        if ((r.on = Create(o, r.way.on, &r.why))) { r.why = r.way.runs.key() + (pmml::isVfgTier(o.tier) ? ", " + VfgEmaLabel(o.backend.ep) : std::string()) + ": " + pace.plan.why; return r; }
        log("ml: " + r.way.runs.key() + " did not start (" + r.why + "): choosing again without it");
        const std::string gone = r.way.runs.backend.key() + r.way.runs.tier; const bool vfg = pmml::isVfgTier(r.way.runs.tier);   // a tier starts or not, once or for each picture
        ways.erase(std::remove_if(ways.begin(), ways.end(), [&](const Way& w) { return w.runs.backend.key() + w.runs.tier == gone || (vfg && pmml::isVfgTier(w.runs.tier) && w.runs.backend.key() == r.way.runs.backend.key()); }), ways.end());
    }
    return r;
}
// The device an anime model runs on and what the models cost there, for Auto's pick (anime_sr.h): ms per input megapixel as films here took (< 0: not yet), else the first
// estimates at the card's factor. asked: the user's own backend. Of several the one that took least for a model both have run; none measured: the first the runtime
// lists. The processor only where it is asked for
struct Upscales { pmml::DeviceInfo on; double card = 1.0; double learned[pm::kAnimeSrModels]; bool there = false; };
inline Upscales UpscalesOn(const std::vector<pmml::DeviceInfo>& devices, const std::string& asked, const pm::measure::StoredCosts& store)
{
    Upscales best; pmml::Backend b; const bool pinned = !asked.empty() && pmml::Backend::parse(asked, &b);
    for (const pmml::DeviceInfo& on : devices) {
        if (pinned ? !PinBackendMatches(asked, b, on.backend, 0) : on.type != "GPU") continue;
        Upscales x; x.on = on; x.there = true; std::fill(std::begin(x.learned), std::end(x.learned), -1.0); int64_t newest[pm::kAnimeSrModels] = {};
        const std::wstring name(on.name.begin(), on.name.end()); if (on.vendorId) x.card = pm::FirstCostsOf(name, pm::FamilyOf(on.vendorId, name)).card;
        store.each([&](const pm::measure::CostKey& k, const pm::measure::Known& v) {
            for (int m = 0; v && m < pm::kAnimeSrModels; ++m)
                if (k.card == on.name && k.engine == kEngine && k.method == pm::learned::kAnime && k.level == on.backend.ep + "." + pm::learned::CardOf(pm::AnimeSrModel(m).id) && v.at >= newest[m]) { newest[m] = v.at; x.learned[m] = v.ms / (double(k.inW) * k.inH / 1e6); }
        }, on.driver);
        bool less = !best.there; for (int m = 0; m < pm::kAnimeSrModels; ++m) less = less || (x.learned[m] > 0 && best.learned[m] > 0 && x.learned[m] < best.learned[m]);
        if (less) best = x;
    }
    return best;
}
// The next way worth a trial at this size: planned with every way nobody measured at its most favourable (one without any estimate: at no cost). -1: the plan stands on
// figures of this PC, or there is nothing to plan. measured: since when figures count is the caller's
inline int NextTrial(const Ask& a, std::vector<Way> ways, const std::function<bool(const Way&)>& measured)
{
    for (Way& w : ways) if (!measured(w)) {
        pm::RowCost& c = w.as.cost; const bool known = c.pairMs < pm::PortableCosts::kNeverFits;
        const double off = std::max(1.0, c.off); c = { known ? c.pairMs / off : 0, known ? c.perFrameMs / off : 0, c.perShownMs, c.cpu };
    }
    const int at = Choose(a, ways).way;
    return at >= 0 && !measured(ways[size_t(at)]) ? at : -1;
}

} // namespace pmvs::ml
