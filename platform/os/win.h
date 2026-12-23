// The one way a platform header reaches <windows.h>: lean (no OLE, RPC or GDI extras) and without the min / max macros, so a shared
// header never turns std::min / std::max into macros for the code that includes it after (ruling J9c4-1 b).
#pragma once
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
