// logic/auto/speeds.h - what this PC knows of the speed of each method Auto may choose, for a person to read. Which methods those are the plan itself says
// (decide.h WeighedFor), over the films a trial plans for; a method's figure is the newest in the one store (cost_store.h), and without one the first
// estimate the plan counts with. Names are types.json's. Pure: no OS, no GPU, no I/O. Contract: tests/contract/cost_store.cpp
#pragma once
#include <algorithm>
#include <string>
#include <string_view>
#include <vector>
#include "../measure/trial.h"   // kTrialFilms
#include "decide.h"
#include "learned_costs.h"

namespace pm::speeds {

struct Speed {
    std::string id, label;      // the provider of types.json and its name for a user
    double ms = 0;              // for one picture of the film, every picture made of it included
    bool measured = false;      // false: a first estimate, on the usual film
    int64_t at = 0;             // when it was measured, ms since 1970
    measure::CostKey key;       // what it is for (level without an element's name)
};
// what the app can know of this PC. g: none = no player has asked the card yet; preset: the user's; d: the screen a film plays on
struct Pc { const Gpu* g = nullptr; std::string driver, preset; Display d; };

// a level without the element an engine that times its stages wrote behind it (live_cost.h EngineKey::row); true: there was one
inline bool WithoutElement(std::string& level)
{
    const size_t dot = level.rfind('.'); const std::string_view last = dot == level.npos ? std::string_view(level) : std::string_view(level).substr(dot + 1);
    for (const measure::element::Row& r : measure::element::kRows) if (last == r.name) { level.resize(dot == level.npos ? 0 : dot); return true; }
    return false;
}
// the newest figure of a method into x. card: whose (empty: every card's)
inline void Newest(Speed& x, const measure::StoredCosts& s, const std::string& card)
{
    s.each([&](measure::CostKey k, const measure::Known& v) {
        if (!v || (k.method != x.id && !k.method.starts_with(x.id + ".")) || (!card.empty() && k.card != card)) return;
        const bool stage = WithoutElement(k.level);
        if (v.at < x.at) return;
        if (stage && x.measured && v.at == x.at && k == x.key) { x.ms += v.ms; return; }   // the same run's next stage
        x.ms = v.ms; x.at = v.at; x.key = std::move(k); x.measured = true;
    });
}
// with a known card: what Auto weighs on it for one of the trials' films, live action or drawn, the most common film first; else what has a figure
inline std::vector<Speed> Of(const measure::StoredCosts& s, const policy::Types& types, const Pc& pc)
{
    std::vector<Speed> out;
    const auto known = [&](const std::string& id) { return std::any_of(out.begin(), out.end(), [&](const Speed& x) { return x.id == id; }); };
    const auto label = [&](const char* type, const std::string& id) { for (const policy::Impl& m : types.find(type)->impls) if (m.provider == id) return m.label; return id; };
    if (!pc.g) {
        for (const char* type : { "fg.method", "upscale.method" }) for (const policy::Impl& m : types.find(type)->impls) { Speed x{ m.provider, m.label }; Newest(x, s, {}); if (x.measured) out.push_back(std::move(x)); }
        return out;
    }
    const learned::Who who{ learned::CardOf(pc.g->name), pc.driver };
    Costs c(FirstCostsOf(pc.g->name, pc.g->family)); learned::Load(s, who, c);
    Settings set; set.preset = pc.preset;   // Auto's choice: no pin of the user's
    for (const measure::TrialFilm& f : measure::kTrialFilms) for (const int drawn : { kOff, 1 }) {
        Source src; src.w = uint32_t(f.w); src.h = uint32_t(f.h); src.fps = double(f.fpsNum) / f.fpsDen; src.hdr = src.tenBit = f.hdr; set.animation = drawn;
        for (const Weighed& w : WeighedFor<NoText>(set, src, pc.d, c, *pc.g)) if (!known(w.method)) {
            Speed x{ w.method, label(w.type.c_str(), w.method), w.ms };
            x.key.level = w.level; x.key.times = w.frames; x.key.inW = f.w; x.key.inH = f.h; x.key.outW = int(pc.d.width); x.key.outH = int(pc.d.height);
            Newest(x, s, who.card); out.push_back(std::move(x));
        }
    }
    // removal of film grain is the user's own switch, no choice of Auto's: listed once it ran here
    if (Speed x{ learned::kGrain, settings::kTable[settings::kRow_grainRemoval].label }; Newest(x, s, who.card), x.measured) out.push_back(std::move(x));
    return out;
}

}  // namespace pm::speeds
