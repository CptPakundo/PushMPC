// The home of text conversion: a stored text (UTF-8) and its wide form, and the filesystem path it names, both ways. Conversions
// that still stand elsewhere are counted by check-structure.py ("UTF-8 conversion") and may only get fewer. Pure, no system header:
// the lowest part (base/), which every part may include (D25), the settings, pmml, the core and the tools alike.
#pragma once
#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>

namespace pm { namespace stored {

// a stored text (UTF-8, D17) and its wide form (UTF-16 on Windows, UTF-32 elsewhere), both ways: the one conversion. A byte that
// starts no UTF-8 character is held as U+DC00 + byte and given back as that byte, so a path row comes back as it went in (D5)
constexpr int kTailBits = 6;   // the bits a UTF-8 continuation byte carries
constexpr unsigned kLeast[] = { 0, 0, 0x80, 0x800, 0x10000 };   // the least character of each UTF-8 length; below it = overlong
inline std::wstring Wide(std::string_view s)
{
    std::wstring w;
    for (size_t i = 0, n; i < s.size(); i += n) {
        const auto at = [&](size_t k) { return k < s.size() ? unsigned(static_cast<unsigned char>(s[k])) : 0u; };
        const unsigned c = at(i), len = c < 0x80 ? 1 : c < 0xC0 ? 0 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : c < 0xF8 ? 4 : 0;
        unsigned u = len > 1 ? c & (0x7F >> len) : c;
        for (n = 1; n < len && (at(i + n) & 0xC0) == 0x80; ++n) u = (u << kTailBits) | (at(i + n) & 0x3F);
        if (len == 0 || n < len || u < kLeast[len] || u > 0x10FFFF || (u >> 11) == 0x1B) { w += wchar_t(0xDC00 + c); n = 1; }
        else if (u > 0xFFFF && sizeof(wchar_t) == 2) w += { wchar_t(0xD7C0 + (u >> 10)), wchar_t(0xDC00 | (u & 0x3FF)) };
        else w += wchar_t(u);
    }
    return w;
}
inline std::string Bytes(std::wstring_view w)
{
    std::string s;
    for (size_t i = 0; i < w.size(); ++i) {
        unsigned u = unsigned(w[i]);
        if (u - 0xD800 < 0x400 && i + 1 < w.size() && unsigned(w[i + 1]) - 0xDC00 < 0x400) u = 0x10000 + ((u - 0xD800) << 10) + (unsigned(w[++i]) - 0xDC00);
        else if (u - 0xDC80 < 0x80) { s += char(u - 0xDC00); continue; }   // a byte Wide held
        const int n = u < 0x80 ? 1 : u < 0x800 ? 2 : u < 0x10000 ? 3 : 4;
        s += char(n == 1 ? u : (0xF00 >> n) | (u >> (kTailBits * (n - 1))));
        for (int k = n - 2; k >= 0; --k) s += char(0x80 | ((u >> (kTailBits * k)) & 0x3F));
    }
    return s;
}
// a UTF-8 text as the path it names, and a path as UTF-8 text; a narrow open of the text reads it through the code page on Windows,
// so every file a text names is opened through Path or Open (D20). Off Windows a path is its bytes, held bytes included
inline std::filesystem::path Path(std::string_view s)
{
#ifdef _WIN32
    return std::filesystem::path(Wide(s));
#else
    return std::filesystem::path(std::string(s));
#endif
}
inline std::string Text(const std::filesystem::path& p)
{
#ifdef _WIN32
    return Bytes(p.native());
#else
    return p.native();
#endif
}
inline std::FILE* Open(std::string_view s, const char* mode)   // the file a text names, opened as fopen would
{
#ifdef _WIN32
    return _wfopen(Path(s).c_str(), Wide(mode).c_str());
#else
    return std::fopen(Path(s).c_str(), mode);
#endif
}

}}  // namespace pm::stored
