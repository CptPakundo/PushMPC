// platform/core/graph_open.h - how a player's host on a Direct3D 11 device opens a graph of the core, on any thread and for every kind of graph, with
// its video memory measured; and the same beside the running graph, to take over (change_over.h). mpv's module, VapourSynth's host, VLC's and
// Kodi's bridge; the MPC filter opens with a configuration of its own. Windows, as the core.
#pragma once
#ifdef _WIN32
#include <string>
#include <thread>
#include <wrl/client.h>
#include "change_over.h"
#include "player_lock.h"
#include "../gpu/adapter.h"   // VideoMemoryReader
#include "../os/caught.h"

namespace pm {

// an open and a close of a core that lets a driver's fault out, as those before PUSHCORE_TEST_FAULT do (a newer one gives back what it held and answers): in functions without C++ unwinding,
// so the player's lock that the core had is given back here
inline PushCore* SehOpenGraph(const PushCoreApi* a, const PushCoreConfig* c, const PushCoreStreamInfo* s, ID3D11Device* d, char* e, uint32_t n, PlayerLock* l)
{
    const int deep = l ? l->Deep() : 0;
    __try { return a->open(c, s, d, e, n); } __except (1) { if (l) l->BackTo(deep); if (n) strcpy_s(e, n, "pushcore_open raised an exception"); return nullptr; }
}
inline std::string SehCloseGraph(const PushCoreApi* a, PushCore* c, PlayerLock* l)   // "" or the fault and where it was raised (caught.h)
{
    const int deep = l->Deep(); char said[MAX_PATH + 64] = "";
    const auto close = [&] { try { a->close(c); } catch (...) {} }; fault::Net(&close, said, sizeof said);
    if (*said) l->BackTo(deep);
    return said;
}

struct GraphOpen {
    const PushCoreApi* api = nullptr; Microsoft::WRL::ComPtr<ID3D11Device> dev; PushCoreStreamInfo si{};
    std::wstring root, shaders, log;                        // the runtimes' folder (never the core's: without them no frame generation starts); "" = the core's own shaders, no log of its own
    std::function<void(const std::string&)> say = [](const std::string&) {};   // the host's log
    PlayerLock* player = nullptr;                           // the lock on dev's context, for as long as the graph lives
    PushCore* operator()(const PushCoreSettings& ps, uint32_t flags, std::string& err) const
    {
        auto cfg = pmSized<PushCoreConfig>();
        cfg.callerNow = PUSHCORE_NOW;
        cfg.pushfpsDir = root.c_str(); cfg.dataDir = L"";
        cfg.sr = cfg.fg = cfg.multiplier = cfg.vfgQuality = -1;
        cfg.shaderDir = shaders.empty() ? nullptr : shaders.c_str();
        cfg.logFile = log.empty() ? nullptr : log.c_str();
        cfg.settings = &ps; cfg.flags = flags;
        if (player) player->Into(cfg);
        char eb[1024] = {};
        PushCore* const core = GraphsMemory().Opened(*api, VideoMemoryReader(dev.Get()), [&] { return SehOpenGraph(api, &cfg, &si, dev.Get(), eb, sizeof(eb), player); }, say);
        if (!core) err = eb[0] ? eb : "failed";
        return core;
    }
};

// room for one more graph like the running one at another count; idle: a graph the host would close for it
inline GraphRoom RoomBeside(const GraphOpen& open, const PushCoreOutputInfo& running, uint32_t multiplier, PushCore* idle)
{
    return GraphsMemory().For(VideoMemoryReader(open.dev.Get()), GraphMemory::Size(running.width, running.height, multiplier), GraphMemory::SizeOf(*open.api, idle));
}

// the graph that is to take over, on a thread of its own, with the GPU-only warm-up: no use of the player's immediate context, so no lock of its
inline void OpenNext(ChangeOver& over, ChangeOver::Kind kind, ChangeOver::Same same, const GraphOpen& open, const PushCoreSettings& ps, CloseGraphFn close,
                     std::function<void(const BesideEnd&)> said)
{
    auto b = std::make_shared<Beside>();
    over.Expect(kind, b, same);
    OpenBeside(b, [](std::function<void()> f) { std::thread(std::move(f)).detach(); }, open.api, kind == ChangeOver::Kind::Change,
               [open, ps](Beside&, std::string& err) { return open(ps, PUSHCORE_FLAG_WARMUP_GPU_ONLY, err); }, std::move(close), std::move(said));
}

}  // namespace pm
#endif
