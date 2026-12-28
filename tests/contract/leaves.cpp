// Module "leaves": a program on Windows that ends before its libraries' own ends run (platform/os/exit_first.h), with a stand-in for a maker's library whose end stands for ever (tests/support/end_waits.cpp)
#ifdef _WIN32
#include "logic_test.h"
#include "platform/os/exit_first.h"
#include "base/program_end.h"
#include "base/clock.h"
#include <atomic>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>
#include <tuple>

namespace {
HANDLE g_out = nullptr;   // the next child's output
constexpr int kOwn = 7, kItsEndRan = 9, kLastStep = 10, kStands = -1;
// so a program ends: a letter a step. l: the maker's library is loaded, f: ours behind all there are, o: an older one than this page is loaded, n: ours is asked for and must not come, u: something is under way, w: short work is (base/program_end.h), d: it is done, c: the core has a last step. Ours lies in an
// install's filter part, where VLC, Kodi and mpv find it (CMakeLists.txt)
int Ended(const char* steps, bool says, DWORD most)
{
    wchar_t exe[MAX_PATH] = {}; GetModuleFileNameW(nullptr, exe, MAX_PATH); std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --tool leaves " + std::wstring(steps, steps + strlen(steps)); STARTUPINFOW si{ sizeof(si) }; PROCESS_INFORMATION pi{}; if (g_out) si.dwFlags = STARTF_USESTDHANDLES, si.hStdOutput = si.hStdError = g_out;
    SetEnvironmentVariableW(L"PM_END_SAYS", says ? L"1" : nullptr); const bool runs = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, g_out != nullptr, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi); SetEnvironmentVariableW(L"PM_END_SAYS", nullptr); if (!runs) return -2;
    DWORD code = 0; const bool over = WaitForSingleObject(pi.hProcess, most) == WAIT_OBJECT_0; if (!over) TerminateProcess(pi.hProcess, 1), WaitForSingleObject(pi.hProcess, INFINITE); GetExitCodeProcess(pi.hProcess, &code); CloseHandle(pi.hThread); CloseHandle(pi.hProcess); return over ? int(code) : kStands;
}
// the same, and what arrived of the 1,000 bytes it wrote into a file and into a pipe through a C runtime's own streams, which it never closed
constexpr int kBytes = 1000; const std::wstring kFile = std::filesystem::temp_directory_path().wstring() + L"leaves-" + std::to_wstring(GetCurrentProcessId()) + L".txt";
std::tuple<int, int, int> Wrote(const char* steps)
{
    SECURITY_ATTRIBUTES sa{ sizeof sa, nullptr, TRUE }; HANDLE in = nullptr, out = nullptr; if (!CreatePipe(&in, &out, &sa, 1 << 16)) return { -2, 0, 0 }; SetHandleInformation(in, HANDLE_FLAG_INHERIT, 0);
    SetEnvironmentVariableW(L"PM_LEAVES_FILE", kFile.c_str()); g_out = out; const int code = Ended(steps, false, 60000); g_out = nullptr; CloseHandle(out); int pipe = 0; char b[4096]; for (DWORD n = 0; ReadFile(in, b, sizeof b, &n, nullptr) && n;) pipe += int(n); CloseHandle(in);
    std::error_code e; const auto size = std::filesystem::file_size(kFile, e); const int file = e ? -1 : int(size); std::filesystem::remove(kFile, e); return { code, file, pipe };
}
// r, m: the bytes written through ucrtbase.dll, through msvcrt.dll; k: a thread takes the file's lock for good (msvcrt.dll gives nobody that lock)
void* g_stream = nullptr; const wchar_t* g_runtime = nullptr;
bool Writes(const wchar_t* runtime)
{
    const HMODULE m = LoadLibraryW(g_runtime = runtime); const auto puts = reinterpret_cast<int(__cdecl*)(const char*, void*)>(GetProcAddress(m, "fputs")); const std::string all(kBytes, 'x'); wchar_t at[MAX_PATH] = {}; GetEnvironmentVariableW(L"PM_LEAVES_FILE", at, MAX_PATH);
    g_stream = reinterpret_cast<void*(__cdecl*)(const wchar_t*, const wchar_t*)>(GetProcAddress(m, "_wfopen"))(at, L"wb"); void* const out = reinterpret_cast<void*(__cdecl*)(int, const char*)>(GetProcAddress(m, "_fdopen"))(1, "wb"); return g_stream && out && puts(all.c_str(), g_stream) >= 0 && puts(all.c_str(), out) >= 0;
}
void Holds() { static std::atomic<bool> has{ false }; std::thread([] { reinterpret_cast<void(__cdecl*)(void*)>(GetProcAddress(GetModuleHandleW(g_runtime), "_lock_file"))(g_stream); has = true; Sleep(INFINITE); }).detach(); while (!has) std::this_thread::yield(); }
}  // namespace

