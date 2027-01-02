// logic/picture/ahead_word.h: the player's side of reading a film ahead: what was read so far, which playing pictures those are, and the one word that comes of it,
// "surely a cut" (or that the place was read and is none). Pure. Contract: tests/contract/ahead.cpp.
#pragma once
#include <deque>
#include <optional>
#include "ahead_blocks.h"

namespace pm::ahead {

// The score from which the word is given. 143 places of 72 stretches, judged by eye, where the guard is in doubt: with it 17 of the 19 cuts are held and 10 of the 117 lights jump; on halves
// held out it gave 88 % of the cuts and 10 % of the lights, a number chosen anew on the other half 69 % of the cuts
inline constexpr float kSure = 0.60f;

// Every picture read so far, run by run; times rise within a run
class Scan {
public:
    struct Place { const std::vector<Picture>* run = nullptr; size_t at = 0; const Picture& operator()(int off = 0) const { return (*run)[at + size_t(off)]; } };
    void Start(const Film& f) { film_ = f; runs_.clear(); }
    const Film& TheFilm() const { return film_; }
    void Add(const Block& b)
    {
        if (b.pictures.empty()) return;
        if (b.fresh || runs_.empty()) runs_.emplace_back();
        runs_.back().insert(runs_.back().end(), b.pictures.begin(), b.pictures.end());
    }
    bool Empty() const { return runs_.empty(); }
    // the picture that stands at t, with at least `before` read right before it and `after` right after; the newest run first
    std::optional<Place> Find(int64_t t, size_t before = 0, size_t after = 0) const
    {
        for (auto r = runs_.rbegin(); r != runs_.rend(); ++r) {
            auto i = std::lower_bound(r->begin(), r->end(), t, [](const Picture& p, int64_t v) { return p.at < v; });
            if (i != r->begin() && (i == r->end() || i->at - t > t - (i - 1)->at)) --i;
            const size_t at = size_t(i - r->begin());
            if (std::llabs(i->at - t) * 2 <= film_.picture && at >= before && at + after < r->size()) return Place{ &*r, at };
        }
        return std::nullopt;
    }

