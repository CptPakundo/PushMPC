// platform/os/quiet_thread.h: this thread gives way to every other one (work that may take its time: the grain meter's, the image model's). A system that refuses leaves it as it is.
#pragma once
#include <thread>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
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
// Somebody waits for a quiet thread's end now: on a busy PC it would get its turn only every few seconds. Elsewhere a quiet thread still gets its share.
inline void HurryThread([[maybe_unused]] std::thread& t)
{
#if defined(_WIN32) && defined(__GLIBCXX__)   // GCC's library for Windows (VLC's module): its threads are winpthreads', which hand their Windows handle out
    SetThreadPriority(static_cast<HANDLE>(pthread_gethandle(t.native_handle())), THREAD_PRIORITY_NORMAL);
#elif defined(_WIN32)
    SetThreadPriority(t.native_handle(), THREAD_PRIORITY_NORMAL);
#endif
}
}  // namespace pm
