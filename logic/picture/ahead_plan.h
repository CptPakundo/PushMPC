// logic/picture/ahead_plan.h: what the program that reads a film ahead does next: where it reads, how fast, when it rests, and whose doing it is
// when the player loses pictures. It knows no clock, file, card or thread: each call is given the time. Pure. Contract: tests/contract/ahead.cpp, on an invented clock.
#pragma once
#include <optional>
#include "ahead_blocks.h"

namespace pm::ahead {

// The network sees this many pictures at once and answers for the middle ones: each needs kContext pictures before it and after it
inline constexpr int kWindow = 100, kContext = 25, kKept = kWindow - 2 * kContext;

// What the player says, as often as it likes. at: the film's time it plays; jumps: counts its seeks; late: counts pictures it showed late
struct Heard {
    int64_t at = kNowhere;
    double rate = 1;
    bool playing = false, saving = false;   // saving: on battery, and the person wants it to last
    int jumps = 0, late = 0;
    bool operator==(const Heard&) const = default;
};
inline std::string Pack(const Heard& h) { std::string s; bytes::Put(s, h.rate); for (const int64_t v : { h.at, int64_t(h.playing), int64_t(h.saving), int64_t(h.jumps), int64_t(h.late) }) bytes::Put(s, v); return s; }
inline bool Unpack(std::string_view s, Heard& h)
{
    int64_t playing = 0, saving = 0, jumps = 0, late = 0;
    if (!bytes::Get(s, h.rate) || !bytes::Get(s, h.at) || !bytes::Get(s, playing) || !bytes::Get(s, saving) || !bytes::Get(s, jumps) || !bytes::Get(s, late) || !(h.rate > 0)) return false;
    h.playing = playing != 0; h.saving = saving != 0; h.jumps = int(jumps); h.late = int(late);
    return s.empty();
}

// ---- Whose doing a lost picture is. On a full PC a player loses pictures whoever reads beside it, and a long rest after each would leave the film without answers. So a loss stops the reading for
// a moment, and what is lost then says it. As often as before: the player's own, and for a while nothing stops the reading. Less: the reading's, and each rest is twice as long as the last
class Blame {
public:
    static constexpr double kOwnMs = 4000;                         // lost for so long after a start or a seek: the player's engine gets going (on a full PC up to 2.6 s after a seek)
    static constexpr double kFirstMs = 2000, kMostMs = 960'000;    // the first rest, the longest
    static constexpr double kLagMs = 500, kSlotMs = 500;           // what is lost so soon after the reading stopped may still be its doing; pictures are lost in heaps (20 to 197 in 0.3 to 1.9 s), so what is counted is half seconds that hold one
    static constexpr double kKnownMs = 60'000, kCalmMs = 30'000;   // what was seen at rest holds for; read so long without a loss: the next rest is a short one again
    static constexpr double kMore = 1.5, kLeast = 3, kMany = 120;  // so many times as often is more; half seconds to know anything by; and to remember

    explicit Blame(double now) : own_(now + kOwnMs) {}
    void Starts(double now) { own_ = std::max(own_, now); }   // this program itself gets going and cannot rest (the network loads: 0.3 to 0.9 s of a core each half second): what is lost says nothing of either
    void Begins(double now) { own_ = now + kOwnMs; rests_ = false; rest_ = kFirstMs; }   // a seek: another place, and the clock of a rest begins anew
    // lost: what the player counts, from wherever it began: its first word tells of the time before. reads: the plan is at work. true: not now
    bool Rest(double now, int lost, bool playing, bool reads)
    {
        const bool first = !lost_;
        const int more = first ? 0 : std::max(0, lost - *lost_);
        lost_ = lost;
        if (first || !playing || now <= own_) { rests_ = false; slot_ = calm_ = now; heap_ = 0; return false; }   // a picture that stands cannot be late
        Count(now, more, rests_ || !reads);
        if (rests_) {
            if (now < until_ && !(now >= least_ && Own())) return true;
            rests_ = false; slot_ = calm_ = now; heap_ = 0;
            rest_ = Own() ? kFirstMs : std::min(2 * rest_, kMostMs);
            return false;
        }
        if (more) calm_ = now; else if (now - calm_ >= kCalmMs) { calm_ = now; rest_ = kFirstMs; }
        if (!more || !reads || (Own() && now - seen_ < kKnownMs)) return false;
        rests_ = true; until_ = now + rest_; least_ = now + kFirstMs; slot_ = now + kLagMs; heap_ = 0;
        return true;
    }

private:
    struct Half { double n = 0, bad = 0; double Often() const { return -std::log(1 - std::min(bad, n - 0.5) / n); } void Fade() { n /= 2; bad /= 2; } };
    void Count(double now, int more, bool still)
    {
        if (now < slot_) return;
        heap_ += more;
        const double n = std::floor((now - slot_) / kSlotMs);
        if (n < 1) return;
        Half& h = still ? without_ : with_;
        h.n += n; h.bad += std::min(n, double(heap_)); slot_ += n * kSlotMs; heap_ = 0;
        if (still) seen_ = now;
        if (h.n > kMany) h.Fade();
    }
    // it lost some at rest too, and no more often while this program read. The half second that began a rest counts for neither: every stretch of reading would end with a loss, and no rest does
    bool Own() const { return without_.n >= kLeast && without_.bad > 0 && (!with_.bad || with_.Often() <= kMore * without_.Often()); }

