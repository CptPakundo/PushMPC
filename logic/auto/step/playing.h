// logic/auto/step/playing.h: the film that plays, for every host without MPC's admission windows: is it late, what gives way, and when that comes back. A host tells what it sees
// (a picture handed over, the work its engine took, a picture it waited for, a seek, the playing speed, the user's change, the screen, a second frame rate) and asks once a source
// picture whether something gives way (Look). It plans under Cap() and Code(), with Happened() as the reason (count.h), and says Decided(). What was given up, what it was decided
// under and what happened since stay here: no host keeps any of it. The rule itself: film.h; when the count may move: count.h; what comes back when: given.h.
// A host that writes a file, or whose player cannot say when a picture is due nor lets it follow the clock, asks for no Look: such a film is never late.
// The playing speed: a host whose picture times are the film's own (mpv) says Speed and hands AtSpeed's times over; one that hands over the player's own dates (VLC) says Speed alone. A
// host that cannot know it says SpeedUnknown: a film that is slowed down is then not late there, and a faster one never is. Nor is one at normal speed whose work is a little over a picture's
// time while something else (a slow source) takes a good part of the clock: seen from there a player that asks late looks the same (VapourSynth calls us once the sources are there).
// One per film, under the host's own lock; the clock is passed in. No log of its own (Say), no thread. KeptFilm: for a filter that is made anew at every seek
#pragma once
#include <cmath>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include "count.h"

namespace pm::step {

class PlayingFilm {
public:
    using Say = std::function<void(const std::string&)>;   // a line for the host's log
    using Gives = LateFilm::Gives;
    static constexpr int64_t kNoSource = INT64_MIN;

    // ---- the film. id: the player's own name of it, "" = it gives none: every open is another film. The same one again under the same preset is a seek in it: a player may make its
    // filter anew there. anew: the user changed something in between
    void Open(std::string_view id, std::string_view preset, double nowS, bool anew = false)
    {
        if (!m_opened || anew || id.empty() || id != m_id || preset != m_preset) Start(preset);
        else if (m_owed) m_rule.Restart();   // the lower count the last filter could not take is this one's
        else (void)m_rule.Break(nowS);
        m_id = id; m_owed = false; m_opened = true; m_seen = false; m_since = {}; m_since.open = true; NextSource();
    }
    void Told(Say say) { m_say = std::move(say); }
    bool Opened() const { return m_opened; }
    bool Seen() const { return m_seen; }   // a picture since the open
    // why the count cannot change before the film is opened again (its rate was declared to the player); null: it can
    void Fixed(const char* why) { m_fixed = why; }
    // another graph makes the pictures from here, or a model that may load yet: the verdict starts over, behind the first picture in time (first) and so many that say nothing
    void NewGraph(int pictures = LateFilm::kWarmUp, bool first = true) { m_rule.Restart(pictures, first); NextSource(); }

    // ---- what happens to it
    void Rate(double fps) { m_fps = fps; Shown(); }   // the film's pictures a second
    void Screen(double hz, bool vrr, bool another = false)   // another: the host knows it is, whatever these say
    {
        if (another || (m_hz > 0 && (hz != m_hz || vrr != m_vrr))) m_since.screen = true;
        m_hz = hz; m_vrr = vrr; Shown();
    }
    void SpeedUnknown() { if (!std::exchange(m_unknown, true)) Line("the player does not say how fast the film plays: one played faster than normal is never seen as late, and work only a little longer than a picture's time may be a slowed film's, so it counts only where it fills the clock"); }
    int64_t AtSpeed(int64_t media) const { return m_speed == 1 ? media : int64_t(double(media) / m_speed); }   // a time in the film as the clock runs through it
    void Speed(double times, double nowS)
    {
        if (times <= 0) return;
        m_unknown = false;
        if (times == m_speed) return;
        m_speed = times; Shown(); Broke("another playing speed", nowS, step::Broke::Speed);
    }
    void Seek(double nowS, const char* what = "a seek") { Broke(what, nowS, step::Broke::Stand); }   // or a pause the host is told of
    void User(std::string_view preset) { Start(preset); m_since.user = true; }   // the user's own change: everything given up is back, by the preset as it is now
    void Cadence() { m_since.cadence = true; }
    void Drawn() { m_since.drawn = true; }
    void Lighter() { if (Given()) Start(m_preset); m_since.lighter = true; }   // the anime upscaler goes for a reason of the player's own: what the film gave up beside it is back

