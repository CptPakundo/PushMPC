// Module "learned": between the one store and Auto's costs (logic/auto/learned_costs.h): what a film measured is what the next plan counts with, in every
// host, and what a run of films makes of a plan. Further the in-film rules beside it: the measured sign hold,
// Neural Rendering and the anime models by size. Every cost is given: no GPU, no clock.
#include "logic_test.h"
#include "../../engines/grain/cost.h"
#include "../../logic/auto/learned_costs.h"
#include "../../logic/auto/portable_k.h"   // DecidePortable
#include "../../logic/auto/step/plan.h"   // Decide
#include "../../logic/measure/account.h"
#include "../../logic/measure/frame_time.h"
#include <cmath>
#include <cstdio>
#include <random>

pm::Gpu PlanGpu(const char* id);   // plan_grid.cpp: a row's GPU from the one capability table

namespace {
using namespace pm;
using measure::CostKey; using measure::StoredCosts;
bool Same(const Choice& a, const Choice& b) { return a.fgMethod == b.fgMethod && a.fgQuality == b.fgQuality && a.multiplier == b.multiplier && a.sr == b.sr && a.srLevel == b.srLevel; }
const Display kDisp{ L"4K 240", 239.96, 3840, 2160, false };
const Source kFilm{ 1920, 1080, 23.976, false, 0.5 };
const learned::Who kCard{ "NVIDIA GeForce RTX 5090", "610.1" };
constexpr uint32_t kQuiet = measure::kWatched;
constexpr int64_t kDay = 86400000;
CostKey Key(std::string method, std::string level, int times = 0, int inW = 1920, int inH = 1080, int outW = 3840, int outH = 2160) { return { {}, {}, std::move(method), std::move(level), times, inW, inH, outW, outH }; }
// a row of the store for each learned member, in the order of Slots
std::vector<CostKey> Rows()
{
    std::vector<CostKey> k;
    for (const learned::FgName& f : learned::kFgNames) k.push_back(Key(f.method, f.level, 2));
    k.push_back(Key(learned::VsrMethod(1), learned::VsrLevel(4, false)));
    for (const UpRow& u : kUpRows) if (u.ms) k.push_back(Key(u.method, ""));
    for (const SrWay way : { SrWay::TwoSteps, SrWay::Above }) k.push_back(Key(learned::WayMethod(Upscaler::Rtx, 1), learned::WayLevel(4, way), 0, 1280, 720));
    for (int i = 0; i < kNrCostClasses; ++i) for (int t = 0; t < 2; ++t) k.push_back(Key(learned::kNr, learned::NrLevel(kNrSizeNative, t != 0), 0, 1920, 1080, kNrCostClassH[i] * 16 / 9, kNrCostClassH[i]));
    k.push_back(Key(learned::kNr, learned::NrLevel(kNrSizeNative, false), 0, 1920, 1080, 1920, 1080));   // NrMs: the first class's own ms
    k.push_back(Key(learned::kHdr, "")); k.push_back(Key(learned::kDeband, "1")); k.push_back(Key(learned::kRest, "")); k.push_back(Key(learned::kSigns, "")); k.push_back(Key(learned::kGrain, "")); k.push_back(Key(learned::kGrainBack, "")); k.push_back(Key(learned::kSeen, ""));
    for (int i = 0; i < kAnimeSrModels; ++i) k.push_back(Key(learned::kAnime, learned::CardOf(AnimeSrModel(i).id)));
    return k;
}
// one film as the filter runs it: plan with what is stored, measure the running method at the card's true ratio x this film's load, plan again until
// it stays, keep it. What it opened with
Choice Play(StoredCosts& store, const Gpu& g, int film, double ratio, uint32_t state = 0, const Source& src = kFilm)
{
    Costs c; learned::Load(store, kCard, c);
    Choice ch = Decide({}, src, kDisp, c, g); const Choice start = ch;
    StoredCosts mine;
    for (int step = 0; step < 6 && ch.multiplier >= 2; ++step) {
        const int k = FgKeyOf(ch.fgMethod, ch.fgQuality); const learned::FgName& f = learned::kFgNames[k];
        c.fgScale[k] = ratio; c.fgLearned[k] = true; c.sizeLaw[k] = {};
        learned::Put(mine, c, kCard, Key(f.method, f.level, ch.multiplier, int(src.w), int(src.h), int(ch.outW), int(ch.outH)), ratio, film * kDay, 240, state | kQuiet);
        const Choice next = Decide({}, src, kDisp, c, g);
        if (Same(next, ch)) break;
        ch = next;
    }
    store.merge(mine);
    return start;
}
}  // namespace

