// platform/os/talk.h: a program of ours that is spoken with while it runs: its input and its output are pipes, and it ends with the one that started it, however that one ends. (One that is
// only heard out at its end: child.h.) No window; it runs below the player; it inherits these two pipes and nothing else the player holds. Windows; Linux and macOS with the first program of this kind there.
#pragma once
#ifdef _WIN32
#include <atomic>
#include <cmath>
#include <string>
#include <utility>
#include <vector>
#include "child.h"   // CommandLine

namespace pm {

class Talk {
public:
    enum class Heard { More, Nothing, Ended };
    Talk() = default;
    Talk(const Talk&) = delete;
    ~Talk() { End(); CloseHandle(wake_); }
    bool Start(const std::wstring& exe, const std::vector<std::string>& words, std::string& why)
    {
        End();
        const auto no = [&](const char* what) { why = std::string(what) + " (" + std::to_string(GetLastError()) + ")"; End(); return false; };
        SECURITY_ATTRIBUTES given{ sizeof given, nullptr, TRUE };
        static std::atomic<unsigned> count{ 0 };
        const std::wstring name = L"\\\\.\\pipe\\pm-talk-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(++count);   // one with a name alone can be read with a limit of time
        HANDLE its[2] = { nullptr, nullptr };   // its input, its output
        const struct Its { HANDLE* h; ~Its() { for (int i = 0; i < 2; ++i) if (h[i] && h[i] != INVALID_HANDLE_VALUE) CloseHandle(h[i]); } } closeIts{ its };
        from_ = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE, PIPE_TYPE_BYTE | PIPE_REJECT_REMOTE_CLIENTS, 1, kRoom, kRoom, 0, nullptr);
        if (from_ == INVALID_HANDLE_VALUE) from_ = nullptr;
        its[1] = from_ ? CreateFileW(name.c_str(), GENERIC_WRITE, 0, &given, OPEN_EXISTING, 0, nullptr) : nullptr;
        if (!its[1] || its[1] == INVALID_HANDLE_VALUE || !CreatePipe(&its[0], &to_, &given, kRoom) || !SetHandleInformation(to_, HANDLE_FLAG_INHERIT, 0)) return no("no pipes to the program");
        job_ = CreateJobObjectW(nullptr, nullptr); came_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{}; limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
        if (!job_ || !SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limit, sizeof limit)) return no("no job for the program");
        STARTUPINFOEXW si{}; si.StartupInfo.cb = sizeof si; si.StartupInfo.dwFlags = STARTF_USESTDHANDLES; si.StartupInfo.hStdInput = its[0]; si.StartupInfo.hStdOutput = its[1];
        SIZE_T bytes = 0; InitializeProcThreadAttributeList(nullptr, 2, 0, &bytes);
        std::vector<unsigned char> room(bytes); si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(room.data());
        if (!InitializeProcThreadAttributeList(si.lpAttributeList, 2, 0, &bytes) || !UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, its, sizeof its, nullptr, nullptr)
            || !UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &job_, sizeof job_, nullptr, nullptr)) return no("the program cannot be prepared");
        std::vector<std::string> all{ stored::Text(exe) }; all.insert(all.end(), words.begin(), words.end());
        std::wstring line = stored::Wide(CommandLine(all)); PROCESS_INFORMATION run{};
        const bool ok = CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT | BELOW_NORMAL_PRIORITY_CLASS, nullptr, nullptr, &si.StartupInfo, &run) != FALSE;
        const DWORD error = GetLastError();
        DeleteProcThreadAttributeList(si.lpAttributeList); SetLastError(error);
        if (!ok) return no("the program did not start");
        CloseHandle(run.hThread); process_ = run.hProcess;
        return true;
    }
    explicit operator bool() const { return process_ != nullptr; }
    bool Say(const std::string& bytes) { DWORD n = 0; return to_ && WriteFile(to_, bytes.data(), DWORD(bytes.size()), &n, nullptr) && n == bytes.size(); }   // for a few words: waits while the program has not taken the last 64 KB
    // what it said, added to `text`; waits for it ms at most, and no longer than until Wake (any thread)
    Heard Hear(std::string& text, double ms)
    {
        if (!process_) return Heard::Ended;
        if (!reading_) {
            ResetEvent(came_); ov_ = {}; ov_.hEvent = came_;
            if (!ReadFile(from_, part_, DWORD(sizeof part_), nullptr, &ov_) && GetLastError() != ERROR_IO_PENDING) return Heard::Ended;
            reading_ = true;
        }
        const HANDLE any[] = { came_, wake_ };
        if (WaitForMultipleObjects(2, any, FALSE, DWORD(std::ceil(ms))) != WAIT_OBJECT_0) return Heard::Nothing;
        DWORD n = 0; reading_ = false;
        if (!GetOverlappedResult(from_, &ov_, &n, FALSE) || !n) return Heard::Ended;
        text.append(part_, n);
        return Heard::More;
    }
    void Wake() { SetEvent(wake_); }
    // its input ends, which tells it to end; it goes within ms, by itself or not. The code it ended with, or -1
    int End(double ms = 0)
    {
        if (to_) CloseHandle(std::exchange(to_, nullptr));
        DWORD code = DWORD(-1);
        if (process_ && WaitForSingleObject(process_, DWORD(ms)) == WAIT_OBJECT_0) GetExitCodeProcess(process_, &code);
        if (reading_) { DWORD n = 0; CancelIoEx(from_, &ov_); GetOverlappedResult(from_, &ov_, &n, TRUE); reading_ = false; }   // it writes into this object
        for (HANDLE* h : { &job_, &process_, &from_, &came_ }) if (*h) CloseHandle(std::exchange(*h, nullptr));   // the job's end is that of a program that still runs
        return int(code);
    }

private:
    static constexpr DWORD kRoom = 1 << 16;
    HANDLE to_ = nullptr, from_ = nullptr, process_ = nullptr, job_ = nullptr, came_ = nullptr, wake_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    OVERLAPPED ov_{}; char part_[kRoom]; bool reading_ = false;
};

}  // namespace pm
#endif
