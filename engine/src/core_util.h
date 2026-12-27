// core_util.h: the helpers and process-wide latches every core unit shares (core.h includes it after the engine headers).
// One declaration each here, one definition each in PushCoreGpu.cpp; no unit keeps a copy of its own.
#pragma once
#include <atomic>
#include <mutex>

struct PushCore;

namespace pushmpc::core {
extern thread_local bool tSwapNextOpen;   // P290: pushcore_swap_next_open (the filter's swap thread, around its open)
veyra::pipeline::SrTarget srTargetOf(unsigned t);   // PushCoreSettings.srTarget -> the engine's SR target
void noFree(void*, uint8_t*);
extern uint8_t gDummy;
// F-T1 diagnostics: the instance that holds the graph lock (warm_state.h) now, read by pushcore_debugPhase; gGraphHolderLock
// guards the pointer (rule at the definition)
extern std::mutex gGraphHolderLock;
extern PushCore* gGraphHolder;
veyra::pipeline::ColorDescription describeColor(const PushCoreStreamInfo& s);
// P591: pin EnhancementSettings::vfgPerfOptimized = false on NVIDIA where the engine has the field (Veyra 2.2.4+); a no-op
// on older engines. Compile-proven only on g6eng (no field there).
template <class S> inline void PinVfgPerfOptimized(S& s, bool nvidia)
{
    if constexpr (requires { s.vfgPerfOptimized = false; }) { if (nvidia) s.vfgPerfOptimized = false; }
    else { (void)s; (void)nvidia; }
}
bool copySettings(const PushCoreSettings* in, PushCoreSettings& out);
uint32_t guardFlowWidth();
const char* fgName(uint32_t b);
extern std::atomic<int> gDlssgLatch;       // RTX 30: the DLSS-G backend this process is latched to
extern std::atomic<int> gHlxFsr4Process;   // HLX FSR 4 or AMD's, decided once per process
}  // namespace pushmpc::core
