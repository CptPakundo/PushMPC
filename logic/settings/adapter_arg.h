// logic/settings/adapter_arg.h: the adapter's text form "vendor hex:device hex:adapter name" (Setup's PUSHMPC_TEST_GPU stand-in, the
// updater's --components --gpu) read into its three parts. The name may hold ':' (split at the first two only). Std only.
#pragma once
#include <cstdint>
#include <cwchar>
#include <string>
#include <string_view>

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
}  // namespace pm
