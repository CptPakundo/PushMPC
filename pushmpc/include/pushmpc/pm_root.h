// pm_root.h: the one root seam (design v4 s2.8 Group 2). pm::Root(kind) is where PushMPC keeps its state; every
// registry path is pm::RegKey(names::kRegSub...) or pm::Root(). Today only the registry root is here (round N2); the
// ini, data and log roots and PUSHMP_HOME join in N3/N4. Values come from the names table (pm_names.h), so the rename
// is one table edit. Tests may point the root at a scratch key (Root() = L"Software\\...-test") and set it back.
#pragma once
#include <string>
#include <vector>
#include "pm_names.h"
#include "pm_names_c.h"   // pm_data_roots

namespace pm {

enum class RootKind : int { Registry };

// the HKCU-relative registry root (default names::kRegRoot)
inline std::wstring& Root(RootKind kind = RootKind::Registry)
{
    (void)kind;
    static std::wstring reg = names::kRegRoot;
    return reg;
}

// <root>\<sub> (sub without a leading backslash; may hold further levels)
inline std::wstring RegKey(const std::wstring& sub) { return Root() + L"\\" + sub; }

// the root is the shipped default (not redirected by a test)
inline bool RootIsDefault() { return Root() == names::kRegRoot; }

// the Windows data root under a given %LOCALAPPDATA% (names::kDataRootWin = "%LOCALAPPDATA%\<folder>": <la>\<folder>)
inline std::wstring DataRootWin(const std::wstring& localAppData)
{
    const std::wstring v = names::kDataRootWin;
    const size_t p = v.find(L'\\');
    return localAppData + L"\\" + (p == std::wstring::npos ? v : v.substr(p + 1));
}

// the same, narrow (names::kDataRootWinA), for code that builds its paths in char
inline std::string DataRootWinA(const std::string& localAppData)
{
    const std::string v = names::kDataRootWinA;
    const size_t p = v.find('\\');
    return localAppData + "\\" + (p == std::string::npos ? v : v.substr(p + 1));
}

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
