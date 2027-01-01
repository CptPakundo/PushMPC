// Opens a web address or a folder with the program the user's system has for it. true = that program was started.
#pragma once
#include <string>
#include "../../base/utf8.h"
#ifdef _WIN32
#include "win.h"
#include <shellapi.h>
#else
#include <vector>
#include "child.h"
#endif

namespace pm {

inline bool OpenForUser(const std::string& what)
{
#ifdef _WIN32
    return INT_PTR(ShellExecuteW(nullptr, L"open", stored::Wide(what).c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > HINSTANCE_ERROR;
#else
#ifdef __APPLE__
    constexpr const char* kOpener = "/usr/bin/open";
#else
    constexpr const char* kOpener = "/usr/bin/xdg-open";
#endif
    static std::vector<Child> started;   // asked again later whether they ended: nobody waits for a browser
    std::erase_if(started, [](const Child& c) { return !c.Running(); });
    Child c;
    if (!c.Start(kOpener, { what })) return false;
    started.push_back(std::move(c));
    return true;
#endif
}

}  // namespace pm
