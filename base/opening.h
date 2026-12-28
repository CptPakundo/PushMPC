// base/opening.h - something slow to open, opened on a thread of its own while the old one works on; its owner asks between two pictures whether it is
// there. For code in a module that may be unloaded: the owner's end waits for an open that still runs (pushcore's hosts stay loaded and need no
// wait: platform/core/change_over.h). Test: routes/kodi/tests/anime_sr_test.cpp
#pragma once
#include <chrono>
#include <future>
#include <optional>
#include <utility>

namespace pm {

template <class T> class Opening {
public:
    bool Busy() const { return m_open.valid(); }
    bool Ends(std::chrono::milliseconds most) const { return !Busy() || m_open.wait_for(most) == std::future_status::ready; }   // nothing runs, or it comes to its end in that time
    template <class Open> void Start(Open&& open) { m_open = std::async(std::launch::async, std::forward<Open>(open)); }
    std::optional<T> Take()   // once it is there; never waits
    {
        if (!Busy() || m_open.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return std::nullopt;
        return m_open.get();
    }
private:
    std::future<T> m_open;   // its end waits for the thread
};

}  // namespace pm
