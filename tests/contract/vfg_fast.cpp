// Module "vfg_fast": contract check of the core's fast-model rules for NVIDIA frame generation (engine/src/VfgFastModel.h): when the second model
// is loaded, who asks for it, and what one pair runs at each level the renderer sends. Every answer is a row named by its id.
#include "logic_test.h"
#include <tuple>
#include "engine/src/VfgFastModel.h"

LOGIC_MODULE(vfg_fast) {
    using namespace pmvfgfast;
    const auto row = [&](const char* id, const std::string& got, const std::string& want) { logic_test::Eq(lt_counts_, got, want, id, __FILE__, __LINE__); };
    const auto bit = [](bool b) { return b ? "1" : "0"; };
    const uint64_t k4 = 3840ull * 2160, k1 = 1920ull * 1080, k8 = 7680ull * 4320;
    // the engine's 4.3 GB up to 4K; above it the model's 1.9 GB grows with the picture (4 x at 8K)
    row("need/1080p-4k-8k", std::to_string(FastModelNeedMB(k1)) + " " + std::to_string(FastModelNeedMB(k4)) + " " + std::to_string(FastModelNeedMB(k8)), "4300 4300 10000");
    const struct { const char* id; bool on, vfg; uint32_t quality; bool mixed; uint64_t freeMB, px; const char* want; } load[] = {   // quality 0 Low, 1 Medium, 2 High
        { "load/medium", true, true, 1, false, 8000, k4, "1" }, { "load/just-fits", true, true, 2, false, 4300, k4, "1" }, { "load/1-mb-short", true, true, 1, false, 4299, k4, "0" },
        { "load/low-is-the-fast-one", true, true, 0, false, 20000, k4, "0" }, { "load/mixed-has-its-second-slot", true, true, 2, true, 20000, k4, "0" },
        { "load/not-asked", false, true, 2, false, 20000, k4, "0" }, { "load/other-backend", true, false, 2, false, 20000, k4, "0" },
        { "load/8k-short", true, true, 2, false, 9999, k8, "0" }, { "load/8k-fits", true, true, 2, false, 10000, k8, "1" } };
    for (const auto& c : load) row(c.id, bit(FastModelWanted(c.on, c.vfg, c.quality, c.mixed, c.freeMB, c.px)), c.want);
    // the setting decides over both askers (the per-pair default, Veyra's own rule): neither, Veyra's, the default, both
    for (const auto& [id, pin, want] : { std::tuple{ "ask/auto-the-default-asker", -1, "0011" }, { "ask/off-never", 0, "0000" }, { "ask/on-either", 1, "0111" } }) {
        std::string got; for (int i = 0; i < 4; ++i) got += bit(FastAsked(pin, i & 2, i & 1));
        row(id, got, want);
    }
    // one pair at levels 0 1 2 3, each without / with the fast model: E the full group, R a reduced one, S no generated frames, F the fast model
    const struct { const char* id; bool warmReduce, clock, warming; int multiplier; const char* want; } pair[] = {
        { "pair/3x", false, true, false, 3, "EERRSSEF" }, { "pair/10x", false, true, false, 10, "EERRSSEF" }, { "pair/2x", false, true, false, 2, "EESSSSEF" }, { "pair/1x", false, true, false, 1, "EEEEEEEE" },
        { "pair/no-clock", false, false, false, 3, "EEEEEEEE" }, { "pair/warming-history", false, true, true, 3, "EEEEEEEE" }, { "pair/warm-up", true, true, false, 3, "RRRRRRRR" },
        { "pair/warm-up-no-clock", true, false, false, 3, "RRRRRRRR" }, { "pair/warm-up-2x", true, true, false, 2, "EESSSSEF" }, { "pair/warm-up-warming-history", true, true, true, 3, "EEEEEEEE" } };
    for (const auto& c : pair) {
        std::string got; for (int i = 0; i < 8; ++i) got += "ERSF"[int(AdmitLevel(c.warmReduce, c.clock, c.warming, c.multiplier, i / 2, i % 2))];
        row(c.id, got, c.want);
    }
    // the level taken from a submit, -3 .. 9: a stale 3 without the fast model is the full group, never 2 (no generated frames)
    for (const bool fast : { false, true }) {
        std::string got; for (int l = -3; l <= 9; ++l) got += std::to_string(SubmitLevel(l, fast));
        row(fast ? "level/with-the-fast-model" : "level/without-it", got, fast ? "0000123333333" : "0000120222222");
    }
    std::string codes; for (Admit a : { Admit::Evaluate, Admit::Reduced, Admit::Skip, Admit::FastForBudget }) codes += std::to_string(DecisionCode(a));
    row("code/fast-has-its-own", codes, "0125");
}
