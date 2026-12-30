// A program started hidden whose output can be read while it runs. What it wrote lies in a file that goes with its last handle: the
// program's own when the starter ended first, so a run goes on and leaves nothing. Words: UTF-8, one argument each.
#pragma once
#include <chrono>
#include <filesystem>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include "../../base/utf8.h"
#ifdef _WIN32
#include "updater_launch.h"   // StartHidden
#else
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <spawn.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace pm {

// the words as one command line, quoted as a program's start code takes them apart again; a plain word stands as it is
inline std::string CommandLine(const std::vector<std::string>& words)
{
    constexpr const char* kPlain = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-,=";
    std::string t;
    for (const std::string& w : words) {
        if (!t.empty()) t += ' ';
        if (!w.empty() && w.find_first_not_of(kPlain) == w.npos) { t += w; continue; }
        size_t slashes = 0;
        t += '"';
        for (const char c : w) {
            if (c == '"') t.append(slashes + 1, '\\');
            slashes = c == '\\' ? slashes + 1 : 0;
            t += c;
        }
        t.append(slashes, '\\') += '"';
    }
    return t;
}

class Child {
#ifdef _WIN32
    HANDLE process = nullptr, text = INVALID_HANDLE_VALUE;
    void Drop() { if (process) CloseHandle(process); if (text != INVALID_HANDLE_VALUE) CloseHandle(text); }
#else
    mutable pid_t process = 0;   // 0 = it has ended
    mutable int code = -1;
    int text = -1; bool group = true;
    void Drop() { if (text >= 0) ::close(text); }
#endif
public:
    Child() = default;
    Child(Child&& o) noexcept { Swap(o); }
    Child& operator=(Child&& o) noexcept { Swap(o); return *this; }
    ~Child() { Drop(); }
    void Swap(Child& o) { std::swap(process, o.process); std::swap(text, o.text);
#ifndef _WIN32
        std::swap(code, o.code); std::swap(group, o.group);
#endif
    }

    // false = not started. along: it goes with the program that starts it, wherever that one is ended with all it started (off Windows: the same process group)
    bool Start(const std::filesystem::path& exe, const std::vector<std::string>& words, bool along = false)
    {
        Child c;
        std::error_code ec;
        if (!std::filesystem::exists(exe, ec)) return false;
        std::vector<std::string> all{ stored::Text(exe) };
        all.insert(all.end(), words.begin(), words.end());
#ifdef _WIN32
        wchar_t dir[MAX_PATH + 1], file[MAX_PATH + 1];
        if (!GetTempPathW(MAX_PATH + 1, dir) || !GetTempFileNameW(dir, L"run", 0, file)) return false;
        constexpr DWORD kShare = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
        SECURITY_ATTRIBUTES given{ sizeof given, nullptr, TRUE };
        c.text = CreateFileW(file, GENERIC_READ | DELETE, kShare, nullptr, OPEN_EXISTING, FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        const HANDLE out = CreateFileW(file, GENERIC_WRITE, kShare, &given, OPEN_EXISTING, 0, nullptr);
        (void)along; const bool ok = c.text != INVALID_HANDLE_VALUE && out != INVALID_HANDLE_VALUE
            && StartHidden(exe.wstring(), stored::Wide(CommandLine(all)), CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS, false, out, &c.process);
        if (out != INVALID_HANDLE_VALUE) CloseHandle(out);
#else
        std::string file = (std::filesystem::temp_directory_path(ec) / "run-XXXXXX").string();
        const int out = ::mkstemp(file.data());
        if (out < 0) return false;
        c.text = ::open(file.c_str(), O_RDONLY | O_CLOEXEC);
        ::unlink(file.c_str());
        ::fcntl(out, F_SETFD, FD_CLOEXEC);
        std::vector<char*> argv;
        for (std::string& w : all) argv.push_back(w.data());
        argv.push_back(nullptr);
        posix_spawn_file_actions_t files; posix_spawn_file_actions_init(&files);
        posix_spawn_file_actions_addopen(&files, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_adddup2(&files, out, STDOUT_FILENO);
        posix_spawn_file_actions_adddup2(&files, out, STDERR_FILENO);
        posix_spawnattr_t own; posix_spawnattr_init(&own);
        posix_spawnattr_setflags(&own, along ? 0 : POSIX_SPAWN_SETPGROUP); c.group = !along;   // its own group: a terminal that stops the app leaves the run alone
        const bool ok = c.text >= 0 && ::posix_spawn(&c.process, argv[0], &files, &own, argv.data(), environ) == 0;
        posix_spawnattr_destroy(&own); posix_spawn_file_actions_destroy(&files);
        ::close(out);
#endif
        if (ok) Swap(c);
        return ok;
    }
    bool Running() const
    {
#ifdef _WIN32
        return process && WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
#else
        int how = 0;
        if (const pid_t ended = process ? ::waitpid(process, &how, WNOHANG) : 0) { process = 0; code = ended > 0 && WIFEXITED(how) ? WEXITSTATUS(how) : -1; }
        return process != 0;
#endif
    }
    // what it ended with; ask Running first. -1 = it runs, or ended without an answer
    int Code() const
    {
#ifdef _WIN32
        DWORD code = 0;
        return process && !Running() && GetExitCodeProcess(process, &code) ? int(code) : -1;
#else
        return code;
#endif
    }
    void Lower() const   // for work nobody waits for: below what else runs. On Windows every one is (Start); elsewhere no program can take it back, so one that times something is not lowered
    {
#ifndef _WIN32
        constexpr int kBelow = 5;   // of 19
        if (process) ::setpriority(PRIO_PROCESS, id_t(process), kBelow);
#endif
    }
    void End()   // at once; what it was doing is lost. Off Windows what it started itself goes too (a download): it has a group of its own (Start)
    {
#ifdef _WIN32
        if (process) { TerminateProcess(process, UINT(-1)); WaitForSingleObject(process, INFINITE); }
#else
        if (Running()) { ::kill(group ? -process : process, SIGKILL); ::waitpid(process, nullptr, 0); process = 0; }
#endif
    }
    // all it wrote so far; ask Running first: one that has ended has written all of it
    std::string Text() const
    {
        std::string t; char part[4096];
#ifdef _WIN32
        DWORD n = 0;
        SetFilePointer(text, 0, nullptr, FILE_BEGIN);
        while (ReadFile(text, part, sizeof part, &n, nullptr) && n) t.append(part, n);
#else
        for (ssize_t n; (n = ::pread(text, part, sizeof part, off_t(t.size()))) > 0;) t.append(part, size_t(n));
#endif
        return t;
    }
};

// What a program says, handed on line by line as it comes. true = it ended by itself; false = not within `most`, and it was ended
template <class Program, class Line> bool Follow(Program& c, const Line& line, std::chrono::milliseconds most, std::chrono::milliseconds look = std::chrono::milliseconds(100))
{
    size_t at = 0;
    for (const auto from = std::chrono::steady_clock::now();; std::this_thread::sleep_for(look)) {
        const bool runs = c.Running(), late = runs && std::chrono::steady_clock::now() - from > most; const std::string t = c.Text();
        for (size_t end; (end = t.find('\n', at)) != t.npos || (!runs && at < t.size()); at = end + 1) {
            if (end == t.npos) end = t.size();
            std::string l = t.substr(at, end - at); while (l.ends_with('\r')) l.pop_back();
            line(l);
        }
        if (!runs) return true;
        if (late) { c.End(); return false; }
    }
}

}  // namespace pm
