// part.h: the part's side of method_abi.h. services.cpp keeps the host's table and gives the engine's log and path functions
// (veyra/Log.h, veyra/RuntimePaths.h) on it, so a backend's source builds into a part unchanged. A part is one file that fills a
// PmMethod per backend and one PM_PART line. guarded() keeps a C++ exception inside the part.
#pragma once
#include "pushmpc/method_abi.h"
#include <algorithm>
#include <exception>
#include <filesystem>
#include <string_view>

namespace pushmpc::part {

const PmHost& host();            // the services, every one there (an older host's missing ones are null)
void keepHost(const PmHost* h);  // once, from the export
void complain(const char* what); // an exception's text into the host's log
std::filesystem::path path(uint32_t which);   // PM_PATH_*, empty when the host has none

template <class F> int32_t guarded(F&& f) {
    try { return f(); } catch (const std::exception& e) { complain(e.what()); } catch (...) { complain("unknown error"); }
    return PM_FAILED;
}
inline int32_t done(bool ok) { return ok ? PM_DONE : PM_FAILED; }
// a text into a field of a table, cut to its size and closed with a 0
template <size_t N> void put(char (&to)[N], std::string_view text) { const size_t n = (std::min)(text.size(), N - 1); memcpy(to, text.data(), n); to[n] = 0; }
template <class T> T taken(const T* from) { T mine; pmTake(&mine, sizeof mine, from); return mine; }

}  // namespace pushmpc::part

// the one export: PM_PART("core-pushflow", "<upstream version>", PM_PART_SHADERS, &kMethod, ...)
#define PM_PART(id_, version_, needs_, ...)                                                                                        \
    extern "C" __declspec(dllexport) const PmPart* pm_part_methods(const PmHost* h) {                                              \
        static const PmMethod* const methods[] = {__VA_ARGS__};                                                                    \
        static const PmPart part = {sizeof(PmPart), PM_METHOD_NOW, PM_METHOD_OLDEST, id_, version_, needs_, uint32_t(sizeof methods / sizeof methods[0]), methods}; \
        pushmpc::part::keepHost(h);                                                                                                \
        return &part;                                                                                                              \
    }
