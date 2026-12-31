// The file of the library (or the program) some code was loaded from, in UTF-8; "" = the system does not say. inside: any address of it
#pragma once
#include <string>
#ifdef _WIN32
#include <filesystem>
#include "win.h"
#else
#include <dlfcn.h>
#endif

namespace pm {
inline std::string LibraryFile(const void* inside)
{
#ifdef _WIN32
    HMODULE self = nullptr; std::wstring p(32768, L'\0');   // the longest path Windows has
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCWSTR>(inside), &self)) return {};
    p.resize(GetModuleFileNameW(self, p.data(), DWORD(p.size())));
    const auto text = std::filesystem::path(p).u8string(); return std::string(text.begin(), text.end());
#else
    Dl_info i{};
    return dladdr(inside, &i) && i.dli_fname ? i.dli_fname : "";
#endif
}
}  // namespace pm
