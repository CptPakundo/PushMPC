// logic/auto/pick.h - Auto's one search. A plan takes one way for each feature (frames, upscaler, ...) and one count of shown pictures. The preset's
// `start` list is the rule: two plans are compared block by block and the first visible difference decides; where none is left, the cheaper one wins.
// No card, maker or method is named here: a card differs only in what runs on it and what that costs. Pure: no OS, GPU, clock or I/O.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <list>
#include <map>
#include <string>
#include <vector>
#include "cadence.h"
#include "ladder.h"    // LadderOrder: the types and the preset as they were read
#include "quality.h"
#include "sizes.h"

namespace pm::pick {

// One way to do a feature's work. Ways of one feature exclude each other; doing without it is a way too (method empty, or a level that says "off")
struct Way {
    std::string feature, method{}, level{};    // types.json's choice type, its provider (cost_store.h's and quality.h's word for it), its level's word
    int most = 1;                              // the most pictures it makes of one (1: it makes none)
    std::map<std::string, std::string> sets{}; // a levelled type's level this way stands for: "upscale.level" -> "4"
    std::vector<std::string> with{};           // it works only beside one of these methods (empty: beside any)
    int tie = 0;                               // between ways of one class, before cost: the lower one (the preset's order of a type the pictures do not decide)
    std::string why{};                         // why it cannot run here ("" = it can)
    std::string style{};                       // the provider of the style it runs in ("nvidia.vsr.high"), where the scores tell its styles apart
    bool is(const Way& o) const { return feature == o.feature && method == o.method && level == o.level; }
};
struct Sizes { Extent in{}, out{}; };
// What a way costs for one source picture at that many shown pictures (ms, as cost_store.h's Cost: off = how many times it may be off, atMost = an upper
// bound already). Below 0: not known, the way is not planned. A way without a feature asks for the rest: the engine's fixed work and the player's
// guess: a first estimate, nothing measured on this PC stands behind it (cost_store.h Cost.measured()): its doubt counts, and the log line says so.
// room: what must stay free beside it
struct Ms { double ms = 0, off = 1; bool atMost = false, processor = false, guess = false; double room = 0; };
using CostOf = std::function<Ms(const Way&, int frames, const Sizes&)>;
// what one cost counts for at that many shown pictures: a guess with its doubt, which takes fewer pictures but never the last ones (from kSureFrames on). The one
// owner of that rule; whether a method could win at all is asked by lower costs (learned_costs.h Least), not by another reading of these
inline constexpr int kSureFrames = 2;
inline double Counts(const Ms& m, int k) { return m.guess && !m.atMost && k > kSureFrames ? m.ms * m.off : m.ms; }
// the user's own choice for a feature; empty / 0 = Auto's
struct Pin { std::string feature, method, level; int frames = 0; };
struct Screen { double hz = 0; bool vrr = false; };

struct Ask {
    const LadderOrder* preset = nullptr;
    const quality::File* quality = nullptr;
    policy::Facts facts;                   // what the preset's limits read (bitrate, drawn, battery ...)
    std::string film;                      // the scores' case (quality.h CaseOf): kind of film, how many times larger, bitrate; "" = not known yet
    double fps = 0;
    Screen screen;
    Sizes sizes;                           // out: what the upscaler makes (no upscaler runs here: the same as in)
    std::vector<Way> ways;                 // everything there is, also what cannot run (its reason is said)
    CostOf cost;
    std::vector<Pin> pins;
    std::vector<std::string> yields;       // blocks the user told to give way first, by a setting of their own: compared after all others, and only where the plan would be late
    std::function<double(int frames)> hold;   // ms over the budget a plan may take for that many pictures (the graph that runs keeps them); what comes after them in the list gets none of it
    std::function<bool(const Way&, int frames)> whole;   // a file of several rates: that many pictures are a whole count for each of them (empty: one rate)
    std::map<std::string, std::vector<std::string>> order;   // the user's own order of a choice type's methods, best first: before any score
    bool brief = false;                    // the plan alone: no second, no next
};
struct Plan {
    std::vector<Way> ways; int frames = 1; double ms = 0, processorMs = 0; bool fits = false, guess = false;
    std::vector<int> place;                // how good it is in each of Pick.blocks (higher = better): the first that differs tells two plans apart
    const Way* of(const std::string& feature) const { for (const Way& w : ways) if (w.feature == feature) return &w; return nullptr; }
    explicit operator bool() const { return !ways.empty(); }
};
struct Pick {
    Plan plan;
    Plan second; std::string decided;      // the best plan with another method that fits too, and the block that put it second ("" = cost)
    Plan next; std::string gains;          // the cheapest better plan that does not fit, and the block it would raise
    double budgetMs = 0;
    std::vector<std::string> blocks;       // what was compared, the first to decide first
    size_t frameBlocks = 0;                // of these the ones up to the last that is about frames
    std::string why;                       // all of it in one line, for the log
    size_t tried = 0;                      // the plans it weighed
};

// the preset's blocks, the first to decide first. A block it leaves out keeps the place it has in the preset it stands on
inline std::vector<std::string> BlocksOf(const policy::Layer& l)
{
    const auto has = [](const std::vector<std::string>& v, const std::string& t) { return std::find(v.begin(), v.end(), t) != v.end(); };
    std::vector<std::string> out = l.base ? BlocksOf(*l.base) : std::vector<std::string>(), own, moved;
    const auto name = [&](const std::string& t) { if (!t.empty() && !has(own, t)) own.push_back(t); };
    for (const policy::Segment& g : l.start) { name(g.type); for (const policy::Segment& m : g.members) name(m.type); }
    for (const std::string& t : own) if (has(out, t)) moved.push_back(t);
    size_t n = 0;
    for (std::string& t : out) if (has(moved, t)) t = moved[n++];
    for (const std::string& t : own) if (!has(moved, t)) out.push_back(t);
    return out;
}

class Search {
public:
    Search(const Ask& ask, bool cut) : a_(ask), types_(ask.preset->types), places_(ask.ways.size()), cut_(cut)
    {
        std::vector<std::string> ids = BlocksOf(a_.preset->policy);
        const auto named = [&](const std::string& t) { return std::find(ids.begin(), ids.end(), t) != ids.end(); };
        for (const quality::Kind& k : a_.quality->kinds) if (!named(k.block)) ids.push_back(k.block);   // what no block of the preset names comes after them
        for (const Way& w : a_.ways) for (const auto& [t, level] : w.sets) if (!named(t)) ids.push_back(t);
        std::stable_partition(ids.begin(), ids.end(), [&](const std::string& t) { return std::find(a_.yields.begin(), a_.yields.end(), t) == a_.yields.end(); });
        yields_ = size_t(std::count_if(ids.begin(), ids.end(), [&](const std::string& t) { return std::find(a_.yields.begin(), a_.yields.end(), t) == a_.yields.end(); }));
        for (const std::string& id : ids) {
            Block b{ id, types_.find(id) };
            b.classes = Classes(id);
            const bool rate = b.type && b.type->onScreen == "frameRate";
            b.reads = rate ? (b.type->impls.front().contextLevels ? Reads::Hold : Reads::Made) : b.classes.empty() ? Reads::Level : Reads::Class;
            out_.blocks.push_back(id);
            if (b.reads == Reads::Made || b.reads == Reads::Hold || (b.reads == Reads::Class && KindOf(id) == "fg.method")) out_.frameBlocks = blocks_.size() + 1;
            blocks_.push_back(std::move(b));
        }
        out_.budgetMs = a_.fps > 0 ? policy::BudgetMs(a_.preset->policy, a_.fps) : 0;
        Features();
    }
    Pick run()
    {
        // a branch is left as soon as the best it could still become is of no use (Walk): the answer is the full walk's
        Value best; At at;
        const auto find = [&] { at.clear(); Each([&](const Value& most) { return at.empty() || Better(most, best); }, [&](const Value& v, const At& ways) { if (at.empty() || Better(v, best)) { best = v; at = ways; } }); };
        find();
        // frames that show a fault: only where no others fit, whatever stands before them in the list
        if (std::any_of(at.begin(), at.end(), [&](const Option* o) { return o->way->most > 1 && Faulty(*o->way); })) {
            const auto all = features_;
            for (auto& f : features_) if (std::any_of(f.begin(), f.end(), [](const Way* w) { return w->most > 1; })) f.erase(std::remove_if(f.begin(), f.end(), [&](const Way* w) { return w->most < 2 || Faulty(*w); }), f.end());
            frames_.clear(); find();
            if (at.empty() || best.late > 0) { features_ = all; frames_.clear(); find(); }
        }
        if (at.empty()) { out_.why = said_ + "nothing can run"; return out_; }
        out_.plan = PlanOf(best, at);
        Value second, next; At secondAt, nextAt;
        if (best.late <= 0 && !a_.brief) {
            Each([&](const Value& most) { return most.over <= 0 && (secondAt.empty() || Better(most, second)); }, [&](const Value& v, const At& ways) {
                bool other = false;
                for (size_t i = 0; i < ways.size(); ++i) other = other || ways[i]->way->method != at[i]->way->method;
                if (other && v.over <= 0 && (secondAt.empty() || Better(v, second))) { second = v; secondAt = ways; }
            });
            const auto useful = [&](const Value& v) { const size_t b = First(v, best); return b < blocks_.size() && v.place[b] > best.place[b] && (nextAt.empty() || v.over < next.over || (v.over == next.over && Better(v, next))); };
            Each(useful, [&](const Value& v, const At& ways) { if (v.over > 0 && useful(v)) { next = v; nextAt = ways; } });
        }
        if (!secondAt.empty()) { out_.second = PlanOf(second, secondAt); if (const size_t b = First(best, second); b < blocks_.size()) out_.decided = blocks_[b].id; }
        if (!nextAt.empty()) { out_.next = PlanOf(next, nextAt); out_.gains = blocks_[First(next, best)].id; }
        out_.why = said_ + Say(out_.plan) + ": " + One(out_.plan.ms) + " of " + One(out_.budgetMs) + " ms" + Guess(out_.plan) + (out_.plan.fits ? "" : ", more than Auto may use: nothing cheaper runs here");
        if (out_.second) out_.why += "; second: " + Say(out_.second) + " (" + (out_.decided.empty() ? "no visible difference, dearer" : Label(out_.decided)) + ")";
        if (out_.next) out_.why += "; next: " + Say(out_.next) + " would take " + One(std::max(out_.next.ms, out_.next.processorMs)) + " ms" + Guess(out_.next) + " (" + Label(out_.gains) + ")";
        return out_;
    }

private:
    enum class Reads { Made, Hold, Class, Level };
    struct Block { std::string id; const policy::Type* type = nullptr; Reads reads = Reads::Level; quality::Classes classes{}; };
    struct Option; using At = std::vector<const Option*>;
    struct Option { const Way* way; double ms, processorMs; std::vector<int> place; bool guess = false; double room = 0; };
    // a plan's places, one a block (higher = better); over: what it takes above the budget, of the resource that is worst off; late: above what it may take at all
    struct Value { std::vector<int> place; int frames = 1, tie = 0; double ms = 0, processorMs = 0, room = 0, over = 0, late = 0; bool guess = false; };

