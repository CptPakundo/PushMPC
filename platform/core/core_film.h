// platform/core/core_film.h - what one film on the Windows core costs, the same for every host of the core (the DirectShow filter, mpv's module, VapourSynth's
// host with VLC's and Kodi's bridge): the one store (logic/measure/cost_store.h) is read before the film's first plan; while it plays the graph's pictures are
// timed (core_account.h) and looked at for other programs (load_look.h); what they cost goes back into the store under the names of learned_costs.h. A host
// calls Stored, Open, Tick once a second and Close, and says what its graph runs; it holds its own lock round each call. Contract: tests/contract/core_film.cpp
#pragma once
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <format>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "../../logic/auto/learned_costs.h"
#include "../../logic/auto/methods.h"
#include "../../logic/measure/frame_time.h"
#include "../../logic/settings/same_graph.h"   // PlanSettings, GraphPart
#include "../os/load_look.h"
#include "../os/power.h"
#include "../store/cost_file.h"
#include "core_account.h"

namespace pm {

// ------------------------------------------------------------------------------------------------ frame generation's figure
// a GPU timing's label = the count the core stamped on its pair (PushCoreGpuTiming.pairMultiplier), 0 (an older core): the graph's
inline int TimingK(uint32_t pairK, int label) { return pairK ? int(pairK) : label; }
// Each sample against its OWN count's prior and show cost (norm(k) -> FgNorm), r = max(ms - show, ms * 0.5) / prior, then one p95 over the ratios. Without a
// plan of counts (plan 0) every sample is the label's. Under 48 samples or a prior <= 0: 0 (no fit)
struct FgSample { uint32_t pairK; double ms; };
inline constexpr size_t kFgFitMinSamples = 48; inline constexpr double kFgFitPct = 0.95;
struct FgNorm { double prior, show; };
template <class Norm> inline double FgFitRatio(uint32_t plan, int label, const FgSample* s, size_t n, Norm norm)
{
    std::vector<double> r;
    for (size_t i = 0; i < n; ++i) {
        const FgNorm k = norm(plan ? TimingK(s[i].pairK, label) : label);
        if (!(k.prior > 0)) return 0;
        r.push_back(std::max(s[i].ms - k.show, s[i].ms * 0.5) / k.prior);
    }
    if (r.size() < kFgFitMinSamples) return 0;
    std::sort(r.begin(), r.end());
    return r[std::min(r.size() - 1, size_t(r.size() * kFgFitPct))];
}

class CoreFilm {
public:
    static constexpr double kSettleSec = 3, kFirstFigureSec = 2;   // a graph's first timings are not its own yet; then kLeastSamples pictures at 24 a second
    static constexpr size_t kLeastSamples = kFgFitMinSamples, kDebandPasses = 64;   // kDebandPasses: the passes behind the core's deband median
    using Say = std::function<void(const std::string&)>;
    // from the system; a test gives its own
    struct Home {
        std::function<measure::StoredCosts()> load = [] { return cost_file::Load(); };
        std::function<StoreSave(const measure::StoredCosts&)> add = [](const measure::StoredCosts& s) { return cost_file::Add(s, cost_file::Folder(), cost_file::kFilmEndMs); };
        std::function<std::unique_ptr<platform::ILoadProbe>()> probe = [] { return platform::MakeLoadProbe(); };
        std::function<bool()> battery = [] { return platform::OnBattery(); };
        std::function<int64_t()> wallMs = [] { return cost_file::NowMs(); };
    };
    // what the running graph makes its pictures with, as its host knows it
    struct Runs {
        PlanSettings set{};                          // the settings it runs with
        std::string preset;                          // the user's, as his film's plans read it now: from which share on other programs count as load is its data
        uint32_t fg = PUSHCORE_FG_NONE; int anime = -1; Caps core;   // what frame generation and which anime model really run, and the most the core makes
        uint32_t w = 0, h = 0;                       // the pictures it hands out
        Source film; Display display;
        SrWay way = SrWay::Once; bool clean = false, coreToneMap = false;   // of its plan (Choice): the optional way to enlarge, artifact reduction, who tone-maps
        double debandMs = -1;                        // the core's median of its last passes
        bool settled = true;                         // false: newer settings wait for their graph
        void Plan(const Choice& c) { way = c.srWay; clean = c.artifactReduction; coreToneMap = c.coreToneMap; }
        void Core(const PushCoreStats& s) { fg = s.fgBackend; anime = s.srMethod == PUSHCORE_SR_METHOD_PMML && s.animeSrModel < uint32_t(kAnimeSrModels) ? int(s.animeSrModel) : -1; debandMs = s.debandActive ? s.debandMs : -1; }
    };

