// Module "pacing": the cadence and part-B multiplier rules of routes/dshow/src/PushMpcPacing.h and the source interval tracker
// (StepTracker + the input-time check In in logic/measure/step.h, LiveMax in routes/dshow/src/PushMpcAuto.h). Pure helpers only: no Decide, no filter, no GPU (moved from
// routes/dshow/tools/auto_test.cpp's CAD-3a / 3b2 row, CAD-4e). Each CHECK carries its intent as the comment above it.
#include "logic_test.h"
#include "../../routes/dshow/src/PushMpcAuto.h"
#include "../../routes/dshow/src/PushMpcPacing.h"
#include "../../logic/measure/pacing.h"
#include <algorithm>
#include <cmath>
#include <vector>

using namespace pm;

namespace {
constexpr double kMs24 = 41.7083;          // 23.976 fps
constexpr double kMs30 = 33.3667;          // 29.97 fps
constexpr double kRate = 8000.0 / kMs30;   // one on-screen rate for both: 8 x 29.97 (24p at 10x, 30p at 8x)
struct Runner { uint32_t multiplier, plan; };   // the settings fields the helpers read
// one stretch of 1-ms-rounded stamps: span (ms at 1.0x), count, seek at its start, playback rate; at its end the expected
// plan and cur interval and the per-pair k (0 = not checked)
struct Stretch { double ms; int count; bool seek; double rate, plan, cur; int k; };
}  // namespace