    // ---- the pictures
    void Worked(double ms) { if (ms >= 0) m_workMs = std::max(0.0, m_workMs) + ms, m_rule.Busy(ms); }   // our engine's work, any part of it, for the source picture under way
    void Source(double tookMs = 0)                                                       // that one is complete: its work against its time; tookMs: how long it was on the clock
    {
        // nobody knows how slow the film plays: work that leaves more of the clock free than Auto itself plans is not what holds the pictures up
        const double time = m_unknown && m_fps > 0 ? std::max(FrameMs(), tookMs * policy::NumberOf(policy::OrderOf(m_preset).policy, policy::Num::Share)) : FrameMs();
        m_rule.Work(std::exchange(m_workMs, -1.0), time);
    }
    // ... both at once, for a whole pair whose making stops when its time is over (film.h Whole)
    void Pair(const PairWork& p) { m_rule.Busy(p.searchMs + p.makeMs); m_rule.Work(m_rule.Whole(p, FrameMs()), FrameMs()); }
    // a picture is on its way to the player. media: its time in the film, 100 ns
    void Handed(const pm_pacing& p, int64_t media) { Seen([&] { m_rule.Picture(p, media); }); }
    // the same where the player asks for pictures by number: source is the source picture it belongs to. Numbers that do not follow each other are a seek. workedMs: our
    // work for this very picture, where the host has not told of it (Worked). true: another source picture
    bool Handed(const pm_pacing& p, int64_t media, int64_t source, double workedMs = -1)
    {
        const bool next = source != m_source;
        if (next && m_source != kNoSource) { if (source == m_source + 1) Source(double(p.handoff - m_sourceAt) / 1e4); else Seek(double(p.handoff) / double(measure::kSecond)); }
        Worked(workedMs);
        Handed(p, media);
        if (next) m_sourceAt = p.handoff;
        m_source = source;
        return next;
    }
    // a picture the host waited for, as long as it can; waitedMs: how long that was, where the wait may have been short (film.h Waited); < 0: it never is
    void Came(bool came, double nowS, int64_t media, double waitedMs = -1) { Seen([&] { m_rule.Waited(came, nowS, media, std::max(0.0, waitedMs), waitedMs < 0 ? 0.0 : FrameMs()); }); }

    // ---- once a source picture, while no other graph is on its way: is the film late, and what gives way? ours: the count is Auto's own
    // A host with Auto's whole plan. catchUp(): what the film's pictures cost, brought up to date before the first plan; under(most, code, beside): count.h GiveWay
    template <class CatchUp, class Under> Gives Look(double nowS, const Choice& runs, bool ours, CatchUp&& catchUp, Under&& under)
    {
        bool done = false;
        const Gives gives = GiveWay(m_rule, nowS, runs, ours && !m_owed, [&](int most, int code, bool beside) { if (!std::exchange(done, true)) catchUp(); return under(most, code, beside); });
        Tell(gives);
        const auto asked = [&](int most, int code, bool beside) { if (!std::exchange(done, true)) catchUp(); return under(most, code, beside); };
        if (gives == Gives::Step) { m_since.cheaper = m_rule.Cheaper(); Line(m_rule.Counts() + ": " + m_rule.Step() + " gives way"); }
        else if (const std::string_view back = step::StepBack(m_rule, nowS, runs, asked); !back.empty()) Line(std::string(back) + " comes back: there is room for it, or the film was at a break");
        else if (gives == Gives::Nothing && ours && !m_fixed && step::CountBack(m_rule, nowS, runs, asked)) { m_since.spare = Cap() ? Cap() : m_rule.Top(); Back(m_since.spare); }
        return gives;
    }
    // ... and one without: k: the count Auto may lower here (1: none, or the user's own); runs(type, code): a picture step that runs here and can be taken back. Step: the host makes it
    // and says StepGiven, or Refused. The count may have come back after it (Most)
    template <class Runs> Gives Look(double nowS, int k, Runs&& runs)
    {
        const Gives gives = m_rule.Judge(nowS, m_owed ? 1 : k, runs); Tell(gives);
        if (gives == Gives::Nothing && k > 1 && !m_fixed && m_rule.CountBack(nowS, k)) Back(Most(k));
        return gives;
    }
    Gives Look(double nowS, int k) { return Look(nowS, k, [](std::string_view, int) { return false; }); }
    std::string Counts() const { return m_rule.Counts(); }
    struct Time { double took = -1, left = 0; };   // ms: what a source picture of it took, and what the film leaves for one
    Time Took() const { return { m_rule.TookMs(), FrameMs() }; }
    void Last(std::string_view type) { m_rule.Last(type); }   // behind every Open: film.h
    const std::string& Step() const { return m_rule.Step(); }   // what Look asked for
    void StepGiven(double nowS) { m_rule.StepGiven(nowS); }
    void Refused(double nowS) { m_rule.Refused(nowS); }
    std::string_view StepBack(double nowS) { return m_rule.StepBack(nowS); }   // the type that may run again, "" = not now

