// One run of the updater: the player that started it, its output, its status in the registry, its paths.
#include "updater.h"

namespace pm::updater {
void StopWith(HANDLE h) {
    g_cancelEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!h) { g_parentGone = true; if (g_cancelEvent) SetEvent(g_cancelEvent); return; }
    HANDLE t = CreateThread(nullptr, 0, [](void* p) -> DWORD {
        WaitForSingleObject(static_cast<HANDLE>(p), INFINITE);
        CloseHandle(static_cast<HANDLE>(p));
        g_parentGone = true;
        if (g_cancelEvent) SetEvent(g_cancelEvent);
        return 0;
    }, h, 0, nullptr);
    if (t) CloseHandle(t); else CloseHandle(h);
}
void WatchParent(DWORD pid) { StopWith(OpenProcess(SYNCHRONIZE, FALSE, pid)); }
bool ParentGone() { return g_parentGone.load(); }

namespace {
HANDLE g_out = nullptr;
bool g_outIsConsole = false;
}
void InitOutput() {
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    if (h && h != INVALID_HANDLE_VALUE && GetFileType(h) != FILE_TYPE_UNKNOWN) { g_out = h; }
    else if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        g_out = CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (g_out == INVALID_HANDLE_VALUE) g_out = nullptr;
    }
    DWORD mode = 0;
    g_outIsConsole = g_out && GetConsoleMode(g_out, &mode);
}
void Out(const std::wstring& s) {
    if (!g_out) return;
    std::wstring line = s + L"\r\n";
    if (g_outIsConsole) { DWORD n = 0; WriteConsoleW(g_out, line.c_str(), DWORD(line.size()), &n, nullptr); return; }
    std::string u = Narrow(line); DWORD n = 0; WriteFile(g_out, u.data(), DWORD(u.size()), &n, nullptr);
}
void Prog(int pct, const std::wstring& text) { if (g.machine) Out(Format(L"@@progress|%d|", pct) + text); }
void Say(const std::wstring& s) { Log::Write(s); if (!g.machine && !g.quiet) Out(s); else if (g.machine) Out(L"@@info|" + s); }

// ------------------------------------------------------------------ status in the registry
void SetStatus(const wchar_t* status, std::wstring message, const std::wstring* available) {
    // whatever happened now, a part that is in without a passed self-test is named until it has passed (null: a word more to what was said before)
    if (status) message += Widen(cl::SayUntested(cl::NewestOf(cl::Load(InstallDir())), [](const std::string& id) { const int i = update::IndexOf(kUnits, id); return i < 0 ? std::string() : InstalledUnit(kUnits[i]).version; }));
    if (!g_late.empty()) {
        message += (message.empty() ? L"" : L" ") + g_late;
        if (status) status = update::LateStatus(status, true);
        if (g.machine) Out(L"@@late|" + g_late);
    }
    if (status) RegSetStr(HKEY_CURRENT_USER, g.regKey, L"Status", status);
    RegSetStr(HKEY_CURRENT_USER, g.regKey, L"Message", message);
    if (available) RegSetStr(HKEY_CURRENT_USER, g.regKey, L"AvailableVersion", *available);
    Log::Writef(L"status %s: %s", status ? status : L"(unchanged)", message.c_str());
    if (g.machine) Out(Format(L"@@status|%s|", status ? status : L"") + message);
}
std::wstring Setting(const wchar_t* name) { return RegGetStr(HKEY_CURRENT_USER, g.regKey, name); }

// ------------------------------------------------------------------ paths
std::wstring InstallDir() {
    return g.installDir.empty() ? pm::InstallRoot() : g.installDir;
}
std::wstring Dir(const wchar_t* sub) { return JoinPath(InstallDir(), sub); }
}  // namespace pm::updater
