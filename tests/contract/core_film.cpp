// Module "core_film": contract of platform/core/core_film.h. Whichever host of the core plays a film, what its pictures cost goes into the one store, and
// the next plan of every host counts with all of it: a cost that is wrong in the first estimates is right after one film. A made-up card and a made-up core;
// the store is a text in memory, no GPU, no file, nothing of this PC's.
#include "logic_test.h"
#include "../../logic/auto/step/plan.h"   // Decide, State, PlanTick; count.h: PlanCount, GiveWay; film.h
#include "../../logic/settings/to_core.h"
#include "../../platform/core/core_film.h"
#include <chrono>
#include <thread>

pm::Gpu PlanGpu(const char* id);   // plan_grid.cpp: a row's GPU from the one capability table

namespace {
using namespace pm;
const learned::Who kCard{ "NVIDIA GeForce RTX 5090", "610.1" };
constexpr double kFps = 24;
// what this card really takes, against its first estimates: frame generation 1.7 times, the upscaler 1.5 times, the rest 2.5 times
struct Truth { double fg = 1.7, sr = 1.5, rest = 2.5; };
Costs Of(const Truth& t)
{
    Costs c; for (int k = 0; k < kFgKeys; ++k) { c.fgScale[k] = t.fg; c.fgLearned[k] = true; }
    c.vsrScale = c.fsrScale = t.sr; c.learnedVsr = c.learnedFsr = true; c.base4k *= t.rest; c.learnedBase = true;
    return c;
}
struct Told { std::vector<PushCoreGpuTiming> made; size_t given = 0, ready = 0; } gCore;
int Give(PushCore*, PushCoreGpuTiming* to, uint32_t size, uint32_t capacity, uint32_t* n)
{
    for (*n = 0; *n < capacity && gCore.given < gCore.ready; ++gCore.given) pmGiveAt(to, size, (*n)++, &gCore.made[gCore.given], sizeof gCore.made[0]);
    return PUSHCORE_OK;
}
// what the core's account says of film grain removal
PushCoreElementCost gGrain{};
int Rows(PushCore*, uint32_t, PushCoreAccountSum*, PushCoreElementCost* rows, uint32_t size, uint32_t, uint32_t* n) { *n = gGrain.count ? 1 : 0; if (*n) pmGiveAt(rows, size, 0, &gGrain, sizeof gGrain); return PUSHCORE_OK; }
// what other programs do to the card at each look
struct Others : platform::ILoadProbe {
    platform::FakeLoadProbe fake{ platform::ThisProcess() }; double use; explicit Others(double u) : use(u) {}
    measure::LoadSnapshot snapshot() override { fake.run(1, measure::Engine::k3D, 0.5, use); return fake.snapshot(); }
};
// a host: how it asks its film. second: one of its clock; its own locks: it takes the times itself; again: it builds its filter anew after so many seconds
struct Host { const char* id; RouteId route; int64_t second; bool ownLocks; int again; };
const Host kHosts[] = { { "dshow", kRouteDshow, 10000000, true, 0 }, { "mpv", kRoutePcMpv, 10000000, false, 40 }, { "vapoursynth", kRoutePcVs, 10000000, false, 50 },
                        { "vlc", kRoutePcBridgeSr, 10000000, false, 0 }, { "kodi", kRoutePcKodi, 1000, false, 0 } };
struct Pc { std::string text; int64_t films = 0; double others = 0; bool battery = false; };   // one PC's store as its file holds it
CoreFilm::Home HomeOf(Pc& pc)
{
    CoreFilm::Home h;
    h.load = [&pc] { return measure::StoredCosts::read(pc.text); };
    h.add = [&pc](const measure::StoredCosts& s) { auto all = measure::StoredCosts::read(pc.text); all.merge(s); pc.text = all.text(); return StoreSave::Ok; };
    h.probe = [&pc] { return std::make_unique<Others>(pc.others); };
    h.battery = [&pc] { return pc.battery; };
    h.wallMs = [&pc] { return ++pc.films * 86400000; };
    return h;
}
const Display kDisp = [] { Display d{ L"4K 240", 239.96, 3840, 2160, false }; d.fullscreen = true; return d; }();
const Source kFilm{ 1920, 1080, 23.976, false, 0.5 };
void Quiet(const std::string&) {}
Choice PlanOf(Pc& pc, const Gpu& g) { return Decide({}, kFilm, kDisp, CoreFilm::Stored(Costs{}, kCard, Quiet, HomeOf(pc)), g); }
// a film in a host: its plans count with what the film store holds (Under), each second gives the pictures of the plan that runs, on a card of that truth
struct Film {
    const Host& h; const Gpu& g; Pc& pc; PushCoreApi api{}; CoreFilm film; int64_t now; std::string preset = "visuals";
    Film(Pc& p, const Host& host, const Gpu& gpu) : h(host), g(gpu), pc(p), film(host.second, HomeOf(p)), now(host.second) { api.takeGpuTimings = Give; gCore = {}; Open(); }
    void Open() { film.Open(CoreFilm::Stored(Costs{}, kCard, Quiet, HomeOf(pc)), kCard, "the film", Quiet); film.Graph(now); }
    void Seek() { film.Close(Quiet); Open(); }   // a host that builds its filter anew
    Choice Under(int most, int code = 0) const { Settings s; s.autoCap = most; Running r; r.ladderUpCap = code; return Decide(s, kFilm, kDisp, film.costs, g, r); }
    double Second(const Choice& c, const Truth& t)   // returns: what a source picture took, ms
    {
        PushCore* const core = reinterpret_cast<PushCore*>(&gCore); const Costs real = Of(t);
        CoreIn in; in.route = h.route; in.display = &kDisp; in.visW = kFilm.w; in.visH = kFilm.h;
        CoreFilm::Runs r; r.set = ToCore<PlanSettings>({}, c, in); r.fg = r.set.fgBackend; r.core = g.core; r.w = c.outW; r.h = c.outH; r.film = kFilm; r.display = kDisp; r.preset = preset; r.Plan(c);
        const double pix = Pix(c.outW, c.outH), fg = c.multiplier > 1 ? FgCost(real, c.fgMethod, c.fgQuality, c.multiplier, pix) : -1, sr = c.sr ? VsrCost(real, c.srLevel, false, pix, c.srFamily, c.srMethod, 0) : -1;
        const double rest = real.base4k * pix + (c.multiplier > 1 ? real.guardScore : 0), all = std::max(0.0, sr) + std::max(0.0, fg) + rest;
        for (int i = 0; i < int(kFps); ++i) {
            PushCoreGpuTiming x{}; x.structSize = sizeof x; x.sourceFrameId = gCore.made.size() + 1; x.pairMultiplier = uint32_t(c.multiplier); x.srMs = sr; x.fgBatchMs = fg; x.nrMs = x.videoHdrMs = -1;
            x.busyMs = x.graphBusyMs = all; gCore.made.push_back(x);
        }
        gCore.ready = gCore.made.size();
        if (h.ownLocks) { CoreAccount::Batch b; CoreAccount::Take(api, core, b); film.account.Keep(b, 0, now); } else film.Read(api, core, now);
        film.Tick(r, now, Quiet);
        while (film.Looking()) std::this_thread::sleep_for(std::chrono::milliseconds(1));   // seconds of a film pass here in no time, the looks' thread needs its own
        now += h.second; return all;
    }
};
// one film of so many seconds; other: from that second on the graph is another one (its count and its upscaler's level one lower) until the end
Choice Play(Pc& pc, const Host& h, const Gpu& g, const Truth& t, int seconds = 90, int other = 0)
{
    const Choice planned = PlanOf(pc, g); Choice c = planned; const auto own = std::make_unique<Film>(pc, h, g); Film& f = *own;   // off the stack, which the rows' own films nearly fill
    for (int s = 0; s < seconds; ++s) {
        if (h.again && s && s % h.again == 0) f.Seek();   // the same film again
        if (other && s == other) { ChoiceMultOf(c, uint32_t(c.multiplier - 1), 0); --c.srLevel; }
        f.Second(c, t);
    }
    f.film.Close(Quiet);
    return planned;
}
// one film of the same plan from end to end, with what the core's account says of film grain removal
void Same(Pc& pc, const Host& h, const Gpu& g, const Choice& c, const Truth& t) { const auto f = std::make_unique<Film>(pc, h, g); f->api.account = Rows; for (int s = 0; s < 30; ++s) f->Second(c, t); f->film.Close(Quiet); }   // not on the stack: the rows' own films fill it
// what gives a late film's count up and brings it back in a host without the windows (LateFilm, which asks Auto's plan on the film's costs; MPC's is the ladder)
struct Gives {
    bool steps, itself = false; step::LateFilm late{ policy::OrderOf("visuals") }; int64_t at = measure::kSecond, media = 0;
    explicit Gives(bool s) : steps(s) { late.Shown(kDisp.refreshHz, kFilm.fps, false); }
    int Most() const { return late.Cap(); }
    int Code() const { return late.Code(); }
    void Second(Film& f, const Choice& c, double ms)
    {
        const double frame = 1000.0 / kFilm.fps;
        for (int i = 0; i < int(kFps); ++i) {   // the clock passes as the work lets it, the film's own time goes on
            at += int64_t(std::max(ms, frame) * 1e4); media += int64_t(frame * 1e4);
            late.Picture({ .handoff = at }, media); late.Work(ms, frame); 
            const auto gives = late.Judge(double(at) / 1e7, c.multiplier, [&](std::string_view, int code) { if (!steps) return false; f.film.CatchUp(Quiet); const Choice p = f.Under(late.Cap(), code); return p.multiplier == c.multiplier && p.predictedMs < f.Under(late.Cap(), late.Code()).predictedMs - 1e-6; },
                [&](int most) { f.film.CatchUp(Quiet); const Choice p = f.Under(most, late.Code()); return step::LateFilm::HostPlan{ p.multiplier, p.predictedMs / p.budgetMs }; });
            if (gives == step::LateFilm::Gives::Step) late.StepGiven(double(at) / 1e7);
            else if (itself && gives == step::LateFilm::Gives::Nothing) (void)step::CountBack(late, double(at) / 1e7, c, [&](int most, int code, bool) { f.film.CatchUp(Quiet); return f.Under(most, code); });
        }
    }
    void Seek() { late.Break(double(at) / 1e7); }
};
std::string Words(const Choice& c) { return std::format("{} {} x{}, {} {} at {}x{}", int(c.fgMethod), c.fgQuality, c.multiplier, c.sr ? int(c.srMethod) : -1, c.srLevel, c.outW, c.outH); }
double At(const Pc& pc, const std::string& method) { double ms = -1; measure::StoredCosts::read(pc.text).each([&](const measure::CostKey& k, const measure::Known& x) { if (k.method == method) ms = x.ms; }); return ms; }
std::string Figures(const Pc& pc)   // all a store says, but for how many pictures said it
{
    std::string s; measure::StoredCosts::read(pc.text).each([&](const measure::CostKey& k, const measure::Known& x) { s += std::format("{} {} {} {}x {}x{} to {}x{}: {:.4g} ms{}, {} runs\n", k.card, k.engine, k.method + " " + k.level, k.times, k.inW, k.inH, k.outW, k.outH, x.ms, x.doubt ? " in doubt" : "", x.ran.size()); });
    return s;
}
// a host plans again while its film plays: MPC through its tick's plan (PlanTick), where a late film's limit is the ladder's cap, the others through PlanCount
Choice Again(step::PlanState& tick, const Film& f, const Host& host, const Choice& c, int most = 0, bool seek = false)
{
    CoreIn in; in.route = host.route; in.display = &kDisp; in.visW = kFilm.w; in.visH = kFilm.h; const PlanSettings ps = ToCore<PlanSettings>({}, c, in); Settings s; const step::Since since{ .broke = seek };
    if (host.ownLocks)
        return step::PlanTick(tick, { f.now, double(host.second), LadderPos{ 0, false, most > 0 }, most, 0, false, 0, false, false, false, 0, true, ps.fgBackend, false, ps }, { s, kFilm, kDisp, f.film.costs, f.g, WalkPolicy(policy::Resolve(s.preset)), since, c }).choice;
    s.autoCap = most;
    return step::PlanCount(since, c, s, step::State{ true, ps.fgBackend, ps, false, false, 0, 0 }.running(), [&](const Settings& x, const Running& r) { return Decide(x, kFilm, kDisp, f.film.costs, f.g, r); });
}
}  // namespace