    // What a plan counts with on this card: its first estimates (c) under what this PC measured, by whatever player, engine module and trial
    static Costs Stored(Costs c, const learned::Who& who, const Say& say, const Home& home = {})
    {
        if (who.card.empty()) return c;
        const learned::Loaded got = learned::Load(home.load(), who, c);
        if (got.card) say(std::format("card factor {:.2f} measured with PushFlow (replaces the name table)", c.card));
        std::string all;
        for (const auto& s : learned::Slots(c)) if (learned::Measured(s)) all += std::format("{}{} {:.3f}", all.empty() ? "" : ", ", learned::CardOf(s.name), *s.v);
        say(std::format("measured costs of {} (driver {}): {} values{}{}; PushFlow {} (Balanced {:.1f} + {:.1f} ms per frame at 4K)", who.card, who.driver, got.values, all.empty() ? "" : ": ", all,
            c.pfBenched ? "timed here" : "estimated", c.pfFirst[1], c.pfNext[1]));
        return c;
    }

    explicit CoreFilm(int64_t second, Home home = {}) : second_(second), home_(std::move(home)) {}   // second: one of the host's clock, in which every time here is

    // what any thread may read of it, without the host's lock (as account.notes): when the film began, ms since 1970 (the store's name for it; 0: none yet), and
    // whether other programs use the card just now
    struct Seen { std::atomic<int64_t> at = 0; std::atomic<bool> loaded = false; };
    const Seen& seen() const { return seen_; }

    CoreAccount account;   // what the running graph's pictures cost
    Costs costs;           // what every plan of the film counts with, a late film's too: as the card does now (Tick)

    // The film that plays from now on, with the costs it was planned with (Stored). film: what names it among this player's; the same one opened again (a
    // player that builds its filter anew at every seek) goes on with what it measured. Returns: another film than before
    bool Open(const Costs& c, learned::Who who, const std::string& film, const Say& say)
    {
        Save(say);
        const bool another = !seen_.at || film != film_;
        if (another) { measured_ = measure::StoredCosts(); seen_.at = std::max(home_.wallMs(), seen_.at + 1); film_ = film; loadSeen_ = false; }
        who_ = std::move(who); costs = quiet_ = c;
        return another;
    }
    bool Looking() const { return look_ && look_->Busy(); }   // a look is under way
    // another graph makes the pictures from now on, or they come at another rate: what was timed before is not its cost
    void Graph(int64_t now) { account.Clear(); from_ = now; told_ = false; }
    void Rate(int64_t now) { from_ = std::max(from_, now); }

