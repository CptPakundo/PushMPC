// An engine module (pmeng.h) found at run time, for the C++ callers on Linux and macOS: the engine module and its side
// engines, VLC for Mac, the IINA bridge. FFmpeg's filter is plain C and has its own (vf_pushmpc.c try_module).
#pragma once
#include <dlfcn.h>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>
#include "../../../platform/os/stay_loaded.h"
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

// What a host keeps for a call that has not come back (pmeng.h PMENG_STUCK, lent): let go when the module says that it is back, on the engine's thread, whatever has become of the host. A
// module that cannot say so: kept to the program's end. One for each instance, made behind its open and before any call; End closes it. The host's library, which the player may let go of,
// stays from the first such call on: what the module calls then is code in it, and what lets the pictures go too
class Lent {
public:
    Lent(const pmeng_api& api, void* h) : m_api(api), m_h(h), m_its(new std::shared_ptr<Of>(m_of)) { if (api.lent) api.lent(h, Back, m_its); }
    Lent(const Lent&) = delete; Lent& operator=(const Lent&) = delete;
    ~Lent() { End(); }
    // its: a picture the standing call reads or writes
    void Keep(std::shared_ptr<void> its) { const std::lock_guard<std::mutex> lk(m_of->lock); if (!m_of->back) m_of->kept.push_back(std::move(its)); Stuck(); }
    void End()
    {
        if (!m_h) return;
        if (!m_api.end) m_api.close(m_h); else if (m_api.end(m_h) == PMENG_STUCK) Stuck();
        m_h = nullptr;
        if (!m_stuck) delete m_its;   // else Back has it, or, with a module that cannot call, it keeps what that may still use
    }
private:
    void Stuck() { if (!std::exchange(m_stuck, true)) pm::StayLoaded(reinterpret_cast<const void*>(&Lent::Back)); }
    struct Of { std::mutex lock; bool back = false; std::vector<std::shared_ptr<void>> kept; };
    static void Back(void* its) { const std::unique_ptr<std::shared_ptr<Of>> of(static_cast<std::shared_ptr<Of>*>(its)); std::vector<std::shared_ptr<void>> gone; const std::lock_guard<std::mutex> lk((*of)->lock); (*of)->back = true; gone.swap((*of)->kept); }
    const pmeng_api m_api; void* m_h; bool m_stuck = false; const std::shared_ptr<Of> m_of = std::make_shared<Of>(); std::shared_ptr<Of>* const m_its;
};

} // namespace pme