LOGIC_MODULE(core_film) {
    const Gpu g = [] { Gpu x = PlanGpu("rtx50"); x.name = L"NVIDIA GeForce RTX 5090"; return x; }();
    const Truth slow; const std::string want = Words(Decide({}, kFilm, kDisp, Of(slow), g)), first = Words(Decide({}, kFilm, kDisp, {}, g));
    CHECK(want != first);   // else no row below says anything
    std::string text, plan;
    for (const Host& h : kHosts) {
        // the first estimates are wrong for this card: the first film opens with them, the plan is the true one after the films its new methods need, and in each host
        Pc pc; std::string last; int films = 0;
        for (; films < 4 && last != want; ++films) { Play(pc, h, g, slow); last = Words(PlanOf(pc, g)); }
        CHECK_MSG(last == want, "%s: after %d films %s, the card's own costs give %s", h.id, films, last.c_str(), want.c_str());
        Pc one; CHECK_EQ(Words(Play(one, h, g, slow)), first);
        const double base = At(one, learned::kRest); CHECK_MSG(std::fabs(base / (Costs{}.base4k * slow.rest) - 1) < 0.01, "%s: the rest of the graph is stored as %.3f ms", h.id, base);
        const Costs reads = CoreFilm::Stored(Costs{}, kCard, Quiet, HomeOf(one)); CHECK_MSG(reads.learnedBase && reads.learnedVsr && std::fabs(reads.base4k / (Costs{}.base4k * slow.rest) - 1) < 0.01 && std::fabs(reads.vsrScale / slow.sr - 1) < 0.01, "%s: the next plan counts the rest as %.3f, the upscaler as %.3f of its estimate", h.id, reads.base4k, reads.vsrScale);
        CHECK_MSG(one.text.find("doubt") == one.text.npos, "%s: a quiet film's figures are in doubt", h.id);
        // the same film leaves the same figures behind, whoever played it: so the same plan for all
        if (text.empty()) text = Figures(one), plan = Words(PlanOf(one, g));
        CHECK_EQ(Figures(one), text);
        CHECK_EQ(Words(PlanOf(one, g)), plan);
    }
    const Host& h = kHosts[1];
    {   // beside another program: kept, in doubt, and it counts until a quiet film ends it; on battery nothing is kept
        Pc busy; busy.others = 0.5; Play(busy, h, g, slow); CHECK(busy.text.find("\"doubt\": true") != busy.text.npos);
        busy.others = 0; Play(busy, h, g, Truth{ 1, 1, 1 }); CHECK(std::fabs(At(busy, learned::kRest) / Costs{}.base4k - 1) < 0.01);
        Pc plug; plug.battery = true; Play(plug, h, g, slow); CHECK(measure::StoredCosts::read(plug.text).empty());
    }
    {   // a card whose upscaler is FSR: what it took is kept as FSR's, and the next plan counts it
        const Gpu amd = PlanGpu("rx9070"); Pc pc; const Choice ran = Play(pc, h, amd, slow); const Costs next = CoreFilm::Stored(Costs{}, kCard, Quiet, HomeOf(pc));
        CHECK_MSG(ran.sr && ran.srMethod == Upscaler::Fsr && next.learnedFsr && !next.learnedVsr && std::fabs(next.fsrScale / slow.sr - 1) < 0.01, "%s: FSR %.3f of its estimate, learned %d", Words(ran).c_str(), next.fsrScale, int(next.learnedFsr));
    }
    // an upscaler in a helper's process that needs a picture's time for each, at every level: far past any estimate, and its cost all the same. Each film leaves it
    // by its host's own way to plan again; its time stands at every level, so the next film does not begin with it, and has all its pictures. That one figure would keep it out for good, since
    // no film measures what it does not run: the app's next start tries it again (trial.h), and a figure as it should be brings it back
    for (const Host& host : { kHosts[0], kHosts[1] }) for (const char* card : { "rx9070", "rx7800" }) {
        Gpu amd = PlanGpu(card); amd.available |= 1u << kCapRtxVsr | 1u << kCapZludaVsr; Pc pc; int films = 0; std::string said;
        for (Choice c = PlanOf(pc, amd); c.srMethod == Upscaler::Rtx && films < 4; c = PlanOf(pc, amd), ++films) {
            const auto own = std::make_unique<Film>(pc, host, amd); Film& f = *own; const int opened = c.multiplier; int left = -1; step::PlanState tick; said += Words(c);
            for (int s = 0; s < 60; ++s) {
                const bool helper = c.sr && c.srMethod == Upscaler::Rtx; Truth t{ 1, 1, 1 }; if (helper) t.sr = 1000 / kFilm.fps / VsrCost({}, c.srLevel, false, Pix(c.outW, c.outH), c.srFamily, c.srMethod, 0);
                if (!helper && left < 0) left = s;
                f.Second(c, t); c = Again(tick, f, host, c);
            }
            f.film.Close(Quiet); said += std::format(", after {} s {}; ", left, Words(c));
            CHECK_MSG(left > 0 && c.sr && c.srMethod != Upscaler::Rtx && c.multiplier == opened, "%s, %s: a film keeps the helper: %s", host.id, card, said.c_str());
        }
        std::printf("  a slow helper, %s, %s: %d films begin with it: %sthen %s\n", host.id, card, films, said.c_str(), Words(PlanOf(pc, amd)).c_str());
        const Choice next = PlanOf(pc, amd), first = [&] { Pc none; return PlanOf(none, amd); }(); CHECK_MSG(films == 1 && next.sr && next.multiplier >= first.multiplier, "%s, %s: %d films begin with a helper that takes a picture's time each, then %s", host.id, card, films, Words(next).c_str());
        const auto pick = [&](const Costs& c) { return Decide({}, kFilm, kDisp, c, amd); }; auto store = measure::StoredCosts::read(pc.text); measure::TrialState at; at.since = 1; const learned::Asked again = learned::Next(store, kCard, Costs{}, at, int(measure::kFilmsKept), {}, pick);
        CHECK_MSG(again.plan.sr && again.plan.srMethod == Upscaler::Rtx && again.open.contains("VsrScale"), "%s, %s: the app's next start tries %s", host.id, card, Words(again.plan).c_str());
        Costs table; const bool put = learned::PutMs(store, table, kCard, learned::KeyOf("VsrScale", again.plan, int(kFilm.w), int(kFilm.h)), VsrCost({}, again.plan.srLevel, false, Pix(again.plan.outW, again.plan.outH), again.plan.srFamily, Upscaler::Rtx, 0), (pc.films + 1) * 86400000, 48, measure::kWatched, measure::Taken::Trial);
        Costs good; learned::Load(store, kCard, good); CHECK_MSG(put && good.vsrWaitMs == 0 && pick(good).srMethod == Upscaler::Rtx, "%s, %s: after a trial with its usual figure %s", host.id, card, Words(pick(good)).c_str());
    }
    {   // a film too short for its graph to settle teaches nothing; another graph shortly before a film's end: the figures of each are its own
        Pc shortFilm; Play(shortFilm, h, g, slow, 4); CHECK(measure::StoredCosts::read(shortFilm.text).empty());
        Pc two; const Choice was = Play(two, h, g, slow, 72, 60); const Costs real = Of(slow); int counts = 0, levels = 0; double worst = 0;
        measure::StoredCosts::read(two.text).each([&](const measure::CostKey& k, const measure::Known& x) {
            for (const auto& f : learned::kFgNames) if (k.method == f.method && k.level == f.level) { ++counts; worst = std::max(worst, std::fabs(x.ms / FgCost(real, f.m, f.q, k.times, Pix(k.outW, k.outH)) - 1)); }
            if (k.method.starts_with("nvidia.vsr")) { ++levels; worst = std::max(worst, std::fabs(x.ms / VsrCost(real, std::atoi(k.level.c_str()), false, Pix(k.outW, k.outH), was.srFamily, was.srMethod, 0) - 1)); }
        });
        CHECK_MSG(counts == 2 && levels == 2 && worst < 0.01, "%d counts, %d levels, %.3f off: %s", counts, levels, worst, Figures(two).c_str());
    }
    std::vector<int> gave;   // the count a late film takes: a host's that can make a picture cheaper (mpv), one's that can move the count alone (Kodi)
    for (const bool itself : { false, true }) for (const Host& host : { kHosts[1], kHosts[4] }) {   // the two rules together: a film planned with stored costs falls behind, takes the count its costs now say fits, and has the stored costs' count again by itself once it has been on time for a while, or at a seek
        const Truth quick{ 0.5, 0.7, 0.6 }, heavy{ quick.fg * 6, quick.sr * 4, quick.rest * 4 }; Pc pc; for (int i = 0; i < 4; ++i) Play(pc, host, g, quick);
        Film f(pc, host, g); Gives gives(host.route == kRoutePcMpv); gives.itself = itself; Choice c = f.Under(0); const int stored = c.multiplier;
        const auto play = [&](const Truth& t, int seconds) { for (int s = 0; s < seconds; ++s) { gives.Second(f, c, f.Second(c, t)); c = f.Under(gives.Most(), gives.Code()); } };
        play(quick, 30); const int kept = c.multiplier;
        play(heavy, 60); const int late = c.multiplier; const double left = 1 - c.predictedMs / c.budgetMs;
        play(quick, 10); const int still = c.multiplier;
        int after = 10; while (c.multiplier == late && after < 90) play(quick, 1), ++after;   // the plan's costs are those of the last minute: a load that ended a moment ago still counts in them
        const int last = c.multiplier; if (!itself) gives.Seek(), c = f.Under(gives.Most(), gives.Code());
        std::printf("  a late film, %s: stored costs x%d (first estimates x%d), kept x%d, late x%d with %.0f %% to spare, on time again x%d, after %d s x%d%s\n", host.id, stored, Decide({}, kFilm, kDisp, {}, g).multiplier, kept, late, left * 100, still, after, c.multiplier, itself ? " by itself" : " at a seek");
        CHECK_MSG(kept == stored && late < stored && late >= 1 && left >= 0 && still == late && last == (itself ? stored : late) && c.multiplier == stored && after >= 20, "%s: a late film with stored costs", host.id);
        gave.push_back(late);
    }
    CHECK_MSG(gave[0] == gave[1], "a late film: x%d in mpv, x%d in Kodi: one plan", gave[0], gave[1]);
    // the count a film is watched at (step/count.h): its costs move by a third and more, up or down, and Auto plans again without a break: the count stays, what a
    // frame costs gives way. At a seek it moves; and a late film's limit takes it down. MPC asks through its tick's plan (PlanTick), where the limit is the ladder's cap
    for (const Host& host : kHosts) for (const double by : { 0.5, 4.0 / 3, 3.0 }) {   // 0.5: a film that opened on the first estimates, on a PC that has learned meanwhile that more fits
        const Truth was = by < 1 ? Truth{ 0.5, 0.7, 0.6 } : Truth{ 1, 1, 1 }, now = by < 1 ? was : Truth{ by, by, by }; Pc pc; if (by < 1) for (int i = 0; i < 4; ++i) Play(pc, host, g, was);
        Film f(pc, host, g); Choice c = by < 1 ? Decide({}, kFilm, kDisp, {}, g) : f.Under(0); const int opened = c.multiplier; std::string moved;
        step::PlanState tick;
        const auto again = [&](int most, bool seek = false) { return Again(tick, f, host, c, most, seek); };
        for (int s = 0; s < 40; ++s) { f.Second(c, was); c = again(0); if (c.multiplier != opened) moved += std::format(" {}s x{}", s, c.multiplier); }
        for (int s = 0; s < 60; ++s) { f.Second(c, now); c = again(0); if (c.multiplier != opened) moved += std::format(" {}s x{}", 40 + s, c.multiplier); }
        const int late = opened - 1, given = again(late).multiplier, seek = again(0, true).multiplier;
        std::printf("  a film without a break, %s: its costs times %.2f: x%d stays%s, a late film's limit of %d gives x%d, a seek x%d\n", host.id, by, opened, moved.empty() ? "" : " NOT", late, given, seek);
        CHECK_MSG(moved.empty() && given == late && (by < 1 ? seek > opened : seek < opened), "%s: costs x%.2f, x%d without a break:%s; under a limit of %d x%d, at a seek x%d", host.id, by, opened, moved.c_str(), late, given, seek);
    }
    {   // MPC's ladder is offered the next picture step also where the held count does not fit any more: the trial of the step holds it too
        int over = 0, offered = 0; Gpu a = g; a.available |= 1u << kCapAnimeSr;
        for (const char* preset : { "visuals", "smoothness" }) for (const int drawn : { 0, 1 }) {
            Settings s; s.preset = preset; Source film = kFilm; film.contentClass = drawn; film.contentConf = 0.9f; const Choice runs = Decide(s, film, kDisp, {}, a);
            CoreIn in; in.display = &kDisp; in.visW = film.w; in.visH = film.h; const PlanSettings ps = ToCore<PlanSettings>(s, runs, in);
            for (double card = 1.05; card < 3; card += 0.05) {
                Costs c; c.card = card; step::PlanState st; if (Decide(s, film, kDisp, c, a).multiplier >= runs.multiplier) continue;
                const step::PlanOut o = step::PlanTick(st, { 1000, 1000.0, {}, 0, 0, false, 0, false, false, false, 0, true, ps.fgBackend, false, ps }, { s, film, kDisp, c, a, WalkPolicy(policy::Resolve(s.preset)), {}, runs });
                CHECK(o.choice.multiplier == runs.multiplier); ++over; offered += o.costNext > 0;
            }
        }
        std::printf("  a held count that does not fit: %d plans, a picture step offered in %d\n", over, offered); CHECK_MSG(over > 0 && offered * 4 >= over * 3, "a picture step offered in %d of %d plans", offered, over);
    }
    {   // the one plan that may take frames without a break: the picture is newly measured as drawn and the anime upscaler, which the preset puts first, comes on; an older verdict takes none
        Source drawn = kFilm; drawn.contentClass = 1; drawn.contentConf = 0.9f; Costs heavy; std::fill(std::begin(heavy.animeSrLearned), std::end(heavy.animeSrLearned), 15.0); Gpu a = g; a.available |= 1u << kCapAnimeSr;
        const auto plan = [&](const Settings& s, const Running& r) { return Decide(s, drawn, kDisp, heavy, a, r); };
        const Choice runs = Decide({}, kFilm, kDisp, {}, g), taken = step::PlanCount({ .drawn = true }, runs, {}, {}, plan), stays = step::PlanCount({}, runs, {}, {}, plan), again = step::PlanCount({ .drawn = true }, taken, {}, {}, plan);
        std::printf("  newly drawn: x%d %d, taken x%d %d, an older verdict x%d %d, once more x%d\n", runs.multiplier, int(runs.srMethod), taken.multiplier, int(taken.srMethod), stays.multiplier, int(stays.srMethod), again.multiplier);
        CHECK(taken.srMethod == Upscaler::Anime && taken.multiplier < runs.multiplier && stays.multiplier == runs.multiplier && again.multiplier == taken.multiplier);
        {   // the upscaler goes for a reason of the player's own: the pictures that gave way for it are back, once and for nothing else; a host that keeps a running count goes with both ways
            const auto without = [&](const Settings& s, const Running& r) { return Decide(s, drawn, kDisp, heavy, g, r); };
            const Choice back = step::PlanCount({ .lighter = true }, taken, {}, {}, without), kept = step::PlanCount({}, taken, {}, {}, without), more = step::PlanCount({ .lighter = true }, back, {}, {}, without);
            std::printf("  the upscaler goes: x%d, without that reason x%d, once more x%d\n", back.multiplier, kept.multiplier, more.multiplier);
            CHECK(back.multiplier > taken.multiplier && kept.multiplier == taken.multiplier && more.multiplier == back.multiplier);
            CHECK(step::Moves({ .drawn = true }, runs, taken) && step::Moves({ .lighter = true }, taken, back) && !step::Moves({}, runs, taken) && !step::Moves({ .drawn = true }, taken, back) && !step::Moves({ .lighter = true }, runs, back));
        }
        Costs dear; dear.card *= 3; a.available &= ~(1u << kCapAnimeSr);   // no anime upscaler here: the verdict alone takes none
        CHECK(Decide({}, drawn, kDisp, dear, a).multiplier < runs.multiplier && step::PlanCount({ .drawn = true }, runs, {}, {}, [&](const Settings& s, const Running& r) { return Decide(s, drawn, kDisp, dear, a, r); }).multiplier == runs.multiplier);
    }
    for (const Host& x : kHosts) {   // film grain removal, in front of the graph: what the core's account says of it is stored whoever plays the film, and the next plan counts it. Not where nobody could
        // look yet, not with too few times, not beside a quiet figure once others used the card
        Settings on; on.grainRemoval = 1; Costs none; const Choice c = Decide(on, kFilm, kDisp, none, g); double ms[4] = {};
        const struct { double p95; uint32_t n, state; } says[] = { { 9, 480, 0 }, { 9, 20, measure::kWatched }, { 7, 480, measure::kWatched }, { 20, 480, measure::kWatched | measure::kLoaded } }; Pc pc;
        for (size_t i = 0; i < std::size(says); ++i) {
            gGrain = { sizeof gGrain, uint32_t(measure::element::Grain), 0, says[i].n, says[i].p95, says[i].p95, 1, 0, says[i].state };
            Same(pc, x, g, c, slow);
            const Costs next = CoreFilm::Stored(Costs{}, kCard, Quiet, HomeOf(pc)); ms[i] = next.grain.learned ? GrainCost(next, kFilm.w, kFilm.h) : 0;
        }
        gGrain = {}; CHECK_MSG(ms[0] == 0 && ms[1] == 0 && std::fabs(ms[2] - 7) < 0.01 && std::fabs(ms[3] - 7) < 0.01, "%s: grain removal counts %.2f %.2f %.2f %.2f ms", x.id, ms[0], ms[1], ms[2], ms[3]);
    }
    {   // the share from which others count is the preset's number: at 0.14 a tenth is still quiet
        Pc pc; pc.others = 0.1; Play(pc, h, g, slow); CHECK(pc.text.find("doubt") == pc.text.npos);
        // the user takes another preset in the middle of the film: its own number counts from there
        const policy::Set shipped = policy::Build({}); policy::Policy strict = policy::Find(shipped, "visuals")->order.policy;
        strict.id = strict.name = "strict"; strict.readOnly = false; strict.numbers = { { "others", 0.05 } }; policy::Install(policy::Build({ { "strict", policy::format(strict) } }));
        Film f(pc, h, g); const Choice c = f.Under(0); const auto play = [&] { for (int s = 0; s < 40; ++s) f.Second(c, slow); return f.film.seen().loaded.load(); };
        const bool before = play(); f.preset = "strict"; const bool after = play(); policy::Install(policy::Build({}));
        CHECK_MSG(!before && after, "a tenth used by others: loaded %d under Prefer visuals, %d under the user's stricter preset", int(before), int(after));
    }
}