    static constexpr int kCounts = 1000;   // above any count of shown pictures: the rhythm weighs more than the count, the same in every ask
    static constexpr int kWhole = 100 * kCounts * kCounts;   // above any longest time on screen: one count for all rates of a file weighs more
    static constexpr double kRounding = 1e-9;   // ms: the same costs added in another order
    static std::string One(double ms) { char t[32]; std::snprintf(t, sizeof t, "%.1f", ms); return t; }
    static const char* Guess(const Plan& p) { return p.guess ? ", a first estimate" : ""; }
    std::string Label(const std::string& id) const { const policy::Type* t = types_.find(id); return t ? t->label : id; }
    std::string Say(const Plan& p) const
    {
        std::string out;
        for (const Way& w : p.ways) {
            if (w.method.empty() || w.level == "off") continue;
            std::string name = w.method;
            if (const policy::Type* t = types_.find(w.feature)) { name = t->label; for (const policy::Impl& i : t->impls) if (i.provider == w.method && !i.label.empty()) name = i.label; }
            out += (out.empty() ? "" : " + ") + name + (w.level.empty() || w.level == "on" ? "" : " " + w.level) + (w.most > 1 ? " " + std::to_string(p.frames) + "x" : "");
        }
        return out.empty() ? "nothing" : out;
    }
    static std::string KindOf(const std::string& block) { return block.rfind("fg.", 0) == 0 ? "fg.method" : block.rfind("upscale.", 0) == 0 ? "upscale.method" : block; }   // the choice type whose methods a block tells apart
    // a block's classes by the scores; a type the user ordered: its methods in that order, the levels of each as scored
    quality::Classes Classes(const std::string& id) const
    {
        quality::Classes c = quality::ClassesOf(*a_.quality, id, a_.film);
        int other = 0;   // the best class among the ways offered here, but for those that take it
        for (const Way& w : a_.ways) if (w.why.empty() && !quality::AsOther(*a_.quality, id, w.method)) other = std::max(other, ClassOf(c, w));
        if (other) for (const Way& w : a_.ways) if (quality::AsOther(*a_.quality, id, w.method)) c[ScoredAs(w)] = other;
        const auto own = c.empty() ? a_.order.end() : a_.order.find(KindOf(id));
        if (own == a_.order.end()) return c;
        for (const Way& w : a_.ways) if (w.feature == own->first && !w.method.empty()) {
            const int as = ClassOf(c, w);
            c[ScoredAs(w)] = kCounts * int(own->second.end() - std::find(own->second.begin(), own->second.end(), w.method)) + as;
        }
        return c;
    }
    static std::string ScoredAs(const Way& w) { return quality::WayId(w.style.empty() ? w.method : w.style, w.level); }
    static int ClassOf(const quality::Classes& classes, const Way& w)
    {
        for (const std::string& id : { ScoredAs(w), quality::WayId(w.method, w.level), w.method }) if (const auto c = classes.find(id); c != classes.end()) return c->second;
        return 0;
    }
    static int LevelOf(const Block& b, const Way& w)   // the top level is the highest number; 0: the way says nothing of it
    {
        const auto s = w.sets.find(b.id);
        if (s == w.sets.end()) return 0;
        if (!b.type) return std::atoi(s->second.c_str());   // no choice type of the data: a rank (candidates.h)
        const auto& levels = b.type->impls.front().levels;
        for (size_t i = 0; i < levels.size(); ++i) if (levels[i].id == s->second) return int(levels.size() - i);
        return 0;
    }
    bool Scored(const Way& w) const { return std::any_of(blocks_.begin(), blocks_.end(), [&](const Block& b) { return b.reads == Reads::Class && ClassOf(b.classes, w) > 0; }); }
    // a fault that shows, where the preset avoids them
    bool Faulty(const Way& w) const { return std::find(faulty_.begin(), faulty_.end(), &w) != faulty_.end(); }
    const Pin* PinOf(const std::string& feature) const { for (const Pin& p : a_.pins) if (p.feature == feature) return &p; return nullptr; }

