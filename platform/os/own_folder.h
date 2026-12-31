// A folder of ours at its end: it goes when nothing is in it. One that is a link, or a junction, is the person's: they keep the place elsewhere, so what is ours in it goes and the link stays
// (std::filesystem::remove takes a link away whatever lies behind it, and what is still there is never found again)
#pragma once
#include <filesystem>
#include <string>

namespace pm {
inline bool IsItself(const std::filesystem::path& dir) { std::error_code e; return std::filesystem::symlink_status(dir, e).type() == std::filesystem::file_type::directory; }   // no link to one
inline void RemoveEmpty(const std::filesystem::path& dir) { std::error_code e; if (IsItself(dir)) std::filesystem::remove(dir, e); }
#ifdef _WIN32
// the same for a program that lies in the folder and goes with it: neither can go while it runs. What cmd.exe is given to do some three seconds later, when it has ended
inline std::wstring RemoveBehind(const std::filesystem::path& program)
{
    const std::filesystem::path dir = program.parent_path();
    return L"/d /c ping -n 4 127.0.0.1 >nul & del /f /q \"" + program.wstring() + L"\"" + (IsItself(dir) ? L" & rmdir \"" + dir.wstring() + L"\"" : L"");
}
#endif
}  // namespace pm
