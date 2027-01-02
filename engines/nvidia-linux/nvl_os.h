// The few OS calls of the CUDA / Video Effects engine, so the same engine serves Linux (x86-64) and Windows on Arm
// (NVIDIA RTX Spark: the win_arm64 nvidia-vfx wheel, CUDA 13), where pushcore has no build.
//   Linux:   dlopen / dlsym, libcuda.so.1, the runtime's nvvfx/libs/*.so
//   Windows: LoadLibraryExW (the runtime folder added with AddDllDirectory), nvcuda.dll from System32, *.dll
#pragma once
#include <fstream>
#include <string>
#ifdef _WIN32
#include <windows.h>
#include "../../base/utf8.h"
#else
#include <dlfcn.h>
#include <sys/stat.h>
#include "../../platform/gpu/nvidia/cuda_there.h"   // the driver's two names
#endif

namespace pmvs::nvl::os {

#ifdef _WIN32
using pm::stored::Wide;
inline std::string LastError() { return "Windows error " + std::to_string(GetLastError()); }
// a library by absolute path (its folder is searched for its own dependencies), or a system one by name (System32)
inline void* Open(const std::string& path, std::string& why)
{
    const bool absolute = path.find(':') != std::string::npos || path.rfind("\\\\", 0) == 0;
    HMODULE h = absolute ? LoadLibraryExW(Wide(path).c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS)
                         : LoadLibraryExW(Wide(path).c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!h) why = path + ": " + LastError();
    return h;
}
inline void* Sym(void* lib, const char* name) { return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(lib), name)); }
inline bool FileExists(const std::string& p) { const DWORD a = GetFileAttributesW(Wide(p).c_str()); return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY); }
// the runtime's library folder joins the DLL search path (the effect DLLs load each other by name)
inline void AddLibraryDir(const std::string& dir) { AddDllDirectory(Wide(dir).c_str()); SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS); }
inline constexpr const char* kDriver = "nvcuda.dll";
inline std::string DriverSays() { return {}; }   // no one file says it there
inline bool DriverByName(std::string&) { return true; }
inline constexpr char kSep = '\\';
#else
inline void* Open(const std::string& path, std::string& why)
{
    void* h = dlopen(path.c_str(), RTLD_NOW | RTLD_GLOBAL);
    if (!h) { const char* e = dlerror(); why = path + ": " + (e ? e : "dlopen failed"); }
    return h;
}
inline void* Sym(void* lib, const char* name) { return dlsym(lib, name); }
inline bool FileExists(const std::string& p) { struct stat st; return stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode); }
inline void AddLibraryDir(const std::string&) {}
inline constexpr const char* kDriver = pm::kCudaLibrary;
// what the driver's kernel module says of itself, its first line (nvl_auto.h DriverIn)
inline std::string DriverSays() { std::ifstream f(pm::kNvidiaDriver); std::string line; std::getline(f, line); return line; }
// the networks of RTX VSR and RTX Video HDR open the driver themselves, as libcuda.so. Distributions have that name beside kDriver, a container may not: then neither loads
inline bool DriverByName(std::string& why) { std::string no; const bool is = Open("libcuda.so", no) != nullptr; if (!is) why = "the driver is not there under the name libcuda.so"; return is; }
inline constexpr char kSep = '/';
#endif

// the runtime's file names (the wheels name the same libraries differently per OS); an effect's own library is named after it
struct Names { const char* image; const char* core; const char* effect; const char* ending; };
#ifdef _WIN32
inline constexpr Names kNames = { "NVCVImage.dll", "NVVideoEffects.dll", "nvVFX", ".dll" };
#else
inline constexpr Names kNames = { "libNVCVImage.so", "libVideoFX.so", "libnvVFX", ".so" };
#endif
inline std::string EffectFile(const char* effect) { return std::string(kNames.effect) + effect + kNames.ending; }

} // namespace pmvs::nvl::os