LOGIC_MODULE(count_question)   // the one question: what frees the count, and nothing else does; why a held one makes no more is said as it is
{
    const Gpu g = [] { Gpu x = PlanGpu("rtx50"); x.name = L"NVIDIA GeForce RTX 5090"; return x; }();
    using S = step::Since; const Choice runs = Decide({}, kFilm, kDisp, {}, g); Costs dear; dear.card *= 3;
    const auto plan = [&](const Settings& s, const Running& r) { return Decide(s, kFilm, kDisp, dear, g, r); };
    const int free = plan({}, {}).multiplier; CHECK(free < runs.multiplier);
    for (const S& since : { S{ .open = true }, S{ .broke = true }, S{ .user = true }, S{ .screen = true }, S{ .cadence = true } }) CHECK(step::PlanCount(since, runs, {}, {}, plan).multiplier == free);
    const Choice held = step::PlanCount({}, runs, {}, {}, plan); CHECK_MSG(held.multiplier == runs.multiplier && held.stoppedAt.find(L"stays while the film plays") != held.stoppedAt.npos, "held: x%d, %s", held.multiplier, pm::stored::Bytes(held.stoppedAt).c_str());
    Settings low; low.autoCap = 2; const Choice under = step::PlanCount({}, runs, low, {}, plan); CHECK_MSG(under.multiplier == 2 && under.stoppedAt.find(L"after late frames") != under.stoppedAt.npos, "under a limit: x%d, %s", under.multiplier, pm::stored::Bytes(under.stoppedAt).c_str());
    Choice one = runs; ChoiceMultOf(one, 1, 0); CHECK_EQ(pm::stored::Bytes(step::PlanCount({}, one, {}, {}, plan).stoppedAt), std::string("1x stays while the film plays without a break"));
    for (const FgMethod m : { FgMethod::Vfg, FgMethod::Dlssg }) for (const double by : { 3.0, 30.0 }) {   // 30: no count of it fits any more
        Settings own; own.fgMethod = m; Costs c; c.card *= by; const Choice was = Decide(own, kFilm, kDisp, {}, g), now = step::PlanCount({}, was, own, {}, [&](const Settings& s, const Running& r) { return Decide(s, kFilm, kDisp, c, g, r); });
        CHECK_MSG(was.multiplier > 1 && now.multiplier == was.multiplier && now.fgMethod == m, "a method of the user's, costs x%.0f: x%d, held x%d", by, was.multiplier, now.multiplier);
    }
    {   // time to spare: up to what the film had and no further, never down, and only what fits
        Costs cheap; cheap.card *= 0.4; const auto light = [&](const Settings& s, const Running& r) { return Decide(s, kFilm, kDisp, cheap, g, r); }; const int k = runs.multiplier;
        const int same = step::PlanCount({ .spare = k }, runs, {}, {}, light).multiplier, more = step::PlanCount({ .spare = k + 1 }, runs, {}, {}, light).multiplier, all = light({}, {}).multiplier, dearer = step::PlanCount({ .spare = k + 1 }, runs, {}, {}, plan).multiplier;
        Settings three; three.autoCap = 3; const Choice two = [&] { Choice c = runs; ChoiceMultOf(c, 2, 0); return c; }(); const int part = step::PlanCount({ .spare = k }, two, three, {}, light).multiplier;
        CHECK_MSG(all > k && same == k && more == k + 1 && dearer == k && part == 3, "time to spare: x%d runs and x%d would fit; had x%d: x%d, had x%d: x%d, nothing to spare x%d, under a limit of 3 x%d", k, all, k, same, k + 1, more, dearer, part);
    }
    Settings fixed; fixed.smoother = 3; CHECK(step::PlanCount({}, runs, fixed, {}, plan).multiplier == 3);   // the user's own count
}

