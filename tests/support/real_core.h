// real_core.h: the core itself beside a test program (pushcore.dll as this build made it), opened as a host opens it, for a small film. Test programs of the engine's build alone
#pragma once
#include "platform/core/loader.h"
#include "platform/core/player_lock.h"
#include "pushmpc/abi_rules.h"
#include <d3d11.h>
#include <filesystem>
#include <string>

struct RealCore {
    PushCoreApi api{}; std::string why;   // why: "" = it is there
    PushCoreSettings s = pmSized<PushCoreSettings>(); PushCoreStreamInfo in = pmSized<PushCoreStreamInfo>();
    RealCore()
    {
        wchar_t self[MAX_PATH * 4]{}; GetModuleFileNameW(nullptr, self, DWORD(std::size(self)));
        const HMODULE dll = LoadLibraryExW((std::filesystem::path(self).parent_path() / L"pushcore.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        why = dll ? pm::TakeTable(pm::CoreEntry(dll), api) : "pushcore.dll does not load: " + std::to_string(GetLastError());
        s.source = PUSHCORE_SETTINGS_PUSHMPC; s.multiplier = 1; s.vfgQuality = 1; s.fgTier = 1; s.cutGuard = 1; s.debandStrength = PUSHCORE_DEBAND_MEDIUM;
        in.width = 640; in.height = 360; in.format = PUSHCORE_INPUT_NV12; in.fpsNum = 24; in.fpsDen = 1; in.range = in.matrix = in.primaries = in.transfer = 1;
    }
    PushCore* open(ID3D11Device* device, const std::filesystem::path& root, std::string& error, uint32_t flags = PUSHCORE_FLAG_NO_WARM_CACHE, pm::PlayerLock* player = nullptr)
    {
        PushCoreConfig c = pmSized<PushCoreConfig>(); c.callerNow = PUSHCORE_NOW; c.pushfpsDir = root.c_str(); c.dataDir = L""; c.settings = &s; c.sr = c.fg = c.multiplier = c.vfgQuality = -1; c.flags = flags;
        if (player) player->Into(c);
        char e[1024]{}; PushCore* const core = api.open(&c, &in, device, e, sizeof e); error = e; return core;
    }
};