LOGIC_MODULE(leaves)
{
    for (const char* runtime : { "r", "m" }) {
        const std::string s = runtime; const auto [code, file, pipe] = Wrote((s + "lfu").c_str()); CHECK_MSG(code == kOwn && file == kBytes && pipe == kBytes, "leaves: written through %s and never closed: ended with %d, %d bytes in the file, %d through the pipe, of %d", runtime, code, file, pipe, kBytes);
    }
    const int asEver = std::get<0>(Wrote(std::string("rk").c_str())), held = std::get<0>(Wrote(std::string("rkfu").c_str())); printf("leaves: a stream held by a thread that is gone: an ordinary end %d, ours %d\n", asEver, held); CHECK_MSG(held != kStands && (held == asEver || held == kOwn), "leaves: a stream held by a thread that is gone: ended with %d, an ordinary end with %d", held, asEver);
    wchar_t exe[MAX_PATH] = {}; GetModuleFileNameW(nullptr, exe, MAX_PATH); const std::filesystem::path logs = std::filesystem::path(exe).parent_path() / "install" / "logs", line = logs / "player-exit.log"; std::error_code e; std::filesystem::create_directories(logs, e); std::filesystem::remove(line, e);
    { (void)Ended("lfu", false, 60000); std::ifstream f(line); const std::string text((std::istreambuf_iterator<char>(f)), {}); CHECK_MSG(text.find("exit code 7") != text.npos && text.find("logic_test") != text.npos, "leaves: the logs say that a player was ended early: '%s'", text.c_str()); }
    {   // one file for every player and every end: they add up, and a large one begins anew, also while another program reads and writes it
        const auto one = std::filesystem::file_size(line, e); (void)Ended("lfu", false, 60000); const auto two = std::filesystem::file_size(line, e); std::ofstream other(line, std::ios::app | std::ios::binary); other << std::string(1 << 20, 'x') << std::flush;
        (void)Ended("lfu", false, 60000); const auto anew = std::filesystem::file_size(line, e); CHECK_MSG(one > 0 && two > one && anew > 0 && anew < 2 * two, "leaves: the file about players' ends: %llu bytes, %llu after one more, %llu after one behind a megabyte", (unsigned long long)one, (unsigned long long)two, (unsigned long long)anew);
    }
    constexpr DWORD kLongMs = 60000, kStandsMs = 4000;   // the first: a bound for a busy machine; the second: an end that is not over by then stands for ever
    for (const auto& [what, steps, says, want] : { std::tuple{ "its end would stand, something is under way", "lfu", false, kOwn }, { "the same, and ours is not there", "lu", false, kStands }, { "short work is under way", "lfw", false, kOwn },
             { "nothing is under way: its end runs", "lf", true, kItsEndRan }, { "what was under way is done: its end runs", "lfud", true, kItsEndRan }, { "it came behind ours", "flu", true, kItsEndRan }, { "it came behind ours, which was asked for once more", "flfu", true, kOwn }, { "the core's last step comes first", "lcfu", false, kLastStep }, { "a filter of an older version has its own: it is let be", "onu", true, kItsEndRan } }) {
        const int got = Ended(steps, says, want == kStands ? kStandsMs : kLongMs); CHECK_MSG(got == want, "leaves: %s: %d, want %d (%d: with its own code, %d: that library's end ran, %d: behind the core's last step, %d: it stood)", what, got, want, kOwn, kItsEndRan, kLastStep, kStands);
    }
}
LOGIC_TOOL(leaves)
{
    wchar_t exe[MAX_PATH] = {}; GetModuleFileNameW(nullptr, exe, MAX_PATH); const std::wstring at = exe; SetEnvironmentVariableW(L"PUSHMPC_DATA_DIR", (at.substr(0, at.find_last_of(L'\\')) + L"\\install").c_str());
    for (const char* s = argc > 0 ? argv[0] : ""; *s; ++s) switch (*s) {
        case 'l': if (!LoadLibraryW(L"end_waits.dll")) return 3; break;
        case 'f': if (const std::string no = pm::LoadLast(); !no.empty()) { std::printf("%s\n", no.c_str()); return 4; } break;
        case 'o': if (!LoadLibraryW(L"older\\PushMpcExit.dll")) return 3; break;
        case 'n': if (pm::LoadLast().empty() || !GetModuleHandleW(pm::kExitDll)) return 6; break;
        case 'r': if (!Writes(L"ucrtbase.dll")) return 3; break;
        case 'm': if (!Writes(L"msvcrt.dll")) return 3; break;
        case 'k': Holds(); break;
        case 'c': pm::TheExits().last = [] { TerminateProcess(GetCurrentProcess(), kLastStep); }; break;
        case 'u': pm::UnderWay(1); break;
        case 'd': pm::UnderWay(-1); break;
        case 'w': (void)new pm::ProgramEnd::Work(); break;
        default: return 5; }
    return kOwn;
}
#endif
