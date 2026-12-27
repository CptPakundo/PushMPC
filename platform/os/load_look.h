// platform/os/load_look.h - do other programs use this card (or the processor) just now? For a thread that must not wait for the answer: the look (load_probe.h: every
// process' GPU counters, up to 19 ms of a processor) runs on a thread of its own at the lowest rank; the answer is taken at the asker's next round.
// One look at a time. The thread lives as long as this object: keep it only while something is measured. Contract: tests/contract/core_account.cpp
#pragma once
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include "../../engine/include/pushmpc/pm_names.h"
#include "../../logic/measure/account.h"   // State
#include "load_probe.h"

namespace pm::platform {

// the programs that work for us, and the desktop's composer: their use counts as ours
inline std::vector<std::string> OurPrograms() { return { names::kAppExeWinA, names::kUpdaterExeA, names::kSetupExeA, names::kSetupBuildExeA, "dwm.exe" }; }

class LoadLook {
public:
    struct Answer { int64_t upTo = 0; bool loaded = false, known = false; };   // for everything measured up to then; a look without an answer (the first one) = not loaded, not known
    // make: the probe, made on the looking thread. programs: those that count as ours. watch: from which share on, and of what
    LoadLook(measure::ForeignWatch watch, uint32_t self, std::vector<std::string> programs, std::function<std::unique_ptr<ILoadProbe>()> make)
        : watch_(std::move(watch)), self_(self), programs_(std::move(programs)), make_(std::move(make)), thread_([this] { Run(); }) {}
    ~LoadLook()
    {
        { std::lock_guard<std::mutex> lk(lock_); stop_ = true; }
        wake_.notify_all(); thread_.join();
    }
    LoadLook(const LoadLook&) = delete; LoadLook& operator=(const LoadLook&) = delete;

    bool Ask(int64_t upTo)   // false: one still runs; ask again at the next round, up to the newer time
    {
        std::lock_guard<std::mutex> lk(lock_);
        if (asked_ || busy_) return false;
        asked_ = upTo; wake_.notify_all();
        return true;
    }
    bool Busy() { std::lock_guard<std::mutex> lk(lock_); return asked_ || busy_; }   // one is under way: its answer is still to come
    void Pause() { std::lock_guard<std::mutex> lk(lock_); pause_ = true; }   // nothing is measured now: the next look starts a window
    std::optional<Answer> Take() { std::lock_guard<std::mutex> lk(lock_); return std::exchange(answer_, std::nullopt); }

private:
    void Run()
    {
#ifdef _WIN32
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
#endif
        const std::unique_ptr<ILoadProbe> probe = make_();
        for (std::unique_lock<std::mutex> lk(lock_);;) {
            wake_.wait(lk, [&] { return stop_ || asked_; });
            if (stop_) return;
            const int64_t upTo = *std::exchange(asked_, std::nullopt); busy_ = true;
            if (std::exchange(pause_, false)) watch_.pause();
            lk.unlock();
            using Is = measure::ForeignWatch::Is; const Is is = watch_.look(probe->snapshot(), self_, programs_);
            lk.lock();
            busy_ = false; answer_ = Answer{ upTo, is == Is::Loaded, is != Is::Unknown };
        }
    }
    measure::ForeignWatch watch_; const uint32_t self_; const std::vector<std::string> programs_; const std::function<std::unique_ptr<ILoadProbe>()> make_;   // the looking thread's
    std::mutex lock_; std::condition_variable wake_;
    std::optional<int64_t> asked_; std::optional<Answer> answer_; bool busy_ = false, pause_ = false, stop_ = false;
    std::thread thread_;   // last: it uses all above
};

// the same on the asking thread, for a trial: what other programs did since the look before, as account.h State; the first look only begins
class LookNow {
public:
    explicit LookNow(measure::ForeignWatch watch) : watch_(std::move(watch)), probe_(MakeLoadProbe()) {}
    uint32_t look()
    {
        using Is = measure::ForeignWatch::Is; const Is is = watch_.look(probe_->snapshot(), ThisProcess(), OurPrograms());
        return is == Is::Unknown ? 0u : uint32_t(measure::kWatched) | (is == Is::Loaded ? uint32_t(measure::kLoaded) : 0u);
    }
private:
    measure::ForeignWatch watch_; const std::unique_ptr<ILoadProbe> probe_;
};

}  // namespace pm::platform
