// platform/store/engine_costs.h - what the system gives the costs of an engine without the Windows core (logic/measure/live_cost.h CostHome): the one store
// on the disk, the PC's clock and battery, and whether other programs used what the engine runs on (its card, or the processor). On Linux and macOS
// the processor alone can be asked: whether a card was shared there, nobody knows
#pragma once
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include "../../base/clock.h"
#include "../../logic/auto/learned_costs.h"   // ForeignShare: from which share on others count as load
#include "../../logic/measure/live_cost.h"
#include "../os/load_look.h"
#include "../os/power.h"
#include "cost_file.h"
#include "system_store.h"

namespace pm {

// the Auto preset this player's film is planned by, where the host knows it better than the general setting (its route's own, an option of the player's, a
// preset changed while the film plays); "" = the stored one. A process has one player: its hosts say it at the open, a film's thread reads it at its next look
class PlayerPreset {
public:
    static void Is(const std::string& id) { PlayerPreset& p = One(); const std::lock_guard<std::mutex> l(p.lock_); p.id_ = id; }
    static std::string Now() { PlayerPreset& p = One(); { const std::lock_guard<std::mutex> l(p.lock_); if (!p.id_.empty()) return p.id_; } return store::StoredSettings().preset; }
private:
    static PlayerPreset& One() { static auto* p = new PlayerPreset(); return *p; }   // never destroyed: an engine may close after the statics
    std::mutex lock_; std::string id_;
};
// from which share on they count: that preset's number
inline measure::ForeignWatch ForeignOn(measure::Side side) { return { learned::ForeignShare(PlayerPreset::Now()), side == measure::Side::Processor }; }
class LookedFor : public measure::OtherPrograms {
public:
    explicit LookedFor(measure::Side side) : look_(ForeignOn(side), platform::ThisProcess(), platform::OurPrograms(), [] { return platform::MakeLoadProbe(); }) {}
    bool Ask(int64_t upTo) override { return look_.Ask(upTo); }
    std::optional<Said> Take() override
    {
        const auto a = look_.Take();
        if (!a) return std::nullopt;
        return Said{ a->upTo, a->known ? measure::kWatched | (a->loaded ? uint32_t(measure::kLoaded) : 0u) : 0u };
    }
private:
    platform::LoadLook look_;
};

// what plays in this process is a trial of the runner's and no film (engine_trial.h)
inline bool& InTrial() { static bool is = false; return is; }

// the player itself is at work beside a trial in its process (a screen saver that draws): what is measured then is in doubt as beside other programs, which the look leaves our own out of
inline std::atomic<bool>& PlayerWorks() { static std::atomic<bool> does{ false }; return does; }

inline measure::CostHome CostHomeOf(measure::Side side)   // side: what the engine's pictures are made on
{
    measure::CostHome h;
    h.load = [] { return cost_file::Load(); };
    h.change = [](const measure::CostHome::Change& c) { cost_file::Update(c, cost_file::Folder(), InTrial() ? WriterLock::kWaitMs : cost_file::kFilmEndMs); };
    h.state = [] { return platform::OnBattery() ? uint32_t(measure::kBattery) : 0u; };
    h.wallMs = [] { return int64_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count()); };
    if (InTrial()) h.by = measure::Taken::Trial;
#ifndef _WIN32
    if (side == measure::Side::Card) return h;
#endif
    h.beside = [side]() -> std::function<uint32_t()> { return [now = std::make_shared<platform::LookNow>(ForeignOn(side))] { return now->look() | (PlayerWorks() ? uint32_t(measure::kLoaded) : 0u); }; };
    h.look = [side] { return std::make_unique<LookedFor>(side); };
    return h;
}

// One film on an engine that tells no time of its own work: each figure is the wall's time of a call that did it, an upper bound. Without Start nothing is kept
class WallFilm {
public:
    void Start(measure::Side side, std::string driver, std::vector<measure::FilmRows::Row> rows) { End(); film_.emplace(CostHomeOf(side), std::move(driver), std::move(rows), true); }
    void End() { film_.reset(); }   // what it measured goes into the store
    // Of({ what, pm::MonoMs(), the call }): braces run from left to right, so the clock is read before the call; pictures: how many it made
    struct Call { measure::Element what; double from; bool done; size_t pictures = 1; };
    bool Of(const Call& c) { if (film_ && c.done && c.pictures) film_->Add(c.what, (MonoMs() - c.from) / double(c.pictures)); return c.done; }
private:
    std::optional<measure::FilmRows> film_;
};

}  // namespace pm
