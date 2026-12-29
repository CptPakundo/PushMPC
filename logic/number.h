// logic/number.h - the one way a decimal number stands in a text of ours (settings, JSON, presets, options, records): with a point, whatever language the program we
// are loaded into has set. C's own functions follow that language: where it writes 0,85, strtod reads "0.85" as 0 and printf writes a comma.
// Pure code: no OS, no I/O. (Apple's library has no std::from_chars for a number with a point.)
#pragma once
#include <cstdio>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <type_traits>

namespace pm {

// what C writes here between the two digits of one half
inline std::string DecimalMark() { char b[16]; const int n = std::snprintf(b, sizeof(b), "%.1f", 0.5); return std::string(b + 1, size_t(n - 2)); }
// the number the text starts with, blanks before it skipped; used = the characters it took, 0 = the text starts with no number
template <class C> double ReadNumber(std::basic_string_view<C> s, size_t* used = nullptr) {
    size_t i = 0;
    std::string t;
    const auto digits = [&] { const size_t from = i; while (i < s.size() && s[i] >= '0' && s[i] <= '9') t += char(s[i++]); return i > from; };
    const auto sign = [&] { if (i < s.size() && (s[i] == '-' || s[i] == '+')) t += char(s[i++]); };
    while (i < s.size() && (s[i] == ' ' || (s[i] >= '\t' && s[i] <= '\r'))) i++;
    sign();
    bool is = digits();
    if (i < s.size() && s[i] == '.') { i++; t += DecimalMark(); is = digits() || is; }
    if (is && i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
        const size_t end = i, len = t.size();
        t += 'e'; i++; sign();
        if (!digits()) { i = end; t.resize(len); }   // "2em": the number is 2
    }
    if (used) *used = is ? i : 0;
    return is ? std::strtod(t.c_str(), nullptr) : 0;
}
// the number behind a key ("ms4k=" in "pass; ms4k=2.31"); -1 = the key is not there
template <class C> double NumberAfter(std::basic_string_view<C> s, std::type_identity_t<std::basic_string_view<C>> key) {
    const size_t at = s.find(key);
    return at == s.npos ? -1 : ReadNumber(s.substr(at + key.size()));
}
// a number as printf wrote it here, with a point
inline std::string Pointed(std::string t) {
    const std::string mark = DecimalMark();
    if (const size_t at = t.find(mark); at != t.npos) t.replace(at, mark.size(), ".");
    return t;
}
// printf for a line that a program or a later run reads: every number on its own, so a comma between two of them stays one
template <class... A> std::string Printed(const char* form, const A&... a) {
    std::string t;
    const auto words = [&] { for (; *form && (form[0] != '%' || form[1] == '%'); form++) { t += *form; if (*form == '%') form++; } };
    const auto one = [&](const auto& v) {
        words();
        const std::string f(form, std::min(std::strcspn(form, "diouxXeEfgGcsp") + 1, std::strlen(form))); form += f.size();
        std::string s(size_t(std::max(0, std::snprintf(nullptr, 0, f.c_str(), v))), ' ');
        std::snprintf(s.data(), s.size() + 1, f.c_str(), v);
        if constexpr (std::is_floating_point_v<std::decay_t<decltype(v)>>) s = Pointed(std::move(s));
        t += s;
    };
    (one(a), ...);
    words();
    return t;
}
template <class... A> int Print(char* to, size_t room, const char* form, const A&... a) {   // as snprintf: the whole length, and what fits
    const std::string t = Printed(form, a...);
    if (room) to[t.copy(to, room - 1)] = 0;
    return int(t.size());
}
template <class... A> void Print(std::FILE* to, const char* form, const A&... a) { const std::string t = Printed(form, a...); std::fwrite(t.data(), 1, t.size(), to); }

}  // namespace pm
