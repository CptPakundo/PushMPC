// pm_root.h: the one root seam (design v4 s2.8 Group 2). pm::Root(kind) is where PushMPC keeps its state; every
// registry path is pm::RegKey(names::kRegSub...) or pm::Root(). Today only the registry root is here (round N2); the
// ini, data and log roots and PUSHMP_HOME join in N3/N4. Values come from the names table (pm_names.h), so the rename
// is one table edit. Tests may point the root at a scratch key (Root() = L"Software\\...-test") and set it back.
#pragma once
#include <string>
#include <vector>
#include "pm_names.h"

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

// the POSIX data roots in search order for HOME and XDG_DATA_HOME as the environment gives them (null or empty = unset):
// macOS's own folder first when mac (names::kDataRootMac), then $XDG_DATA_HOME/<leaf of names::kDataRootLinux> (absolute
// paths only, the XDG rule) and names::kDataRootLinux under HOME (Homebrew's pushmpc-setup uses these two on macOS too)
inline std::vector<std::string> DataRootsPosix(const char* home, const char* xdgDataHome, bool mac)
{
    const std::string lx = names::kDataRootLinuxA;   // "~/<...>/<leaf>"
    std::vector<std::string> r;
    if (mac && home && *home) r.push_back(home + std::string(names::kDataRootMacA).substr(1));
    if (xdgDataHome && *xdgDataHome == '/') r.push_back(xdgDataHome + lx.substr(lx.rfind('/')));
    if (home && *home) r.push_back(home + lx.substr(1));
    return r;
}

}  // namespace pm
