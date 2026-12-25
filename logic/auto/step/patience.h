// logic/auto/step/patience.h: how long a host waits for an engine that is busy (it takes no picture and gives none) before the film goes on without it, for every host that hands an engine
// pictures and can go on without one (mpv's module tells its filter, pmeng.h patience). The engine itself says what is long: twice the longest it has been busy in this film and came back
// from, or twice a picture's own time where that is more, for an engine that just keeps up takes that. Never under kLeastMs: a sound engine on a full PC has stood for 2.7 s in one call
// (measured), and the core gives a helper program 3 s before it goes on by itself (WorkerLife::Bounds), which is better than losing the engine. An engine that is starting or making another
// graph is no part of this: its host asks nothing of the rule then. The film's name as in failed.h: a player makes its filter anew at every seek, and what the engine has shown stays;
// "": nothing is kept. One thread; the clock is passed in
#pragma once
#include <algorithm>
#include <mutex>
#include <string>
#include <utility>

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

}  // namespace pm::step
