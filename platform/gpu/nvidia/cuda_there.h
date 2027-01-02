// platform/gpu/nvidia/cuda_there.h: NVIDIA's engine on Linux needs the CUDA library, which distributions pack apart from the driver. Where the driver runs and the library is missing, no engine of
// NVIDIA's can start, and the app says so beside what plays in its place. Test: routes/vapoursynth/tests/nvl_test.cpp
#pragma once
#include "../../../logic/status/lack.h"
#if defined(__linux__) && !defined(__ANDROID__) && defined(__x86_64__)   // where NVIDIA publishes the engine's runtime (nvl_engine.cpp)
#include <dlfcn.h>
#include <unistd.h>
#endif

namespace pm {

inline constexpr const char *kNvidiaDriver = "/proc/driver/nvidia/version", *kCudaLibrary = "libcuda.so.1";

// for the record of what plays (platform/os/live_show.h Lacks); why empty: nothing to say. wanted: no other engine is picked by hand
inline live::Lack CudaLack([[maybe_unused]] bool wanted = true, [[maybe_unused]] const char* driver = kNvidiaDriver, [[maybe_unused]] const char* library = kCudaLibrary)
{
    live::Lack l{ "NvidiaEngine" };
#if defined(__linux__) && !defined(__ANDROID__) && defined(__x86_64__)
    if (!wanted || access(driver, R_OK) != 0) return l;
    if (void* const lib = dlopen(library, RTLD_LAZY | RTLD_LOCAL)) dlclose(lib); else l.why = "noCuda";
#endif
    return l;
}

}  // namespace pm