    // the pictures timed since the last call, at most once a second; the DirectShow filter takes them itself, under two locks (core_account.h)
    void Read(const PushCoreApi& api, PushCore* core, int64_t now) { if (std::exchange(core_, core) != core) Graph(now); account.Read(api, core, now, second_); }
    // once a second while the film plays: were the pictures alone on the card, and what do they cost
    void Tick(const Runs& r, int64_t now, const Say& say)
    {
        if (ran_.w && !Same(r)) Graph(now);
        ran_ = r;
        if (std::exchange(preset_, r.preset) != r.preset) Rest();   // the next look counts by the new share
        Look(r, say);
        if (!r.w || !r.h) return;
        const uint32_t pc = home_.battery() ? uint32_t(measure::kBattery) : 0u;
        Learn(costs, r, pc | (loadSeen_ ? uint32_t(measure::kLoaded) : 0u), false, say);
        if (loadSeen_) Learn(quiet_, r, pc, true, say);
    }
    // The film falls behind and its host plans what gives way: the costs as the newest pictures of the running graph say, not smoothed and not waiting for the
    // look at other programs, whose load slows this film too. Nothing of it is kept for later films. Under a figure's least pictures: as they are
    void CatchUp(const Say& say) { if (ran_.w && ran_.h) Learn(costs, ran_, 0, false, say, false); }
    // the pictures stop for good or for now
    void Close(const Say& say) { Rest(); Save(say); }
    void Rest() { look_.reset(); lookAt_ = 0; seen_.loaded = false; }   // no more looks: the thread that looks ends
    void Save(const Say& say) { Write(Unsaved(), say, home_); }
    // in two steps, for a host that must not hold its lock while the file is written
    measure::StoredCosts Unsaved() { return std::exchange(unsaved_, false) ? measured_ : measure::StoredCosts{}; }
    static void Write(const measure::StoredCosts& s, const Say& say, const Home& home = {}) 
    {
        const StoreSave is = s.empty() ? StoreSave::Unchanged : home.add(s);
        if (is == StoreSave::Busy) say("measured costs: not kept, the store's lock was not had"); else if (is == StoreSave::Failed) say("measured costs: the store could not be written");
    }

private:
    // the same work as at the last tick; what starts after a graph is open (its method, its model) is no other work
    bool Same(const Runs& r) const
    {
        const PlanSettings a = GraphPart(r.set), b = GraphPart(ran_.set);
        return std::memcmp(&a, &b, sizeof a) == 0 && r.w == ran_.w && r.h == ran_.h && (r.fg == ran_.fg || ran_.fg == PUSHCORE_FG_NONE) && (r.anime == ran_.anime || ran_.anime < 0);
    }
    // Were the pictures timed since the last look measured while other programs used this card? A look at the first picture, one when a graph has enough of
    // them for its first figure, then one per stretch a figure looks back on (account.h kWindow), as the engines without the core; none while no pictures are
    // timed. The look runs on a thread of its own: its answer counts at the next tick, for the pictures it was asked about
    void Look(const Runs& r, const Say& say)
    {
        const int64_t newest = account.Newest(), figure = Settled() + int64_t(kFirstFigureSec * double(second_));
        if (const auto said = look_ ? look_->Take() : std::nullopt) {
            if (seen_.loaded.exchange(said->loaded) != said->loaded) say(said->late ? "Auto: nobody can say in time whether another program uses this GPU: costs measured now are kept in doubt" : said->loaded ? "Auto: another program uses this GPU: costs measured now are kept in doubt" : "Auto: the GPU is ours alone again");
            if (said->loaded && !loadSeen_) { loadSeen_ = true; quiet_ = costs; }
            account.Judge(judged_, said->upTo, said->loaded, said->known);
            const auto at = [&](int64_t t) { return int64_t(double(t) * double(measure::kSecond) / double(second_)); };
            if (said->known) account.notes->State(measure::kWatched | (said->loaded ? measure::kLoaded : 0u), at(judged_), at(said->upTo));
            judged_ = said->upTo; debandJudged_ = debandAsked_;
        }
        if (std::exchange(newest_, newest) < newest) {
            if (!look_) look_ = std::make_unique<platform::LoadLook>(learned::ForeignShare(preset_), platform::ThisProcess(), platform::OurPrograms(), home_.probe);
            const bool due = !lookAt_ || (lookAt_ < figure && newest >= figure) || double(newest - lookAt_) / double(second_) >= double(measure::kWindow) / double(measure::kSecond);
            if (due && look_->Ask(newest)) { lookAt_ = newest; debandAsked_ = r.debandMs; }
        } else if (look_) { look_->Pause(); lookAt_ = 0; seen_.loaded = false; }
    }
    // 3 s after the graph started, and 3 s after a playback-rate change (the admission's reduced groups and the old rate's pictures are still in the timings then)
    int64_t Settled() const { return from_ + int64_t(kSettleSec * double(second_)); }
    // Refines c from the times of the running graph (p95 over its pictures; only full frame generation groups count), smoothed: how the card does now, for
    // this film's decisions. What is kept for later films is the store's rule: the quiet pictures' figure, and where there is none the loaded ones', in doubt
    void Learn(Costs& c, const Runs& r, uint32_t state, bool quietOnly, const Say& say, bool keep = true)   // keep: false: CatchUp
    {
        const PlanSettings& a = r.set;
        const double pix = Pix(r.w, r.h), pixFilm = Pix(r.film.w, r.film.h);
        c.srcPix = pixFilm;
        // a member's new value: into c, and into the store under its method, level and the pictures made of one (0: it makes none)
        const auto teach = [&](double& v, bool& known, double x, const std::string& method, const std::string& level, int times, size_t n, bool whole = false) {   // whole: not smoothed
            v = keep && known && !whole ? v * 0.5 + x * 0.5 : x; known = true;
            if (!keep) return;
            unsaved_ |= learned::Put(measured_, c, who_, { {}, {}, method, level, times, int(r.film.w), int(r.film.h), int(r.w), int(r.h) }, v, seen_.at, n, state);
        };
        std::vector<double> sr, nr, hdr, rest, hold;
        std::vector<FgSample> fg; int kOff = 0;   // kOff: samples whose pair ran at another count than the label
        const bool signs = a.multiplier >= 2 && a.heldFrames != 0 && (a.holdFlags & PUSHCORE_HOLD_SIGNS) != 0;   // the sign hold has a cost of its own in the plan
        const int mult = std::min<int>(int(a.multiplier), MaxMultiplier(MethodOf(r.fg), r.core));   // capped for the methods that make 2x alone
        state |= measure::kWatched;
        for (const auto& s : account.Pictures()) {
            if (s.at < Settled() || (keep && s.at > judged_) || (quietOnly && s.loaded)) continue;
            if (!s.watched) state &= ~uint32_t(measure::kWatched);
            const measure::FrameTimes own = measure::FrameTime(s.t, signs);
            const bool full = s.level == 0 && own.fgMs > 0;
            if (a.multiplier >= 2 && full) { fg.push_back({ s.t.pairMultiplier, own.fgMs }); kOff += TimingK(s.t.pairMultiplier, mult) != mult; }
            if (a.sr && s.t.srMs > 0) sr.push_back(s.t.srMs);
            if (a.nr && s.t.nrMs > 0) nr.push_back(s.t.nrMs);
            if (a.videoHdr && s.t.videoHdrMs > 0) hdr.push_back(s.t.videoHdrMs);
            // the rest of the graph (colour, conversions, the cut guard): its own work minus the timed stages, no waits; full groups only
            if (a.multiplier < 2 || full) { if (own.restMs >= 0 && (!signs || own.signsMs > 0)) rest.push_back(own.restMs); if (own.signsMs > 0) hold.push_back(own.signsMs); }
        }
        const auto p95 = [](std::vector<double>& v) { std::sort(v.begin(), v.end()); return v[std::min(v.size() - 1, size_t(v.size() * kFgFitPct))]; };
        const auto within = [](double x, learned::Sound s) { return std::isfinite(x) && x > s.lo && x < s.hi; };
        if (fg.size() >= kFgFitMinSamples && KnownFg(r.fg)) {
            const FgMethod m = MethodOf(r.fg); const int q = CoreFgQuality(m, a), key = FgKeyOf(m, q);
            // the renderer's work for the shown pictures runs on the same card meanwhile and stretches the batch: Decide adds it separately (ShowCost), so it
            // is taken out here, per sample at its pair's count
            const double x = FgFitRatio(a.plan, mult, fg.data(), fg.size(), [&](int k) { return FgNorm{ FgPrior(c, m, q, k, pix), ShowCost(c, r.display, r.film.hdr && !r.display.hdr, r.coreToneMap, k, pix, pixFilm) }; });
            if (within(x, learned::kFgRatio)) { TakeSize(c, key, c.fgScale[key], pix); teach(c.fgScale[key], c.fgLearned[key], x, learned::kFgNames[key].method, learned::kFgNames[key].level, mult, fg.size()); }
            if (!std::exchange(told_, true)) say(std::format("Auto: {} of {} frame generation times ran at another count than {}x ({})", kOff, fg.size(), mult, a.plan ? "each counted at its own" : "all counted at this one"));
        }
        if (sr.size() >= kLeastSamples) {
            const Upscaler um = UpscalerOfCore(a.srMethod) == Upscaler::Auto ? Upscaler::Rtx : UpscalerOfCore(a.srMethod);   // the one map (plain / none: RTX, as asked)
            const double ms = p95(sr); const int level = int(a.srQuality), style = int(a.srFamily);
            Costs prior = c;
            if (r.way != SrWay::Once) {   // an optional way to enlarge: its own ratio, the plain pass's stays as it is
                const int i = r.way == SrWay::Above; prior.srWayScale[i] = 1.0;
                const Extent via = Between({ r.film.w, r.film.h }, { r.w, r.h });
                const double base = SrCost(prior, r.way, Pix(via.w, via.h), level, false, pix, style, UpscalerOfCore(a.srMethod), 0);
                if (const double x = base > 0 ? ms / base : 0; within(x, learned::kWayRatio)) teach(c.srWayScale[i], c.learnedSrWay[i], x, learned::WayMethod(UpscalerOfCore(a.srMethod), style), learned::WayLevel(level, r.way), 0, sr.size());
            } else if (a.srMethod == PUSHCORE_SR_METHOD_PMML) {   // the anime upscaler: the stage's own time per input megapixel, per model
                if (const double x = r.anime >= 0 ? AnimeSrLearnFromGpu(ms, sr.size(), r.film.w, r.film.h) : 0; x > 0) { double& v = c.animeSrLearned[r.anime]; bool known = v > 0; teach(v, known, x, learned::kAnime, learned::CardOf(AnimeSrModel(r.anime).id), 0, sr.size()); }
            } else {
                const UpRow& u = UpRowOf(um); prior.vsrScale = 1.0; prior.vsrWaitMs = 0; prior.sizeLaw[kSizeVsr] = {}; if (u.ms) prior.*u.scale = 1.0;
                const double base = VsrCost(prior, level, r.clean, pix, style, um, 0), x = base > 0 ? ms / base : 0;
                const bool helper = learned::Waits(x);   // no mean with another level's then
                if (!within(x, learned::kUpscaleRatio)) {}
                else if (um == Upscaler::Rtx) { TakeSize(c, kSizeVsr, c.vsrScale, pix); const bool waited = std::exchange(c.vsrWaitMs, helper ? ms : 0) > 0; teach(c.vsrScale, c.learnedVsr, x, learned::VsrMethod(style), learned::VsrLevel(level, r.clean), 0, sr.size(), helper || waited); }
                else if (u.ms) teach(c.*u.scale, c.*u.learned, x, u.method, "", 0, sr.size(), helper);
            }
        }
        // Neural Rendering per processed megapixel at the running graph's work size and temporal flag (the preset dials, else the engine's defaults); "NrMs" only
        // from a 1080p-class graph without it. Its input is the upscaler's output: the graph's output size, as Decide plans it
        if (nr.size() >= kLeastSamples) {
            const bool dials = (a.extMask & PUSHCORE_EXT_NR_DIALS) != 0; const int size = dials ? int(a.nrSize) : kNrSizeRealtime, t = dials && a.nrTemporal ? 1 : 0;
            const double mpx = NrWorkMpx(int(r.w), int(r.h), size), ms = p95(nr); const int cls = NrCostClass(mpx);
            if (mpx > 0) { teach(c.nrPerMpx[cls][t], c.nrLearnedAt[cls][t], ms / mpx, learned::kNr, learned::NrLevel(size, t != 0), 0, nr.size()); c.nrAtMpx[cls][t] = mpx; }
            if (cls == 0 && !t) { c.nrMs = c.learnedNr ? c.nrMs * 0.5 + ms * 0.5 : ms; c.learnedNr = true; }
        }
        if (hdr.size() >= kLeastSamples) teach(c.hdr4k, c.learnedHdr, p95(hdr) / std::max(1e-3, pix * c.card), learned::kHdr, "", 0, hdr.size());
        // (not while new settings wait for their graph: the samples are still the running graph's, the hold flags not: the sign hold's time must never reach base4k)
        if (rest.size() >= kLeastSamples && r.settled) teach(c.base4k, c.learnedBase, std::clamp(Rest4k(c, p95(rest), int(a.multiplier), pix), kBase4kMin, kRestMax), learned::kRest, "", 0, rest.size());
        if (hold.size() >= kLeastSamples && r.settled) teach(c.signs4k, c.learnedSigns, std::clamp(p95(hold) / std::max(1e-3, pix * c.card), kSigns4kMin, kRestMax), learned::kSigns, "", 0, hold.size());
        // deband: the core's median of the last passes, back to the medium-strength 1080p equivalent (x1.3 for the p95)
        const auto& pictures = account.Pictures(); bool mixed = false; size_t passes = 0;
        for (size_t i = pictures.size(); quietOnly && i-- > 0 && passes < kDebandPasses;) if (pictures[i].at <= judged_) { mixed |= pictures[i].loaded; ++passes; }
        if (keep && a.deband && !mixed && debandJudged_ > 0 && r.film.w && r.film.h) {
            const double unit = DebandCost(Costs{}, int(a.debandStrength), r.film.w, r.film.h) / Costs{}.deband1080, x = debandJudged_ * 1.3 / std::max(1e-3, unit);
            if (within(x, learned::kDebandMs)) teach(c.deband1080, c.learnedDeband, x, learned::kDeband, std::to_string(a.debandStrength), 0, kDebandPasses);
        }
        // film grain removal, from the core's account, which knows of each time what others did then (CatchUp: also before anybody looked)
        // ... and putting it back, over the finished pictures
        const auto grain = [&](bool runs, const PushCoreElementCost& g, Costs::Sized& to, double at, const char* method) {
            if (!runs || g.count < kLeastSamples || !(at > 0) || (keep && !(g.state & measure::kWatched)) || (quietOnly && (g.state & measure::kLoaded)) || !within(g.msP95, learned::kGrainMs)) return;
            state = (state & measure::kBattery) | (g.state & (measure::kWatched | measure::kLoaded)); bool known = to.at.contains(at);
            teach(to.at[at], known, g.msP95, method, "", 0, g.count); to.learned = true; to.asks.erase(at); };
        grain(a.grainRemoval != 0, account.Grain(), c.grain, pixFilm, learned::kGrain);
        grain(a.grainRemoval != 0 && (a.extMask & PUSHCORE_EXT_GRAIN_BACK) != 0, account.GrainBack(), c.grainBack, pix, learned::kGrainBack);
    }

    const int64_t second_; const Home home_;
    learned::Who who_; std::string film_, preset_; Seen seen_;   // preset_: the one the looks count by
    measure::StoredCosts measured_; bool unsaved_ = false;   // what this film measured; the store does not have all of it yet
    // once other programs used the card in this film, what is kept goes on from the quiet pictures alone (quiet_); all of them still teach costs
    bool loadSeen_ = false; Costs quiet_;
    std::unique_ptr<platform::LoadLook> look_;
    // up to where the looks' answers go (what is newer is not learned from yet), the newest picture a tick ago, the one the last look was asked for (0: the
    // next look starts a window), and since when the running graph makes them; the deband's figure as it was asked about, then as it was judged
    int64_t judged_ = 0, newest_ = 0, lookAt_ = 0, from_ = 0; double debandAsked_ = -1, debandJudged_ = -1;
    bool told_ = false;
    Runs ran_; const PushCore* core_ = nullptr;
};

}  // namespace pm
