// CaughtOnce.h: the one rule for an exception a caller deliberately survives. Call WarnCaughtOnce only inside a catch
// block: it logs one warning per (site, exception text) and process, then the caller keeps its stated safe value. Up to
// 64 distinct pairs are remembered (a bound on memory and log volume; after that nothing more is logged).
#pragma once
#include <exception>
#include <format>
#include <mutex>
#include <set>
#include <string>
#include <utility>

#include "veyra/Log.h"

namespace pushmpc {
inline void WarnCaughtOnce(const char* site, const char* keeps) noexcept {
    try {
        std::string what = "non-standard exception";
        try { throw; } catch (const std::exception& e) { what = e.what(); } catch (...) {}
        static std::mutex lock;
        static std::set<std::pair<std::string, std::string>> said;
        {
            std::lock_guard<std::mutex> lk(lock);
            if (said.size() >= 64 || !said.emplace(site, what).second) return;
        }
        veyra::log::warn("pushcore", std::format("{} threw ({}); {}", site, what, keeps));
    } catch (...) {}
}
}  // namespace pushmpc
