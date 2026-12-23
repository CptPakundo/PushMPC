// An engine module (pmeng.h) found at run time, for the C++ callers on Linux and macOS: the engine module and its side
// engines, VLC for Mac, the IINA bridge. FFmpeg's filter is plain C and has its own (vf_pushmpc.c try_module).
#pragma once
#include <dlfcn.h>
#include <string>
#include "pmeng.h"

namespace pme {

// the folder of the binary that holds `mine`, with its trailing / ("" = not known)
inline std::string FolderOf(const void* mine)
{
    Dl_info di;
    const std::string file = dladdr(mine, &di) && di.dli_fname ? di.dli_fname : "";
    return file.substr(0, file.rfind('/') + 1);
}

struct EngineModule {
    pmeng_api api{};       // as this side knows it: what the module lacks is null
    void* dl = nullptr;    // null = not usable, why says so
    std::string why;
    explicit operator bool() const { return dl != nullptr; }
};
// never unloaded: the module holds warm engine state
inline EngineModule LoadEngineModule(const std::string& path)
{
    EngineModule m;
    void* h = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!h) { const char* e = dlerror(); m.why = std::string("not loaded (") + (e ? e : "?") + ")"; return m; }
    const auto get = reinterpret_cast<pmeng_get_api_fn>(dlsym(h, "pmeng_get_api"));
    char why[256] = {};
    if (pmeng_take_api(&m.api, get ? get(PMENG_NOW) : nullptr, PMENG_NOW, PMENG_OLDEST, why, sizeof(why))) m.dl = h;
    else m.why = path + ": " + why;
    return m;
}

} // namespace pme
