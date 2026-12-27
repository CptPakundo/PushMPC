// What this process measured on the files it played and other files of the DirectShow route ask about: which are interlaced, which are film in a
// TV signal. The class's own part is in filter.h, the bodies in source_measure.cpp.
#pragma once
#include <mutex>
#include <set>
#include <string>

extern std::mutex g_ilLock;
extern std::set<std::wstring> g_interlacedFiles;
extern std::set<std::wstring> g_telecineFiles;     // measured telecine (2:3 pulldown): passed through, never LAV-deinterlaced
