// Module "learned": the learned-cost store (routes/dshow/src/PushMpcLearned.h) as one table of session sequences. A row: the
// store's start values, then steps; a step runs sessions as the filter does (BeginSession, LoadBench + LoadCosts, SaveSession
// with the step's measured values, RecordBench when it holds a speed test run {first, next, rebuild} ms for every tier), then
// compares per name the store's saved text and the value its readers load at that session ("" = the prior). Measured names
// are taken only by the store's own slot names (learned::Slots); any other counts as not taken.
// Code CHECKs where a table cannot hold the answer (C05-3): Decide over a run of sessions against the old rule (the saved value
// = the last session's), the model-3 subkey and Reset, the in-session rest split (LearnRest) and Decide's measured sign hold.
// ReadSaved, the reader of a host that does not learn (routes/vapoursynth autopick.h): a known answer over every slot at its lower bound.
#include "logic_test.h"
#include "../../logic/auto/step/plan.h"   // Decide, LearnRest
#include "../../logic/measure/frame_time.h"
#include "../../routes/dshow/src/PushMpcLearned.h"
#include <cmath>
#include <cstdio>
#include <tuple>

pm::Gpu PlanGpu(const char* id);   // plan_grid.cpp: a row's GPU from the one capability table

namespace {
using namespace pm;
using Map = learned::Values;
using Measured = std::map<std::wstring, double>;
struct Step { Measured measured; Map want; int sessions = 1; bool again = false; std::vector<double> bench; };
Step Again(Measured m, Map w) { return { m, w, 1, true }; }   // the same session saved once more (a periodic save)
Step Bench(std::vector<double> b, Map w, int n = 1) { return { {}, w, n, false, b }; }
struct Row { const char* id; Map start; std::vector<Step> steps; };
const Row kRows[] = {
    { "slower3", {}, { { { { L"FgScale3", 1.0 } }, { { L"FgScale3", L"1.0000" } } }, { { { L"FgScale3", 3.0 } }, { { L"FgScale3", L"1.0000" } } }, { { { L"FgScale3", 3.0 } }, { { L"FgScale3", L"3.0000" } }, 2 }, { { { L"FgScale3", 0.9 } }, { { L"FgScale3", L"0.9000" } } }, Again({ { L"FgScale3", 1.1 } }, { { L"FgScale3", L"1.1000" }, { L"FgScale3.h", L"3:3.0000;4:3.0000;5:1.1000" } }) } },
    { "untrusted", {}, { { { { L"FgScale3", 2.0 } }, { { L"FgScale3", L"" } } } } },
    { "expiry", {}, { { { { L"FgScale3", 0.5 } }, {}, 3 }, { {}, { { L"FgScale3", L"0.5000" } }, 19 }, { {}, { { L"FgScale3", L"" } } } } },
    { "text", { { L"Session", L"9" }, { L"FgScale1.h", L"7:1.2500;9:0.5000" } }, { { {}, { { L"FgScale1.h", L"7:1.2500;9:0.5000" }, { L"FgScale1", L"0.5000" } } } } },
    { "speed", {}, { Bench({ 6, 4, 1 }, { { L"PfFirst1", L"6.000" }, { L"PfRebuild1", L"1.000" } }), { {}, {}, 9 }, Bench({ 5, 4, 1 }, { { L"PfFirst1", L"5.000" } }), { {}, {}, 9 }, Bench({ 9, 4, 1 }, { { L"PfFirst1", L"5.000" } }), { {}, {}, 39 }, Bench({ 9, 4, 1 }, { { L"PfFirst1", L"5.000" } }) } },
    { "signs", {}, { { { { L"Signs4kMs", 2.40 } }, { { L"Signs4kMs", L"" } }, 2 }, { { { L"Signs4kMs", 2.40 } }, { { L"Signs4kMs", L"2.4000" } } } } },
    { "oldkey", { { L"Gpu", L"gpu" }, { L"Model", learned::kModel }, { L"Base4kMs.h", L"1:0.6000;2:0.6000;3:0.6000" }, { L"Base4kMs", L"0.6000" } }, { { {}, { { L"Base4kMs", L"0.6000" }, { L"Signs4kMs", L"" } } } } },
    // P333: nothing measured = the prior; an anime value is trusted from the first session that measured it, slower than the prior too
    // (GPU p95 8.272 ms at 1920x1040), and a faster later session lowers it at once; the next session, measuring nothing, loads it
    { "anime", {}, { { {}, { { L"AnimeSr-artcnn-c4f32", L"" } } }, { { { L"AnimeSr-artcnn-c4f32", 8.272 / 1.9968 } }, { { L"AnimeSr-artcnn-c4f32", L"4.1426" } } }, { { { L"AnimeSr-artcnn-c4f32", 6.0 / 1.9968 } }, { { L"AnimeSr-artcnn-c4f32", L"3.0048" } } }, { {}, { { L"AnimeSr-artcnn-c4f32", L"3.0048" } } } } },
    // W4e: the NR value keeps its measured work size, paired by session with the value Resolve picks (not the lowest size); an older key
    // (value history only) loads without a size. W4d: the 8 NrMpx slots, each its own value: at / below the prior per Mpx trusted at once, above it not
    { "nrsize", {}, { { { { L"NrMpx-1080-t0", 1.5 / 0.9216 }, { L"NrAtMpx-1080-t0", 0.9216 } }, { { L"NrMpx-1080-t0", L"1.6276" }, { L"NrAtMpx-1080-t0", L"0.9216" } } }, { { { L"NrMpx-1080-t0", 1.0 }, { L"NrAtMpx-1080-t0", 2.0736 } }, { { L"NrMpx-1080-t0", L"1.0000" }, { L"NrAtMpx-1080-t0", L"2.0736" } } } } },
    { "nrold", { { L"Session", L"1" }, { L"NrMpx-1080-t0.h", L"1:1.6276" } }, { { {}, { { L"NrMpx-1080-t0", L"1.6276" }, { L"NrAtMpx-1080-t0", L"" } } } } },
    { "nrslots", {}, { { { { L"NrMpx-1080-t0", 1.2 }, { L"NrMpx-1080-t1", 1.1 }, { L"NrMpx-1440-t0", 3.0 }, { L"NrMpx-1440-t1", 1.25 }, { L"NrMpx-2160-t0", 1.4 }, { L"NrMpx-2160-t1", 1.5 }, { L"NrMpx-4320-t0", 1.6 }, { L"NrMpx-4320-t1", 1.3 } },
        { { L"NrMpx-1080-t0", L"1.2000" }, { L"NrMpx-1080-t1", L"1.1000" }, { L"NrMpx-1440-t0", L"" }, { L"NrMpx-1440-t0.h", L"1:3.0000" }, { L"NrMpx-1440-t1", L"1.2500" }, { L"NrMpx-2160-t0", L"1.4000" }, { L"NrMpx-2160-t1", L"1.5000" }, { L"NrMpx-4320-t0", L"1.6000" }, { L"NrMpx-4320-t1", L"1.3000" } } } } },
};
struct Sim { Map v; std::map<int, double> old; std::vector<Choice> starts, startsOld; int lowered = 0, loweredOld = 0; };   // lowered: stepped down in-session
bool Same(const Choice& a, const Choice& b) { return a.fgMethod == b.fgMethod && a.fgQuality == b.fgQuality && a.multiplier == b.multiplier && a.sr == b.sr && a.srLevel == b.srLevel; }
const Display kDisp{ L"4K 240", 239.96, 3840, 2160, false };
const Source kFilm{ 1920, 1080, 23.976, false, 0.5 };
// one session as the filter runs it: Decide at the start; the running key measured at the card's true ratio x this session's load,
// Decide again in-session until it stays; then the new rules save it (SaveSession), the old rule keeps the last value
void Session(Sim& s, const Gpu& g, double load, double ratio, const Source& src = kFilm) {
    auto run = [&](Costs c, std::map<int, double>& measured, int& lowered) {
        Choice ch = Decide({}, src, kDisp, c, g);
        const Choice start = ch;
        for (int step = 0; step < 6 && ch.multiplier >= 2; ++step) {
            const int k = FgKeyOf(ch.fgMethod, ch.fgQuality);
            measured[k] = c.fgScale[k] = ratio * load; c.fgLearned[k] = true;
            const Choice next = Decide({}, src, kDisp, c, g);
            if (Same(next, ch)) break;
            ch = next;
        }
        lowered += ch.multiplier < start.multiplier || ch.fgQuality < start.fgQuality;
        return start;
    };
    const uint32_t sid = learned::BeginSession(s.v);
    Costs c; learned::LoadBench(s.v, sid, c); ApplyMeasuredCard(c); learned::LoadCosts(s.v, sid, c);
    std::map<int, double> m; s.starts.push_back(run(c, m, s.lowered));
    Measured named; for (auto& [k, x] : m) named[std::format(L"FgScale{}", k)] = x;
    learned::SaveSession(s.v, sid, named, c);
    Costs o; for (auto& [k, x] : s.old) { o.fgScale[k] = x; o.fgLearned[k] = true; }
    std::map<int, double> mo; s.startsOld.push_back(run(o, mo, s.loweredOld));
    for (auto& [k, x] : mo) s.old[k] = x;
}
}  // namespace