    std::optional<int> lost_;
    double own_, slot_ = 0, calm_ = 0, seen_ = 0, until_ = 0, least_ = 0, rest_ = kFirstMs;
    bool rests_ = false; int heap_ = 0;
    Half with_, without_;
};

// ---- Where and how fast
struct Do {
    enum class Act { Read, Start, Stop, Wait } act = Act::Wait;
    enum class Why { None, Quiet, Late, Saving, Pace, Ahead, Covered } why = Why::None;
    int64_t at = 0;          // Start: the first picture it must answer for; it reads kContext pictures before it
    double ms = 0;           // Wait: at most
    bool hurry = false;      // the place that plays is nearly without answers: it takes its turn right behind the player. Else only what nobody else wants
};

class Plan {
public:
    using Act = Do::Act; using Why = Do::Why;
    static constexpr double kQuietMs = 2000;                                     // the player's own work after a start or a seek
    static constexpr double kSafeS = 10, kResumeS = 60, kFarS = 120;             // film ahead of the player: enough to slow down; read on below; rest from
    static constexpr double kFast = 8, kGentle = 2;                              // times the film's pace: with enough ahead; where the disk or the network would feel it
    static constexpr double kSeekS = 0.5, kKeyGuessS = 2, kPaceGuess = 4;         // finding a key picture, and one window; until a run was measured: how far before its place the key picture lies, and its pace
    static constexpr double kGains = 1.25, kStretch = 4;                         // reading no faster than this times the film, it starts so many times as far ahead and reads the film in stretches
    static constexpr double kPatience = 2, kPollMs = 50, kBurstMs = 200;

    explicit Plan(double now) : quiet_(now + kQuietMs), blame_(now) {}
    void Know(const Film& f, bool gentle) { film_ = f; gentle_ = gentle; }
    const Film& TheFilm() const { return film_; }

