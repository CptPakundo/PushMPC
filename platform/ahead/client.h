// platform/ahead/client.h: a player's side of reading a film ahead, the same for every route. The route says which film plays, where it stands, and what its scene guard measured of the pairs it showed; it asks what the scan knows of a pair. What reads, and where and how, it does not know. Every call but Open and
// Close may come from the thread that shows the pictures: none waits. No answer is the usual one: nothing was read yet, or the film cannot be read. A route holds it by its seat (seat.h).
#pragma once
#ifdef _WIN32
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include "../../base/clock.h"
#include "../../base/fmt.h"
#include "../../engine/include/pushmpc/pm_data_root.h"
#include "../../logic/picture/ahead_plan.h"
#include "../../logic/picture/ahead_word.h"
#include "../os/talk.h"

namespace pm::ahead {

class Client {
public:
    Client() = default;
    Client(const Client&) = delete;
    ~Client() { Close(); }
    static std::wstring Program() { return InstalledPart(std::wstring(L"ahead\\") + names::kAheadExe); }

    // What plays, as the route knows it. twice: the route's word that this is a file which a second reader may open beside the player. Only the route can know it: a stream without an end, or a
    // source that serves one connection, would lose the player's own. Without the word nothing is started and nothing is opened
    struct Source { std::wstring file; bool twice = false; };
    // card: the LUID of the graphics card the player uses; 0: the route does not know it, and the first one that plays is taken. The program starts on this client's own thread
    void Open(const Source& source, uint64_t card, const std::wstring& program = Program())
    {
        Close();
        match_.Start(); { std::lock_guard lock(m_); scan_ = {}; shift_ = kNowhere; said_ = {}; }
        { std::lock_guard lock(h_); heard_ = {}; }
        end_ = over_ = false; starts_ = 0; heardMs_ = MonoMs();
        if (!source.twice) { Say({ State::Refused, "only the player may read it" }); over_ = true; return; }
        thread_ = std::thread([this, film = source.file, card, program] { Work(film, card, program); over_ = true; });
    }
    void Close() { End(); if (thread_.joinable()) thread_.join(); }
    void End() { end_ = true; talk_.Wake(); }          // the same without waiting for it; Close or Open has to follow
    bool Lives() const { return !end_ && !over_; }     // it reads, or will: else there is nothing to tell it or to ask

    // with each picture: the film's time of it. A step of more than a second either way is a seek
    void Plays(int64_t at, double rate, bool playing)
    {
        bool tell = false;
        {
            std::lock_guard lock(h_);
            const bool jumped = heard_.at == kNowhere || std::llabs(at - heard_.at) > kJump;
            heard_.jumps += jumped && heard_.at != kNowhere;
            tell = jumped || playing != heard_.playing;
            heard_.at = at; heard_.rate = rate > 0 ? rate : 1; heard_.playing = playing; jumped_ = jumped_ || jumped;
        }
        if (tell) talk_.Wake();
    }
    void Late(int count) { std::lock_guard lock(h_); heard_.late = count; }    // the pictures shown late so far
    void Saving(bool on) { std::lock_guard lock(h_); heard_.saving = on; }
    // what the route's guard measured of a pair it showed, by which the two clocks are matched
    void Saw(const Seen& s) { std::lock_guard lock(h_); if (seen_.size() < kMostSeen) seen_.push_back(s); }

    // what is known of these two pictures of the film, which play one after the other
    Word WordOf(int64_t a, int64_t b) const
    {
        std::unique_lock lock(m_, std::try_to_lock);
        return lock.owns_lock() && shift_ != kNowhere ? ahead::WordOf(scan_, a + shift_, b + shift_) : Word::Unknown;
    }
    struct Status { State state = State::Opening; std::string text; bool matched = false; int64_t shift = 0; double leadS = 0; int starts = 0; };
    Status Now() const
    {
        Heard h; { std::lock_guard lock(h_); h = heard_; }
        std::lock_guard lock(m_);
        const int64_t shift = shift_ == kNowhere ? 0 : shift_;
        Status s{ said_.state, said_.text, shift_ != kNowhere, shift, h.at == kNowhere ? 0 : double(scan_.Until(h.at + shift) - h.at - shift) / double(kSecond), starts_ };
        // it says itself why it has no answer; only one that gets no turn at all cannot
        if (const double silent = MonoMs() - heardMs_; Lives() && h.playing && s.leadS <= 0 && (s.state == State::Opening || s.state == State::Reading) && silent > kSilentMs)
            s.text += Fmt("; not a word from it for over %.0f s: this PC leaves it no turn", std::floor(silent / kSilentMs) * kSilentMs / 1000);
        return s;
    }

private:
    static constexpr int64_t kJump = kSecond;
    static constexpr size_t kMostSeen = 256;
    static constexpr double kTellMs = 250, kEndMs = 300, kSilentMs = 15'000;   // while it reads it speaks every 10 s at least
    static constexpr int kStarts = 2;   // one that stops for no reason it can name is started once more

