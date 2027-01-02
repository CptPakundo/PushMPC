// Module "pacing": the cadence and part-B multiplier rules of routes/dshow/src/PushMpcPacing.h and the source interval tracker
// (StepTracker + the input-time check In in logic/measure/step.h, LiveMax in routes/dshow/src/PushMpcAuto.h). Pure helpers only: no Decide, no filter, no GPU (moved from
// routes/dshow/tools/auto_test.cpp's CAD-3a / 3b2 row, CAD-4e). Each CHECK carries its intent as the comment above it.
#include "logic_test.h"
#include "step_seq.h"
#include "../../logic/auto/decide.h"
#include "../../logic/measure/step.h"
#include "../../routes/dshow/src/PushMpcPacing.h"
#include "../../platform/core/core_film.h"   // FgFitRatio
#include "../../routes/dshow/src/input_facts.h"
#include "../../logic/measure/pacing.h"
#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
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
// HeldShareNet (P376, the held-on-time rule's safety net): win d= h= [n=] a window's delivered and held frames -> 1 when the net turned. Field: active
SeqSubject NetSubject()
{
    const auto net = std::make_shared<HeldShareNet>();
    SeqSubject r;
    r.name = [](const std::string&, double&) { return false; };
    r.ops["win"] = [net](SeqArgs& a) { const uint64_t d = uint64_t(a.Num("d")), h = uint64_t(a.Num("h")); return std::string(net->Window(d, h) ? "1" : "0"); };
    r.fields = { { "active", [net] { return double(net->active); } } };
    return r;
}
}  // namespace