    // ---- what a plan is made under
    int Cap() const { return m_owed ? m_most : m_rule.Cap(); }   // the most pictures the film still takes, 0: none were given up
    int Code() const { return m_rule.Code(); }                   // how far down the preset's list the picture steps are
    int Most(int k) const { const int cap = Cap(); return cap && cap < k ? cap : k; }
    bool Given() const { return Cap() != 0 || Code() != 0; }
    // since Auto last decided: something to decide for, and what it was
    bool Due() const { return Moved() || m_since.Free() || m_since.drawn || m_since.lighter; }
    bool Moved() const { return Cap() != m_most || Code() != m_code || m_since.cheaper || m_since.spare; }   // the film gave something up, or has it back
    bool Less() const { return Code() > m_code || (Cap() && (!m_most || Cap() < m_most)) || m_since.cheaper; }
    Since Happened() const { return m_since; }
    void Decided() { m_most = Cap(); m_code = Code(); m_since = {}; }

private:
    void Start(std::string_view preset) { m_preset = preset; m_rule = LateFilm(policy::OrderOf(m_preset)); m_owed = false; Shown(); NextSource(); }
    template <class Note> void Seen(Note&& note)   // none for so long that the film stood still: a pause no host here is told of (film.h Picture)
    {
        const uint32_t was = m_rule.Breaks(); const int cap = Cap();
        note(); m_seen = true;
        if (m_rule.Breaks() == was) return;
        m_since.broke = true; m_source = kNoSource; m_workMs = -1; if (cap && !Cap()) Line("a pause: the made pictures given up are back");
    }
    void NextSource() { m_source = kNoSource; m_workMs = -1; }
    double FrameMs() const { return m_fps > 0 ? 1000.0 / (m_fps * m_speed) : 0; }   // 0: a film whose rate nobody knows: no work is held against its time
    void Shown() { m_rule.Shown(m_hz, m_fps * m_speed, m_vrr); }
    void Broke(const char* what, double nowS, step::Broke kind)
    {
        const int cap = Cap(); const bool back = m_rule.Break(nowS, kind); m_since.broke = true; NextSource();
        if (back && cap) Line(std::string(what) + ": the made pictures given up are back");
    }
    void Back(int k) { Line("on time, with time to spare: up to " + std::to_string(k) + " pictures a frame again"); }
    void Tell(Gives gives)
    {
        if (const char* why = m_rule.Kept(); why && !m_owed) Line(std::string("the film is late, ") + why);
        if (gives != Gives::Pictures) return;
        const std::string to = m_rule.Counts() + ": at most " + std::to_string(m_rule.Cap()) + " pictures a frame ";
        m_owed = m_fixed != nullptr; Line(to + (m_owed ? std::string("from the next seek on: ") + m_fixed : std::string("from here")));
    }
    void Line(const std::string& s) const { if (m_say) m_say(s); }

    LateFilm m_rule;
    std::string m_id, m_preset; Say m_say; const char* m_fixed = nullptr;
    bool m_opened = false, m_seen = false, m_owed = false;   // owed: a lower count that waits for the next open (Fixed)
    Since m_since; int m_most = 0, m_code = 0;   // since Auto last decided, and what of it that was made under
    double m_hz = 0, m_fps = 0, m_speed = 1, m_workMs = -1; bool m_vrr = false, m_unknown = false; int64_t m_source = kNoSource, m_sourceAt = 0;
};

// The film of a host whose filter a player makes anew at every seek: what it gave up goes on there, kept in the process under the player's own number of the file ("": nothing is kept)
// until another file plays. A host opens it (Play) only where somebody watches: a film that is written to a file is never late, and one that was not opened never is
class KeptFilm {
public:
    PlayingFilm film;
    KeptFilm() = default;
    ~KeptFilm()
    {
        if (m_file.empty() || !film.Seen()) return;   // an engine that handed nothing out (Auto took another one) has nothing to say
        Kept& k = Last(); const std::lock_guard<std::mutex> lk(k.lock);
        k.film = std::move(film); k.film.Told({}); k.file = m_file;
    }
    KeptFilm(const KeptFilm&) = delete;
    KeptFilm& operator=(const KeptFilm&) = delete;
    // the stream is planned: from here on the film is watched. fps, hz, vrr: what the plan counts with
    void Play(const std::string& file, std::string_view preset, double fps, double hz, bool vrr, double nowS, PlayingFilm::Say say)
    {
        m_file = file;
        if (Kept& k = Last(); !file.empty()) { const std::lock_guard<std::mutex> lk(k.lock); if (k.file == file) film = k.film; }
        film.Told(std::move(say)); film.Open(file, preset, nowS); film.Rate(fps); film.Screen(hz, vrr); film.Decided();
    }
    bool Plays() const { return film.Opened(); }
    void Seek(double nowS) { if (Plays()) film.Seek(nowS); }
    void Speed(double times, double nowS) { if (Plays()) times > 0 ? film.Speed(times, nowS) : film.SpeedUnknown(); }   // 0: the player did not say
    void Worked(double ms) { if (Plays()) film.Worked(ms); }
    // a picture is on its way (film.Handed with the source picture's number); media: its time in the film, at no speed; k: the count Auto may lower here (1: none, or the user's own). Pictures: from here on fewer; Step: film.Step goes (Last)
    PlayingFilm::Gives Handed(const pm_pacing& p, int64_t media, int64_t source, int k)
    {
        return Plays() && film.Handed(p, film.AtSpeed(media), source) ? film.Look(double(p.handoff) / double(measure::kSecond), k) : PlayingFilm::Gives{};
    }
    int Most(int k) const { return Plays() ? film.Most(k) : k; }
private:
    struct Kept { std::mutex lock; std::string file; PlayingFilm film; };
    static Kept& Last() { static Kept* k = new Kept(); return *k; }   // never destroyed: an engine may close after the statics
    std::string m_file;
};

}  // namespace pm::step