LOGIC_MODULE(learned) {
    const Gpu g = [] { Gpu x = PlanGpu("rtx50"); x.name = L"NVIDIA GeForce RTX 5090"; return x; }();
    {   // every member: what one film put in is what the next plan holds, through the text of the file
        const std::vector<CostKey> rows = Rows(); Costs c; const auto slots = learned::Slots(c);
        std::map<std::wstring, int> names; for (const auto& s : slots) ++names[s.name];
        CHECK(names.size() == slots.size() && rows.size() == slots.size());   // a name listed twice would load one value into two
        StoredCosts store; std::vector<double> put; int bad = 0;
        for (size_t i = 0; i < slots.size(); ++i) {
            const double v = slots[i].name == L"NrMs" ? std::sqrt(0.005 * 100) * NrWorkMpx(1920, 1080, kNrSizeNative) : std::sqrt(slots[i].sound.lo * slots[i].sound.hi); put.push_back(v);
            if (!slots[i].is(rows[i])) { ++bad; std::printf("  learned %ls: its row is not its own\n", slots[i].name.c_str()); }
            if (slots[i].name != L"NrMs") learned::Put(store, c, kCard, rows[i], v, kDay, 240, kQuiet);
            *slots[i].v = v; if (slots[i].wait && learned::Waits(v)) *slots[i].wait = v * slots[i].unit(Costs{}, rows[i]);   // the film goes on with it: a way to enlarge is a ratio to the pass as it runs here
        }
        const StoredCosts back = StoredCosts::read(store.text());
        Costs got; const auto g1 = learned::Slots(got); const learned::Loaded l = learned::Load(back, kCard, got);
        for (size_t i = 0; i < g1.size(); ++i) if (std::fabs(*g1[i].v / put[i] - 1) >= 1e-4 || (g1[i].flag && !*g1[i].flag)) { ++bad; std::printf("  learned %ls: %.4f, put %.4f\n", g1[i].name.c_str(), *g1[i].v, put[i]); }
        bad += l.values != int(g1.size()) || std::fabs(got.nrAtMpx[2][0] - 8.2944) > 1e-9;
        CHECK_EQ(bad, 0);
        Costs other; CHECK(learned::Load(back, { "AMD Radeon RX 9070 XT", "1" }, other).values == 0);   // another card has rows of its own
        CHECK(!learned::Put(store, c, kCard, rows[0], 1e9, kDay, 240, kQuiet) && !learned::Put(store, c, kCard, Key("no.such", ""), 1, kDay, 240, kQuiet));
    }
    for (const UpRow& u : kUpRows) if (*u.method) {   // each upscaler under the name Auto and the app list it by; what it took is what the next plan counts, and that is no estimate
        CHECK_EQ(std::string(u.method), ProviderOf(policy::Current().types, "upscale.method", int(u.v), settings::kWords_upscaler));
        StoredCosts s; Costs c; learned::Put(s, c, kCard, Key(u.v == Upscaler::Rtx ? learned::VsrMethod(0) : u.method, u.v == Upscaler::Rtx ? "1" : ""), 1.4, kDay, 240, kQuiet); learned::Load(s, kCard, c);
        Costs hlx = c; hlx.hlxFsrShare = 4; Gpu weak = g; weak.available |= 1u << kCapHlxFsr4;   // FSR as that card runs it: the measured one has the share in it
        const auto ms = [&](const Costs& x) { return VsrCost(x, 1, false, 1, 0, u.v, 0); }; Choice p; p.sr = true; p.srMethod = u.v; p.outW = 3840; p.outH = 2160; const auto open = [&](Costs x) { return learned::Open(x, p, {}).contains(u.member); };
        CHECK_MSG(std::fabs(ms(c) / ms({}) - 1.4) < 1e-6 && std::fabs(ms(PlanCosts(hlx, weak)) / ms(c) - 1) < 1e-6 && open({}) && !open(c), "%s: %.3f of its estimate", u.method, ms(c) / ms({}));
    }
    for (const SrWay way : { SrWay::TwoSteps, SrWay::Above }) for (const Upscaler u : { Upscaler::Rtx, Upscaler::Nis }) {   // an optional way to enlarge: its ratio is to the
        // pass as it runs here, so what it took comes back over a slower pass too, and the plain pass's own ratio learns nothing from it
        Costs ran; ran.vsrScale = 1.6; ran.learnedVsr = true; StoredCosts s;
        learned::Put(s, ran, kCard, Key(learned::VsrMethod(0), "4", 0, 1280, 720), 1.6, kDay, 240, kQuiet); ran.nisScale = 1.2; ran.learnedNis = true; learned::Put(s, ran, kCard, Key(UpRowOf(Upscaler::Nis).method, "", 0, 1280, 720), 1.2, kDay, 240, kQuiet);
        const bool in = learned::Put(s, ran, kCard, Key(learned::WayMethod(u, 0), learned::WayLevel(4, way), 0, 1280, 720), 1.3, 2 * kDay, 240, kQuiet); ran.srWayScale[int(way) - 1] = 1.3;
        Costs c; learned::Load(s, kCard, c); const Extent via = Between({ 1280, 720 }, { 3840, 2160 });
        const auto ms = [&](const Costs& x) { return SrCost(x, way, Pix(via.w, via.h), 4, false, 1, 0, u, 0); };
        CHECK(in && std::fabs(ms(c) / ms(ran) - 1) < 1e-6 && std::fabs(c.vsrScale - 1.6) < 1e-6 && std::fabs(c.nisScale - 1.2) < 1e-6);
    }
    {   // a film beside another program moves nothing once a quiet one is known; planted: the same film kept as if it were quiet opens lower. On a PC that is never
        // quiet its own loaded films count, and the first quiet one ends them
        StoredCosts s, planted; const Choice first = Play(s, g, 1, 1.0); Play(planted, g, 1, 2.5);
        const Choice second = Play(s, g, 2, 1.0); Play(s, g, 3, 2.5, measure::kLoaded); const Choice after = Play(s, g, 4, 1.0);
        CHECK(Same(first, second) && Same(second, after) && !Same(Play(planted, g, 2, 2.5), first));
        StoredCosts busy; Play(busy, g, 1, 2.5, measure::kLoaded); const Choice own = Play(busy, g, 2, 2.5, measure::kLoaded); Play(busy, g, 3, 1.0);
        CHECK(Same(own, Play(planted, g, 4, 2.5)) && !Same(own, first));
    }
    {   // a card that is slower than the table: the second film opens with the plan its true costs give, and so do all after it
        StoredCosts s; Play(s, g, 1, 1.6);
        Costs ideal; for (int k = 0; k < kFgKeys; ++k) { ideal.fgScale[k] = 1.6; ideal.fgLearned[k] = true; }
        const Choice want = Decide({}, kFilm, kDisp, ideal, g); bool settled = true, found = false;
        for (int i = 2; i < 12; ++i) { const bool same = Same(Play(s, g, i, 1.6), want); settled = settled && (same || !found); found = found || same; }
        CHECK(found && settled);
    }
    {   // ten openings of one film, its times off by up to 20 %: one other plan at most after the first measurement
        std::mt19937 gen(7); std::uniform_real_distribution<double> d(0.9, 1.1); int most = 0;
        for (int pc = 0; pc < 20; ++pc) {
            StoredCosts s; Choice was = Play(s, g, 1, d(gen)); int moved = 0;
            for (int i = 2; i <= 10; ++i) { const Choice now = Play(s, g, i, d(gen)); moved += i > 2 && !Same(now, was); was = now; }
            most = std::max(most, moved);
        }
        logic_test::Report(lt_counts_, most <= 1, "noise of 20 %: one other plan at most", __FILE__, __LINE__, "(" + std::to_string(most) + ")");
    }
    {   // a size never played, from this PC's own sizes: a card whose frame generation costs a larger fixed part than the table says
        const Costs d; const FgMethod m = FgMethod::Vfg; const int key = FgKeyOf(m, 1);
        const double at4k = FgPrior(d, m, 1, 2, 1.0);
        const auto truth = [&](double pix) { return at4k * (1.4 + 0.2 * pix); };
        int film = 0;
        const auto play = [&](StoredCosts& v, int w, int h, double ratio) { Costs c; learned::Put(v, c, kCard, Key("nvidia.vfg", "medium", 2, 1280, 720, w, h), ratio, ++film * kDay, 240, kQuiet); };
        const std::pair<int, int> sizes[] = { { 1280, 720 }, { 1920, 1080 }, { 3840, 2160 }, { 2560, 1440 } };
        const double pix = Pix(3200, 1800), under = Pix(640, 360);
        const auto off = [&](const Costs& c, double want, double p) { return std::fabs(FgCost(c, m, 1, 2, p) / want - 1); };
        StoredCosts v, flat; bool three = true; Costs c, t;
        for (const auto& [w, h] : sizes) {
            c = {}; learned::Load(v, kCard, c); three = three && !c.sizeLaw[key].covers(pix);   // up to three sizes: the one value, as before
            play(v, w, h, truth(Pix(w, h)) / FgPrior(d, m, 1, 2, Pix(w, h))); play(flat, w, h, 0.9);
        }
        c = {}; learned::Load(v, kCard, c); learned::Load(flat, kCard, t);
        Costs plain = c; plain.sizeLaw[key] = {};
        CHECK(three && off(c, truth(pix), pix) < 0.001 && off(plain, truth(pix), pix) > 0.02);
        CHECK(FgCost(c, m, 1, 2, under) == FgCost(plain, m, 1, 2, under) && off(t, 0.9 * FgPrior(d, m, 1, 2, pix), pix) < 0.001);   // outside the sizes; sizes that follow the table
        TakeSize(c, key, c.fgScale[key], pix);   // the film measures it now: the one value goes on from the law's
        CHECK(!c.sizeLaw[key].covers(pix) && off(c, truth(pix), pix) < 0.001);
    }
    {   // PushFlow's Balanced tier measured here, at any size and count: the card's own factor, and with it the other tiers and all that nothing measured; its own cost
        // stays the measured one. Another tier alone, or a cold one, leaves the name table's
        for (const int times : { 2, 4, 8 }) {
            StoredCosts s, cold; const CostKey k = Key(learned::kFlow, "balanced", times, 1280, 720, 1920, 1080); const double pix = Pix(1920, 1080); Costs one; const double ms = 2 * FgPrior(one, FgMethod::PushFlow, 1, times, pix);
            learned::PutMs(s, one, kCard, k, ms, kDay, 48, kQuiet, measure::Taken::Trial); learned::PutMs(cold, one, kCard, k, ms, kDay, 48, kQuiet | measure::kCold, measure::Taken::Trial);
            learned::PutMs(cold, one, kCard, Key(learned::kFlow, "fast", 2), ms, kDay, 48, kQuiet, measure::Taken::Trial);
            const Costs d; Costs c, none; CHECK(!learned::Load(cold, kCard, none).card && !none.pfBenched && none.card == d.card);
            CHECK(learned::Load(s, kCard, c).card && std::fabs(c.card - 2) < 1e-4 && std::fabs(FgCost(c, FgMethod::PushFlow, 1, times, pix) / ms - 1) < 1e-4 &&
                  std::fabs(FgCost(c, FgMethod::PushFlow, 2, 2, pix) / FgCost(d, FgMethod::PushFlow, 2, 2, pix) - 2) < 1e-4 && std::fabs(FgPrior(c, FgMethod::Vfg, 1, 2, pix) / FgPrior(d, FgMethod::Vfg, 1, 2, pix) - 2) < 1e-4);
        }
    }
    {   // a graph whose colour and conversions take 0.6 ms at 4K on a card of factor 2, at 1440p with the deband on: the deband's pass is in the account but not in
        // the graph's part, so the rest teaches 0.6, the guard's test taken off and nothing else; without frame generation there is no guard
        Costs c; c.card = 2; const double pix = Pix(2560, 1440), base = 0.6 * pix * c.card, guard = c.guardScore * c.card, deband = DebandCost(c, int(DebandStrength::Medium), 1920, 1080);
        const auto rest = [&](double graph, double fg) { return pm::measure::FrameTime(PushCoreGpuTiming{ .colorMs = 0.1, .srMs = 2, .fgBatchMs = fg, .nrMs = -1, .videoHdrMs = -1, .busyMs = graph + deband, .graphBusyMs = graph }).restMs; };
        CHECK(deband > 0.05 && std::fabs(Rest4k(c, rest(base + guard + 2 + 9, 9), 2, pix) - 0.6) < 1e-9 && std::fabs(Rest4k(c, rest(base + 2, -1), 1, pix) - 0.6) < 1e-9);
    }
    {
        // Decide counts the measured sign hold in place of the prior, once (the old fold: base4k 2.85 + the 0.45 prior)
        Source an{ 1920, 1080, 23.976, false, 0.011 }; an.contentClass = 1; an.contentConf = 0.96f;
        Settings ten; ten.smoother = 2; ten.sharper = 2;   // 2x: everything fits, so the plans differ by the costs alone
        Display vrr = kDisp; vrr.vrr = true; vrr.fullscreen = true;
        Costs pri, meas, fold; meas.signs4k = 2.40; meas.learnedSigns = true; fold.base4k = 2.85; fold.learnedBase = true;
        const Choice dp = Decide(ten, an, vrr, pri, {}), dm = Decide(ten, an, vrr, meas, {}), db = Decide(ten, an, vrr, fold, {});
        CHECK((dp.holdFlags & 4u) && (dm.holdFlags & 4u) && std::fabs((dm.predictedMs - dp.predictedMs) - (2.40 - costs::prior<costs::Id::Signs4k>())) < 1e-6 && std::fabs((db.predictedMs - dm.predictedMs) - costs::prior<costs::Id::Signs4k>()) < 1e-6);
    }
    {   // film grain removal On: the plan counts it and the rest makes room; what a film measured is what the next plan counts, a trial asks for it until then. A measured time that does
        // not even fit beside no added pictures takes it off, with words, and the plan is the one without it; a first estimate as slow never does, nor one slow film or a busy PC: a new
        // film asks again until three runs with this driver say so, the last of them quiet
        const Source uhd{ 3840, 2160, 23.976, false, 0.5 }; Display tv = kDisp; tv.fullscreen = true; Settings on, two, onTwo; on.grainRemoval = onTwo.grainRemoval = 1; two.smoother = onTwo.smoother = 2;
        StoredCosts s; Costs c, m; learned::Put(s, c, kCard, Key(learned::kGrain, "", 0, 3840, 2160), 12, kDay, 240, kQuiet); learned::Load(s, kCard, m);
        const auto plan = [&](const Settings& x, const Costs& y, const Source& f) { return Decide(x, f, tv, y, g); }; const auto more = [&](const Costs& y, const Source& f) { return plan(onTwo, y, f).predictedMs - plan(two, y, f).predictedMs; };
        CHECK(std::fabs(more(c, uhd) - 6.1) < 1e-6 && std::fabs(more(m, uhd) - 12) < 1e-3 && std::fabs(more(c, kFilm) - 6.1 / 4) < 1e-6 && std::fabs(more(m, kFilm) - 3) < 1e-3);
        const Choice off = plan({}, m, uhd), took = plan(on, m, uhd); CHECK_MSG(took.grainRemoval == 1 && !took.grainKept && took.multiplier < off.multiplier && took.multiplier > 1 && took.predictedMs <= took.budgetMs, "with it x%d, %.1f of %.1f ms; without x%d", took.multiplier, took.predictedMs, took.budgetMs, off.multiplier);
        const auto open = [&](const Choice& p, Costs x) { return learned::Open(x, p, {}).contains("GrainMs"); }; CHECK(open(took, c) && !open(took, m) && !open(off, c) && learned::KeyOf("GrainMs", took, 3840, 2160).method == learned::kGrain);
        const auto ran = [&](int films, uint32_t state, const char* driver) { StoredCosts t; Costs x; for (int i = 1; i <= films; ++i) learned::Put(t, c, kCard, Key(learned::kGrain, "", 0, 3840, 2160), 40, i * kDay, 240, state); learned::Who who = kCard; who.driver = driver; learned::Load(t, who, x); return x; };
        const char* const same = kCard.driver.c_str(); const uint32_t busy = kQuiet | measure::kLoaded; Costs slow = ran(3, kQuiet, same), guess; guess.grain.at4k = 40;
        for (const Costs& asks : { ran(1, kQuiet, same), ran(2, kQuiet, same), ran(3, busy, same), ran(3, kQuiet, "another") }) { const Choice again = plan(on, asks, uhd); CHECK_MSG(again.grainRemoval == 1 && !again.grainKept && GrainCost(asks, 3840, 2160) > 39, "%s", stored::Bytes(again.grainNote).c_str()); }
        const Choice late = plan(on, slow, uhd), stays = plan(on, guess, uhd), half = plan(on, slow, kFilm);
        CHECK_MSG(!late.grainRemoval && late.grainKept && late.grainNote.find(L"40.0 ms a picture") != late.grainNote.npos && Same(late, off) && late.predictedMs == off.predictedMs, "%s", stored::Bytes(late.grainNote).c_str());
        CHECK(stays.grainRemoval == 1 && !stays.grainKept && half.grainRemoval == 1);   // a guess; a quarter of the picture
        {   // a card far too slow for it, one without a graphics unit: a second a picture at two pictures a second is no bad sample. It goes off, with both numbers
            const learned::Who soft{ "llvmpipe", "26.2", "vulkan" }; StoredCosts t; for (int i = 1; i <= int(measure::kFilmsKept); ++i) learned::Put(t, c, soft, Key(learned::kGrain, "", 0, 1280, 720, 1280, 720), 1000, i * kDay, 240, kQuiet);
            grain::Wish wish; wish.on = true; wish.fps = 2; std::string why; const grain::Takes takes = grain::AskedNow({ soft.card, soft.driver, "vulkan", measure::Side::Card }, t, Costs{}, { 1280, 720 }, wish, why, {});
            CHECK_MSG(takes.of.ms == 0 && why == "too slow here: 1000.0 ms a picture, 425.0 ms are left for it", "%.1f ms, '%s'", takes.of.ms, why.c_str());
            // with other shaders for it what the older ones took is still counted, but it is no verdict: grain removal gets its try, and the first film of these says what they take, under their own version
            const grain::Home now{ soft.card, soft.driver, "vulkan", measure::Side::Card, "2" }; const auto ask = [&] { why.clear(); return grain::AskedNow(now, t, Costs{}, { 1280, 720 }, wish, why, {}); };
            const grain::Takes tries = ask(); CHECK_MSG(std::fabs(tries.of.ms - 1000) < 1 && why.empty(), "%.1f ms, '%s'", tries.of.ms, why.c_str());
            { measure::CostHome home; home.change = [&](const measure::CostHome::Change& x) { x(t); }; home.state = [] { return kQuiet; }; home.wallMs = [] { return 9 * kDay; };
              grain::FilmTakes film(home, now, 1280, 720, false); for (int64_t i = 0, from = Mono100ns(); i < 240; ++i) film.add(20, from + i * measure::kSecond / 24); }   // ten seconds of it: the first two do not count
            const grain::Takes better = ask(); const measure::Known its = t.of({ soft.card, soft.engine, learned::kGrain, "", 0, 1280, 720, 1280, 720 }, soft.driver, now.version);
            CHECK_MSG(std::fabs(better.of.ms - 20) < 1 && why.empty() && its && !its.doubt, "%.1f ms, '%s', in doubt %d", better.of.ms, why.c_str(), its.doubt);
        }
        {   // room for one, the core's SDR to HDR or grain removal: what the user switched on goes before Auto, each way round, and one that a default switched on behind Auto's HDR; HDR by hand runs whatever it takes, and what is left is asked beside it, as in our own engines' list. With room for both, both; and
            // while a film plays the player's signal stays what it was told, whatever the figures say by then
            Display bright = tv; bright.hdr = true; const double share = 0.6 * off.budgetMs, little = 0.1 * off.budgetMs;
            const auto costs = [&](double grainMs, double hdrMs) { StoredCosts t; for (int i = 1; i <= int(measure::kFilmsKept); ++i) learned::Put(t, c, kCard, Key(learned::kGrain, "", 0, 3840, 2160), grainMs, i * kDay, 240, kQuiet); Costs x; learned::Load(t, kCard, x); x.itm4k = hdrMs; return x; };
            const auto asks = [&](int grain, int hdr) { Settings x; x.grainRemoval = grain; x.sdrToHdr = hdr; return x; }; const auto at = [&](const Settings& x, const Costs& y) { return Decide(x, uhd, bright, y, g); };
            const Costs one = costs(share, share), room = costs(little, little); Costs byDefault = one; byDefault.grainByHand = false;
            const Choice hand = at(asks(1, kAuto), one), both = at(asks(1, 1), one), behind = at(asks(1, kAuto), byDefault), alone = at(asks(kOff, kAuto), one), all = at(asks(1, kAuto), room);
            CHECK_MSG(hand.grainRemoval == 1 && !hand.hdr && hand.hdrNote.find(L"beside grain removal, which you switched on") != hand.hdrNote.npos && hand.predictedMs <= hand.budgetMs, "both, grain removal by hand: %d, HDR %s, %.1f of %.1f ms", hand.grainRemoval, stored::Bytes(hand.hdrNote).c_str(), hand.predictedMs, hand.budgetMs);
            CHECK_MSG(!both.grainRemoval && both.grainKept && both.hdr && !behind.grainRemoval && behind.grainKept && behind.hdr && alone.hdr && all.grainRemoval == 1 && all.hdr, "HDR by hand %d (grain removal %d), beside a default's grain removal %d (that one %d), alone %d, with room for both %d", both.hdr, both.grainRemoval, behind.hdr, behind.grainRemoval, alone.hdr, all.hdr);
            const auto inFilm = [&](const step::Since& since, const Choice& runs, const Costs& now) { return step::PlanCount(since, runs, asks(1, kAuto), {}, [&](const Settings& x, const Running& r) { return Decide(x, uhd, bright, now, g, r); }).hdr; };
            CHECK_MSG(inFilm({}, all, one) && !inFilm({}, hand, room) && !inFilm({ .broke = true }, hand, room) && inFilm({ .user = true }, hand, room) && !inFilm({ .user = true }, all, one), "in the film HDR stays on %d and off %d; at the user's change it is asked again", inFilm({}, all, one), !inFilm({}, hand, room));
        }
        // a player that shows every picture at once: the plan without removal, with the reason where it was asked for
        Source once = uhd; once.atOnce = true; const Choice atOnce = plan(on, m, once), nobody = plan({}, m, once); CHECK(!atOnce.grainRemoval && atOnce.grainKept && atOnce.grainNote == L"off, this player shows every picture at once" && Same(atOnce, off) && atOnce.predictedMs == off.predictedMs && !nobody.grainKept);
        // grain put back, in an engine without the Windows core: its time once for each shown picture, on the card or on the processor; the core's plan as well
        {
            const auto beside = [&](double back, bool processor, int k) { PortableFacts x; x.smoother = k; x.fps = 24; x.displayHz = 240; x.height = 1080; x.gpu = true; x.showMs = 0; x.pairMs = 5; x.genMs = 1; x.grain = { 4, 1, false, { back, 1, processor } }; return DecidePortable({ x, "", kRouteVsPortable }); };
            const int most = beside(0, false, PM_SMOOTHER_AUTO).k, some = beside(3, false, PM_SMOOTHER_AUTO).k, own = beside(5, true, PM_SMOOTHER_AUTO).k; CHECK_MSG(some < most && some >= 2 && own < most && own >= 2, "with 3 ms for each shown picture x%d, with 5 on the processor, whose time is its own, x%d, without x%d", some, own, most);
            // ... and in the core's: its first estimate, then what a film of any size measured over a finished picture as large as this one
            Settings back = onTwo; back.grainRestore = true; const auto over = [&](const Costs& y) { return plan(back, y, uhd).predictedMs - plan(onTwo, y, uhd).predictedMs; };
            StoredCosts laid = s; learned::Put(laid, c, kCard, Key(learned::kGrainBack, "", 0, 1920, 1080, 3840, 2160), 3, 2 * kDay, 240, kQuiet); Costs own4k; learned::Load(laid, kCard, own4k);
            CHECK_MSG(std::fabs(over(m) - 2 * m.itm4k * m.card) < 1e-6 && over(m) > 0 && std::fabs(over(own4k) - 2 * 3) < 1e-6, "put back over two pictures: %.3f ms more, measured %.3f", over(m), over(own4k));
        }
        // a small film's figure, most of it fixed, is no measurement of a large picture: 2 ms at 640x360 never takes removal off at 4K, and each size keeps its own beside a newer one
        StoredCosts sd; learned::Put(sd, c, kCard, Key(learned::kGrain, "", 0, 640, 360), 2, 2 * kDay, 240, kQuiet); Costs small; learned::Load(sd, kCard, small); sd.merge(s); Costs both; learned::Load(sd, kCard, both);
        CHECK(small.grain.learned && plan(on, small, uhd).grainRemoval == 1 && std::fabs(more(small, uhd) - 6.1) < 1e-3 && std::fabs(GrainCost(small, 640, 360) - 2) < 1e-3 && std::fabs(GrainCost(both, 3840, 2160) - 12) < 1e-3 && std::fabs(GrainCost(both, 640, 360) - 2) < 1e-3);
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
        Costs named(FirstCostsOf(L"RX 7600", kRdna3));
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
        // 8.272 ms, slower than the estimate, measured in one film is what the next one plans; a faster film later lowers it at once
        StoredCosts film; Costs c; const CostKey k = Key(learned::kAnime, learned::CardOf(AnimeSrModel(3).id), 0, 1920, 1040, 3840, 2080);
        const auto next = [&](double ms, int day) { learned::Put(film, c, kCard, k, AnimeSrLearnFromGpu(ms, 275, 1920, 1040), day * kDay, 275, kQuiet); Costs n; learned::Load(film, kCard, n); return PickAnimeSr(policy::OrderOf("visuals").policy, 1920, 1040, 3840, 2080, 23.976, false, n.card, n.animeSrLearned, 3).ms; };
        const double slow = next(8.272, 1), fast = next(6.0, 2); CHECK(std::abs(slow - 8.272) < 0.01 && std::abs(fast - 6.0) < 0.01);
    }
    for (const auto& [name, family] : { std::pair{ L"NVIDIA GeForce RTX 2060", kRtx20 }, { L"Intel(R) Arc(TM) Graphics", kIntel } }) {   // slow cards of the table: what the dearest anime model may
        // take there, by our own estimate and its doubt, is a figure that counts once it was measured
        const Costs c(FirstCostsOf(name, family)); int model = 0; for (int i = 1; i < kAnimeSrModels; ++i) if (AnimeSrMsPerMpx(i) > AnimeSrMsPerMpx(model)) model = i;
        const double ms = AnimeSrMsPerMpx(model) * c.card * c.off[size_t(costs::Id::AnimeSr)]; StoredCosts s; Costs put = c, got;
        const bool kept = learned::Put(s, put, kCard, Key(learned::kAnime, learned::CardOf(AnimeSrModel(model).id)), AnimeSrLearnFromGpu(ms, 240, 1000, 1000), kDay, 240, kQuiet); learned::Load(s, kCard, got);
        CHECK_MSG(kept && std::fabs(got.animeSrLearned[model] - ms) < 1e-3, "%s: %.0f ms a megapixel: kept %d, %.0f come back", learned::CardOf(name).c_str(), ms, int(kept), got.animeSrLearned[model]);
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
}
