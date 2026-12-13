#include "routes/dshow/src/log.h"
#include "routes/dshow/src/PushMpcLogs.h"                  // old logs go (filter logs and the per-process engine log)
#include "engine/include/pushmpc/pm_data_root.h"
#include <cstdio>
#include <mutex>
#include <share.h>

std::string Narrow(const std::wstring& w)
{
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}
std::wstring Widen(const std::string& s)
{
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), w.data(), n);
    return w;
}
bool FileExists(const std::wstring& p) { const DWORD a = GetFileAttributesW(p.c_str()); return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY); }
bool DirExists(const std::wstring& p) { const DWORD a = GetFileAttributesW(p.c_str()); return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY); }
std::wstring TrimSlashes(std::wstring s) { while (!s.empty() && (s.back() == L'\\' || s.back() == L'/')) s.pop_back(); return s; }
std::wstring ParentDir(const std::wstring& p) { const auto i = p.find_last_of(L"\\/"); return i == std::wstring::npos ? std::wstring() : p.substr(0, i); }

// ------------------------------------------------------------------------------------------------ log
// Old logs go: PushMpcLogs.h (the filter's own files, the last 20 sessions within 50 MB; the engine log too since F-T1)
static void PruneLogs(const std::wstring& dir) { pm::logs::PruneLogs(dir); }
std::wstring LogDir()
{
    static const std::wstring dir = [] {
        std::wstring d = pm::DataRoot();
        if (d.empty()) d = pm::DataRootWin(L"C:\\Temp");
        CreateDirectoryW(d.c_str(), nullptr);
        d += L"\\logs"; CreateDirectoryW(d.c_str(), nullptr);
        PruneLogs(d);
        return d;
    }();
    return dir;
}
std::wstring Stamp()
{
    SYSTEMTIME st; GetLocalTime(&st);
    return std::format(L"{:04}{:02}{:02}-{:02}{:02}{:02}-{}", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, GetCurrentProcessId());
}
static std::mutex g_logLock;
static FILE* g_log = nullptr;
void Log(const std::string& s)
{
    std::lock_guard<std::mutex> lk(g_logLock);
    if (!g_log) {
        const std::wstring path = LogDir() + L"\\routes\dshow-" + Stamp() + L".log";
        g_log = _wfsopen(path.c_str(), L"a", _SH_DENYWR);
    }
    if (!g_log) return;
    SYSTEMTIME st; GetLocalTime(&st);
    fprintf(g_log, "%02d:%02d:%02d.%03d [%lu] qpc %.3f %s\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, GetCurrentThreadId(), QpcMs(Qpc()), s.c_str());
    fflush(g_log);
}
void LogW(const std::wstring& s) { Log(Narrow(s)); }