    // what is left of each feature: it runs here, the user's pin, the preset's limits; without a score only where nothing scored runs
    void Features()
    {
        if (a_.preset->policy.avoidVisible) for (const Way& w : a_.ways) if (quality::Faulty(*a_.quality, w.method, w.level, a_.film)) faulty_.push_back(&w);
        for (const Way& w : a_.ways) {
            const auto at = std::find_if(features_.begin(), features_.end(), [&](const auto& f) { return f.front()->feature == w.feature; });
            if (at == features_.end()) features_.push_back({ &w }); else at->push_back(&w);
        }
        for (auto& f : features_) {
            const std::string feature = f.front()->feature;   // a copy: f loses its entries below
            const auto keep = [&](auto&& test) { std::vector<const Way*> k; for (const Way* w : f) if (test(*w)) k.push_back(w); const bool any = !k.empty(); if (any) f = std::move(k); return any; };
            const Pin* pin = PinOf(feature);
            if (pin && !pin->method.empty()) for (const Way* w : f) if (w->method == pin->method && !w->why.empty()) { said_ += w->method + " cannot run here (" + w->why + "); "; break; }
            f.erase(std::remove_if(f.begin(), f.end(), [](const Way* w) { return !w->why.empty(); }), f.end());
            if (pin && pin->method.empty() && pin->level.empty()) pin = nullptr;   // a pinned count takes no way away
            if (pin && !keep([&](const Way& w) { return (pin->method.empty() || w.method == pin->method) && (pin->level.empty() || w.level == pin->level); })) pin = nullptr;
            for (const Block& b : blocks_) if (const policy::Held h = policy::held(types_, a_.preset->policy, b.id, a_.facts, pin != nullptr); h.tier && b.reads != Reads::Hold)
                keep([&](const Way& w) { const int l = LevelOf(b, w); return !l || l <= int(b.type->impls.front().levels.size()) - h.tier; });
            if (!pin && std::any_of(f.begin(), f.end(), [&](const Way* w) { return Scored(*w); })) keep([&](const Way& w) { return w.method.empty() || Scored(w); });
            if (!pin) keep([&](const Way& w) { return w.most > 1 || !Faulty(w); });
            for (const Way* w : f) most_ = std::max(most_, w->most);
        }
        features_.erase(std::remove_if(features_.begin(), features_.end(), [](const auto& f) { return f.empty(); }), features_.end());
        for (const Pin& p : a_.pins) if (p.frames > 0) pinned_ = std::min(p.frames, most_);
        for (const Block& b : blocks_) if (b.reads == Reads::Hold)
            if (const policy::Held h = policy::held(types_, a_.preset->policy, b.id, a_.facts, pinned_ > 0); h.tier) { most_ = std::min(most_, policy::LevelAt(types_, b.id, h.tier)); pinned_ = std::min(pinned_, most_); }
    }
    // every plan that can run, with its value; useful(the most a branch could become): whether it is worth going on
    template <class Useful, class Visit> void Each(Useful&& useful, Visit&& visit)
    {
        for (int k = pinned_ ? pinned_ : 1; k <= (pinned_ ? pinned_ : most_); ++k) {
            if (!pinned_ && k > 1 && a_.fps * k > a_.screen.hz * kRefreshSlack) break;
            Frames& f = FramesOf(k);
            if (f.options.empty()) continue;
            At at;
            Walk(f, 0, at, useful, visit);
        }
    }
    // one count of shown pictures: each feature's options, the best first, and what the features from each place on can add at most (Value.ms and tie: at least)
    struct Frames { int k = 0; double spare = 0; std::vector<std::vector<Option>> options; std::vector<Value> so, rest; Value most; };
    Frames& FramesOf(int k)
    {
        for (Frames& f : frames_) if (f.k == k) return f;
        Frames& f = frames_.emplace_back(); f.k = k;
        for (const auto& of : features_) { f.options.push_back(OptionsOf(of, k)); if (f.options.back().empty()) { f.options.clear(); return f; } }
        Value none; none.frames = k; none.place.assign(blocks_.size(), 0);
        const size_t n = f.options.size();
        f.so.assign(n + 1, none); f.rest.assign(n + 1, none); f.most = none;
        f.spare = k > 1 && EveryRefresh(a_.screen.hz, a_.screen.vrr, a_.fps * k) ? kFixedRefreshSpareMs : 0.0;
        const Ms rest = a_.cost({}, k, a_.sizes);
        Value& v = f.so[0];
        (rest.processor ? v.processorMs : v.ms) += Counts(rest, k); v.room = rest.room; v.guess = rest.guess;
        for (size_t i = 0; i < blocks_.size(); ++i) {   // what the count alone decides
            if (blocks_[i].reads == Reads::Made) v.place[i] = k > 1;
            if (blocks_[i].reads == Reads::Hold) {   // the longest time one picture stands, then the even rhythm, then more pictures
                const int even = a_.screen.vrr || CadenceEven(a_.screen.hz, a_.fps * k);
                v.place[i] = (even - 2 * int(std::lround(HoldMs(a_.screen.hz, a_.screen.vrr, a_.fps * k) / kSameHoldMs))) * kCounts + k;
            }
        }
        for (size_t i = n; i-- > 0;) {
            std::vector<Option>& of = f.options[i];
            std::stable_sort(of.begin(), of.end(), [](const Option& a, const Option& b) { return a.place > b.place; });
            Value& r = f.rest[i]; r = f.rest[i + 1];
            const auto least = [&](auto value) { auto x = value(of.front()); for (const Option& o : of) x = std::min(x, value(o)); return x; };
            r.ms += least([](const Option& o) { return o.ms; }); r.processorMs += least([](const Option& o) { return o.processorMs; }); r.room += least([](const Option& o) { return o.room; }); r.tie += least([](const Option& o) { return o.way->tie; });
            for (size_t b = 0; b < blocks_.size(); ++b) r.place[b] -= least([b](const Option& o) { return -o.place[b]; });
        }
        return f;
    }
    void Add(Value& to, const Value& a, const auto& b) const
    {
        to.ms = a.ms + b.ms; to.processorMs = a.processorMs + b.processorMs; to.room = a.room + b.room;
        for (size_t i = 0; i < blocks_.size(); ++i) to.place[i] = a.place[i] + b.place[i];
    }
    void Judge(Value& v, const Frames& f) const { v.over = std::max({ v.ms + v.room + f.spare - out_.budgetMs, v.processorMs > 0 ? v.processorMs + f.spare - out_.budgetMs : 0.0, 0.0 }); v.late = std::max(0.0, v.over - (a_.hold ? a_.hold(f.k) : 0.0)); }
    const std::vector<int>& PlacesOf(const Way& w) const   // the same at every count
    {
        std::vector<int>& p = places_[size_t(&w - a_.ways.data())];
        if (p.empty()) for (const Block& b : blocks_) p.push_back(b.reads == Reads::Class ? (Scored(w) ? ClassOf(b.classes, w) : LevelOf(b, w)) : b.reads == Reads::Level ? LevelOf(b, w) : 0);   // one the scores do not know: by the level it says
        return p;
    }
    std::vector<Option> OptionsOf(const std::vector<const Way*>& f, int k) const
    {
        std::vector<Option> out;
        const bool counts = std::any_of(f.begin(), f.end(), [](const Way* w) { return w->most > 1; });
        for (const Way* w : f) {
            if (counts && (w->most > 1 ? k < 2 || k > w->most : k > 1)) continue;
            const Ms m = a_.cost(*w, k, a_.sizes);
            if (m.ms < 0) continue;
            Option o{ w, m.processor ? 0 : Counts(m, k), m.processor ? Counts(m, k) : 0, PlacesOf(*w), m.guess, m.room };
            if (k > 1 && w->most > 1 && a_.whole && a_.whole(*w, k)) for (size_t i = 0; i < blocks_.size(); ++i) if (blocks_[i].reads == Reads::Hold) o.place[i] = kWhole;
            // of two ways nothing tells apart the cheaper one is enough
            const auto same = std::find_if(out.begin(), out.end(), [&](const Option& x) { return x.place == o.place && x.way->tie == w->tie && x.way->with == w->with && x.way->method == w->method && (x.processorMs > 0) == (o.processorMs > 0); });
            if (same == out.end()) out.push_back(std::move(o)); else if (o.ms + o.processorMs + o.room < same->ms + same->processorMs + same->room) *same = std::move(o);
        }
        return out;
    }
    template <class Useful, class Visit> void Walk(Frames& f, size_t i, At& at, Useful& useful, Visit& visit)
    {
        Value& v = f.so[i];
        if (i == f.options.size()) {
            for (const Option* o : at) if (!o->way->with.empty() && std::none_of(at.begin(), at.end(), [&](const Option* x) { return x != o && std::find(o->way->with.begin(), o->way->with.end(), x->way->method) != o->way->with.end(); })) return;
            Judge(v, f); ++out_.tried;
            visit(v, at);
            return;
        }
        for (const Option& o : f.options[i]) {
            Value& n = f.so[i + 1];
            Add(n, v, o); n.tie = v.tie + o.way->tie; n.guess = v.guess || o.guess;
            if (cut_) { Add(f.most, n, f.rest[i + 1]); f.most.ms -= kRounding; f.most.tie = n.tie + f.rest[i + 1].tie; Judge(f.most, f); if (!useful(f.most)) continue; }
            at.push_back(&o); Walk(f, i + 1, at, useful, visit); at.pop_back();
        }
    }
    size_t First(const Value& a, const Value& b) const { size_t i = 0; while (i < blocks_.size() && a.place[i] == b.place[i]) ++i; return i; }   // the block that tells them apart
    bool Better(const Value& a, const Value& b) const
    {
        if (a.late != b.late) return a.late < b.late;   // both fit: 0
        const size_t i = First(a, b);
        if (i >= out_.frameBlocks && i < yields_ && a.over != b.over) return a.over < b.over;   // what the frames alone may take
        if (i < blocks_.size()) return a.place[i] > b.place[i];
        return a.tie != b.tie ? a.tie < b.tie : a.ms + a.processorMs < b.ms + b.processorMs;
    }
    static Plan PlanOf(const Value& v, const std::vector<const Option*>& at)
    {
        Plan p; p.frames = v.frames; p.ms = v.ms; p.processorMs = v.processorMs; p.fits = v.late <= 0; p.guess = v.guess; p.place = v.place;
        for (const Option* o : at) p.ways.push_back(*o->way);
        return p;
    }

    const Ask& a_;
    const policy::Types& types_;
    std::vector<Block> blocks_;
    std::vector<std::vector<const Way*>> features_;
    std::vector<const Way*> faulty_;
    mutable std::vector<std::vector<int>> places_;
    std::list<Frames> frames_;
    int most_ = 1, pinned_ = 0;
    size_t yields_ = 0;   // the first block the user told to give way
    bool cut_ = true;   // false: the full walk, for the row that compares the two
    std::string said_;
    Pick out_;
};

inline Pick Best(const Ask& a, bool cut = true) { return a.preset && a.quality && a.cost && a.fps > 0 && a.screen.hz > 0 ? Search(a, cut).run() : Pick{}; }   // no film or no screen yet: no plan

}  // namespace pm::pick
