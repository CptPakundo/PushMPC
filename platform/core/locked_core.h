// platform/core/locked_core.h - the table of a core that does not take the player's lock itself yet (interface under PUSHCORE_LOCKS_ITSELF): the same functions, each called with that lock
// held, as every host did round its calls before. A core that takes it itself is handed on as it is. One core a module, as everywhere. Not under the lock: lastError and debugPhase, which
// any thread may ask while a call runs; an open beside a running film (its warm-up leaves the player's context alone) and every close: both take long, and the decoder would stand. Windows, as the core. Test: the contract's core_abi
#pragma once
#ifdef _WIN32
#include <type_traits>
#include "player_lock.h"

namespace pm {

class LockedCore {
public:
    static const PushCoreApi* Round(const PushCoreApi& core, PlayerLock& player)
    {
        if (core.now >= PUSHCORE_LOCKS_ITSELF) return &core;
        State& s = S(); s.real = s.table = core; s.player = &player;
        s.table.open = Open;
        Hold<&PushCoreApi::canSubmit, &PushCoreApi::submit, &PushCoreApi::poll, &PushCoreApi::presented, &PushCoreApi::flush, &PushCoreApi::setSettings,
             &PushCoreApi::applySettings, &PushCoreApi::reload, &PushCoreApi::outputInfo, &PushCoreApi::stats, &PushCoreApi::stageSpans, &PushCoreApi::takeGpuTimings, &PushCoreApi::drain,
             &PushCoreApi::routeHandover, &PushCoreApi::routeState, &PushCoreApi::routeAdopt, &PushCoreApi::routeReset, &PushCoreApi::releaseVideoSr, &PushCoreApi::upgradeVideoSr,
             &PushCoreApi::account, &PushCoreApi::accountNote>();
        return &s.table;
    }

private:
    struct State { PushCoreApi real{}, table{}; PlayerLock* player = nullptr; };
    static State& S() { static State* s = new State(); return *s; }   // never destroyed: a graph may close after the statics
    static PushCore* Open(const PushCoreConfig* config, const PushCoreStreamInfo* stream, ID3D11Device* device, char* error, uint32_t size)
    {
        State& s = S(); if (config && config->flags & PUSHCORE_FLAG_WARMUP_GPU_ONLY) return s.real.open(config, stream, device, error, size);
        const auto mine = s.player->Mine(); return s.real.open(config, stream, device, error, size);
    }
    template <auto Member, class Fn = std::remove_reference_t<decltype(std::declval<PushCoreApi&>().*Member)>> struct Held;
    template <auto Member, class R, class... A> struct Held<Member, R (*)(A...)> { static R Call(A... a) { const auto mine = S().player->Mine(); return (S().real.*Member)(a...); } };
    template <auto... Member> static void Hold() { State& s = S(); ((s.real.*Member ? void(s.table.*Member = Held<Member>::Call) : void()), ...); }
};

}  // namespace pm
#endif
