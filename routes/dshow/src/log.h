// The DirectShow route's small services every file of it uses: clock, text, file tests, the log, and Guarded (nothing throws into the player).
#pragma once
#include <windows.h>
#include <cstdint>
#include <exception>
#include <format>
#include <string>

// ------------------------------------------------------------------------------------------------ small helpers
inline int64_t Qpc() { LARGE_INTEGER v; QueryPerformanceCounter(&v); return v.QuadPart; }
inline double QpcFreq() { static const double f = [] { LARGE_INTEGER q; QueryPerformanceFrequency(&q); return double(q.QuadPart); }(); return f; }
inline double QpcMs(int64_t v) { return double(v) * 1000.0 / QpcFreq(); }
std::string Narrow(const std::wstring& w);
std::wstring Widen(const std::string& s);
bool FileExists(const std::wstring& p);
bool DirExists(const std::wstring& p);
std::wstring TrimSlashes(std::wstring s);
std::wstring ParentDir(const std::wstring& p);
std::wstring LogDir();
std::wstring Stamp();
void Log(const std::string& s);
void LogW(const std::wstring& s);

// Nothing may throw across the COM / Win32 boundary into MPC-HC (RC1 F4: a std::regex_error from Copy diagnostics
// ended MPC-HC): every property-page handler and exported function runs inside this.
template <class R, class F> R Guarded(const char* where, R fail, F&& f) noexcept
{
    try { return f(); }
    catch (const std::exception& e) { try { Log(std::format("{}: exception caught ({}), MPC-HC keeps running", where, e.what())); } catch (...) {} }
    catch (...) { try { Log(std::format("{}: unknown exception caught, MPC-HC keeps running", where)); } catch (...) {} }
    return fail;
}