LOGIC_MODULE(pacing) {
    // pacing record: lateness = handoff - due (> 0 late); slack = due - ready, < 0 when the picture was ready only after it was due
    const measure::PacingRecord early{ 100, 70, 104 }, readyLate{ 100, 120, 125 };
    CHECK(early.Lateness() == 4 && early.Slack() == 30 && readyLate.Slack() == -20);
    const int vfgCeiling = MaxMultiplier(FgMethod::Vfg, Caps{});
    const double fps24and25[] = { 1000.0 / kMs24, 25.0 };
    const double fps24and30[] = { 1000.0 / kMs24, 1000.0 / kMs30 };
    // BuiltMult: 24p and 25p share no rate up to the ceiling -> 0 (part A); 24p alone at R -> 10
    CHECK_EQ(BuiltMult(kRate, fps24and25, 2, vfgCeiling), 0);
    CHECK_EQ(BuiltMult(kRate, fps24and25, 1, vfgCeiling), 10);
    // PairMult (the submit path's per-pair k): 24p at R needs 10 > ceiling 9 -> 0; no plan -> 0; 30p -> 8; no span -> 0
    CHECK_EQ(PairMult(8, kMs30, kMs24, 9), 0);
    CHECK_EQ(PairMult(0, kMs24, kMs24, vfgCeiling), 0);
    CHECK_EQ(PairMult(8, kMs30, kMs30, vfgCeiling), 8);
    CHECK_EQ(PairMult(8, kMs30, 0, vfgCeiling), 0);
    // PlanMult (m_mult): a per-pair k 10 on plan 8 -> 8; part A (plan 0) = the graph's (3; 0 -> 1); FG fallback 1 -> 1
    CHECK_EQ(PlanMult(10, 8), 8u);
    CHECK_EQ(PlanMult(3, 0), 3u);
    CHECK_EQ(PlanMult(0, 0), 1u);
    CHECK_EQ(PlanMult(1, 8), 1u);
    // ChoiceMultOf: graph 10 over plan 8 = part B (multiplier 8, built 10); plan 0 or graph == plan = part A (built 0). AskMultOf (ToCore's
    // ask, CAD-6) is its inverse (graph == plan asks plan 0); a ceiling below the graph clamps it (9)
    Choice choice;
    const struct { uint32_t graph, plan; int mult, built, ceiling; Runner ask; } inverse[] = { { 10, 8, 8, 10, 16, { 10, 8 } }, { 3, 0, 3, 0, 16, { 3, 0 } },
        { 8, 8, 8, 0, 16, { 8, 0 } }, { 10, 8, 8, 10, 9, { 9, 8 } } };
    for (const auto& v : inverse) { Runner ask{}; ChoiceMultOf(choice, v.graph, v.plan); AskMultOf(ask, choice, v.ceiling); CHECK(choice.multiplier == v.mult && choice.built == v.built && SameAsk(ask, v.ask)); }
    // LivePlanOf: a rewrite keeps part B while the running route varies k live (a raise 10 over live 8 too)
    Runner raise{ 10, 8 };
    LivePlanOf(raise, choice, 8);
    CHECK(raise.multiplier == 10 && raise.plan == 8 && choice.multiplier == 8 && choice.built == 10);
    // LivePlanOf: the route does not vary k live (0) -> part A at the plan's k, settings and choice together
    Runner notLive{ 10, 8 };
    LivePlanOf(notLive, choice, 0);
    CHECK(notLive.multiplier == 8 && notLive.plan == 0 && choice.multiplier == 8 && choice.built == 0);
    // LivePlanOf: plan 0 = ChoiceMultOf, the settings untouched
    Runner partA{ 3, 0 };
    LivePlanOf(partA, choice, 0);
    CHECK(partA.multiplier == 3 && partA.plan == 0 && choice.multiplier == 3 && choice.built == 0);
    // LiveMax as BuiltMult's ceiling: no delivery cap -> 24p+30p part B (10); the battery's 2x cap -> no part B
    CHECK_EQ(BuiltMult(kRate, fps24and30, 2, LiveMax(FgMethod::Vfg, Gpu{}, false, 0)), 10);
    CHECK_EQ(BuiltMult(kRate, fps24and30, 2, LiveMax(FgMethod::Vfg, Gpu{}, false, 2)), 0);
    // LiveMax: native NVIDIA VFG its ceiling; DirectML VFG, Intel VSR and FSR FG 0; PushFlow 4, within the delivery cap
    Gpu rdna4;
    rdna4.family = kRdna4;
    CHECK_EQ(LiveMax(FgMethod::Vfg, Gpu{}, false, 0), MaxMultiplier(FgMethod::Vfg, Gpu{}));
    CHECK_EQ(LiveMax(FgMethod::Vfg, rdna4, false, 0), 0);
    CHECK_EQ(LiveMax(FgMethod::PushFlow, rdna4, false, 0), 4);
    CHECK_EQ(LiveMax(FgMethod::PushFlow, rdna4, false, 3), 3);
    CHECK_EQ(LiveMax(FgMethod::Vfg, Gpu{}, true, 0), 0);
    CHECK_EQ(LiveMax(FgMethod::Fsr, Gpu{}, false, 0), 0);
    // no part B with a 1x cadence (30p and 60p)
    const double fps30and60[] = { 29.97, 59.94 };
    CHECK_EQ(BuiltMult(59.94, fps30and60, 2, 16), 0);
    // SamePlan compares the plan's k; SameAsk the whole request (a refused copy is retried only when it differs)
    CHECK(SamePlan(Runner{ 10, 8 }, Runner{ 10, 8 }));
    CHECK(!SamePlan(Runner{ 10, 8 }, Runner{ 10, 0 }));
    CHECK(SamePlan(Runner{ 8, 8 }, Runner{ 8, 0 }));
    CHECK(SameAsk(Runner{ 10, 8 }, Runner{ 10, 8 }));
    CHECK(!SameAsk(Runner{ 8, 8 }, Runner{ 10, 8 }));
    CHECK(!SameAsk(Runner{ 8, 8 }, Runner{ 8, 0 }));
    // SeenFps: a 0 span is skipped; the rate scales the fps
    double seenFps[2];
    const double spans[] = { kMs24, 0 };
    CHECK_EQ(SeenFps(spans, size_t(2), 2.0, seenFps, 2), size_t(1));
    CHECK(std::fabs(seenFps[0] - 2000.0 / kMs24) < 1e-9);
    // StepTracker::Seen: 1-ms spans snap to the nearest seen cadence, a gap or an in-between span to none
    StepTracker seen;
    seen.seen = { kMs24, kMs30 };
    CHECK(seen.Seen(42.0) == kMs24 && seen.Seen(41.0) == kMs24);
    CHECK(seen.Seen(34.0) == kMs30 && seen.Seen(33.0) == kMs30);
    CHECK(seen.Seen(37.5) == 0 && seen.Seen(83.4) == 0);
    // the per-pair k of a snapped span: 24p at 2x -> 5, 24p -> 10, 30p -> 8
    CHECK_EQ(PairMult(8, kMs30, seen.Seen(21.0 * 2) / 2, vfgCeiling), 5);
    CHECK_EQ(PairMult(8, kMs30, seen.Seen(42.0), vfgCeiling), 10);
    CHECK_EQ(PairMult(8, kMs30, seen.Seen(33.0), vfgCeiling), 8);
    // two close cadences -> the nearest
    seen.seen = { 41.7, 45.0 };
    CHECK(seen.Seen(43.0) == 41.7 && seen.Seen(43.6) == 45.0);
    // FgFitRatio (CAD-4g): A = the pre-4h LearnCosts expression bit for bit (ramp, both max branches); B each k by its own prior/show (pairK 0 -> label 1.4, 8 -> 2.0); < 48 -> 0
    const auto norm = [](int k) { return FgNorm{ k * 0.5, k == 10 ? 9.0 : 2.0 }; };
    std::vector<FgSample> ramp, two;
    for (int i = 0; i < 60; ++i) ramp.push_back({ 8u, 1.0 + i * 0.37 }), two.push_back({ i % 2 ? 0u : 8u, i % 2 ? 14.0 : 10.0 });
    CHECK(FgFitRatio(0, 10, ramp.data(), 60, norm) == std::max(1.0 + 57 * 0.37 - 9.0, (1.0 + 57 * 0.37) * 0.5) / 5.0 && FgFitRatio(8, 10, two.data(), 60, norm) == 2.0 && FgFitRatio(0, 10, two.data(), 60, norm) == 1.4 && FgFitRatio(8, 10, two.data(), 47, norm) == 0);
    // SourceMoved (CAD-4h): fps bit strictly over 3 % off an applied fps (exactly 3 % no; none applied never), seen bit on a count change; CAD-8: 0 and 1 seen are one state
    const struct { double fps; size_t nCad; AppliedSource a; int want; } moved[] = { { 103.0, 1, { 100, 1 }, 0 }, { 103.5, 1, { 100, 1 }, kFpsMoved },
        { 96.5, 2, { 100, 1 }, kFpsMoved | kSeenMoved }, { 50.0, 0, { 0, 1 }, 0 }, { 50.0, 1, { 0, 1 }, 0 } };
    for (const auto& m : moved) CHECK_EQ(SourceMoved(m, m.a), m.want);
    // WindowStepMs (CAD-4i): part B level 0 -> the plan step (R = 8 x 29.97 while 24p plays); part A, level 1, no plan step -> the source step
    const struct { uint32_t plan; int level; double planMs; double want; } win[] = { { 8, 0, kMs30, kMs30 }, { 0, 0, kMs30, kMs24 }, { 8, 1, kMs30, kMs24 }, { 8, 0, 0, kMs24 } };
    for (const auto& w : win) CHECK(WindowStepMs(w.plan, w.level, w.planMs, kMs24) == w.want);
    // the source interval (CAD-3a): cur follows sustained stretches (a 20-step burst kept), plan = the shortest sustained
    // (an 8-step seed replaced, never relaxes, kept over a seek, / rate), one plan change per sequence; S3j: a 12-step 24p
    // burst does not blend into a stuck value. k = the per-pair k at plan 8 x 30p (10 for 24p, 8 for 30p, 5 at 2x)
    const std::vector<std::vector<Stretch>> sequences = {
        { { kMs24, 40, false, 1, kMs24, kMs24, 10 }, { kMs30, 20, false, 1, kMs24, kMs24, 10 }, { kMs24, 60, false, 1, kMs24, kMs24, 10 },
          { kMs30, 120, false, 1, kMs30, kMs30, 8 }, { kMs24, 150, false, 1, kMs30, kMs24, 10 }, { kMs24, 40, true, 1, kMs30, kMs24, 10 },
          { kMs24, 40, false, 2, kMs30 / 2, kMs24 / 2, 5 } },
        { { kMs30, 8, false, 1, kMs30, kMs30, 8 }, { kMs24, 200, false, 1, kMs24, kMs24, 10 } },
        { { kMs24, 64, false, 1, 0, 0, 0 }, { kMs30, 84, false, 1, 0, 0, 0 }, { kMs24, 12, false, 1, 0, 0, 0 }, { kMs30, 320, false, 1, kMs30, kMs30, 8 } },
    };
    for (const auto& sequence : sequences) {
        StepTracker tracker;
        double t = 0;
        double lastPlan = 0;
        int planChanges = 0;
        tracker.Add(0, true, 1.0);
        for (const Stretch& stretch : sequence) {
            for (int i = 0; i < stretch.count; ++i) {
                t += stretch.ms * 1e4 / stretch.rate;
                const long long stamp = (long long)(t + 5000) / 10000 * 10000;
                tracker.Add(stamp, stretch.seek && i == 0, stretch.rate);
                planChanges += lastPlan > 0 && std::fabs(tracker.Plan(1.0) - lastPlan) > 0.15;
                lastPlan = tracker.Plan(1.0);
            }
            const int pairK = PairMult(8, kMs30, tracker.Step(stretch.rate), vfgCeiling);
            CHECK(!stretch.k || pairK == stretch.k);
            CHECK(!stretch.plan || std::fabs(tracker.Plan(stretch.rate) - stretch.plan) < 0.15);
            CHECK(!stretch.cur || std::fabs(tracker.Step(stretch.rate) - stretch.cur) < 0.15);
        }
        CHECK_EQ(planChanges, 1);
    }
    // the input-time check (TS-1, StepTracker::In): one row per input sequence (ms; the first sample flagged as a discontinuity), and
    // which samples must be replaced (shown at the previous output + one step); every other output == its input. Rows: LOCK-R4b i2's
    // real wild sequence -> all but the first on the step grid (the media type's 41.7083 ms: nothing measurable); the largest measured
    // legitimate gap (kMaxGapMs) after 1-ms-rounded 23.976 -> untouched; mixed 24/30 -> untouched; 4 wild times inside 23.976 -> replaced
    // with the first true time after them (its step is from a wild one), then back on the original times
    const auto stamps = [](std::vector<double> v, double ms, int n) { for (int i = 0; i < n; ++i) v.push_back(std::round(v.back() + ms)); return v; };
    const std::vector<double> clean24 = stamps({ 0 }, kMs24, 20);
    std::vector<double> gap = clean24, burst = clean24;
    gap.push_back(gap.back() + StepTracker::kMaxGapMs);
    for (double w : { 69388935484.836, -45689569767.424, 3647220961.003, 0.0, std::round(clean24.back() + 5 * kMs24) }) burst.push_back(w);   // 4 wild, then the true time
    const struct { std::vector<double> ms; std::vector<int> wild; } inputs[] = {
        { { 0, 0, 69388935484.836, -45689569767.424, 3647220961.003, 73036156445.839, -42042348806.421, 7294441922.006, 76683377406.842,
            10941662883.009, 14588883844.012, 83977819328.848 }, { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 } },
        { stamps(gap, kMs24, 20), {} },
        { stamps(stamps({ 0 }, kMs24, 40), kMs30, 40), {} },
        { stamps(burst, kMs24, 10), { 21, 22, 23, 24, 25 } },
    };
    for (const auto& row : inputs) {   // one check per row: the first sample off its expected output (-1 = none), then the count
        StepTracker t;
        long long prevOut = 0;
        int firstOff = -1;
        for (size_t i = 0; i < row.ms.size(); ++i) {
            const long long pts = std::llround(row.ms[i] * 1e4), step = t.base > 0 ? std::llround(t.Step(1.0) * 1e4) : 417083;
            const bool wild = std::count(row.wild.begin(), row.wild.end(), int(i)) > 0;
            const auto out = t.In(pts, true, i == 0, 1.0, 417083);
            if (firstOff < 0 && !(out.replaced == wild && out.pts == (wild ? prevOut + step : pts))) firstOff = int(i);
            prevOut = out.pts;
        }
        CHECK_EQ(firstOff, -1);
        CHECK_EQ(t.replaced, (unsigned long long)row.wild.size());
    }
}
