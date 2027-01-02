// pm_pc_test_start.h: the start of a bridge test with the stub core, <test> <pm_pushcore.dll> <stub core folder> <scratch folder>
// (pm_pc_abi_test, pm_pcsr_test): a registry root and data folder of its own, the stub core's log, the bridge.
#pragma once
#include <cstdio>
#include <string>
#include "../../../platform/store/own_root.h"   // this run's own root, never the real settings

inline std::wstring g_stub, g_log;   // the stub core's folder; its log, in the scratch folder

struct BridgeStart {
    const pm::test::OwnRoot own;   // before the bridge loads: its log, its settings and its presets stay there
    HMODULE bridge = nullptr;      // none = the reason is printed, the test ends red
    BridgeStart(const wchar_t* who, wchar_t** argv) : own(who)
    {
        g_stub = argv[2];
        g_log = std::wstring(argv[3]) + L"\\stub.log";
        CreateDirectoryW(argv[3], nullptr);   // made here: a missing folder must not read as empty-log row failures
        FILE* f = nullptr;
        if (_wfopen_s(&f, g_log.c_str(), L"wb") || !f) { std::printf("cannot write the stub log %ls\n", g_log.c_str()); return; }
        fclose(f);
        SetEnvironmentVariableW(L"PUSHCORE_STUB_LOG", g_log.c_str());
        SetEnvironmentVariableW(L"PUSHCORE_STUB_SR", L"1");
        bridge = LoadLibraryW(argv[1]);
        if (!bridge) std::printf("cannot load %ls\n", argv[1]);
    }
};
