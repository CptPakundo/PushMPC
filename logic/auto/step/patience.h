// logic/auto/step/patience.h: how long a host waits for an engine that is busy (it takes no picture and gives none) before the film goes on without it, for every host that hands an engine
// pictures and can go on without one (mpv's module tells its filter, pmeng.h patience). The engine itself says what is long: twice the longest it has been busy in this film and came back
// from, or twice a picture's own time where that is more, for an engine that just keeps up takes that. Never under kLeastMs: a sound engine on a full PC has stood for 2.7 s in one call
// (measured), and the core gives a helper program 3 s before it goes on by itself (WorkerLife::Bounds), which is better than losing the engine. An engine that is starting or making another
// graph is no part of this: its host asks nothing of the rule then. The film's name as in failed.h: a player makes its filter anew at every seek, and what the engine has shown stays;
// "": nothing is kept. One thread; the clock is passed in
#pragma once
#include <algorithm>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>
#include "../../../base/bounded_calls.h"

namespace pm::step {

class Patience {
public:
    static constexpr double kLeastMs = 4000, kTimes = 2;
    explicit Patience(std::string film = {}) : m_film(std::move(film))
    {
        Kept& k = Last(); const std::lock_guard<std::mutex> lk(k.lock);
        if (!m_film.empty() && k.film == m_film) m_longestMs = k.longestMs;
    }
    void Busy(double nowS) { if (m_since < 0) m_since = nowS; }   // it could not take a picture
    void Moved(double nowS, bool starting = false)                // it took one, or gave one
    {
        const double ms = m_since < 0 || starting ? 0 : (nowS - m_since) * 1000; m_since = -1;
        Took(ms);
    }
    void Took(double ms)                                          // so long one call of it was, and it came back
    {
        if (ms <= m_longestMs) return;
        m_longestMs = ms; if (m_film.empty()) return;
        Kept& k = Last(); const std::lock_guard<std::mutex> lk(k.lock); k.film = m_film; k.longestMs = ms;
    }
    double Ms(double frameMs) const { return std::max(kLeastMs, kTimes * std::max(m_longestMs, frameMs)); }
private:
    struct Kept { std::mutex lock; std::string film; double longestMs = 0; };
    static Kept& Last() { static Kept* k = new Kept(); return *k; }   // never destroyed: an engine may close after the statics
    std::string m_film; double m_since = -1, m_longestMs = 0;
};

// When an engine has started: it has given a picture that took all of its work, a made one; or the third in a row of an engine that makes none (what it hands out of the film's own costs it nothing: it
// can have two of those before the first made one). A copy that it holds where the film stands still (Held) is neither: a film that opens on a title card has not started it. Building its shaders and sessions is part of that first one, which took 5 s and more on a machine without a graphics card
class Started {
public:
    void Gave(bool made) { m_is = m_is || made || ++m_own > 2; }
    void Held() { m_own = 0; }
    void Again() { m_is = false; m_own = 0; }
    explicit operator bool() const { return m_is; }
private:
    bool m_is = false; int m_own = 0;
};

// ... and how long one call may take of an engine that its host owns itself (base/bounded_calls.h): until it has started it is starting, and nobody can say how long that takes.
// It starts again (Starts) with whatever makes it build something: other settings, a seek or another film in the same engine. The numbers: a picture's call has stood for 2.7 s and came back
// (kLeastMs is 4 s), a whole graph has taken 1.8 to 16 s to open (gates.h), of which a first picture's call has a part; a reload is a whole one and gets the time of an open on top (bounded_core.h)
class CallTime {
public:
    static constexpr double kMostMs = 10000;   // as mpv's filter waits (vf_pushmpc.c wait_ms)
    explicit CallTime(double srcFps, double mostMs = kMostMs) : m_frameMs(srcFps > 0 ? 1000 / srcFps : 0), m_mostMs(mostMs) {}
    double Most() const { return m_started ? std::min(m_patience.Ms(m_frameMs), m_mostMs) : m_mostMs; }
    void Took(double ms) { if (m_started) m_patience.Took(ms); }
    void Gave(bool made) { m_started.Gave(made); }   // a picture came of it
    void Starts() { m_started.Again(); }
private:
    Patience m_patience; const double m_frameMs, m_mostMs; Started m_started;
};
// a call that has been away for so long behind its own bound may still come back, but nothing waits for that any more: what the user asks for is read and answered as without the engine. Chosen, not
// measured: as long again as the longest call may take
inline constexpr double kGoneMs = CallTime::kMostMs;
// the bound that goes by it. left: what the host does once, when a call has not come back
inline BoundedHost BoundBy(std::vector<std::string> engines, const std::shared_ptr<CallTime>& time, std::function<void()> left = {})
{
    return { std::move(engines), [time] { return time->Most(); }, [time](double ms) { time->Took(ms); }, std::move(left), {}, {} };
}

}  // namespace pm::step
