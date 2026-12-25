// A library that stays in its program until the program ends, whoever unloads it: what it keeps for a file (a warm engine, what was measured) outlives
// the host object it was loaded for. VapourSynth, for one, frees its plugins with every core, and mpv makes a new core at every seek.
#pragma once
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace pm {

// inside: any address of the library itself
inline void StayLoaded(const void* inside)
{
#ifdef _WIN32
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, static_cast<LPCWSTR>(inside), &self);
#else
    Dl_info i{};
    if (dladdr(inside, &i) && i.dli_fname) (void)dlopen(i.dli_fname, RTLD_NOW | RTLD_NOLOAD | RTLD_NODELETE);
#endif
}

}  // namespace pm