LOGIC_MODULE(pacing) {
    // the pacing record (logic/measure/pacing.h), one run: late = handoff - due, slack = due - ready, wait = ready - asked; what is not known
    // (kNo) stays not known. Times in ms after t0; one refresh = 16.7 ms; since = the last resume or seek
    constexpr double kNo = -1e9;
    const struct { double since, due, asked, ready, handoff, late, slack, wait; } feed[] = {
        { 0, 100, 80, 90, 100, 0, 10, 10 },                          // on time
        { 0, 116.7, 90, 100, 133.4, 16.7, 16.7, 10 },                // handed over one refresh late, finished in time
        { 0, 133.4, 110, 150.1, 150.1, 16.7, -16.7, 40.1 },          // finished one refresh after it was due
        { 0, kNo, 150, 140, 151, kNo, kNo, -10 },                    // the due time is not known
        { 5000, 5010, kNo, 160, 5010, 0, kNo, kNo },                 // a pause: finished before it, so the pause is not slack
        { 6000, 6020, 5990, 6010, 6020, 0, 10, kNo },                // a seek: asked for before it, finished after it
        { 6000, 6028.3, 6012.1, 6020, 6028.3, 0, 8.3, 7.9 },         // twice the speed: half the step, nothing late
        { 6000, kNo, kNo, kNo, 6030, kNo, kNo, kNo } };              // only the hand-off is known
    pm_pacing_run run{};
    int firstOff = -1;
    for (const auto& f : feed) {
        const auto at = [](double ms) { return ms == kNo ? int64_t(0) : int64_t(1000000 + std::llround(ms * 1e4)); };
        const auto is = [](double got, double want) { return want == kNo ? std::isnan(got) : std::fabs(got - want) < 1e-6; };
        run.since = at(f.since);
        const pm_pacing p = pm_pacing_note(&run, { .due = at(f.due), .asked = at(f.asked), .ready = at(f.ready), .handoff = at(f.handoff) });
        if (firstOff < 0 && !(is(pm_pacing_late(p), f.late) && is(pm_pacing_slack(p), f.slack) && is(pm_pacing_wait(p), f.wait))) firstOff = int(&f - feed);
    }
    CHECK_EQ(firstOff, -1);
    CHECK_EQ(PacingText(run), "pacing: 8 pictures handed over; late 2 of 6 (worst 16.7 ms), finished after the due time 1 of 5; "
                              "the player waited for 4 of 5 (17.00 ms on average); time on screen known for 0");
    CHECK_EQ(PacingText({}), "pacing: 0 pictures handed over; due time not known; request time not known; time on screen known for 0");
    // a film behind its clock (measure::CatchUp), 24 pictures a second, 20 s of them: the clock is `late` ms ahead of the picture that comes now, behind `waited` ms without one, and gives a picture every
    // `each` ms. stands: so soon the clock begins to stand, for as long as it is ahead (a sound renderer's, whose sound goes on with the packet that came now); none: it runs on
    constexpr double kNone = 1e9, kCoarse = 10;   // the clock gives a new time every 10 ms, as Windows' sound renderer does: what it is behind in between is no standing
    const struct { double late, waited, each, stands; int skippedMost; double behind, ends; } films[] = {   // behind: the most it is behind the clock; ends: and in the end
        { 0, 40, 41.7, kNone, 0, 0, 0 },             // on time
        { 300, 40, 3, kNone, 9, 0, 0 },              // it has the pictures ready: back on the clock within moments
        { 5000, 40, 3, kNone, 140, 0, 0 },           // ... also from far
        { 5000, 40, 41.7, kNone, 25, 5125, 5125 },   // they come as they play: shown, and the film stays behind
        { 5000, 40, 40, kNone, 26, 5125, 5125 },     // ... and a little faster: not worth a minute without pictures
        { 3000, 3300, 3, 20, 0, 3125, 0 },           // a hole with sound in it, the source ready again: nothing is skipped, and the film plays as the sound does
        { 8000, 8300, 3, 37, 0, 8125, 0 },
        { 8000, 8300, 41.7, 37, 6, 8125, 0 },        // ... and where it gives pictures no faster than they play; a hitch of 130 ms at 2.5 s is one like any other, though the clock stands
        { 3000, 3300, 3, 400, 0, 3125, 0 },          // ... also where its sound comes a good while behind the picture
        { 3000, 3300, 3, kNone, 90, 3125, 0 },       // a hole without sound: the film goes to the clock
    };
    for (const auto& f : films) {
        measure::CatchUp c; const int64_t step = 417083; const bool sound = f.stands < kNone; double real = 0, shown = 0, most = 0, apart = 0, still = 0; int skipped = 0;
        const auto units = [](double ms) { return int64_t(ms * 1e4); }; const auto clock = [&](double r) { r = std::floor(r / kCoarse) * kCoarse; return units(r < f.stands ? f.late + r : std::max(f.late + f.stands, r)); }; const auto behind = [&] { return double(c.Behind(clock(real), units(real))) / 1e4; };
        for (int i = 0; i < 480; ++i) {
            const double pts = i * 41.7083; real = std::max(real, i * f.each + (sound && i >= 60 && i < 64 ? 130 : 0)); while (double(clock(real)) / 1e4 - behind() < pts - 2 * 41.7083) real += 1;   // read two pictures ahead at most
            if (c.Skip(clock(real), units(real), units(i ? 1 : f.waited), units(pts), step)) { ++skipped; continue; }
            most = std::max(most, behind()); double at = real; while (double(clock(at)) / 1e4 - double(c.Behind(clock(at), units(at))) / 1e4 < pts) at += 1;
            still = std::max(still, at - shown); shown = at; if (sound && at > 3000) apart = std::max(apart, std::fabs(at - pts));   // the sound plays `at` now
        }
        CHECK_MSG(skipped <= f.skippedMost && std::fabs(most - f.behind) < 60 && std::fabs(behind() - f.ends) < 100, "%.0f ms behind, a picture every %.1f ms, the clock stands %s: %d skipped, %.0f ms behind at most, %.0f in the end", f.late, f.each, sound ? "for the sound" : "never", skipped, most, behind());
        CHECK_MSG(!sound || (apart < 50 && still < 800), "%.0f ms behind, a picture every %.1f ms: from 3 s on %.0f ms from the sound at most, %.0f ms without a new picture", f.late, f.each, apart, still);
    }
    const int vfgCeiling = MaxMultiplier(FgMethod::Vfg, Caps{});
    // input type facts (input_facts.h, e04b option b: connect = the defaults + the stream's rule). Edge 1: one ratio number keeps
    // the last ratio (none after the reset); edge 2: colour at connect is a change from none (the connect caller does not react);
    // frame time kept when absent, colour 0 when its present bit is off
    const InputFacts oneRatio = InputFactsOf({}, { 0, 0, 16, 0, 1920 }), hdr = InputFactsOf({}, { 400000, kColourInfoPresent | 0x1000, 16, 9, 3840 });
    CHECK(oneRatio.arX == 0 && oneRatio.arY == 0 && oneRatio.atpf == kFrame24p && oneRatio.stride == 1920);
    CHECK(hdr.ctrl != InputFacts{}.ctrl && hdr.atpf == 400000 && hdr.arY == 9 && InputFactsOf(hdr, { 0, 0x1000, 0, 0, 3840 }).atpf == 400000);
    CHECK(InputFactsOf(hdr, { 0, 0x1000, 0, 0, 3840 }).ctrl == 0 && InputFactsOf(hdr, { 0, 0x1000, 0, 0, 3840 }).arX == 16);
    // ... another picture: its ratio is its own, and what changed is named
    const InputFacts sd = InputFactsOf(hdr, { 0, hdr.ctrl, 0, 0, 1440, 1440, 1080, 1440, 1080 }); const InputChange turned = InputChangeOf(hdr, sd), same = InputChangeOf(sd, sd), flat = InputChangeOf(sd, InputFactsOf(sd, { 0, hdr.ctrl, 4, 3, 1440, 1440, 1080, 1440, 1080 }));
    CHECK(!sd.arX && sd.w == 1440 && turned.picture && turned.shape && !turned.colour && !same.picture && !same.shape && !same.colour && !flat.picture && flat.shape);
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
    CHECK_EQ(BuiltMult(kRate, fps24and30, 2, LiveMax(LiveCeiling(FgMethod::Vfg, Gpu{}), Gpu{}, false, 0)), 10);
    CHECK_EQ(BuiltMult(kRate, fps24and30, 2, LiveMax(LiveCeiling(FgMethod::Vfg, Gpu{}), Gpu{}, false, 2)), 0);
    // LiveMax: native NVIDIA VFG its ceiling; DirectML VFG, Intel VSR and FSR FG 0; PushFlow 4, within the delivery cap
    Gpu rdna4;
    rdna4.family = kRdna4;
    CHECK_EQ(LiveMax(LiveCeiling(FgMethod::Vfg, Gpu{}), Gpu{}, false, 0), MaxMultiplier(FgMethod::Vfg, Gpu{}));
    CHECK_EQ(LiveMax(LiveCeiling(FgMethod::Vfg, rdna4), rdna4, false, 0), 0);
    CHECK_EQ(LiveMax(LiveCeiling(FgMethod::PushFlow, rdna4), rdna4, false, 0), 4);
    CHECK_EQ(LiveMax(LiveCeiling(FgMethod::PushFlow, rdna4), rdna4, false, 3), 3);
    CHECK_EQ(LiveMax(LiveCeiling(FgMethod::Vfg, Gpu{}), Gpu{}, true, 0), 0);
    CHECK_EQ(LiveMax(LiveCeiling(FgMethod::Fsr, Gpu{}), Gpu{}, false, 0), 0);
    // a pair's span (P71): inside a pair its own; before the first timestamp, after the last or over a gap of more than 1 s: not known (0)
    const std::map<int64_t, int> sent{ { 0, 0 }, { 417083, 0 }, { 20000000, 0 } };
    CHECK(PairSpan100ns(sent, 100000) == 417083 && PairSpan100ns(sent, 417083) == 0 && PairSpan100ns(sent, -5) == 0 && PairSpan100ns(sent, 30000000) == 0);
    // a log gate: at most one line per 5 s, the held-back ones counted once
    LogGate gate; const bool lines[] = { gate.Allow(0, 5000), gate.Allow(1000, 5000), gate.Allow(4999, 5000), gate.Allow(5000, 5000) };
    CHECK(lines[0] && !lines[1] && !lines[2] && lines[3] && gate.TakeHeld() == 2 && gate.TakeHeld() == 0);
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
    // PairOf: one on-screen rate (8 x 30p) over 24p, a gap of two 24p pictures (keeps the last), 30p, a cut in the time line, 24p; part A says 0
    double last = 0;
    const struct { double spanMs; int k; } walk[] = { { 42.0, 10 }, { 83.4, 10 }, { 33.0, 8 }, { 0, 8 }, { 42.0, 10 } };
    for (const auto& w : walk) {
        const PairPlan p = PairOf(last, seen, w.spanMs, 1.0, 8, kMs30, vfgCeiling);
        CHECK_EQ(p.k, w.k);
        CHECK(std::fabs(p.rate - kRate) < 0.01 && std::fabs(p.k * 1000.0 / p.stepMs - p.rate) < 0.5);
    }
    CHECK_EQ(PairOf(last, seen, 42.0, 1.0, 0, kMs30, vfgCeiling).k, 0);
    // SourcePace (mpv, the bridge): nothing until a second cadence is sustained; then Auto is asked with both, at the faster one's rate; the pair's
    // count after it, a repeated picture is no new one, a cut keeps the last count; cadences no one rate fits: the host's own choice stands
    {
        struct Ask { double fps = 24; size_t nCad = 0; double cad[4] = {}; };
        struct Say { int multiplier = 5, built = 0; };
        const auto fits = [](const Ask& a) { return a.nCad == 2 && std::fabs(a.fps - 30) < 0.1 ? Say{ 4, 5 } : Say{}; };
        SourcePace p; double t = 0;
        const auto feed = [&](double fps, int n) { for (int i = 0; i < n; ++i) { p.Feed(std::llround(t) * 10000, false, 24); t += 1000.0 / fps; } };
        feed(24, 110);
        CHECK(!p.Moved() && PlanOf(p.Decide(Ask{}, fits)) == 0 && p.Next(0, 5) == 0);
        feed(30, 110);
        CHECK(p.Moved() && p.Decide(Ask{}, fits).built == 5 && p.Decide(Ask{}, [](const Ask& a) { return Say{ int(a.fps) }; }).multiplier == 24);
        p.Take();
        CHECK(!p.Moved() && p.Next(4, 5) == 4 && p.Nominal(24, 4, 5) == 5 && p.Nominal(30, 4, 5) == 4 && p.Nominal(24, 0, 5) == 5);
        feed(24, 2);   // the pair ending at the first is still 30p's
        CHECK_EQ(p.Next(4, 5), 5);
        p.Feed(p.steps.last, false, 24);
        CHECK_EQ(p.Next(4, 5), 5);
        p.Feed(0, true, 24);
        CHECK(p.Next(4, 5) == 5 && !p.Moved());
    }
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
    // the held-on-time rule (P370 / P374, AdmissionLateGenerated beside the old rule) at 8x 23.976 (a frame is late from 2.6 ms) on 240 Hz:
    // late at the Deliver call, after it, the refresh read (0 = not yet) -> counted by the old rule, by the admission
    using measure::LateGenerated; using measure::AdmissionLateGenerated; using measure::LateReal;
    const int64_t step24 = 417083, r240 = 41666;
    const struct { const char* id; int64_t atStart, after, refresh; bool old, counted; } lateRows[] = {
        { "on time, no hold: by neither", 0, 10000, r240, false, false }, { "on time at the hand-over, held one refresh: the old rule alone", 5000, 5000 + r240, r240, true, false },
        { "a 3-refresh stall counts", 5000, 5000 + 3 * r240, r240, true, true }, { "late at the hand-over counts", 30000, 40000, r240, true, true },
        { "refresh not read: the old rule", 5000, 5000 + r240, 0, true, true }, { "a hold of 1.5 refreshes is none", 0, r240 + r240 / 2, r240, true, false },
        { "one 100 ns more is a stall", 0, r240 + r240 / 2 + 1, r240, true, true }, { "a long hold that ends on time: by neither (never more than the old rule)", -50000, 20000, r240, false, false },
    };
    for (const auto& w : lateRows) {
        const bool ok = LateGenerated(w.after, step24, 8) == w.old && AdmissionLateGenerated(w.atStart, w.after, step24, 8, w.refresh) == w.counted;
        if (!ok) std::printf("  pacing: held on time: %s\n", w.id);
        CHECK(ok);
    }
    // and never a frame the old rule does not count: 4 refreshes x 101 starts x 201 holds x 3 multipliers
    const auto never = [&] {
        for (int64_t rf : { int64_t(0), r240, int64_t(69444), int64_t(166833) }) for (int64_t s0 = -50000; s0 <= 50000; s0 += 1000) for (int64_t h = 0; h <= 200000; h += 1000)
            for (uint32_t mm : { 2u, 5u, 8u }) if (AdmissionLateGenerated(s0, s0 + h, step24, mm, rf) && !LateGenerated(s0 + h, step24, mm)) return false;
        return true;
    };
    CHECK(never());
    // the rule is on unless PUSHMPC_TEST_HOLD_EXEMPT is exactly 0
    for (const char* on : { (const char*)nullptr, "", "1", "00", "0 " }) CHECK(HoldExemptFromEnv(on));
    CHECK(!HoldExemptFromEnv("0"));
    const std::string netOn = "win d=60 h=19 n=11 ?0; win d=60 h=19 ?1; want active=1";
    const SeqRow nets[] = {
        { "net", "on after 12 windows in a row over 30 % held, not after 11", netOn, "" },
        { "net", "a broken run never turns it on", "win d=60 h=19 n=11; win d=60 h=18; win d=60 h=19 n=11 ?0", "active=0" },
        { "net", "exactly 30 % never turns it on", "win d=60 h=18 n=30 ?0", "active=0" },
        { "net", "under 8 delivered never turns it on", "win d=7 h=7 n=30 ?0", "active=0" },
        { "net", "off after 8 windows in a row at or under 30 %; a high one starts the count over", netOn + "; win d=60 h=10 n=7 ?0; win d=60 h=40 ?0; win d=60 h=10 n=7 ?0; want active=1; win d=60 h=10 ?1", "active=0" },
    };
    SeqRows(lt_counts_, "pacing", { { "net", NetSubject } }, nets, __FILE__, __LINE__);
    // the late rules by each output's own pair (PairSpan100ns, P71) beside the median step. The pair's span in 23.976 material is the median
    // within 100 ns, with 1 ms timestamps within 1 ms; in a 24 / 30 mix (33.4 and 41.7 ms pairs, median 33.4) at 4x an output is late by its
    // own slot: 0.45 of it is in time, 1.1 is late, a real frame 0.95 late is in time; the counts over 299 pairs, and the median rule's
    std::map<int64_t, int> cfr, mkv, vfr;
    for (int i = 0; i < 240; ++i) { const int64_t p = int64_t(i) * 10000000 * 1001 / 24000; cfr[p] = 0; mkv[(p + 5000) / 10000 * 10000] = 0; }
    int64_t at = 0;
    for (int i = 0; i < 300; ++i) { vfr[at] = 0; at += i % 5 < 3 ? 333667 : 417083; }
    const auto offMedian = [&](const std::map<int64_t, int>& m) { int64_t most = 0; for (auto i = m.begin(); std::next(i) != m.end(); ++i) most = std::max<int64_t>(most, std::llabs(PairSpan100ns(m, i->first + 1) - step24)); return most; };
    CHECK(offMedian(cfr) <= 1 && offMedian(mkv) <= 10000);
    const struct { const char* id; double late; bool gen; int own, median; } mixed[] = { { "generated, 0.45 of the slot", 0.45, true, 0, 357 }, { "generated, 1.1", 1.1, true, 897, 897 }, { "real, 1.1", 1.1, false, 299, 299 }, { "real, 0.95", 0.95, false, 0, 119 } };
    for (const auto& w : mixed) {
        int own = 0, median = 0;
        for (auto i = vfr.begin(); std::next(i) != vfr.end(); ++i) for (int k = w.gen ? 1 : 0; k < (w.gen ? 4 : 1); ++k) {
            const int64_t span = std::next(i)->first - i->first, mine = PairSpan100ns(vfr, i->first + span * k / 4), late = int64_t(w.late * double(w.gen ? span / 4 : span));
            own += w.gen ? LateGenerated(late, mine, 4) : LateReal(late, mine); median += w.gen ? LateGenerated(late, 333667, 4) : LateReal(late, 333667);
        }
        if (own != w.own || median != w.median) std::printf("  pacing: own pair: %s: %d, median rule %d\n", w.id, own, median);
        CHECK(own == w.own && median == w.median);
    }
    // R3, the Deliver lead from the exact refresh of the window's display (half a period - 0.4 ms; moved from auto_test, R-c05g1)
    const struct { double hz; int us; } lead[] = { { 60.0, 7933 }, { 60000.0 / 1001.0, 7941 }, { 240.016, 1683 }, { 144.0, 3072 },
        { 0, 7933 }, { std::nan(""), 7933 }, { 1.0, 7933 }, { 1e9, 0 } };   // no rate read (0, not a number, 1 Hz) = 60 Hz; never below 0
    for (const auto& l : lead) CHECK_EQ(LeadUsFor(l.hz), l.us);
}
