// pm::step facts: what the live Auto stepper (design: one pure step(state, facts, params, ...) for both Auto loops) is
// given per event. Plain C++17 data: no OS, clock, I/O or globals; time only as nowMs from the host's clock. -1 = not known.
// State / Params / Action land with their first user (S6a); PlanFacts' inputs are filled by the Decide move (C2).
#pragma once
#include <cstdint>

namespace pm::step {

enum class Ev : uint8_t { Window, PlanTick, Wake };
enum class Wake : uint8_t { None, RateChange, Flush, Seek, SwapLanded, CostGaveUp, PlanDrop, NrCut, Settings };

// the renderer's own counts for one window (the screen evidence)
enum class ScrUnknown : uint8_t { No, Stuck, Reset, Straddle };
struct Screen { uint32_t expected = 0, drawn = 0, rdrop = 0; bool known = false; ScrUnknown unknown = ScrUnknown::No; int qpState = -1; };

// one 250 ms admission window: delivery counts and the window's own facts
struct WindowSample {
    double nowMs = 0, winMs = -1;
    int level = 0; uint32_t mult = 0; double srcStepMs = 0, refreshHz = 0;
    uint64_t pres = 0, late = 0, dropped = 0, lateRaw = 0, heldOnTime = 0;
    Screen scr;
    bool holdExcused = false, heldNetOn = false;
};
// the core's measured costs as the window saw them (today's stats; later the measurement account)
struct CostFacts {
    int statsOk = -1, busyRun = 0;
    double fullRecentMs = -1; int fullRecentN = 0; double reducedRecentMs = -1; int reducedRecentN = 0;
    double ratio = -1, routeMs = 0, predictedFull = -1, budget = -1, ageMs = -1;
};
// the seamless swap / quick start as the window saw it (-1 = no such moment)
struct SwapFacts {
    bool open = false, oldAttached = false, quickPhase = false, traceOpen = false, transition = false;
    double msSinceStart = -1, msSinceHandover = -1, msSinceTeardown = -1;
    uint32_t landSerial = 0;
};
// the PC's load (the load probe, measurement design M3): unknown until it exists
enum class LoadTag : uint8_t { Unknown, Quiet, Shared, Throttled };
struct LoadFacts { LoadTag tag = LoadTag::Unknown; bool othersBusy = false; double coreClkMHz = -1, memClkMHz = -1; };
// Decide's inputs, all explicit (filled by the Decide move; placeholders until then)
struct Settings; struct Source; struct Display; struct Gpu;
struct PlanFacts { const Settings* settings = nullptr; const Source* source = nullptr; const Display* display = nullptr;
                   const Gpu* gpu = nullptr; };   // Gpu carries the loaded core's Caps (logic/auto/caps.h)

struct Facts {
    Ev ev = Ev::Window; Wake why = Wake::None; double nowMs = 0;
    WindowSample w; CostFacts cost; SwapFacts swap; LoadFacts load; PlanFacts plan;
};

}  // namespace pm::step
