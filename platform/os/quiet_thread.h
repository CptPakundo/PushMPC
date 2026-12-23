// platform/os/quiet_thread.h: this thread gives way to every other one (work that may take its time: the grain meter's). A system that refuses leaves it as it is.
#pragma once
#ifdef _WIN32
#include <windows.h>
#elif defined(__APPLE__)
#include <pthread/qos.h>
#elif defined(__linux__)
#include <sys/resource.h>
#endif

namespace pm {
inline void QuietThread()
{
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
#elif defined(__APPLE__)
    pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
#elif defined(__linux__)
    constexpr int kNice = 10;   // of 19: half the way down
    setpriority(PRIO_PROCESS, 0, kNice);   // on Linux 0 is the calling thread
#endif
}
}  // namespace pm
