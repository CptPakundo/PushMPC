// stand-ins where a test builds the Mac's hosts elsewhere (tests/unit/apple_stand_test.cpp; its CMake target gives them the system headers' names). dlopen: every library is this program, whose
// module answers pmeng_get_api; what else a test has a name for: standSymbol. Apple's pixel buffers: counted, with a size and nothing in them
#pragma once
#include <atomic>
#include <cstdint>
#include <cstring>
#include "../../routes/mpv/include/pmeng.h"
struct Dl_info { const char* dli_fname; };
enum { RTLD_LAZY = 1, RTLD_NOW = 2, RTLD_LOCAL = 0, RTLD_NOLOAD = 4, RTLD_NODELETE = 8 };
inline int dladdr(const void*, Dl_info* i) { i->dli_fname = "stand/this"; return 1; }
inline void* dlopen(const char*, int) { static int here; return &here; }
inline void* (*standSymbol)(const char*) = nullptr;
inline void* const RTLD_DEFAULT = nullptr;
inline void* dlsym(void*, const char* name) { if (void* const its = standSymbol ? standSymbol(name) : nullptr) return its; return std::strcmp(name, "pmeng_get_api") ? nullptr : reinterpret_cast<void*>(&pmeng_get_api); }
inline int dlclose(void*) { return 0; }   // on Linux the test's sources hold the screen's reader too (platform/display/vrr_active.h)
inline const char* dlerror() { return "stand"; }
using OSType = uint32_t;
struct StandBuffer { std::atomic<int> refs{ 1 }; int w = 0, h = 0; OSType format = 0; };
using CVPixelBufferRef = StandBuffer*;
enum : OSType { kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange = 1, kCVPixelFormatType_420YpCbCr8BiPlanarFullRange, kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange, kCVPixelFormatType_420YpCbCr10BiPlanarFullRange };
enum { kCVPixelBufferLock_ReadOnly = 1, kCVReturnSuccess = 0 };
inline size_t CVPixelBufferGetWidth(CVPixelBufferRef b) { return size_t(b->w); }
inline size_t CVPixelBufferGetHeight(CVPixelBufferRef b) { return size_t(b->h); }
inline OSType CVPixelBufferGetPixelFormatType(CVPixelBufferRef b) { return b->format; }
inline size_t CVPixelBufferGetPlaneCount(CVPixelBufferRef) { return 0; }   // so nobody reads one
inline int CVPixelBufferLockBaseAddress(CVPixelBufferRef, int) { return -1; }
inline void CVPixelBufferUnlockBaseAddress(CVPixelBufferRef, int) {}
inline void* CVPixelBufferGetBaseAddressOfPlane(CVPixelBufferRef, size_t) { return nullptr; }
inline size_t CVPixelBufferGetBytesPerRowOfPlane(CVPixelBufferRef, size_t) { return 0; }
inline std::atomic<int>& CVPixelBuffersAll() { static std::atomic<int> n{ 0 }; return n; }
inline int CVPixelBuffersStanding() { return CVPixelBuffersAll(); }
inline CVPixelBufferRef CVPixelBufferCreateStand(int w = 0, int h = 0) { ++CVPixelBuffersAll(); auto* const b = new StandBuffer(); b->w = w; b->h = h; b->format = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange; return b; }
inline CVPixelBufferRef CVPixelBufferRetain(CVPixelBufferRef b) { if (b) ++b->refs; return b; }
inline void CVPixelBufferRelease(CVPixelBufferRef b) { if (b && --b->refs == 0) { --CVPixelBuffersAll(); delete b; } }