    void Work(const std::wstring& film, uint64_t card, const std::wstring& program)
    {
        for (; !end_ && starts_ < kStarts;) {
            std::string why;
            ++starts_; heardMs_ = MonoMs();
            if (!talk_.Start(program, {}, why)) { Say({ State::Failed, why }); return; }
            talk_.Say(Message(Kind::Asked, Pack(Asked{ card, stored::Bytes(film) })));
            const bool over = Speak();
            const int code = talk_.End(end_ ? kEndMs : 0);
            if (over || end_) return;
            Say({ starts_ < kStarts ? State::Opening : State::Failed, Fmt("the program that reads ahead stopped (%d)", code) });
        }
    }
    // until it has said that it cannot, or the player is gone (true), or it stopped (false)
    bool Speak()
    {
        std::string text; double told = 0; Heard last;
        while (!end_) {
            const auto heard = talk_.Hear(text, kTellMs);
            if (heard == Talk::Heard::More) { heardMs_ = MonoMs(); if (!Understand(text)) return Cannot(); }
            if (heard == Talk::Heard::Ended) return false;
            std::vector<Seen> seen; Heard now; bool jumped;
            { std::lock_guard lock(h_); seen.swap(seen_); now = heard_; jumped = std::exchange(jumped_, false); }
            if (jumped) match_.Jumped();
            for (const Seen& s : seen) match_.Saw(s);
            match_.Look(scan_, int64_t(MonoMs()));   // without the lock, which the picture's question only tries: this thread alone changes the scan
            { std::lock_guard lock(m_); shift_ = match_.Found() ? match_.Shift() : kNowhere; }
            if (now.at != kNowhere) now.at += match_.Shift();
            if (now != last && (jumped || now.playing != last.playing || MonoMs() - told >= kTellMs)) { talk_.Say(Message(Kind::Heard, Pack(now))); last = now; told = MonoMs(); }
        }
        return true;
    }
    bool Cannot() const { std::lock_guard lock(m_); return said_.state == State::Refused || said_.state == State::Failed; }   // its own last word
    bool Understand(std::string& text)   // false: it has said its last word, or nothing of ours
    {
        std::string_view left = text, body; Kind kind{}; Took took;
        while ((took = Take(left, kind, body)) == Took::One) {
            Block b; Film f; Said s;
            std::lock_guard lock(m_);
            if (kind == Kind::Block && Unpack(body, b)) scan_.Add(b);
            if (kind == Kind::Film && Unpack(body, f)) scan_.Start(f);
            if (kind == Kind::State && Unpack(body, s)) { said_ = s; if (s.state == State::Refused || s.state == State::Failed) return false; }
        }
        text.erase(0, text.size() - left.size());
        return took != Took::Torn;
    }
    void Say(const Said& s) { std::lock_guard lock(m_); said_ = s; }

    Talk talk_; std::thread thread_; std::atomic<bool> end_{ true }, over_{ true }; std::atomic<int> starts_{ 0 }; std::atomic<double> heardMs_{ 0 };   // when it spoke last
    Matching match_;                                                          // this client's thread's own
    mutable std::mutex m_; Scan scan_; int64_t shift_ = kNowhere; Said said_;   // what was read, and how far its clock is from the player's (kNowhere: not matched); changed by that thread alone
    mutable std::mutex h_; Heard heard_; std::vector<Seen> seen_; bool jumped_ = false;   // what the route says: held for a moment only
};

}  // namespace pm::ahead
#endif