    // On a PC whose processor is full an idle program gets next to no turn (4K HDR: none of the answers in time, where it can read 398 pictures a second), and the work is small: 1 to 2 ms of
    // one core a picture
    // ready: the network can be asked
    Do Next(double now, const Heard& h, bool ready)
    {
        if (!ready) blame_.Starts(now);
        Do d = What(now, h);
        d.hurry = h.playing && !h.saving && d.why != Why::Covered && Lead(h) < (hurry_ ? kSafeS : kSafeS / 2);   // on a full PC the lead shrinks as soon as it stops hurrying
        if (d.hurry != hurry_ && run_) run_->Count(now, run_->read);
        hurry_ = d.hurry;
        return d;
    }
private:
    Do What(double now, const Heard& h)
    {
        if (h.jumps != jumps_) { jumps_ = h.jumps; quiet_ = now + kQuietMs; blame_.Begins(now); if (run_) run_->judged = false; }
        if (run_ && waits_ && run_->from != kNowhere) run_->idle += now - *waits_;
        waits_.reset();
        const bool blamed = h.at != kNowhere && blame_.Rest(now, h.late, h.playing, run_ && !resting_);
        if (h.saving) return Rest(now, Why::Saving);
        const int64_t here = Here(h), from = Open(here);
        const double lead = Seconds(from - here);
        const bool covered = from > film_.end - film_.picture / 2;
        if (run_ && (covered || !Serves(now, h, here, from))) { run_.reset(); return { Act::Stop }; }
        if (covered) return Rest(now, Why::Covered);
        if (blamed) return Rest(now, Why::Late);
        if (now < quiet_) return Rest(now, Why::Quiet);
        resting_ = lead >= (resting_ ? kResumeS : kFarS);
        if (resting_) return Rest(now, Why::Ahead);
        if (!run_) {
            run_ = Run{ .at = Aim(h, here, from), .started = now };
            turn_ = now;
            return { Act::Start, Why::None, run_->at };
        }
        if (now < turn_) { waits_ = now; return { Act::Wait, Why::Pace, 0, std::min(turn_ - now, kPollMs) }; }
        const double times = Pace(lead) * std::max(1.0, h.rate);
        turn_ = std::max(turn_, now - kBurstMs) + Seconds(film_.picture) * kMilli / times;
        return { Act::Read };
    }
public:
    // one picture was read at t; the run's first is a key picture somewhere before the place asked for
    void Read(double now, int64_t t)
    {
        if (!run_) return;
        if (run_->read == kNowhere) {
            run_->first = t; run_->Count(now, t);
            if (!AtStart(run_->at)) key_ = (key_ + Seconds(std::max<int64_t>(0, run_->at - kContext * film_.picture - t))) / 2;
        }
        run_->read = t;
    }
    // the network answered for the pictures from a to b of the run that goes on
    void Answered(double now, int64_t a, int64_t b)
    {
        spans_.Add(a, b, film_.picture);
        if (!run_ || b < run_->first) return;
        if (!run_->answered) {
            run_->answered = true;
            if (a > run_->at) nothing_.Add(run_->at, a, film_.picture);   // the file begins later than asked: nothing there, and it is not asked for again
        }
        if (const double s = (now - run_->since - run_->idle) / kMilli; s > 0 && run_->read > run_->from) { const double p = Seconds(run_->read - run_->from) / s; pace_ = hurry_ ? p : std::max(pace_, p); }   // what it can where it has to: when nobody else works, it may get nothing
    }
    // the film is at its end
    void Ended()
    {
        if (run_) film_.end = std::min(film_.end, run_->read == kNowhere ? run_->at : run_->read);
        run_.reset();
    }
    void Kept(int64_t a, int64_t b) { spans_.Add(a, b, film_.picture); }   // known from an earlier day
    double Lead(const Heard& h) const { const int64_t here = Here(h); return Seconds(Open(here) - here); }

private:
    static constexpr double kMilli = 1000;
    struct Span { int64_t a, b; };
    struct Spans {   // sorted, apart
        std::vector<Span> v;
        void Add(int64_t a, int64_t b, int64_t one)
        {
            const int64_t beside = one + one / 2;
            auto i = std::find_if(v.begin(), v.end(), [&](const Span& s) { return s.b + beside >= a; });
            auto j = i;
            for (; j != v.end() && j->a <= b + beside; ++j) { a = std::min(a, j->a); b = std::max(b, j->b); }
            v.insert(v.erase(i, j), { a, b });
        }
        const Span* At(int64_t t, int64_t one) const { for (const Span& s : v) if (t >= s.a - one / 2 && t <= s.b + one / 2) return &s; return nullptr; }
    };
    struct Run {
        int64_t at = 0;
        double started = 0;
        int64_t first = kNowhere, read = kNowhere;   // the first and the last picture read
        double since = 0, idle = 0; int64_t from = kNowhere;   // its pace is counted from here: the clock, what of it it was told to wait, the picture read then
        void Count(double now, int64_t at) { since = now; idle = 0; from = at; }
        bool answered = false, judged = true;   // judged: no seek since it started or since it was found to serve
    };
    static double Seconds(int64_t t) { return double(t) / double(kSecond); }
    int64_t Here(const Heard& h) const { return h.at == kNowhere ? film_.start : std::clamp(h.at, film_.start, std::max(film_.start, film_.end)); }
    // the first place from t on that is neither read nor known to hold nothing
    int64_t Open(int64_t t) const
    {
        for (bool on = true; on;) {
            on = false;
            for (const Spans* s : { &spans_, &nothing_ }) if (const Span* x = s->At(t, film_.picture); x && x->b + film_.picture > t) { t = x->b + film_.picture; on = true; }
        }
        return t;
    }
    // While it plays, a run starts where the film will be when its first answer comes. While it stands, where it stands: no answer would ever come for that place
    int64_t Aim(const Heard& h, int64_t here, int64_t from) const
    {
        if (!h.playing) return from;
        const double times = pace_ > kGains * h.rate ? 1 : kStretch;
        const int64_t then = here + int64_t(h.rate * times * First() * double(kSecond));
        return then < film_.end && !AtStart(from) ? std::max(from, then) : from;
    }
    // how long a run takes to its first answer, in seconds: to a key picture, on to the place, and the window behind it
    double First() const { return kSeekS + (key_ + Seconds((kContext + kKept + kContext) * film_.picture)) / pace_; }
    bool AtStart(int64_t t) const { return t - kContext * film_.picture <= film_.start; }   // the film's beginning is its own context, and no key picture has to be found
    // does the run that goes on lead to `from`, and no later than a new one would?
    bool Serves(double now, const Heard& h, int64_t here, int64_t from)
    {
        Run& r = *run_;
        if (!r.answered && r.judged && h.playing == playing_) return true;
        const int64_t slack = kSecond / 2;
        playing_ = h.playing;
        if (r.at > Aim(h, here, from) + slack) return false;   // it begins behind the place that is needed
        const int64_t ready = (r.read == kNowhere ? r.at : r.read) - kContext * film_.picture;
        const double go = Seconds(from - ready), gain = pace_ - (h.playing ? h.rate : 0);
        const bool serves = go <= Seconds(kKept * film_.picture) || (gain > 0 && go / gain <= kPatience * First() + std::max(0.0, quiet_ - now) / kMilli);
        r.judged = r.judged || serves;
        return serves;
    }
    double Pace(double lead) const { return gentle_ ? (lead < kSafeS ? kFast : kGentle) : lead < kSafeS ? std::numeric_limits<double>::infinity() : kFast; }
    Do Rest(double now, Why why) { turn_ = now; waits_ = now; return { Act::Wait, why, 0, kPollMs }; }

    Film film_;
    bool hurry_ = true, gentle_ = false, resting_ = false, playing_ = false;
    int jumps_ = 0;
    double quiet_, turn_ = 0, key_ = kKeyGuessS, pace_ = kPaceGuess;
    Blame blame_;
    Spans spans_, nothing_;
    std::optional<Run> run_;
    std::optional<double> waits_;
};

}  // namespace pm::ahead
