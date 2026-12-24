// logic/settings/adapter_arg.h: the hosts' argument text forms, read in one place. Std only.
//   ParseAdapterArg  "vendor hex:device hex:adapter name" (Setup's PUSHMPC_TEST_GPU stand-in, the updater's --components --gpu) into
//                    its three parts; the name may hold ':' (split at the first two only)
//   ListArg          a list "a,b,c" (the updater's --unlocks-off and --user, a catalogue field's "a|b"): its parts in order, empty ones kept
//   NumberArg        a whole decimal number (the updater's --parent-pid, --give-back); 0 = none, or other text in it
#pragma once
#include <algorithm>
#include <cstdint>
#include <cwchar>
#include <string>
#include <string_view>
#include <vector>

namespace pm {
struct AdapterArg { uint32_t vendor = 0, device = 0; std::wstring name; };
// false = malformed (a part missing, or vendor / device not hex)
inline bool ParseAdapterArg(std::wstring_view g, AdapterArg& out) {
    constexpr int kHex = 16;
    const size_t a = g.find(L':'), b = a == g.npos ? g.npos : g.find(L':', a + 1);
    if (b == g.npos || a == 0 || b == a + 1) return false;
    const std::wstring v(g.substr(0, a)), d(g.substr(a + 1, b - a - 1));
    wchar_t* e = nullptr;
    out.vendor = uint32_t(wcstoul(v.c_str(), &e, kHex)); if (*e) return false;
    out.device = uint32_t(wcstoul(d.c_str(), &e, kHex)); if (*e) return false;
    out.name = g.substr(b + 1);
    return true;
}
inline uint64_t NumberArg(const std::wstring& s) { wchar_t* e = nullptr; const uint64_t v = wcstoull(s.c_str(), &e, 10); return *e ? 0 : v; }
inline std::vector<std::string_view> ListArg(std::string_view s, char sep = ',') {
    std::vector<std::string_view> r;
    while (!s.empty()) { const size_t e = (std::min)(s.find(sep), s.size()); r.push_back(s.substr(0, e)); s.remove_prefix((std::min)(e + 1, s.size())); }
    return r;
}
}  // namespace pm