LOGIC_MODULE(learned) {
    int failed = 0, notTaken = 0;
    for (const Row& r : kRows) {
        Map v = r.start;
        uint32_t sid = 0;
        int at = 0, bad = 0;
        for (const Step& s : r.steps) {
            ++at;
            Costs names;
            for (const auto& m : s.measured) {   // a slot's own name, or an NR slot's paired work size (NrAtMpx)
                bool slot = false;
                for (const auto& sl : learned::Slots(names)) { int i = 0, t = 0; slot = slot || sl.name == m.first || (learned::NrSlotOf(names, sl.v, i, t) && NrAtSlotName(i, t != 0) == m.first); }
                notTaken += !slot;
            }
            for (int i = 0; i < s.sessions; ++i) {
                if (!s.again) sid = learned::BeginSession(v);
                Costs c; learned::LoadBench(v, sid, c); learned::LoadCosts(v, sid, c);
                learned::SaveSession(v, sid, s.measured, c);
                if (!s.bench.empty()) { const double f[3] = { s.bench[0], s.bench[0], s.bench[0] }, n[3] = { s.bench[1], s.bench[1], s.bench[1] }, b[3] = { s.bench[2], s.bench[2], s.bench[2] }; learned::RecordBench(v, sid, f, n, b); }
            }
            // what the readers load at this session: the slots by their own names, the speed test per tier ("" = the prior)
            Costs c; Map loaded; learned::LoadBench(v, sid, c); const int counted = learned::LoadCosts(v, sid, c);
            const bool bench = c.pfBenched; int slots = 0;   // the count the filter logs: the slots loaded (an NR slot's work size is no value of its own)
            for (const auto& sl : learned::Slots(c)) {
                if (sl.flag ? *sl.flag : *sl.v >= 0) { loaded[sl.name] = std::format(L"{:.4f}", *sl.v); ++slots; }
                if (int i = 0, t = 0; learned::NrSlotOf(c, sl.v, i, t) && c.nrAtMpx[i][t] > 0) loaded[NrAtSlotName(i, t != 0)] = std::format(L"{:.4f}", c.nrAtMpx[i][t]);
            }
            if (counted != slots) { ++bad; std::printf("  learned row %s step %d: %d values counted, %d loaded\n", r.id, at, counted, slots); }
            using Tier = std::tuple<const wchar_t*, double, bool>;
            for (int t = 0; t < 3; ++t) for (const auto& [n, x, ok] : { Tier{ L"PfFirst", c.pfFirst[t], bench }, Tier{ L"PfNext", c.pfNext[t], bench }, Tier{ L"PfRebuild", c.pfRebuild[t], c.pfRebuildBenched } })
                if (ok) loaded[std::format(L"{}{}", n, t)] = std::format(L"{:.3f}", x);
            for (const auto& [name, want] : s.want) {   // a value: saved and loaded alike; a history (.h): its saved text
                const std::wstring got = learned::Get(v, name), load = name.ends_with(L".h") ? want : learned::Get(loaded, name);
                if (got != want || load != want) { ++bad; std::printf("  learned row %s step %d: %ls saved \"%ls\", loaded \"%ls\", want \"%ls\"\n", r.id, at, name.c_str(), got.c_str(), load.c_str(), want.c_str()); }
            }
        }
        failed += bad > 0;
    }
    std::printf("  learned sessions: %d rows (%d failed), %d names not taken\n", int(std::size(kRows)), failed, notTaken);
    CHECK_EQ(failed, 0);
    CHECK_EQ(notTaken, 0);
    const Gpu g = [] { Gpu x = PlanGpu("rtx50"); x.name = L"NVIDIA GeForce RTX 5090"; return x; }();
    {   // a loaded session between clean ones: the next clean session picks what it picked before; the old rule starts it lowered
        Sim s; Session(s, g, 1.0, 1.0); Session(s, g, 1.0, 1.0); Session(s, g, 2.5, 1.0);
        for (int i = 0; i < 4; ++i) Session(s, g, 1.0, 1.0);
        bool back = true; for (size_t i = 3; i < s.starts.size(); ++i) back = back && Same(s.starts[i], s.starts[1]);
        CHECK(back);
        CHECK(!Same(s.startsOld[3], s.startsOld[1]));
    }
    {   // loaded sessions in a row are how the card does then: saved slower; 22 clean ones bring the pick back (unused keys expire)
        Sim s; Session(s, g, 1.0, 1.0);
        for (int i = 0; i < 4; ++i) Session(s, g, 2.5, 1.0);
        CHECK(!Same(s.starts.back(), s.starts[0]));
        for (int i = 0; i < 22; ++i) Session(s, g, 1.0, 1.0);
        CHECK(Same(s.starts.back(), s.starts[0]));
    }
    {   // a genuinely slower card (every key 1.6x the prior): converges by session 7 to the pick its true costs give, then stays
        Sim s; for (int i = 0; i < 12; ++i) Session(s, g, 1.0, 1.6);
        Costs ideal; for (int k = 0; k < kFgKeys; ++k) { ideal.fgScale[k] = 1.6; ideal.fgLearned[k] = true; }
        int firstStable = -1;
        for (int i = 0; i < 12 && firstStable < 0; ++i) { bool rest = true; for (int j = i; j < 12; ++j) rest = rest && Same(s.starts[j], s.starts[i]); if (rest) firstStable = i; }
        CHECK(firstStable >= 0 && firstStable <= 6 && Same(s.starts.back(), Decide({}, kFilm, kDisp, ideal, g)));
    }
    {   // mixed content: two files alternate on one key with true ratios 0.85 / 1.35: in-session step-downs at most the old rule's + 1
        Sim s; const Source b{ 1280, 720, 23.976, false, 0.5 };
        for (int i = 0; i < 12; ++i) Session(s, g, 1.0, i % 2 ? 1.35 : 0.85, i % 2 ? b : kFilm);
        CHECK(s.lowered <= s.loweredOld + 1);
    }
    {   // steady unloaded input: the old rule's picks (at/above the priors in every session; slower from the 4th session on)
        Sim fast, slow; for (int i = 0; i < 8; ++i) { Session(fast, g, 1.0, 0.85); Session(slow, g, 1.0, 1.25); }
        bool sameFast = true, sameSlow = true;
        for (size_t i = 0; i < fast.starts.size(); ++i) sameFast = sameFast && Same(fast.starts[i], fast.startsOld[i]);
        for (size_t i = 3; i < slow.starts.size(); ++i) sameSlow = sameSlow && Same(slow.starts[i], slow.startsOld[i]);
        CHECK(sameFast);
        CHECK(sameSlow);
    }
    {   // model 3 values go to the subkey model3 (kept); model 4 starts over; nothing to keep on model 4 or in an empty key
        Map v; v[L"Gpu"] = L"x"; v[L"Model"] = L"3"; v[L"FgScale3"] = L"2.000";
        const Map before = v;
        CHECK(learned::OldModelKey(v) == L"model3");
        learned::Reset(v, L"x");
        CHECK(v.count(L"FgScale3") == 0 && learned::Get(v, L"Model") == learned::kModel && learned::OldModelKey(v).empty() && learned::OldModelKey(before) == L"model3");
        CHECK(learned::OldModelKey(Map{}).empty());
    }
    {   // a graph whose colour and conversions take 0.6 ms at 4K on a card of factor 2, at 1440p with the deband on: the deband's pass is in the account but not in
        // the graph's part, so the rest teaches 0.6, the guard's test taken off and nothing else; without frame generation there is no guard
        Costs c; c.card = 2; const double pix = Pix(2560, 1440), base = 0.6 * pix * c.card, guard = c.guardScore * c.card, deband = DebandCost(c, int(DebandStrength::Medium), 1920, 1080);
        const auto rest = [&](double graph, double fg) { return pm::measure::FrameTime(PushCoreGpuTiming{ .colorMs = 0.1, .srMs = 2, .fgBatchMs = fg, .nrMs = -1, .videoHdrMs = -1, .busyMs = graph + deband, .graphBusyMs = graph }).restMs; };
        CHECK(deband > 0.05 && std::fabs(Rest4k(c, rest(base + guard + 2 + 9, 9), 2, pix) - 0.6) < 1e-9 && std::fabs(Rest4k(c, rest(base + 2, -1), 1, pix) - 0.6) < 1e-9);
    }
    {   // the sign hold's cost learned apart (Signs4kMs), never folded into base4k (window 9, F2L: rest 0.45 -> 2.85 ms with it on)
        Costs c;   // sign hold off: the rest is base4k, the sign hold keeps its prior
        CHECK(LearnRest(c, 0.45, false, false) == RestLearned::Base && c.learnedBase && std::fabs(c.base4k - 0.45) < 1e-9 && !c.learnedSigns && c.signs4k == kSignsMs4k && Costs{}.signs4k == kSignsMs4k);
        bool baseKept = true;   // sign hold on: base4k left alone, the rest minus base4k is the sign hold's
        for (int i = 0; i < 6; ++i) { LearnRest(c, 2.85, true, true); baseKept = baseKept && std::fabs(c.base4k - 0.45) < 1e-9; }
        CHECK(baseKept && c.learnedSigns && std::fabs(c.signs4k - 2.40) < 1e-9);
        Costs old; old.base4k = 2.85; old.learnedBase = true;   // no base measured this session: against the prior base
        LearnRest(old, 2.85, true, false);
        CHECK(old.base4k == 2.85 && std::fabs(old.signs4k - (2.85 - Costs{}.base4k)) < 1e-9);
        Costs tiny; tiny.base4k = 0.5; LearnRest(tiny, 0.3, true, true);   // under base4k: the stored floor; not a number: nothing
        Costs bad; const RestLearned bl = LearnRest(bad, std::nan(""), true, true);
        CHECK(tiny.signs4k == kSigns4kMin && bl == RestLearned::None && !bad.learnedSigns && !bad.learnedBase);
        // Decide counts the measured sign hold in place of the prior, once (the old fold: base4k 2.85 + the 0.45 prior)
        Source an{ 1920, 1080, 23.976, false, 0.011 }; an.contentClass = 1; an.contentConf = 0.96f;
        Settings ten; ten.smoother = 10; ten.sharper = 2;
        Display vrr = kDisp; vrr.vrr = true; vrr.fullscreen = true;
        Costs pri, meas, fold; meas.signs4k = 2.40; meas.learnedSigns = true; fold.base4k = 2.85; fold.learnedBase = true;
        const Choice dp = Decide(ten, an, vrr, pri, {}), dm = Decide(ten, an, vrr, meas, {}), db = Decide(ten, an, vrr, fold, {});
        CHECK((dp.holdFlags & 4u) && (dm.holdFlags & 4u) && std::fabs((dm.predictedMs - dp.predictedMs) - (2.40 - kSignsMs4k)) < 1e-6 && std::fabs((db.predictedMs - dm.predictedMs) - kSignsMs4k) < 1e-6);
    }
    {   // the frame generation priors (FgPrior) and what each method's learned cost is kept under: VFG grows with the multiplier above 8x too; PushFlow
        // above 4x runs flow once (the pair's first frame, then a rebuild per further frame), its rebuild prior scaled by the card where the speed
        // test did not time it; FG Lite and HelixSR FG have keys of their own; without a speed test the name table's card factor stays
        const Costs c;
        auto at = [](const Costs& k, FgMethod m, int x) { return FgPrior(k, m, 1, x, 1.0); };
        CHECK(at(c, FgMethod::Vfg, 16) > at(c, FgMethod::Vfg, 10) && at(c, FgMethod::Vfg, 10) > at(c, FgMethod::Vfg, 8));
        CHECK(at(c, FgMethod::PushFlow, 5) < at(c, FgMethod::PushFlow, 4) && at(c, FgMethod::PushFlow, 16) > at(c, FgMethod::PushFlow, 10) &&
              std::fabs(at(c, FgMethod::PushFlow, 10) - (c.pfFirst[1] + 8 * c.pfRebuild[1]) * c.card) < 1e-9);
        Costs old; old.pfBenched = true; old.pfRebuild[1] = 0.5; old.card = 2.0;
        CHECK(std::fabs(at(old, FgMethod::PushFlow, 6) - (c.pfFirst[1] + 4 * 0.5 * 2.0)) < 1e-9);
        CHECK(FgKeyOf(FgMethod::Dlssg, kDlssgLiteQ) == kKeyDlssgLite && FgKeyOf(FgMethod::Dlssg, 0) == kKeyDlssg && FgKeyOf(FgMethod::HelixFg, 1) == kKeyHelixFg &&
              MaxMultiplier(FgMethod::HelixFg, Caps{}) == 6 && CapOf(FgMethod::HelixFg) == kCapHelixFg);
        Costs named; named.card = CardFactor(L"RX 7600", kRdna3);
        CHECK(!ApplyMeasuredCard(named) && !named.cardMeasured && std::fabs(named.card - 6.0) < 1e-9);
    }
    {   // anime SR: this card's measurement replaces the prior: 1080p drawn on an RDNA3 card with the anime models picks the plain or
        // C4F32 model from the priors, and neither once both are measured slow here (40 ms per Mpx)
        Gpu ra = PlanGpu("rx7800"); ra.available |= 1u << kCapAnimeSr; ra.reason[kCapAnimeSr].clear();
        Source bd{ 1920, 1080, 23.976, false, 0.5 }; bd.contentClass = 1; bd.contentConf = 0.9f;
        Settings lad; lad.preset = "smoothness";
        Costs slow; slow.animeSrLearned[3] = 40.0; slow.animeSrLearned[0] = 40.0;
        const Choice p = Decide(lad, bd, kDisp, {}, ra), m = Decide(lad, bd, kDisp, slow, ra);
        CHECK((p.animeModel == 3 || p.animeModel == 0) && m.animeModel != 3 && m.animeModel != 0);
    }
    {   // anime SR (P324 a): the learned cost comes from the graph's GPU stage time (p95), never the blocked CPU wall time: 6.52 ms at
        // 1920x1040 plans 6.52 ms (no transfer on top); fewer than 48 GPU samples, no time or no size: nothing learned; the prior (C4F32 at
        // 1920x1040, about 6.5 ms with the transfer) unchanged; a learned value is the whole stage cost
        const double x = AnimeSrLearnFromGpu(6.52, 246, 1920, 1040), prior = AnimeSrCostMs(3, 1920, 1040, 3840, 2080, 1.0, -1.0);
        CHECK(std::abs(x - 6.52 / (1920.0 * 1040 / 1e6)) < 1e-9 && std::abs(AnimeSrCostMs(3, 1920, 1040, 3840, 2080, 1.0, x) - 6.52) < 1e-9);
        CHECK(AnimeSrLearnFromGpu(6.52, 47, 1920, 1040) < 0 && AnimeSrLearnFromGpu(0, 246, 1920, 1040) < 0 && AnimeSrLearnFromGpu(6.52, 246, 0, 0) < 0);
        CHECK(prior > 6.0 && prior < 7.0);
        CHECK(std::abs(AnimeSrCostMs(3, 1920, 1080, 3840, 2160, 1.0, 2.0) - 2.0 * 1920 * 1080 / 1e6) < 1e-9);
        // P333 (learned in one session, loaded in the next; nothing measured = the prior): the session row "anime"
        const std::wstring key = std::wstring(L"AnimeSr-") + AnimeSrModel(3).id;
        // P333b (a): one session alone raises the anime cost to at most 1.5x its prior; 2 sessions that agree, uncapped
        Map sv; learned::Reset(sv, L"gpu");
        auto sess = [&](Map& vv, double measuredMs, const std::vector<std::wstring>& skip) {   // one session: load, measure (< 0: none), save
            const uint32_t sid = learned::BeginSession(vv);
            Costs cc; learned::LoadCosts(vv, sid, cc);
            Measured m;
            if (measuredMs > 0) m[key] = AnimeSrLearnFromGpu(measuredMs, 275, 1920, 1040);
            learned::SaveSession(vv, sid, m, cc, skip);
        };
        auto planNext = [&](Map vv, Costs* out = nullptr) {   // what the next session loads and plans (a copy)
            const uint32_t sid = learned::BeginSession(vv);
            Costs cc; learned::LoadCosts(vv, sid, cc);
            if (out) *out = cc;
            return AnimeSrCostMs(3, 1920, 1040, 3840, 2080, cc.card, cc.animeSrLearned[3]);
        };
        // P333: 8.272 ms, slower than the prior, learned in one session is what the next one plans; the other values' 3-session rule would keep the prior
        Map slow; learned::Reset(slow, L"gpu"); sess(slow, 8.272, {});
        Costs next; planNext(slow, &next); double kept = 0;
        const AnimeSrPick pk = PickAnimeSr(1920, 1040, 3840, 2080, 23.976, false, next.card, next.animeSrLearned, 3);
        CHECK(std::abs(pk.ms - 8.272) < 0.01);
        CHECK(!learned::Resolve(learned::Decode(learned::Get(slow, key + L".h")), 2, AnimeSrModel(3).msPerMpx * next.card, kept));
        sess(sv, 3.0 * prior, {});
        const double one = planNext(sv);
        sess(sv, 3.0 * prior, {});
        CHECK(std::abs(one - 1.5 * prior) <= 0.02 && std::abs(planNext(sv) - 3.0 * prior) < 0.02);
        // (b) the two agreeing 3x sessions make Auto skip C4F32 at 23.976 fps; each session that skips it marks it, and its entries
        // expire after 3 sessions, so C4F32 is planned (and measured) again; unmarked, the 20-session staleness keeps it skipped
        auto pickOf = [&](const Map& vv, int& skipped) {
            Costs cc; planNext(vv, &cc);
            const AnimeSrPick p = PickAnimeSr(1920, 1040, 3840, 2080, 23.976, false, cc.card, cc.animeSrLearned, -1);
            skipped = AnimeSrSkippedByLearned(p, 1920, 1040, 3840, 2080, 23.976, false, cc.card, cc.animeSrLearned);
            return p.model;
        };
        Map ctl = sv;
        int skipSessions = 0, skipNow = -1, back = -1;
        for (int k = 0; k < 10; ++k) {
            const int m = pickOf(sv, skipNow);
            if (m == 3) { back = k; break; }
            if (skipNow != 3) break;
            ++skipSessions;
            sess(sv, -1, { key });
        }
        int ctlSkip = -1;
        for (int k = 0; k < 3; ++k) sess(ctl, -1, {});
        const int ctlModel = pickOf(ctl, ctlSkip);
        CHECK(back >= 1 && skipSessions <= 3 && ctlModel != 3 && ctlSkip == 3);
    }
    {   // W4g: a learned NR value planned in another work-size class scales its measured ms by the prior's size curve (NrSizeCurve:
        // NrSizeScale above 1080p, pixels at or below it), never below its measured ms: 1080p -> 1440p x1.578, -> 8K x12; 4K -> 8K x4;
        // 720p -> 1440p by pixels to 1080p then the curve
        auto eqg = [](double a, double b) { return std::abs(a - b) < 1e-4; };
        Costs c10; c10.nrLearnedAt[0][0] = true; c10.nrPerMpx[0][0] = 2.0; c10.nrAtMpx[0][0] = 2.0736;              // 1080p 4.1472 ms
        Costs c4k; c4k.nrLearnedAt[2][0] = true; c4k.nrPerMpx[2][0] = 10.0 / 8.2944; c4k.nrAtMpx[2][0] = 8.2944;     // 4K 10 ms
        Costs c7; c7.nrLearnedAt[0][0] = true; c7.nrPerMpx[0][0] = 1.5 / 0.9216; c7.nrAtMpx[0][0] = 0.9216;          // 720p 1.5 ms
        double v1 = 0, v2 = 0, v3 = 0, v4 = 0, v5 = 0;
        const bool b1 = NrPlanMs(c10, 3.6864, false, v1), b2 = NrPlanMs(c10, 33.1776, false, v2), b3 = NrPlanMs(c4k, 33.1776, false, v3);
        const bool b4 = NrPlanMs(c7, 3.6864, false, v4), b5 = NrPlanMs(c4k, 2.0736, false, v5);
        const double k14 = NrSizeScale(3.6864);
        CHECK(b1 && eqg(v1, 4.1472 * k14) && b2 && eqg(v2, 4.1472 * 12.0) && b3 && eqg(v3, 40.0) && b4 && eqg(v4, 1.5 * k14 / (0.9216 / 2.0736)) &&
              b5 && eqg(v5, 10.0) && eqg(NrSizeCurve(0.9216), 0.9216 / 2.0736) && eqg(NrSizeCurve(2.0736), 1.0) && eqg(NrSizeCurve(8.2944), 3.0));
    }
    {   // W4c: the learned NR cost by work size + temporal flag (NrWorkMpx / NrPlanMs): same class per Mpx (at / above the class size),
        // another class by the size curve (W4g) never below it, temporal-off stands in for on (not modelled), old NrMs = 1080p temporal-off
        auto eq = [](double a, double b) { return std::abs(a - b) < 1e-6; };
        Costs leg; leg.learnedNr = true; leg.nrMs = 3.992;                              // the old key alone (this PC's value)
        Costs same; same.nrLearnedAt[2][1] = true; same.nrPerMpx[2][1] = 2.5;          // 4K temporal-on measured
        Costs off1; off1.nrLearnedAt[0][0] = true; off1.nrPerMpx[0][0] = 2.0;          // 1080p temporal-off only
        Costs off4; off4.nrLearnedAt[2][0] = true; off4.nrPerMpx[2][0] = 2.0;          // 4K temporal-off only
        Costs both = leg; both.nrLearnedAt[0][0] = true; both.nrPerMpx[0][0] = 1.0;    // the new slot wins over the old key
        double m1 = 0, m2 = 0, m3 = 0, m4 = 0, m5 = 0, m6 = 0, z = 0;
        const bool k1 = NrPlanMs(same, 8.2944, true, m1), k2 = NrPlanMs(off1, 8.2944, true, m2), k3 = NrPlanMs(off4, NrWorkMpx(1280, 720, kNrSizeRealtime), false, m3);
        const bool k4 = NrPlanMs(same, 2.0736, false, m4), k5 = NrPlanMs(both, 2.0736, false, m5), k6 = NrPlanMs(leg, 2.0736, true, m6);
        CHECK(eq(NrWorkMpx(3840, 2160, kNrSizeRealtime), 2.0736) && eq(NrWorkMpx(3840, 2160, kNrSizeNative), 8.2944) && eq(NrWorkMpx(1280, 720, kNrSizeRealtime), 0.9216) &&
              eq(NrWorkMpx(2560, 1080, kNrSizeRealtime), 1920.0 * 810 / 1e6) && NrCostClass(8.2944) == 2 && NrCostClass(0.9216) == 0 && NrCostClass(3.6864) == 1 &&
              k1 && eq(m1, 20.736) && k2 && eq(m2, 4.1472 * 3.0) && k3 && eq(m3, 16.5888) && k4 && eq(m4, 2.5 * 8.2944) && k5 && eq(m5, 2.0736) && k6 && eq(m6, 3.992) &&
              !NrPlanMs(Costs{}, 8.2944, true, z) && NrCostSlotName(2, true) == L"NrMpx-2160-t1" && NrCostSlotName(0, false) == L"NrMpx-1080-t0");
        // Decide counts it: an Auto preset at 4K x the size scale 3, Custom / an older core x1; W4d: a 720p plan (Sharper Off: NR on the
        // source) never below the class (HEAD 58bac9e counted 1.774 ms from NrMs 3.992), never below the prior
        Settings na, nc; na.cleanUp = kNrAuto; nc.cleanUp = kNrCustom;
        Settings naOff = na, ncOff = nc; naOff.sharper = kOff; ncOff.sharper = kOff;
        Gpu gOld; gOld.nrDials = false;
        const Source low4k{ 3840, 2160, 24.0, true, 0.10, true }, s720{ 1280, 720, 23.976, false, 0.10, false };
        const Display d60{ L"60", 60.0, 1920, 1080, false };
        const double fl = std::max(3.992, Costs{}.nrMs);
        const Choice g4 = Decide(na, low4k, kDisp, leg, {}), gc = Decide(nc, low4k, kDisp, leg, {}), go = Decide(na, low4k, kDisp, leg, gOld);
        const Choice h7 = Decide(naOff, s720, d60, leg, {}), hc = Decide(ncOff, s720, d60, leg, {});
        CHECK(g4.nr && eq(g4.nrCountedMs, fl * 3.0) && gc.nr && eq(gc.nrCountedMs, fl) && go.nr && eq(go.nrCountedMs, fl) && h7.nr && eq(h7.nrCountedMs, fl) && hc.nr && eq(hc.nrCountedMs, fl));
        // W4e: the learned NR value keeps its measured work size (nrAtMpx): plan = per Mpx x the plan's size, never below the measured ms
        // (720p 1.5 ms -> 720p 1.5, 1080p 3.375); a value without a stored size (an older key) keeps the W4d class floor (over-counts x2.25)
        Costs sub; sub.nrLearnedAt[0][0] = true; sub.nrPerMpx[0][0] = 1.5 / 0.9216;    // a 720p graph measured at 1.5 ms, no size stored
        double e1 = 0, e2 = 0, e3 = 0, e4 = 0, e5 = 0, e6 = 0, f2 = 0;
        Costs at7; at7.nrLearnedAt[0][0] = true; at7.nrPerMpx[0][0] = 1.5 / 0.9216; at7.nrAtMpx[0][0] = 0.9216;   // 720p measured 1.5 ms
        const bool r1 = NrPlanMs(at7, 0.9216, false, e1), r2 = NrPlanMs(at7, 2.0736, false, e2), r3 = NrPlanMs(at7, NrWorkMpx(854, 480, kNrSizeRealtime), false, e3);
        const bool r4 = NrPlanMs(at7, 8.2944, false, e4), r5 = NrPlanMs(sub, 0.9216, false, e5), r6 = NrPlanMs(leg, 0.9216, false, e6), q2 = NrPlanMs(off1, 0.9216, false, f2);
        CHECK(r1 && eq(e1, 1.5) && r2 && eq(e2, 3.375) && r3 && eq(e3, 1.5) && r4 && eq(e4, 10.125) && r5 && eq(e5, 3.375) && r6 && eq(e6, 3.992) && q2 && eq(f2, 2.0 * 2.0736));
    }
    {   // a host that does not learn reads the shared saved values only: every slot at its lower bound, each NR size and the speed test are
        // saved; the filter's own (Base4kMs, IvsrScale, XessScale, AnimeSr-*) are not read. Pure: a name -> text map, no registry
        Map v; Costs any;
        std::map<std::wstring, int> names; for (const auto& s : learned::Slots(any)) ++names[s.name];
        CHECK(names.size() == learned::Slots(any).size());   // a name listed twice would load one slot's value into two
        for (const auto& s : learned::Slots(any)) v[s.name] = std::format(L"{}", s.lo);
        for (int i = 0; i < kNrCostClasses; ++i) for (int t = 0; t < 2; ++t) v[NrAtSlotName(i, t != 0)] = std::format(L"{}", kNrAtMpxLo);
        for (int t = 0; t < 3; ++t) v[std::format(L"PfFirst{}", t)] = v[std::format(L"PfNext{}", t)] = L"1.5";
        Costs c; const Costs d{};
        const int n = learned::ReadSaved([&](const std::wstring& k) { return learned::Get(v, k); }, c);
        CHECK(n == kFgKeys + 5 + 4 * kNrCostClasses + 6 && c.fgLearned[3] && c.fgScale[3] == 0.05 && c.pfBenched && c.pfNext[2] == 1.5
              && c.base4k == d.base4k && !c.learnedBase && !c.learnedIvsr && !c.learnedXess && c.animeSrLearned[0] == d.animeSrLearned[0]);
    }
}
