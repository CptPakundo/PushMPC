// logic/auto/first_costs.h - the reader of the first estimates: what a method costs before this PC has measured it (schema/auto/first_costs.json, where the
// rows are explained). The figures are data: the shipped file, or the copy of it built in here, and over it the user's own file of the same form, row by
// row (platform/store/cost_file.h loads both; this file does no I/O). Contract: tests/contract/cost_store.cpp
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>
#include "../json.h"
#include "first_costs_builtin.h"

namespace pm::first {

// the costs, in the order a run's copy holds them, each with how many values it has (by level, by multiplier 2x to 16x, by model ...)
inline constexpr size_t kMaxPoints = 15;
enum class Id : uint8_t {
    VsrStandard, VsrHighBitrate, VsrStreaming, VsrArtifact, VsrP95, DlssSr, FsrSr, NisSr, IntelVsr, XessSr, AnimeSr, AnimeSrTransfer, SrAbove,
    VfgMedium, VfgHigh, VfgLowShare, DlssgFlow, DlssgPerFrame, DlssgLiteShare, HelixNextShare, PfFirst, PfNext, PfRebuild,
    FsrFg, Fsr4Fg, NvofEngine, NvofInterpShare, AmdFrc, VplFi, XefgFlow, XefgPerFrame,
    VfgSize, PfSize, Deband1080, DebandShare, Base4k, Signs4k, Grain4k, LineArt4k, Nr, Hdr4k, Itm4k, CoreToneMap4k, GuardScore, RendererToneMap4k, Compose4k, HlxFsrShare, VulkanPair, VulkanPicture, NrBesideFrames4k, NrUnderRead, CostDrift, Vision4k,
    Count   // last
};
struct IdRow { const char* name; size_t n; bool someCards = false; };   // someCards: no card without a row of its own runs it
inline constexpr IdRow kIds[] = {
    { "VsrStandard", 4 }, { "VsrHighBitrate", 4 }, { "VsrStreaming", 4 }, { "VsrArtifact", 4 }, { "VsrP95", 1 }, { "DlssSr", 1 }, { "FsrSr", 1 }, { "NisSr", 1 }, { "IntelVsr", 1 },
    { "XessSr", 1 }, { "AnimeSr", 11 }, { "AnimeSrTransfer", 1 }, { "SrAbove", 1 }, { "VfgMedium", kMaxPoints }, { "VfgHigh", kMaxPoints }, { "VfgLowShare", 1 }, { "DlssgFlow", 1 }, { "DlssgPerFrame", 1 },
    { "DlssgLiteShare", 1 }, { "HelixNextShare", 1 }, { "PfFirst", 3 }, { "PfNext", 3 }, { "PfRebuild", 3 }, { "FsrFg", 1 }, { "Fsr4Fg", 1, true }, { "NvofEngine", 1 }, { "NvofInterpShare", 1 },
    { "AmdFrc", 1 }, { "VplFi", 1 }, { "XefgFlow", 1 }, { "XefgPerFrame", 1 }, { "VfgSize", 2 }, { "PfSize", 2 }, { "Deband1080", 1 }, { "DebandShare", 4 }, { "Base4k", 1 }, { "Signs4k", 1 }, { "Grain4k", 1 },
    { "LineArt4k", 1 }, { "Nr", 1 }, { "Hdr4k", 1 }, { "Itm4k", 1 }, { "CoreToneMap4k", 1 }, { "GuardScore", 1 }, { "RendererToneMap4k", 1 }, { "Compose4k", 1 }, { "HlxFsrShare", 1 }, { "VulkanPair", 2 }, { "VulkanPicture", 2 }, { "NrBesideFrames4k", 1 }, { "NrUnderRead", 1 }, { "CostDrift", 1 }, { "Vision4k", 1 } };
static_assert(std::size(kIds) == size_t(Id::Count), "first costs: one row per id, in order");
inline constexpr double kPixels4k = 3840.0 * 2160.0;   // the output the general rows are for
// every cost of one card: ms as on an RTX 5090, times `card` for this one
// off: how many times a figure may be off for this card
struct Base { std::array<std::array<double, kMaxPoints>, size_t(Id::Count)> ms{}; double card = 1; std::array<double, size_t(Id::Count)> off = [] { std::array<double, size_t(Id::Count)> a; a.fill(1); return a; }();
    std::array<bool, size_t(Id::Count)> measured{};   // the row this card goes by is a measurement
};

struct Row {
    std::string id, on, card, family, source;   // on: what of the card does the work; card / family: whose row this is ("" both = every card's)
    std::vector<double> v{};                    // "ms" or "share", or "factor"
    bool factor = false;                        // a card's own: times the general row
    double off = 1;
    int outW = 0, outH = 0;                     // the output it was taken at (0: 3840 x 2160)
    bool user = false;                          // the user's own: over a measurement too
    bool measured = false;                      // its source is a measurement: a plan never goes below it
    bool sameAs(const Row& b) const { return id == b.id && card == b.card && family == b.family && outW == b.outW && outH == b.outH; }
};
struct Table {
    std::vector<Row> rows;
    std::string report;   // "" = every row was read; else what was not
    Base base;            // an RTX 5090's
    const Row* find(std::string_view id) const { for (const Row& r : rows) if (r.id == id && r.card.empty() && r.family.empty()) return &r; return nullptr; }
    // the row of this card (its name in upper case): the first whose words its name holds, else its family's, else none
    const Row* named(std::string_view id, std::string_view name) const { for (const Row& r : rows) if (r.id == id && !r.card.empty() && name.find(r.card) != name.npos) return &r; return nullptr; }
    const Row* row(std::string_view id, std::string_view name, std::string_view family) const
    {
        if (const Row* r = named(id, name)) return r;
        for (const Row& r : rows) if (r.id == id && r.card.empty() && !r.family.empty() && r.family == family) return &r;
        return nullptr;
    }
    // what each costs on this card. factor rows: of a cost, and of what of the card does its work ("on"); ms rows: this card's own figure, at their output
    Base of(std::string_view name, std::string_view family, double fallback = 0) const
    {
        Base b = base;
        const Row* card = named("card", name); if (!card && fallback <= 0) card = row("card", name, family);
        if (card) b.card = card->v[0]; else if (fallback > 0) b.card = fallback;
        for (size_t i = 0; i < std::size(kIds); ++i) {
            const Row *all = find(kIds[i].name), *own = row(kIds[i].name, name, family), *part = all && !all->on.empty() ? row(all->on, name, family) : nullptr;
            // the doubt: this card's own figure has its own; else the widest of the general figure's and of what carries it over to this card
            double& off = b.off[i]; off = all ? all->off : 1;
            if (card) off = std::max(off, card->off);
            if (own) off = own->factor ? std::max(off, own->off) : own->off;
            b.measured[i] = (own ? own : all) && (own ? own : all)->measured;
            if (part && !(own && !own->factor)) off = std::max(off, part->off);
            if (card && card->off <= 1 && !own && !part) off = 1;   // the card the general figures were taken on
            const double pix = own && own->outW ? double(own->outW) * own->outH / kPixels4k : 1.0;
            for (size_t k = 0; k < kIds[i].n; ++k) {
                double& ms = b.ms[i][k];
                if (own && !own->factor && own->v.size() == kIds[i].n) { ms = own->v[k] / pix / b.card; continue; }
                if (own && own->factor) ms *= own->v[0];
                if (part && part->factor) ms *= part->v[0];
            }
        }
        return b;
    }
};

inline std::vector<Row> ReadRows(const std::string& text, bool user, std::string& report)
{
    std::vector<Row> out;
    JValue v; std::string err;
    const auto say = [&](const std::string& what) { report += (report.empty() ? "" : "; ") + std::string(user ? "the user's first costs: " : "first costs: ") + what; };
    if (!JsonParse(text, v, err)) { say(err); return out; }
    const JValue *format = v.get("format"), *rows = v.get("rows");
    if (!format || format->n != builtin::kFirstCostsFormat || !rows || rows->type != JValue::Array) { say("not a file this version reads"); return out; }
    for (const JValue& x : rows->a) {
        Row r{ x.str("id"), x.str("on"), x.str("card"), x.str("family"), x.str("source") };
        for (const char* key : { "ms", "share", "factor" }) if (const JValue* n = x.get(key)) {
            r.factor = n == x.get("factor");
            if (n->type == JValue::Number) r.v.push_back(n->n);
            for (const JValue& one : n->a) r.v.push_back(one.n);
        }
        if (const JValue* o = x.get("off"); o && o->n > 1) r.off = o->n;
        if (const JValue* o = x.get("out"); o && o->a.size() == 2) { r.outW = int(o->a[0].n); r.outH = int(o->a[1].n); }
        r.user = user; if (const JValue* m = x.get("measured")) r.measured = m->b;
        const auto known = std::find_if(std::begin(kIds), std::end(kIds), [&](const IdRow& i) { return r.id == i.name; });
        if (known != std::end(kIds) && !r.factor && r.v.size() != known->n) { say("\"" + r.id + "\" has " + std::to_string(r.v.size()) + " values, not " + std::to_string(known->n)); continue; }
        if (r.id.empty() || r.v.empty() || std::any_of(r.v.begin(), r.v.end(), [](double n) { return !(n > 0); })) say("\"" + r.id + "\" has no cost above 0"); else out.push_back(std::move(r));
    }
    return out;
}
// shipped: the part's file ("" = it is not there); user: the user's own ("" = none). What a program needs and the shipped file does not have (an older
// part, a broken file) comes from the copy built in
inline Table Read(const std::string& shipped = {}, const std::string& user = {})
{
    Table t;
    const auto over = [&](const std::vector<Row>& better) {   // the better rows stand first and replace those of the same cost and card
        t.rows.erase(std::remove_if(t.rows.begin(), t.rows.end(), [&](const Row& r) { return std::any_of(better.begin(), better.end(), [&](const Row& b) { return r.sameAs(b); }); }), t.rows.end());
        t.rows.insert(t.rows.begin(), better.begin(), better.end());
    };
    t.rows = ReadRows(builtin::kFirstCosts, false, t.report);
    if (!shipped.empty()) over(ReadRows(shipped, false, t.report));
    if (!user.empty()) over(ReadRows(user, true, t.report));
    for (size_t i = 0; i < std::size(kIds); ++i)
        if (const Row* r = t.find(kIds[i].name)) std::copy(r->v.begin(), r->v.end(), t.base.ms[i].begin()), t.base.measured[i] = r->measured; else if (!kIds[i].someCards) t.report += "; " + std::string(kIds[i].name) + " has no row";
    return t;
}

// the file in effect: the built-in copy until a loader installs one. One is never freed while the process lives (a plan may read it)
template <class T> class InEffect {
    std::mutex m; std::vector<std::unique_ptr<const T>> keep; std::atomic<const T*> now{ nullptr };
public:
    const T& Install(T t)
    {
        const std::lock_guard<std::mutex> l(m);
        keep.push_back(std::make_unique<const T>(std::move(t)));
        now = keep.back().get();
        return *keep.back();
    }
    template <class Own> const T& Current(Own&& builtIn) { if (const T* t = now.load()) return *t; static const T own = builtIn(); return own; }
};
inline InEffect<Table>& Reg() { static InEffect<Table> r; return r; }
inline const Table& Install(Table t) { return Reg().Install(std::move(t)); }
inline const Table& Current() { return Reg().Current([] { return Read(); }); }

}  // namespace pm::first
