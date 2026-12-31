// printf-style text as a string: for code that must build where <format> is missing (Debian 12's compiler, older Mac libraries)
#pragma once
#include <cstdarg>
#include <cstdio>
#include <string>

namespace pm {

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 1, 2)))
#endif
inline std::string Fmt(const char* f, ...)
{
    va_list a, b;
    va_start(a, f); va_copy(b, a);
    const int n = std::vsnprintf(nullptr, 0, f, a);
    std::string s(n > 0 ? size_t(n) : 0, '\0');
    if (n > 0) std::vsnprintf(s.data(), s.size() + 1, f, b);
    va_end(b); va_end(a);
    return s;
}

}  // namespace pm
