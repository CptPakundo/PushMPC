// logic/auto/learned_costs.h - between the one store of measured costs (logic/measure/cost_store.h) and what a plan counts with (pm::Costs): which row
// of the store each learned member is, and how its ms become that member. The store holds ms as they were measured; a member is those ms against the
// shape of the same work (Slot.unit), so a figure serves every size and multiplier the shape covers. What counts of several figures is the store's rule,
// not this file's. Pure: no OS, no GPU, no I/O. Contract: tests/contract/learned.cpp
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>
#include "../measure/cost_store.h"
#include "../measure/trial.h"
#include "anime_sr.h"
#include "methods.h"    // UpRow, VsrCost
#include "nr_cost.h"
#include "plan_costs.h"
#include "plan_types.h"   // Choice
#include "policy_set.h"   // types.json others

namespace pm::learned {

using measure::CostKey; using measure::Figure; using measure::StoredCosts;

// others' share of a shader node (or the processor) from which it counts as load: the user's preset's number (types.json others)
inline double ForeignShare(std::string_view preset) { return policy::NumberOf(preset, policy::Num::Others); }
inline constexpr const char* kCore = "core";    // CostKey.engine: the Windows core, whatever player runs it

struct Who { std::string card, driver, engine = kCore, version = {}; };   // the card as its driver names it, that driver's version, and who ran the methods there
using Names = measure::Names;   // of members (Slot.name)
inline std::string CardOf(const std::wstring& name) { std::string s; for (wchar_t c : name) s += c < L'\x80' ? char(c) : '?'; return s; }

// ------------------------------------------------------------------------------------------------ the members
// the frame generation keys' methods and levels (index = FgKey)
struct FgName { const char *method, *level; FgMethod m; int q; };
inline constexpr const char* kFlow = "push.flow";
inline constexpr FgName kFgNames[] = { { "nvidia.vfg", "low", FgMethod::Vfg, 0 }, { "nvidia.vfg", "medium", FgMethod::Vfg, 1 }, { "nvidia.vfg", "high", FgMethod::Vfg, 2 },
    { "nvidia.dlssg", "standard", FgMethod::Dlssg, 0 }, { kFlow, "fast", FgMethod::PushFlow, 0 }, { kFlow, "balanced", FgMethod::PushFlow, 1 }, { kFlow, "quality", FgMethod::PushFlow, 2 },
    { "amd.fsrfg", "", FgMethod::Fsr, 0 }, { "amd.frc", "", FgMethod::AmdFrc, 0 }, { "nvidia.nvof", "", FgMethod::Nvof, 0 }, { "intel.vpl", "", FgMethod::Vpl, 0 }, { "intel.xefg", "", FgMethod::XeFg, 0 },
    { "nvidia.dlssg", "lite", FgMethod::Dlssg, kDlssgLiteQ }, { "helix.fg", "", FgMethod::HelixFg, 0 } };
static_assert(std::size(kFgNames) == size_t(kFgKeys), "learned costs: one row per frame generation key");
inline constexpr const char *kVsr = UpRowOf(Upscaler::Rtx).method, *kAnime = "push.anime", *kNr = "push.nr", *kHdr = "videoHdr", *kDeband = "push.deband", *kRest = "unstaged", *kSigns = "subtitle", *kGrain = "push.grain", *kGrainBack = "push.grain.back", *kSeen = "push.vision";   // no method: the element's name (account.h)
inline std::string VsrMethod(int style) { return std::string(kVsr) + (style == 1 ? ".high" : style == 2 ? ".streaming" : ".standard"); }
inline std::string VsrLevel(int level, bool clean) { return (clean ? "clean" : "") + std::to_string(level); }
// an optional way to enlarge (methods.h PickSrWay) keeps figures of its own: the upscaler's method, its level with the way behind it
inline constexpr const char* kWayMark[] = { ".two", ".above" };   // SrWay - 1
inline std::string WayMethod(Upscaler u, int style) { const UpRow& r = UpRowOf(u); return r.ms ? r.method : VsrMethod(style); }
inline std::string WayLevel(int level, SrWay way) { return VsrLevel(level, false) + kWayMark[int(way) - 1]; }
inline int StyleOf(const CostKey& k) { return k.method == VsrMethod(1) ? 1 : k.method == VsrMethod(2) ? 2 : 0; }
inline std::string NrLevel(int size, bool temporal) { return std::to_string(size) + (temporal ? "t" : ""); }
inline double OutPix(const CostKey& k) { return Pix(uint32_t(k.outW), uint32_t(k.outH)); }
inline Costs From(const Costs& c, const CostKey& k) { Costs p = c; p.srcPix = Pix(uint32_t(k.inW), uint32_t(k.inH)); return p; }   // the costs with the row's input size
inline double NrMpx(const CostKey& k) { return NrWorkMpx(k.outW, k.outH, std::atoi(k.level.c_str())); }   // the size of a row of Neural Rendering's
inline bool NrTemporal(const CostKey& k) { return !k.level.empty() && k.level.back() == 't'; }

// what counts as a sound value of a member; outside is a bad sample: a ratio to the first estimate, ms at 4K (or of one picture), ms per megapixel
struct Sound { double lo, hi; };
// An upscaler (kUpscaleRatio) that takes ten times its estimate is no bad sample: one in a helper's process may need a picture's whole time for each. The
// wait is in its span, and only as its cost does Auto take another. The end: past the 3 s after which a helper is given up (WorkerLife::Bounds), against
// the least estimate. An optional way to enlarge (kWayRatio) is a ratio to the pass as it runs here: ten times that is one. Film grain and the anime
// upscalers take a slow device any time (by our own estimates an RTX 2060 534 ms a megapixel, Intel's graphics 928): they end at kLongestMs, or a figure would be dropped, and the
// work stay on, just where it takes longest
inline constexpr Sound kFgRatio = { 0.05, 20 }; inline constexpr Sound kUpscaleRatio = { 0.1, 1e5 }, kWayRatio = { 0.1, 10 }; inline constexpr Sound kNrPerMpx = { 0.005, 100 };
inline constexpr Sound kNrPicture = { 0.05, 200 }; inline constexpr Sound kHdrMs = { 0.05, 30 }; inline constexpr Sound kDebandMs = { 0.001, 20 };
inline constexpr Sound kRestMs = { 0.05, 20 }; inline constexpr Sound kSignsMs = { kSigns4kMin, 20 }; inline constexpr Sound kGrainMs = { 0.01, costs::kLongestMs }; inline constexpr Sound kAnimePerMpx = { kAnimeSrLearnMinMsPerMpx, kAnimeSrLearnMaxMsPerMpx };
inline bool Waits(double ratio) { return ratio > kWayRatio.hi; }   // so far past its estimate it waits for a helper, whose time does not follow the level: its ms stand as they are
// a learned member: its name (tests and logs), its flag (none: unknown = -1), the first estimate whose doubt the plan counts it with, its sound values; is: the store's rows of it; unit: the ms a value of 1 stands for in such a row
struct Slot {
    std::wstring name; double* v; bool* flag; first::Id id; Sound sound;
    std::function<bool(const CostKey&)> is;
    std::function<double(const Costs&, const CostKey&)> unit;
    SizeLaw* law = nullptr; int key = 0;   // law: kept by picture size too
    double* at = nullptr;                  // where the size it was measured at goes
    std::map<double, double>* sizes = nullptr;   // each size's own figure, by the picture's size / 4K, for work no law of the size is known of
    bool over = false;                     // its shape holds what the members before it learned: a ratio to a pass as it runs here, not to the table
    bool shown = false;                    // with sizes: work over the finished picture: its size counts, not the film's
    std::set<double>* asks = nullptr;      // with sizes: those whose figure is no verdict yet (plan_costs.h Judged)
    double* wait = nullptr;                // an upscaler of several levels: where its ms go once it Waits
};
inline std::vector<Slot> Slots(Costs& c)
{
    std::vector<Slot> s;
    using first::Id;
    const auto method = [](const char* m) { return [m](const CostKey& k) { return k.method == m; }; };
    const auto perCard = [](const Costs& d, const CostKey& k) { return OutPix(k) * d.card; };
    for (int i = 0; i < kFgKeys; ++i) {
        const FgName& f = kFgNames[i];
        s.push_back({ L"FgScale" + std::to_wstring(i), &c.fgScale[i], &c.fgLearned[i], FgIdOf(c, f.m, f.q), kFgRatio, [&f](const CostKey& k) { return k.method == f.method && k.level == f.level; },
                      [&f](const Costs& d, const CostKey& k) { return FgPrior(d, f.m, f.q, std::max(2, k.times), OutPix(k)); }, &c.sizeLaw[i], i });
    }
    s.push_back({ L"VsrScale", &c.vsrScale, &c.learnedVsr, Id::VsrStandard, kUpscaleRatio, [](const CostKey& k) { return k.method.starts_with(kVsr) && !k.level.empty() && k.level.find('.') == k.level.npos; }, [](const Costs& d, const CostKey& k) {
        const Costs p = From(d, k);
        return costs::vsrMs(p, k.level.starts_with("clean") ? p.vsrAr : costs::vsrTable(p, StyleOf(k)), k.level.back() - '0', OutPix(k)) * p.card; }, &c.sizeLaw[kSizeVsr], kSizeVsr });
    s.back().wait = &c.vsrWaitMs;
    for (const UpRow& u : kUpRows) if (u.ms)   // the upscalers of one level: before the ways, which hold a pass as it runs here
        s.push_back({ std::wstring(u.member, u.member + std::string_view(u.member).size()), &(c.*u.scale), &(c.*u.learned), u.first, kUpscaleRatio, [&u](const CostKey& k) { return k.method == u.method && k.level.empty(); },
                      [&u](const Costs& d, const CostKey& k) { Costs p = d; p.*u.scale = 1; return VsrCost(p, 1, false, OutPix(k), 0, u.v, 0); } });
    for (const SrWay way : { SrWay::TwoSteps, SrWay::Above }) {
        const int i = int(way) - 1;
        s.push_back({ way == SrWay::Above ? L"SrAboveScale" : L"SrTwoStepsScale", &c.srWayScale[i], &c.learnedSrWay[i], Id::VsrStandard, kWayRatio, [i](const CostKey& k) { return k.level.ends_with(kWayMark[i]); }, [way](const Costs& d, const CostKey& k) {
            Costs p = From(d, k); p.srWayScale[0] = p.srWayScale[1] = 1;
            Upscaler u = Upscaler::Rtx; for (const UpRow& r : kUpRows) if (r.ms && k.method == r.method) u = r.v;
            const Extent via = Between({ uint32_t(k.inW), uint32_t(k.inH) }, { uint32_t(k.outW), uint32_t(k.outH) });
            return SrCost(p, way, Pix(via.w, via.h), k.level.front() - '0', false, OutPix(k), StyleOf(k), u, 0); }, nullptr, 0, nullptr, nullptr, true });
    }
    for (int i = 0; i < kNrCostClasses; ++i) for (int t = 0; t < 2; ++t)   // ms per megapixel worked on, by the class of that size and the temporal flag
        s.push_back({ NrCostSlotName(i, t != 0), &c.nrPerMpx[i][t], &c.nrLearnedAt[i][t], Id::Nr, kNrPerMpx, [i, t](const CostKey& k) { return k.method == kNr && NrCostClass(NrMpx(k)) == i && NrTemporal(k) == (t != 0); },
                      [](const Costs&, const CostKey& k) { return NrMpx(k); }, nullptr, 0, &c.nrAtMpx[i][t] });
    s.push_back({ L"NrMs", &c.nrMs, &c.learnedNr, Id::Nr, kNrPicture, [](const CostKey& k) { return k.method == kNr && NrCostClass(NrMpx(k)) == 0 && !NrTemporal(k); }, [](const Costs&, const CostKey&) { return 1.0; } });
    s.push_back({ L"Hdr4kMs", &c.hdr4k, &c.learnedHdr, Id::Base4k, kHdrMs, method(kHdr), perCard });
    s.push_back({ L"Deband1080Ms", &c.deband1080, &c.learnedDeband, Id::Deband1080, kDebandMs, method(kDeband),
                  [](const Costs& d, const CostKey& k) { return DebandCost(d, std::atoi(k.level.c_str()), uint32_t(k.inW), uint32_t(k.inH)) / d.deband1080; } });
    s.push_back({ L"Base4kMs", &c.base4k, &c.learnedBase, Id::Base4k, kRestMs, method(kRest), perCard });
    s.push_back({ L"Signs4kMs", &c.signs4k, &c.learnedSigns, Id::Signs4k, kSignsMs, method(kSigns), perCard });
    const auto sized = [&](const wchar_t* name, Costs::Sized& v, Id id, const char* m) { s.push_back({ name, &v.ms, &v.learned, id, kGrainMs, method(m), [](const Costs&, const CostKey&) { return 1.0; }, nullptr, 0, nullptr, &v.at, false, id != Id::Grain4k, &v.asks }); };
    sized(L"GrainMs", c.grain, Id::Grain4k, kGrain); sized(L"GrainBackMs", c.grainBack, Id::Itm4k, kGrainBack); sized(L"SeenMs", c.seen, Id::Vision4k, kSeen);
    for (int i = 0; i < kAnimeSrModels; ++i)
        s.push_back({ std::wstring(L"AnimeSr-") + AnimeSrModel(i).id, &c.animeSrLearned[i], nullptr, Id::AnimeSr, kAnimePerMpx, [id = CardOf(AnimeSrModel(i).id)](const CostKey& k) { return k.method == kAnime && k.level == id; },
                      [](const Costs&, const CostKey& k) { return double(k.inW) * k.inH / 1e6; } });
    return s;
}

// ------------------------------------------------------------------------------------------------ what nothing here measured (logic/measure/trial.h)
inline bool Measured(const Slot& s) { return s.flag ? *s.flag : *s.v > 0; }
// each member nothing measured, at its most favourable: what could win then is worth a trial. given: those that stay at their first estimate. How far
// an estimate may be off: the most any row of the first estimates says of itself. At its least it has no doubt left, so the plan (pick.h Counts) does not add one
inline void Least(Costs& c, const Names& given)
{
    double off = 1; for (const first::Row& r : first::Current().rows) off = std::max(off, r.off);
    for (int i = 0; i < kAnimeSrModels; ++i) if (c.animeSrLearned[i] < 0 && !given.contains("AnimeSr-" + CardOf(AnimeSrModel(i).id))) c.animeSrLearned[i] = AnimeSrMsPerMpx(i) * c.card / off;
    for (const Slot& s : Slots(c)) if (s.flag && !*s.flag && *s.v > 0 && !given.contains(CardOf(s.name))) *s.v /= off, c.off[size_t(s.id)] = 1;
}
// the members a plan stands on that nothing measured (c: as this PC's figures make it) and that are not given up
inline Names Open(Costs& c, const Choice& p, const Names& given)
{
    Names on{ "Base4kMs" };
    if (p.multiplier > 1) on.insert("FgScale" + std::to_string(FgKeyOf(p.fgMethod, p.fgQuality)));
    if (p.sr && p.srWay != SrWay::Once) on.insert(p.srWay == SrWay::Above ? "SrAboveScale" : "SrTwoStepsScale");
    else if (p.sr && p.srMethod == Upscaler::Anime && p.animeModel >= 0) on.insert("AnimeSr-" + CardOf(AnimeSrModel(p.animeModel).id));
    else if (p.sr) on.insert(UpRowOf(p.srMethod).member);
    if (p.nr) on.insert(CardOf(NrCostSlotName(NrCostClass(NrWorkMpx(int(p.outW), int(p.outH), p.nrCoreDials && p.nrAuto ? p.nrDials.size : kNrSizeRealtime)), p.nrCoreDials && p.nrAuto && p.nrDials.temporal)));
    if (p.hdr && !p.hdrItm) on.insert("Hdr4kMs");
    if (p.deband) on.insert("Deband1080Ms");
    if (p.grainRemoval) on.insert("GrainMs");
    Names open; for (const Slot& s : Slots(c)) if (const std::string n = CardOf(s.name); on.contains(n) && !given.contains(n) && !Measured(s)) open.insert(n);
    return open;
}
// whether what the plan counts has a first estimate in it
inline bool OnEstimates(Costs& c, const Choice& p) { return !Open(c, p, {}).empty(); }

// where what a plan's run measured of a member is kept, for a film of inW x inH
inline CostKey KeyOf(const std::string& name, const Choice& p, int inW, int inH)
{
    CostKey k; k.inW = inW; k.inH = inH; k.outW = int(p.outW); k.outH = int(p.outH);
    const bool dials = p.nrCoreDials && p.nrAuto;
    if (name.starts_with("FgScale")) { const FgName& f = kFgNames[FgKeyOf(p.fgMethod, p.fgQuality)]; k.method = f.method; k.level = f.level; k.times = p.multiplier; }
    else if (name.starts_with("Sr")) { k.method = WayMethod(p.srMethod, p.srFamily); k.level = WayLevel(p.srLevel, p.srWay); }
    else if (name.starts_with("AnimeSr-")) { k.method = kAnime; k.level = name.substr(std::string_view("AnimeSr-").size()); }
    else if (name.starts_with("Nr")) { k.method = kNr; k.level = NrLevel(dials ? p.nrDials.size : kNrSizeRealtime, dials && p.nrDials.temporal); }
    else if (name == "VsrScale") { k.method = VsrMethod(p.srFamily); k.level = VsrLevel(p.srLevel, p.artifactReduction); }
    else if (name == "Deband1080Ms") { k.method = kDeband; k.level = std::to_string(p.debandStrength); }
    else if (const auto u = std::find_if(std::begin(kUpRows), std::end(kUpRows), [&](const UpRow& r) { return name == r.member; }); u != std::end(kUpRows)) k.method = u->method;
    else k.method = name == "Hdr4kMs" ? kHdr : name == "GrainMs" ? kGrain : name == "Base4kMs" ? kRest : "";
    return k;
}

// ------------------------------------------------------------------------------------------------ in and out
// ms as they were measured, for a member this key is a row of and against its shape a sound value; c: the card's first estimates
inline bool PutMs(StoredCosts& to, Costs& c, const Who& who, CostKey key, double ms, int64_t at, size_t pictures, uint32_t state, measure::Taken by)
{
    key.card = who.card; key.engine = who.engine;
    for (const Slot& s : Slots(c)) if (s.is(key)) {
        const double unit = s.unit(c, key), v = unit > 0 ? ms / unit : 0;
        if (!(v >= s.sound.lo && v <= s.sound.hi)) return false;
        Figure f; f.at = at; f.ms = ms; f.pictures = uint32_t(pictures); f.by = by; f.driver = who.driver; f.version = who.version;
        return to.put(key, f, state);
    }
    return false;
}
// What a film measured of one member goes into its store: value as the member holds it, key with the sizes it ran at; filmAt: when the film began;
// state: account.h State of those pictures
inline bool Put(StoredCosts& to, Costs& c, const Who& who, CostKey key, double value, int64_t filmAt, size_t pictures, uint32_t state)
{
    key.card = who.card; key.engine = who.engine;
    for (const Slot& s : Slots(c)) if (s.is(key)) return PutMs(to, c, who, key, value * s.unit(c, key), filmAt, pictures, state, measure::Taken::Film);
    return false;
}
// The card's own factor, from a run of PushFlow's Balanced tier here in place of the name table's guess: its time is shaders and a network, as the other
// methods' are; never from a run other programs slowed, since all that nothing measured follows it. The other tiers and the frames made from the grids
// alone go by the table's shares
inline bool LoadCard(const StoredCosts& s, const Who& who, Costs& c)
{
    Costs d(first::Current().base); d.card = 1; const FgName& f = kFgNames[kKeyPfBal]; int64_t newest = -1; double v = 0;
    s.each([&](const CostKey& k, const measure::Known& x) {
        if (!x || (x.doubt && !x.ran.empty()) || x.at <= newest || k.card != who.card || k.engine != who.engine || k.method != f.method || k.level != f.level) return;
        if (const double r = x.ms / FgPrior(d, f.m, f.q, std::max(2, k.times), OutPix(k)); r >= kFgRatio.lo && r <= kFgRatio.hi) { newest = x.at; v = r; }
    }, who.driver, who.version);
    if (!(v > 0)) return false;
    for (int t = 0; t < int(kPfTiers); ++t) { c.pfFirst[t] = d.pfFirst[t] * v; c.pfNext[t] = d.pfNext[t] * v; c.pfRebuild[t] = d.pfRebuild[t] * v; }
    c.pfBenched = c.pfRebuildBenched = true;
    return ApplyMeasuredCard(c);
}
// What this PC measured into the costs of a run (the card's first estimates before that). runs, since: only members with that many separate runs of this driver since then (logic/measure/trial.h). Several sizes: the newest film's value, and a law over the sizes where that predicts them better (SizeLawOf)
struct Loaded { int values = 0; bool card = false; };
inline Loaded Load(const StoredCosts& s, const Who& who, Costs& c, int runs = 0, int64_t since = 0)
{
    Loaded out;
    out.card = LoadCard(s, who, c);
    const Costs d = c;   // the shapes: as no measured value changed them
    struct One { int64_t at = -1; double v = 0; size_t runs = 0; };
    for (const Slot& slot : Slots(c)) {
        One known[2]; CostKey at[2]; std::map<double, One> rows[2], each[2]; std::set<int64_t> ran;   // [1]: in doubt
        s.each([&](const CostKey& k, const measure::Known& x) {
            if (!x || k.card != who.card || k.engine != who.engine || !slot.is(k)) return;
            const double unit = slot.unit(slot.over ? c : d, k), v = unit > 0 ? x.ms / unit : 0;
            if (!(v >= slot.sound.lo && v <= slot.sound.hi) || (x.atMost && slot.flag && *slot.v > 0 && v >= *slot.v)) return;   // "at most" more than is known anyway
            for (const int64_t at : x.ran) if (at >= since) ran.insert(at);
            One &size = rows[x.doubt][slot.key == kSizeVsr ? costs::vsrWork(From(d, k), OutPix(k)) : OutPix(k)];
            if (x.at > size.at) size = { x.at, v };
            if (slot.sizes) if (One& own = each[x.doubt][slot.shown ? OutPix(k) : Pix(uint32_t(k.inW), uint32_t(k.inH))]; x.at > own.at) own = { x.at, v, x.ran.size() };
            if (x.at > known[x.doubt].at) { known[x.doubt] = { x.at, v }; at[x.doubt] = k; }
        }, who.driver, who.version);
        const bool doubt = known[0].at < 0 || (known[1].at > known[0].at && known[1].v < known[0].v);   // beside a quiet figure, also one at another size or count, only a newer lower one
        const One now = known[doubt]; const CostKey& from = at[doubt]; const std::map<double, One>& sizes = rows[doubt];
        if (now.at < 0 || int(ran.size()) < runs) continue;
        *slot.v = now.v; ++out.values; if (slot.wait) *slot.wait = Waits(now.v) ? now.v * slot.unit(d, from) : 0;
        if (slot.flag) *slot.flag = true;
        if (slot.at) *slot.at = NrMpx(from);
        for (const bool inDoubt : { true, false }) for (const auto& [pix, one] : each[inDoubt]) {   // a quiet figure before one in doubt
            (*slot.sizes)[pix] = one.v;
            if (inDoubt || one.runs < measure::kFilmsKept) slot.asks->insert(pix); else slot.asks->erase(pix);
        }
        if (slot.law) {
            std::vector<costs::Sample> at;
            for (const auto& [pix, one] : sizes) at.push_back({ pix, one.v });
            *slot.law = SizeLawOf(d, slot.key, at, now.v);
        }
    }
    return out;
}


// ------------------------------------------------------------------------------------------------ the next trial (logic/measure/trial.h)
// What a PC would plan if each member without `runs` runs since then cost as little as it could, and which of those this plan stands on: that plan is the
// next trial; none open: there is nothing to try. With more than one run asked (a later start of the app) only a plan that is not the pick anyway
struct Asked { Choice plan; Names open; };
template <class Pick> Asked Next(const StoredCosts& s, const Who& who, const Costs& first, const measure::TrialState& at, int runs, Names given, Pick&& pick)
{
    for (const auto& [name, n] : at.tried) if (n >= int(measure::kFilmsKept)) given.insert(name);   // it had its runs, whatever they gave
    Costs c = first, now = first; Load(s, who, c, runs, at.since); const Costs known = c; Least(c, given);
    Asked a; a.plan = pick(c);
    Costs k = known; a.open = Open(k, a.plan, given);
    if (runs > 1) { Load(s, who, now); if (a.plan.sameGraph(pick(now))) a.open.clear(); }
    return a;
}

}  // namespace pm::learned
