// platform/os/load_look.h - do other programs use this card (or the processor) just now? For a thread that must not wait for the answer: the look (load_probe.h: every
// process' GPU counters, up to 19 ms of a processor) runs on a thread of its own at the lowest rank; the answer is taken at the asker's next round.
// One look at a time. On a full PC the lowest rank may get no turn for long, and what waits for the answer would learn nothing: a look that has not answered within kLateMs is taken for "others were at
// work" (in doubt, which teaches a film all the same), so is each question while it is still away, and what it says later undoes nothing. The thread lives as long as this object: keep it only while something is measured. Contract: tests/contract/core_account.cpp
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
#include "../../base/clock.h"
#include "../../engine/include/pushmpc/pm_names.h"
#include "../../logic/measure/account.h"   // State
#include "load_probe.h"
#include "quiet_thread.h"

namespace pm::platform {

// the programs that work for us, and the desktop's composer: their use counts as ours
inline std::vector<std::string> OurPrograms() { return { names::kAppExeWinA, names::kUpdaterExeA, names::kSetupExeA, names::kSetupBuildExeA, "dwm.exe" }; }

class LoadLook {
public:
    static constexpr double kLateMs = 2000;   // measured with every core of a PC at work: 50 to 800 ms, the first of a film up to two seconds
    struct Answer { int64_t upTo = 0; bool loaded = false, known = false, late = false; };   // late: nobody could say. For everything measured up to then; a look without an answer (the first one) = not loaded, not known
    // make: the probe, made on the looking thread. programs: those that count as ours. watch: from which share on, and of what
    LoadLook(measure::ForeignWatch watch, uint32_t self, std::vector<std::string> programs, std::function<std::unique_ptr<ILoadProbe>()> make, double lateMs = kLateMs)
        : watch_(std::move(watch)), self_(self), programs_(std::move(programs)), make_(std::move(make)), lateMs_(lateMs), thread_([this] { Run(); }) {}
    ~LoadLook()
    {
        { std::lock_guard<std::mutex> lk(lock_); stop_ = true; }
        wake_.notify_all(); HurryThread(thread_); thread_.join();   // an engine's end waits here
    }
    LoadLook(const LoadLook&) = delete; LoadLook& operator=(const LoadLook&) = delete;

    bool Ask(int64_t upTo)   // false: one still runs; ask again at the next round, up to the newer time
    {
        std::lock_guard<std::mutex> lk(lock_);
        if (asked_ || busy_) { if (!late_ || answer_) return false; answer_ = Late(upTo); return true; }
        asked_ = upTo_ = upTo; since_ = MonoMs(); late_ = false; wake_.notify_all();
        return true;
    }
    bool Busy() { std::lock_guard<std::mutex> lk(lock_); return asked_ || busy_; }   // one is under way: its answer is still to come
    void Pause() { std::lock_guard<std::mutex> lk(lock_); pause_ = true; }   // nothing is measured now: the next look starts a window
    std::optional<Answer> Take()
    {
        std::lock_guard<std::mutex> lk(lock_);
        if ((asked_ || busy_) && !late_ && MonoMs() - since_ > lateMs_) late_ = true, answer_ = Late(upTo_);
        return std::exchange(answer_, std::nullopt);
    }

private:
    static Answer Late(int64_t upTo) { return { upTo, true, true, true }; }
    void Run()
    {
        { const std::lock_guard<std::mutex> lk(lock_); if (stop_) return; QuietThread(); }
        const std::unique_ptr<ILoadProbe> probe = make_();
        for (std::unique_lock<std::mutex> lk(lock_);;) {
            wake_.wait(lk, [&] { return stop_ || asked_; });
            if (stop_) return;
            const int64_t upTo = *std::exchange(asked_, std::nullopt); busy_ = true;
            if (std::exchange(pause_, false)) watch_.pause();
            lk.unlock();
            using Is = measure::ForeignWatch::Is; const Is is = watch_.look(probe->snapshot(), self_, programs_);
            lk.lock();
            busy_ = false; if (!late_) answer_ = Answer{ upTo, is == Is::Loaded, is != Is::Unknown };
        }
    }
    measure::ForeignWatch watch_; const uint32_t self_; const std::vector<std::string> programs_; const std::function<std::unique_ptr<ILoadProbe>()> make_;   // the looking thread's
    const double lateMs_; std::mutex lock_; std::condition_variable wake_;
    std::optional<int64_t> asked_; std::optional<Answer> answer_; bool busy_ = false, pause_ = false, stop_ = false;
    int64_t upTo_ = 0; double since_ = 0; bool late_ = false;   // the newest look: what it was asked for, since when, and whether it was answered for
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
