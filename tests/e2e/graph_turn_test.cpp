// module graph_turn of egress_contract_test: one graph of a process is built or taken down at a time (engine/src/graph_turn.h). Who waits for whom; and what a driver's fault in the one that has the turn leaves for the next, on the real core
// beside this program and Windows' software adapter (the fault is raised by PUSHCORE_TEST_FAULT alone).
#include "../contract/logic_test.h"
#include "engine/src/graph_turn.h"
#include "engine/tools/warp_adapter.h"
#include "pushmpc/pm_data_root.h"
#include "tests/support/real_core.h"
#include <cmath>

namespace {
struct Film {
    Microsoft::WRL::ComPtr<ID3D11Device> device; RealCore core; pm::PlayerLock player; int deep = 0; std::string words;   // deep: how often the player's own lock is held now
    Film()
    {
        const auto a = WarpAdapter(); if (a) D3D11CreateDevice(a.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr);
        player.Set([](void* d) { ++*static_cast<int*>(d); }, [](void* d) { --*static_cast<int*>(d); }, &deep);
    }
    PushCore* open() { return core.open(device.Get(), pm::DataPath(L"graphturn"), words, PUSHCORE_FLAG_NO_WARMUP, &player); }
    void fault(bool on) { PushCoreTestOptions o = pmSized<PushCoreTestOptions>(); o.flags = on ? PUSHCORE_TEST_FAULT : 0; core.api.testOptions(&o); }
    std::string turn() { char b[512]{}; core.api.debugPhase(nullptr, b, sizeof b); return b; }   // who has it
};
}

LOGIC_MODULE(graph_turn)
{
    {   // who has the turn: a step every 100 s for a while and then it is through; one that is in its step for longer and longer. No clock: a look is a call
        struct Turn { double stepMs; int until; int looks = 0; bool try_lock_for(std::chrono::milliseconds) { return ++looks > until; } };
        constexpr double kStepMs = 100000; constexpr int kLooks = 50;
        Turn moves{ kStepMs, kLooks }, stands{ kStepMs, kLooks }; const auto now = [](Turn& t) { return [&t] { return std::fmod(t.looks * t.stepMs / 4, t.stepMs); }; };
        const auto age = [](Turn& t) { return [&t] { return t.looks * t.stepMs / 4; }; };
        const bool came = pushmpc::core::TakeTurn(moves, now(moves)), waited = pushmpc::core::TakeTurn(stands, age(stands));
        CHECK_MSG(came && moves.looks == kLooks + 1, "who waits for one that moves on gets the turn: %d, after %d looks", came, moves.looks);
        CHECK_MSG(!waited && stands.looks == 5, "nobody waits for one that stands: %d, after %d looks", waited, stands.looks);
    }
    if (!logic_test::Option("part").empty()) return logic_test::Skip(lt_counts_, "the core is not in this build");
    Film f; if (!f.device || !f.core.why.empty()) { CHECK_MSG(false, "no core or no software device: %s", f.core.why.c_str()); return; }
    PushCore* const plays = f.open(); if (!plays) { CHECK_MSG(false, "the film does not play on the software device: %s", f.words.c_str()); return; }
    // the fault's own words say that it came to it; the next one asks for the turn only where it is free, for else it would wait
    f.fault(true); PushCore* const broke = f.open(); f.fault(false); const std::string words = f.words, turn = f.turn(); const int deep = f.deep;
    PushCore* const next = turn == "free" ? f.open() : nullptr;
    CHECK_MSG(!broke && words.starts_with("pushcore_open raised an exception (0xc0000005) in: open: build") && turn == "free" && deep == 0 && next, "a fault in an open: '%s'; the turn: %s, the player's lock held %d times, the next film %s", words.c_str(), turn.c_str(), deep, next ? "opens" : f.words.c_str());
    if (!next) return;
    f.fault(true); f.core.api.close(next); f.fault(false); const std::string after = f.turn(); const int left = f.deep;
    PushCore* const more = after == "free" ? f.open() : nullptr;
    CHECK_MSG(after == "free" && left == 0 && more, "a fault in a close: the turn: %s, the player's lock held %d times, the next film %s", after.c_str(), left, more ? "opens" : f.words.c_str());
    if (more) f.core.api.close(more), f.core.api.close(plays);
}
