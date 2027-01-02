// logic/picture/ahead_read.h: the loop of the program that reads a film ahead: pictures in, windows of them to the network, what it answers out, in the order the plan
// (ahead_plan.h) says. The film, the network, the clock and the player stand behind World: engines/ahead has the real ones, tests/contract/ahead.cpp invented ones.
// Pure. Contract: tests/contract/ahead.cpp.
#pragma once
#include <array>
#include <deque>
#include <span>
#include "ahead_plan.h"
#include "cut.h"

namespace pm::ahead {

// A film's picture as the network sees it: red, green, blue, one byte each, row by row
inline constexpr int kSmallX = 48, kSmallY = 27, kSmallN = kSmallX * kSmallY, kSmallBytes = 3 * kSmallN;
struct Small { int64_t at = 0; std::array<uint8_t, size_t(kSmallBytes)> rgb{}; };

// The light of it, as the guard of a player measures it (cut.h): the same two numbers of a pair then, on fewer places
inline cut::Grid LightOf(const Small& s)
{
    constexpr float kRed = 0.2126f, kGreen = 0.7152f, kBlue = 0.0722f;   // BT.709
    constexpr size_t kThree = 3;
    static_assert(kSmallN <= cut::kGridN);
    cut::Grid g{};
    for (size_t i = 0; i < size_t(kSmallN); ++i) g[i] = uint8_t(kRed * s.rgb[kThree * i] + kGreen * s.rgb[kThree * i + 1] + kBlue * s.rgb[kThree * i + 2] + 0.5f);
    return g;
}

// The pictures of one run, cut into the network's windows: each answers for kKept of them, and sees kContext on both sides. Beyond the film's ends the first and the last
// picture stand for what is not there, as the network was taught
class Windows {
public:
    using Window = std::array<const Small*, size_t(kWindow)>;
    using Scores = std::array<float, size_t(kWindow)>;
    void Begin(int64_t at, const Film& film) { *this = {}; at_ = at; film_ = film; }
    void Push(const Small& s)
    {
        if (count_ && s.at <= known_.back().at) return;   // a broken file's picture from before
        const cut::Grid light = LightOf(s);
        const cut::Measures m = cut::Measure(count_ ? light_ : light, light, kSmallN);
        light_ = light;
        small_.push_back(s);
        known_.push_back({ s.at, 0, ToByte(m.meanB / kByte), ChangeToByte(m.mrSad) });
        if (!count_) whole_ = s.at <= film_.start + film_.picture / 2;
        if (next_ == kUnset && s.at + film_.picture / 2 >= at_ && (whole_ || count_ >= size_t(kContext))) next_ = count_;
        ++count_;
    }
    void End() { end_ = true; if (next_ == kUnset) next_ = count_; }
    bool AtEnd() const { return end_; }
    bool Has() const { return next_ < count_ && (end_ || count_ >= next_ + size_t(kKept + kContext)); }
    size_t Waiting() const { return next_ < count_ ? count_ - next_ : 0; }
    Window Next() const
    {
        Window w;
        for (int i = 0; i < kWindow; ++i) {
            const int64_t k = std::clamp<int64_t>(int64_t(next_) + i - kContext, int64_t(count_ - small_.size()), int64_t(count_) - 1);
            w[size_t(i)] = &small_[size_t(k) - (count_ - small_.size())];
        }
        return w;
    }
    Block Answered(const Scores& s)
    {
        Block b{ .fresh = !said_ };
        said_ = true;
        const size_t from = count_ - known_.size(), to = std::min(next_ + size_t(kKept), count_);
        for (size_t i = next_; i < to; ++i) { Picture p = known_[i - from]; p.score = ToByte(s[i - next_ + size_t(kContext)]); b.pictures.push_back(p); }
        next_ = to;
        const size_t keep = next_ - std::min(next_, size_t(kContext));   // what the next window still sees
        for (; count_ - small_.size() < keep && small_.size() > 1; ) { small_.pop_front(); known_.pop_front(); }
        return b;
    }

private:
    static constexpr size_t kUnset = std::numeric_limits<size_t>::max();
    int64_t at_ = 0;
    Film film_;
    std::deque<Small> small_;
    std::deque<Picture> known_;
    cut::Grid light_{};
    size_t count_ = 0, next_ = kUnset;
    bool whole_ = false, end_ = false, said_ = false;
};

// What it is at, for whoever asks why no answer comes
struct At { State state = State::Opening; Do::Why why = Do::Why::None; bool hurry = true; bool operator==(const At&) const = default; };

// World: double Now(); bool Gone(); Heard Listen(); void Wait(double ms, Do::Why) at most, less when something came; bool Seek(int64_t t) to a key picture at or before it;
// Got Read(Small&); bool Ready() the network can be asked; void Ask(const Windows::Window&, bool card), answered by Answer, one at a time;
// bool Answer(Ran&); void Say(const Block&); void Say(const At&) where it changed; void Hurry(bool) as Do::hurry
enum class Got { Picture, End, Failed };
struct Ran { Windows::Scores scores{}; bool card = false, failed = false; double ms = 0; };

// until the player is gone (true) or the film or the network cannot be used any further (false). The network runs on the card, last in its line (platform/gpu/last_in_line.h), and on the processor
// only where the card failed: there a window takes a second and more of several cores, on a full PC the worst place
template <class World> bool ReadAhead(World& w, Plan& plan)
{
    constexpr size_t kMostWaiting = size_t{ 4 } * kKept;   // pictures read and not yet asked about: more only fills the memory
    constexpr double kLookMs = 10;
    Windows windows;
    bool asked = false, stale = false, running = false, card = true, hurry = true;   // it starts in a hurry: an idle one would wait seconds for the turn in which it learns that it should be
    At at;
    const auto say = [&](State s, Do::Why y) { if (const At now{ s, y, hurry }; now != at) w.Say(at = now); };
    while (!w.Gone()) {
        if (Ran r; asked && w.Answer(r)) {
            const double now = w.Now();
            asked = false;
            if (r.failed) { if (!r.card) return false; card = false; }   // the same window again, on the processor
            else if (!stale) { const Block b = windows.Answered(r.scores); plan.Answered(now, b.pictures.front().at, b.pictures.back().at); w.Say(b); }
            stale = false;
        }
        const Heard h = w.Listen();
        if (!asked && running && windows.Has() && w.Ready()) { w.Ask(windows.Next(), card); asked = true; }
        if (running && windows.AtEnd() && !asked && !windows.Has()) { plan.Ended(); running = false; }
        const Do d = plan.Next(w.Now(), h, w.Ready());
        if (d.hurry != hurry) w.Hurry(hurry = d.hurry);
        switch (d.act) {
        case Do::Act::Wait:
            if (d.why == Do::Why::Pace) say(State::Reading, Do::Why::None);   // between two pictures
            else say(d.why == Do::Why::Covered ? State::Covered : d.why == Do::Why::Ahead ? State::Ahead : State::Resting, d.why);
            w.Wait(d.ms, d.why);
            break;
        case Do::Act::Stop: running = false; stale = asked; break;
        case Do::Act::Start:
            windows.Begin(d.at, plan.TheFilm());
            running = true; stale = asked;
            w.Seek(d.at - (kContext + 1) * plan.TheFilm().picture);
            break;
        case Do::Act::Read:
            say(State::Reading, Do::Why::None);
            if (windows.AtEnd() || windows.Waiting() >= kMostWaiting) { w.Wait(kLookMs, Do::Why::None); break; }
            if (Small s; true) {
                const Got got = w.Read(s);
                if (got == Got::Failed) return false;
                if (got == Got::End) { windows.End(); break; }
                plan.Read(w.Now(), s.at); windows.Push(s);
            }
            break;
        }
    }
    return true;
}

}  // namespace pm::ahead
