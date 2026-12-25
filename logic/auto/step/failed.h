// logic/auto/step/failed.h: the engines that failed in the film that plays, for every host that goes on without one (mpv's module, VLC). The film's next break (a seek) tries the same one
// once more: a PC that is full for a moment holds a job up too long, and that is no reason to lose the engine for the film. After the second time it stays out until another film plays, or
// until what the user asks for is another than it was (Asked: whatever tells the host so, compared as a whole). Only an engine's own failure is noted: a host that could not hand it a
// picture, or take one, has nothing to say about it. film "": a player that gives its films no names opens another one each time, and nothing is kept; or all of them are one, by the name
// the host gives them (nameless), where a failure costs too much for that
#pragma once
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <utility>

namespace pm::step {

template <class Asked> class FailedEngines {
public:
    static constexpr int kTries = 2;
    static constexpr int64_t kAgainUs = 10 * 1000000ll;   // a film that is written to a file has no seek: there the second try comes so much of the film later. Chosen, not measured: a
                                                          // conversion runs faster than the film, and a full card needs a moment to have room again
    explicit FailedEngines(std::string nameless = {}) : m_nameless(std::move(nameless)) {}
    void Note(std::string film, Asked asked, const std::string& engine, const std::string& why)
    {
        if (film.empty()) film = m_nameless;
        if (film.empty()) return;
        const std::lock_guard<std::mutex> lk(m_lock);
        if (film != m_film || !(asked == m_asked)) { m_film = film; m_asked = std::move(asked); m_engines.clear(); }
        Of& e = m_engines[engine]; ++e.times; e.why = why;
    }
    bool Out(std::string film, const Asked& asked, const std::string& engine, std::string& why)   // true: not again in this film, and why
    {
        const std::lock_guard<std::mutex> lk(m_lock);
        if (film.empty()) film = m_nameless;
        if (film != m_film) return false;
        if (!(asked == m_asked)) m_engines.clear();
        const auto it = m_engines.find(engine);
        if (it == m_engines.end() || it->second.times < kTries) return false;
        why = "it failed twice in this film (" + it->second.why + ")";
        return true;
    }
private:
    struct Of { int times = 0; std::string why; };
    const std::string m_nameless; std::mutex m_lock; std::string m_film; Asked m_asked{}; std::map<std::string, Of> m_engines;   // by the engine's name
};

}  // namespace pm::step