// a preset that puts the count before the pictures' quality: the late film's plan makes the same count for less, so that gives way and the count stays; the host's next plan has it. Late all the
// same: then pictures go, once. With time to spare both are back, by the same plan
LOGIC_MODULE(cheaper_pictures)   // of its own, as the one above: core_film's films nearly fill the stack
{
    int seen = 0, kept = 0, back = 0, fewer = 0; const Display& d = kDisp;
    for (const char* card : { "rtx50", "rtx40", "rtx30" }) for (double by = 1.05; by < 4; by += 0.05) {
        const Gpu x = PlanGpu(card); Settings s; s.preset = "smoothness"; Costs now; Choice runs = Decide(s, kFilm, d, now, x);
        Costs dear; dear.card *= by; const Choice want = Decide(s, kFilm, d, dear, x); if (!(want.multiplier == runs.multiplier && step::FgGivesWay(runs, want))) continue;
        ++seen; step::LateFilm late(policy::OrderOf(s.preset)); late.Shown(d.refreshHz, kFilm.fps, false); now = dear; double t = 100, media = 0; const Choice first = runs;
        const auto under = [&](int most, int code, bool beside) { Settings u = s; u.autoCap = most; Running r; r.ladderUpCap = code; if (beside) r.fgRunningMethod = int(runs.fgMethod), r.fgRunningQ = runs.fgQuality, r.fgRunningMult = runs.multiplier; return step::PlanCount({ .open = !beside }, runs, u, r, [&](const Settings& a, const Running& b) { return Decide(a, kFilm, d, now, x, b); }); };
        const auto plays = [&](double ms, double seconds, step::Since what) {   // true: something was given up, or came back (what.spare)
            for (const double end = media + seconds; media < end; media += 1 / kFilm.fps) {
                t += std::max(ms / 1000, 1 / kFilm.fps); late.Work(ms, 1000 / kFilm.fps); late.Picture({ .handoff = int64_t(t * 1e7) }, int64_t(media * 1e7));
                const auto g = step::GiveWay(late, t, runs, true, under); if (g == step::LateFilm::Gives::Nothing && !(what.spare && step::CountBack(late, t, runs, under))) continue;
                if (g == step::LateFilm::Gives::Step && !late.Cheaper()) continue;
                if (what.spare) what.spare = late.Top(); what.cheaper = late.Cheaper() && g == step::LateFilm::Gives::Step;
                Settings u = s; u.autoCap = late.Cap(); Running r; r.ladderUpCap = late.Code(); r.fgRunningMethod = int(runs.fgMethod), r.fgRunningQ = runs.fgQuality, r.fgRunningMult = runs.multiplier;
                runs = step::PlanCount(what, runs, u, r, [&](const Settings& a, const Running& b) { return Decide(a, kFilm, d, now, x, b); }); return true;
            }
            return false;
        };
        (void)plays(55, 60, {}); const bool cheaper = runs.multiplier == first.multiplier && step::FgGivesWay(first, runs); kept += cheaper;
        const auto saved = std::pair{ late, runs }; (void)plays(40, 4, {}); now = {}; (void)plays(12, 60, { .spare = 1 }); back += runs.multiplier == first.multiplier && runs.fgQuality == first.fgQuality;
        std::tie(late, runs) = saved; now = dear; int steps = 0; while (runs.multiplier == first.multiplier && steps < 5) (void)plays(55, 60, {}), ++steps; fewer += runs.multiplier < first.multiplier && steps == 1;
    }
    std::printf("  late, and the plan makes the same count with cheaper pictures: %d plans, the count kept in %d, both back in %d, fewer pictures only after it in %d\n", seen, kept, back, fewer);
    CHECK_MSG(seen > 0 && kept == seen && back == seen && fewer == seen, "%d plans: kept %d, back %d, fewer %d", seen, kept, back, fewer);
}
