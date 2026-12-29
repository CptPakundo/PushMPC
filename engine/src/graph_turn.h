// graph_turn.h: one graph of the process is built or taken down at a time (warm_state.h graphLock). Who waits for the turn waits as long as whoever has it moves on: a first build loads models
// for tens of seconds, so the time counts from its last step (PushCore::setPhase) and not from its beginning. One that has not taken a step for kStandsMs stands, in a driver call that may
// never come back: nobody waits for that. Test: the module graph_turn of egress_contract_test
#pragma once
#include <chrono>
#include <mutex>

namespace pushmpc::core {

constexpr double kStandsMs = 120000;   // three times the longest single step seen: NvVFX_Load, up to 35 s (P21)
constexpr int kLookMs = 250;   // how often who waits looks at that step

// true: the turn is lk's. standsMs(): for how long who has it has been in its step (0: nobody has it)
template <class Lock, class StandsMs> bool TakeTurn(Lock& lk, StandsMs&& standsMs)
{
    while (!lk.try_lock_for(std::chrono::milliseconds(kLookMs))) if (standsMs() > kStandsMs) return false;
    return true;
}

}  // namespace pushmpc::core
