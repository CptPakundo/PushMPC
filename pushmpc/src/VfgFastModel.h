// VfgFastModel.h: the pushcore side of the per-pair VFG fast model (P453 ladder rung 2, P471), header only, no engine
// headers (unit-tested in held_test).
// The engine already loads a second, faster VFG model when EnhanceGraph's vfgFastFallback is set (VfgBackend.cpp,
// initialize: mode = quality - 1, except on Ada (SM 8.9) High graphs, which load Low as the fast model; not for the
// mixed tier, not when the graph already runs Low, only with 4.3 GB of the budget free) and runs a pair on it when the admission returns FgDecision::Fast / FastForBudget (EnhanceGraph.cpp,
// out.fgFast). pushcore keeps it off for files today (PushCoreGpu.cpp, initializePreview: gd.vfgFastFallback = false).
// This header holds the two rules the wiring needs:
//  (a) FastModelWanted: load the fast model for a file only when it can help (VFG quality above Low, not mixed) and the
//      VRAM fits. The engine's own check is a flat 4.3 GB free (about 1.9 GB for the model at 4K plus headroom); above
//      4K the model grows with the output pixels, so the need grows with them here, never below the engine's 4.3 GB.
//  (b) Admit: the per-pair admission from the renderer's level. Levels 0..2 are today's mapping (PushCoreGpu.cpp admit());
//      level 3 is new: "lower the cost, keep the rate": FastForBudget when the fast model was asked for, otherwise the
//      full group (the next level, the FG step-down, is the renderer's to send: user rule, step-downs last).
// P583: on by default (FastModelEnabled); PUSHMPC_TEST_VFG_FAST=0 turns it off for a test row.
#pragma once
#include <cstdint>

namespace pmvfgfast {

constexpr uint64_t kPixels4K = 3840ull * 2160ull;
constexpr uint64_t kModelMB4K = 1900;      // the fast model at 4K (VfgBackend.cpp comment, RTX 5070 2026-11-01)
constexpr uint64_t kEngineFreeMB = 4300;   // VfgBackend.cpp: memoryBudget > memoryUsage + 4300 MB

// VRAM (MB free) the fast model needs at this output size: the engine's 4.3 GB, plus the model's growth above 4K
inline uint64_t FastModelNeedMB(uint64_t outPixels)
{
    const uint64_t model = outPixels > kPixels4K ? (kModelMB4K * outPixels + kPixels4K - 1) / kPixels4K : kModelMB4K;
    return kEngineFreeMB - kModelMB4K + model;
}

// vfgQuality: the engine's VFG model 0 Low, 1 Medium, 2 High. mixed: the mixed tier (its second slot is taken).
inline bool FastModelWanted(bool enabled, bool vfgBackend, uint32_t vfgQuality, bool mixed, uint64_t freeMB, uint64_t outPixels)
{
    if (!enabled || !vfgBackend || mixed || vfgQuality == 0 || outPixels == 0) return false;
    return freeMB >= FastModelNeedMB(outPixels);
}

// P583 (design notes-p579 3A): the fast model is asked for by default on every frame-generation graph (FastModelWanted still
// declines Low, mixed and a short VRAM budget). knob = PUSHMPC_TEST_VFG_FAST (nullptr unset): "0" is the test-off switch, any
// other value or unset = on. Never on the quick-start graph: its load would delay the first frame; the full graph after the
// handover loads it.
inline bool FastModelEnabled(const char* knob, bool quickGraph, bool fg)
{
    if (!fg || quickGraph) return false;
    return !(knob && knob[0] == '0' && knob[1] == 0);
}

// WIRE-A2b-4k: the ONE "fast model asked" fact for the graph (EnhanceGraph vfgFastFallback) and pushcore's ladder (fastLive):
// pin = the VfgFastFallback row (E-ABI EXT_VFG_FAST: -1 Auto, 0 Off, 1 On); wanted = FastModelWanted (the per-pair default);
// veyra = Veyra's own rule (EngineController: async VFG, High at >= 3x or auto-regulate, multiplier >= 2). Auto = the default
// asker; Off = never (both askers); On = either asker.
inline bool FastAsked(int pin, bool wanted, bool veyra) { return pin < 0 ? wanted : pin != 0 && (wanted || veyra); }

enum class Admit { Evaluate, Reduced, Skip, FastForBudget };

// Mirrors PushCoreGpu.cpp admit() for levels 0..2 and adds level 3.
//  warmReduce: P290 (a2) warm-up reduced groups (warming && warmReduced in pushcore)
//  clock: the renderer sent a stream clock with this submit; level: its admission level
//  fastLoaded: the fast model was asked for on this graph (the engine runs the chosen model when it could not load it)
inline Admit AdmitLevel(bool warmReduce, bool clock, bool warmingHistory, int multiplier, int level, bool fastLoaded)
{
    if (warmReduce && !warmingHistory && multiplier > 2) return Admit::Reduced;
    if (!clock || warmingHistory || multiplier < 2 || level <= 0) return Admit::Evaluate;
    if (level == 1 && multiplier > 2) return Admit::Reduced;
    if (level == 3) return fastLoaded ? Admit::FastForBudget : Admit::Evaluate;
    return Admit::Skip;
}

// P492: the level pushcore admits from the renderer's submit. Level 3 ("lower the cost, keep the rate") without the fast
// model is the full group (0), never 2 (no generated frames): a renderer that still sends 3 for a submit or two after a
// swap to a graph without the model must not drop the rate. Every other level as before (0..2 kept; above 3: 3 with the
// model, 2 without).
inline int SubmitLevel(int level, bool fastLoaded)
{
    if (level == 3 && !fastLoaded) return 0;
    const int top = fastLoaded ? 3 : 2;
    return level < 0 ? 0 : level > top ? top : level;
}

// The bookkeeping code (pushcore decisionOf: 0 full, 1 reduced, 2 none, 3 reset seed, 4 cold). A fast pair gets its
// own code 5: it is a full group on screen but its cost is not the full model's, so it must stay out of costFull.
inline int DecisionCode(Admit a)
{
    switch (a) {
    case Admit::Evaluate: return 0;
    case Admit::Reduced: return 1;
    case Admit::Skip: return 2;
    case Admit::FastForBudget: return 5;
    }
    return 0;
}

}  // namespace pmvfgfast