    // the last picture read without a gap from t on; t where nothing is
    int64_t Until(int64_t t) const
    {
        for (const int64_t from = t;;) {
            const auto p = Find(t);
            if (!p || p->run->back().at <= t) return std::max(from, t);
            t = p->run->back().at + film_.picture;
        }
    }

private:
    Film film_;
    std::deque<std::vector<Picture>> runs_;
};

// What is known of the pair of these two playing pictures? a, b: their times in the scan's clock. Nothing, where they are not neighbours there too; the cut only where a is a
// peak: a mapping that is off by one gives no cut to a neighbour. The values are the core's (PUSHCORE_AHEAD_*)
enum class Word : uint32_t { Unknown, NoSureCut, SureCut };
inline Word WordOf(const Scan& s, int64_t a, int64_t b, float sure = kSure)
{
    const auto p = s.Find(a, 1, 1);
    if (!p || std::llabs((*p)(1).at - b) * 2 > s.TheFilm().picture) return Word::Unknown;
    const uint8_t here = (*p)().score;
    return FromByte(here) >= sure && here > (*p)(-1).score && here >= (*p)(1).score ? Word::SureCut : Word::NoSureCut;
}

// ---- Which picture of the scan is the one that plays: a player's clock may begin elsewhere than the file's. The player's guard measures the same two things of each
// pair it shows, and the distance at which both series are most alike is the one. scan time = playing time + Shift()
struct Seen { int64_t at = 0; float change = 0, light = -1; };   // the second picture of a pair that played: its time, the pair's mrSad, its mean light 0..1 (< 0: not measured)

namespace match {
inline constexpr int kWindow = 96, kLeast = 32;   // pairs compared; 48 confirmed fewer of the labelled clips
inline constexpr double kGood = 0.6, kAhead = 0.15, kLost = 0.4, kSearch = 0.5;   // alike at least; more than any other distance by; given up below; seconds round each guess. 16 of 22 clips confirmed in one window, none wrongly
inline constexpr int kBeyond = 3;                 // and this many pictures more
inline constexpr int64_t kAgainMs = 1000, kCheckMs = 10'000;
inline constexpr double kNone = -2;

inline double Alike(const std::vector<double>& a, const std::vector<double>& b)   // Pearson's r
{
    constexpr size_t kFew = 3; constexpr double kFlat = 1e-12;
    const size_t n = a.size();
    if (n < kFew) return kNone;
    double ma = 0, mb = 0, ab = 0, aa = 0, bb = 0;
    for (size_t i = 0; i < n; ++i) { ma += a[i] / double(n); mb += b[i] / double(n); }
    for (size_t i = 0; i < n; ++i) { const double x = a[i] - ma, y = b[i] - mb; ab += x * y; aa += x * x; bb += y * y; }
    return aa <= kFlat || bb <= kFlat ? kNone : ab / std::sqrt(aa * bb);
}
// of the change and, where enough pairs have it, of the step of the light: the second parts distances two pictures apart in animation drawn on twos
struct How { double alike = kNone; int pairs = 0; };
inline How At(const std::deque<Seen>& seen, const Scan& scan, int64_t shift)
{
    std::vector<double> a, b, c, d;
    const int64_t one = scan.TheFilm().picture;
    for (size_t k = seen.size() - std::min(seen.size(), size_t(kWindow)); k < seen.size(); ++k) {
        const auto p = scan.Find(seen[k].at + shift, 1);
        if (!p) continue;
        a.push_back(seen[k].change); b.push_back(ChangeFromByte((*p)().change));
        if (k && seen[k].light >= 0 && seen[k - 1].light >= 0 && std::llabs(seen[k].at - seen[k - 1].at - one) * 2 < one) {
            c.push_back(double(seen[k].light) - seen[k - 1].light); d.push_back(double(FromByte((*p)().light)) - FromByte((*p)(-1).light));
        }
    }
    const double change = Alike(a, b), light = c.size() * 2 >= a.size() ? Alike(c, d) : kNone;
    return { change > kNone && light > kNone ? (change + light) / 2 : change, int(a.size()) };
}
}  // namespace match

class Matching {
public:
    bool Found() const { return found_; }
    int64_t Shift() const { return found_ ? shift_ : 0; }   // before it is found: the two clocks are taken for one
    double Alike() const { return alike_; }
    void Saw(const Seen& s) { seen_.push_back(s); if (seen_.size() > size_t(2 * match::kWindow)) seen_.pop_front(); }
    void Jumped() { seen_.clear(); }   // another place of the same film: its clock stays
    void Start() { *this = {}; }
    // now and then, from a thread that may take a while
    void Look(const Scan& scan, int64_t nowMs)
    {
        if (nowMs < next_ || seen_.size() < size_t(match::kLeast) || scan.Empty()) return;
        next_ = nowMs + (found_ ? match::kCheckMs : match::kAgainMs);
        if (found_) {
            const match::How h = match::At(seen_, scan, shift_);
            if (h.pairs < match::kLeast) return;
            alike_ = h.alike;
            if (alike_ < match::kLost) { found_ = false; next_ = nowMs; }
            return;
        }
        const int64_t one = scan.TheFilm().picture;
        const int steps = int(std::ceil(match::kSearch * double(kSecond) / double(one))) + match::kBeyond;
        struct Try { int64_t shift; double alike; };
        std::vector<Try> tries;
        for (const int64_t guess : { int64_t(0), scan.TheFilm().start })
            for (int k = -steps; k <= steps; ++k) {
                const int64_t shift = guess + k * one;
                if (std::any_of(tries.begin(), tries.end(), [&](const Try& t) { return std::llabs(t.shift - shift) * 2 < one; })) continue;
                if (const match::How h = match::At(seen_, scan, shift); h.pairs >= match::kLeast) tries.push_back({ shift, h.alike });
            }
        if (tries.empty()) return;
        const Try best = *std::max_element(tries.begin(), tries.end(), [](const Try& x, const Try& y) { return x.alike < y.alike; });
        double next = match::kNone;   // its two neighbours are always nearly as alike
        for (const Try& t : tries) if (std::llabs(t.shift - best.shift) > one + one / 2) next = std::max(next, t.alike);
        alike_ = best.alike;
        if (best.alike >= match::kGood && best.alike - next >= match::kAhead) { found_ = true; shift_ = best.shift; next_ = nowMs + match::kCheckMs; }
    }

private:
    std::deque<Seen> seen_;
    bool found_ = false;
    int64_t shift_ = 0, next_ = 0;
    double alike_ = match::kNone;
};

}  // namespace pm::ahead
