// SPDX-License-Identifier: GPL-3.0-or-later
// A portable route's measured costs: one pair, one generated frame (portable_k.h PortableFactsFor; the engines' seeds hand them in)
#pragma once
#include "row_cost.h"   // ShownSteps
namespace pm {
// what film grain removal takes for one source picture beside a portable engine, where it runs (ms 0: it does not); off: as PortableCosts' own; processor: whose time it is, else the card's
// back: what putting it back takes for one shown picture (ms 0: it is not put back)
// wants, left: where it does not run for being too slow, what it would take and what the film leaves it
struct GrainMs { double ms = 0, off = 1; bool processor = false; struct Back { double ms = 0, off = 1; bool processor = false; } back = {}; double wants = 0, left = 0;
    bool byHand = false;   // the user switched it on; else a default did, and Auto's HDR goes before it
    double Of(int shown) const { return ms + back.ms * shown; }   // both, for a source picture of which so many are shown
};
// a value a route already holds, or (a callable returning one) its calibration
// guess: this was not measured on this PC; a first estimate that may be off so many times (pick.h Counts), or not even that (Unknown). here: the estimate
// stands on what other sizes took on this PC
struct PortableCosts {
    double pairMs = 0, genMs = 0; bool guess = false; double off = 1; bool here = false; GrainMs grain{}; ShownSteps each{};
    static constexpr double kNeverFits = 3600e3;   // ms: no picture has an hour, so Auto makes none; 0 would let every count fit
    static PortableCosts Unknown() { return { kNeverFits, kNeverFits, true }; }
    PortableCosts operator()() const { return *this; }
};
}  // namespace pm
