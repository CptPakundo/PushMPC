// core_exports.h: the functions of PushCoreApi that stand in a unit of their own (core_exports.cpp puts them into the table)
#pragma once
#include "pushmpc/pushcore_abi.h"
extern "C" {
int pushcore_capabilities(uint64_t adapterLuid, const wchar_t* rootDir, PushCoreCaps* out);      // gpu_caps.cpp
int pushcore_pushFlowBench(uint64_t adapterLuid, const wchar_t* rootDir, PushCoreFlowBench* io);   // pushflow_bench.cpp
int pushcore_selfTest(uint64_t adapterLuid, const wchar_t* rootDir, uint32_t which, uint32_t flags, char* report, uint32_t reportSize);   // PushCoreSelfTest.cpp
int pushcore_prewarm(const PushCoreConfig* config, const PushCoreSettings* settings, uint64_t adapterLuid);   // warm_state.cpp
int pushcore_prewarmRelease(void);
}
