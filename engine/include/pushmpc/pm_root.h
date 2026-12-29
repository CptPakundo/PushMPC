// pm_root.h: the one root seam (design v4 s2.8 Group 2). pm::Root(kind) is where PushMPC keeps its state; every
// registry path is pm::RegKey(names::kRegSub...) or pm::Root(). Today only the registry root is here (round N2); the
// ini, data and log roots and PUSHMP_HOME join in N3/N4. Values come from the names table (pm_names.h), so the rename
// is one table edit. One override: env PUSHMPC_REG_ROOT (PM_REG_ROOT_ENV) points a whole run, child processes included,
// at another HKCU-relative root; tests use SetRoot (in-process + env) and put back the root they found.
#pragma once
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>
#include "pm_names.h"
#include "pm_names_c.h"   // pm_data_roots

namespace pm {

enum class RootKind : int { Registry };

// the HKCU-relative registry root: env PM_REG_ROOT_ENV when set (read once), else names::kRegRoot
inline std::wstring& Root(RootKind kind = RootKind::Registry)
{
    (void)kind;
    static std::wstring reg = [] {
#if defined(_WIN32)
        wchar_t b[512]; size_t n = 0;
        if (pm_wenv_s(&n, b, std::size(b), L"" PM_REG_ROOT_ENV) == 0 && n > 1) return std::wstring(b);
#endif
        return std::wstring(names::kRegRoot);
    }();
    return reg;
}

// points this process and its later children (through the env) at root v; returns the root it replaced, to put back
inline std::wstring SetRoot(const std::wstring& v)
{
    std::wstring old = Root();
    Root() = v;
#if defined(_WIN32)
    _wputenv_s(L"" PM_REG_ROOT_ENV, v == names::kRegRoot ? L"" : v.c_str());
#endif
    return old;
}

// <root>\<sub> (sub without a leading backslash; may hold further levels)
inline std::wstring RegKey(const std::wstring& sub) { return Root() + L"\\" + sub; }

// a named kernel object (mutex, pipe) of this root: base for the default root (the shipped names), else
// base-<FNV-1a of the root>, so parent and child of one run agree and two runs never share one
inline std::wstring ScopedName(const std::wstring& base)
{
    if (Root() == names::kRegRoot) return base;
    constexpr uint32_t kFnvBasis = 2166136261u, kFnvPrime = 16777619u;   // FNV-1a 32-bit
    constexpr int kHexDigits = 8;
    uint32_t h = kFnvBasis;
    for (wchar_t c : Root()) h = (h ^ uint32_t(c)) * kFnvPrime;
    std::wstring s = base + L"-";
    for (int i = kHexDigits - 1; i >= 0; --i) s += L"0123456789abcdef"[(h >> (4 * i)) & 0xF];
    return s;
}

// the Windows data root under a given %LOCALAPPDATA%: <la>\<PM_DATA_FOLDER> (the folder derived once, by the generator, from
// names::kDataRootWin; pm_data_roots uses the same macro), wide and narrow
inline std::wstring DataRootWin(const std::wstring& localAppData) { return localAppData + L"\\" PM_DATA_FOLDER_W; }
inline std::string DataRootWinA(const std::string& localAppData) { return localAppData + "\\" PM_DATA_FOLDER_A; }

// the data roots in search order for this process (pm_data_roots in pm_names_c.h: the one implementation of the order),
// each + the native separator + sub when sub is given (e.g. "pmml")
inline std::vector<std::string> DataRoots(const std::string& sub = {})
{
#if defined(_WIN32)
    const char sep = '\\';
#else
    const char sep = '/';
#endif
    char r[3][PM_ROOT_CAP];
    std::vector<std::string> v;
    for (int i = 0, n = pm_data_roots(r); i < n; ++i) v.push_back(sub.empty() ? std::string(r[i]) : r[i] + std::string(1, sep) + sub);
    return v;
}

}  // namespace pm
