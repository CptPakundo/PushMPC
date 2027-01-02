// pm::step, every number of the step rules that is no preset's (those: ../policy_set.h NumberOf). Data only
#pragma once
#include <cstdint>

namespace pm::step {

// The values: kParams
struct Params {
    double windowMs;                      // one admission window
    int histWins;                         // windows in each delivery history
    double probeMs;                       // a step up this fresh is taken back after one bad window
    double backoffResetMs, backoffStartS; // this long after the last step up the backoff starts over, at this many seconds
    int minFrames;                        // a window with fewer generated frames is no evidence
    double lateFrac4;                     // late share of the last four windows at full groups (two in a row: Shares)
    int minFrames4;                       // the last four together are no evidence with fewer generated frames
    int graceSevereLate;                  // a grace window counts from this many late frames (and more than half)
    int scrMissWins, scrMissNeed, scrCostWins;   // the windows looked at for Shares.lost, this many of them missing; cost over budget in this many of the last four known
    double swapExcuseMs;                  // a swap excuses or holds its windows this long at most (measured swaps 1563-2864 ms start -> retire)
    // the moves (move.h)
    double budgetFrac;                    // the share of the output interval a full group may cost
    double ratioDefault, ratioMin, ratioMax;   // full / reduced group cost: before both are measured; the clamp. NO SOURCE yet: measure (initial import)
    double doubleWithinMs, backoffMinS, backoffMaxS, backoffFactor;   // a step down this soon after a step up multiplies the backoff, inside these bounds
    double rateOver, rateHoldS;           // a faster playback rate: full groups over the new budget by this factor step at once; the hold after it
    int graceDown;                        // grace windows after a step down
    // Auto's better-plan path (the host's tick)
    double upgradeWatchFromMs, upgradeWatchMs;   // an upgrade that leaves full groups this long after it (from, until) did not hold
    double graphWaitMs, costChangeWaitMs;        // no cost-driven change this soon after a new graph; after the last cost change
    double upgradeBudgetFrac;                    // an upgrade must be predicted inside this share of the budget
    double failedUpgradeBarMs;                   // a graph whose upgrade did not hold is not tried again this long
    // a count of made pictures that comes back while the film plays (given.h Bar): on time with time to spare for so long before it; after a try that failed not again for the first wait, twice as long after each
    // further one, the longest at the most. Chosen, not measured: the waits are the delivery check's of November, the stretch that of a cost change
    double countSpareMs, countWaitMs, countWaitMostMs;
    int graceStart, graceRun, graceSeek;  // grace windows at least: after activation or an old graph's retire (the first GPU batches run cold); after Run; after a seek (P71: armed at the first submit after the flush)
    uint32_t heldShareMinTested; double heldShareLogged;   // the core's held share counts from this many tested frames on (~4 s at 24 fps) and is logged once at this share (animation-like). Log only: Auto's animation signal is ContentDetect's class alone (PushMpcAuto.h). No measurement backs either (arch-rule 3 open)
    uint32_t settingsReadTicks, learnedSaveTicks;   // the Auto tick (one a second) re-reads the settings every this many ticks (a settings serial change at the next tick); saves the learned costs every this many (and at stop). Not measured: a disk / registry cadence, no Auto decision
    // the anime switch (anime_switch.h SwitchDue): the anime model, the class sent to pushcore, held frames on / off at most once per this many s (the first at once). Not measured (arch-rule 3 open)
    double animeModelGapS, pcClassGapS, pcDrawnGapS;
};
// By name: a field added in the middle moves no value (the compiler refuses a wrong order)
inline constexpr Params kParams = {
    .windowMs = 250.0, .histWins = 4, .probeMs = 1500.0, .backoffResetMs = 15000.0, .backoffStartS = 1.0, .minFrames = 3,
    .lateFrac4 = 0.12, .minFrames4 = 8, .graceSevereLate = 6,
    .scrMissWins = 6, .scrMissNeed = 4, .scrCostWins = 3, .swapExcuseMs = 3500.0,
    .budgetFrac = 0.92, .ratioDefault = 2.2, .ratioMin = 1.6, .ratioMax = 3.0,
    .doubleWithinMs = 3000.0, .backoffMinS = 2.0, .backoffMaxS = 30.0,
    .backoffFactor = 2.0, .rateOver = 1.15, .rateHoldS = 1.0, .graceDown = 2,
    .upgradeWatchFromMs = 2500.0, .upgradeWatchMs = 10000.0, .graphWaitMs = 10000.0, .costChangeWaitMs = 20000.0, .upgradeBudgetFrac = 0.95,
    .failedUpgradeBarMs = 300000.0, .countSpareMs = 20000.0, .countWaitMs = 60000.0, .countWaitMostMs = 960000.0, .graceStart = 8, .graceRun = 2, .graceSeek = 2,
    .heldShareMinTested = 96, .heldShareLogged = 0.20, .settingsReadTicks = 2, .learnedSaveTicks = 30,
    .animeModelGapS = 30.0, .pcClassGapS = 10.0, .pcDrawnGapS = 30.0,
};

}  // namespace pm::step
