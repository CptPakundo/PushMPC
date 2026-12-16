/* base/env.h: the one reader of the process environment (plan row e26). Every product read of an environment variable
   goes through here; scripts/structure.json's owner job "environment read" refuses a raw read anywhere else in product
   code. The variables are listed in schema/names.json "env". In base (beside utf8.h) because every part reads the
   environment, the generated names header included. One header for C, C++ and Objective-C; each entry keeps the shape
   and the view of the call it replaces, so a site changes its name only:
     pm_env(name)                  getenv: the C runtime's copy, NULL when unset ("" when set empty)
     pm_env_s(len, buf, cap, name) getenv_s (MSVC)
     pm_wenv(name), pm_wenv_s(...) _wgetenv, _wgetenv_s (MSVC)
     pm_env_w / pm_env_a           GetEnvironmentVariableW / A: the process block, which also sees SetEnvironmentVariable
                                   calls made after start (the CRT copy does not), so the two views stay apart
     pm_env_expand_w               ExpandEnvironmentStringsW
     pm_env_int_a(name, def)       the process block's value as an int (atoi), def when unset (Windows)
     pm_env_str / pm_env_wstr      C++: the CRT copy as std::string / the process block as std::wstring (Windows; 1024+
                                   characters read as unset); "" when unset
   The Win32 entries are declared here, not through windows.h, so a caller's NOMINMAX / WIN32_LEAN_AND_MEAN order holds. */
#ifndef PUSHMPC_BASE_ENV_H
#define PUSHMPC_BASE_ENV_H
#ifndef RC_INVOKED
#include <stddef.h>
#include <stdlib.h>

#ifdef __cplusplus
extern "C" {
#endif
#if defined(_WIN32)
__declspec(dllimport) unsigned long __stdcall GetEnvironmentVariableW(const wchar_t* name, wchar_t* buf, unsigned long n);
__declspec(dllimport) unsigned long __stdcall GetEnvironmentVariableA(const char* name, char* buf, unsigned long n);
__declspec(dllimport) unsigned long __stdcall ExpandEnvironmentStringsW(const wchar_t* src, wchar_t* dst, unsigned long n);
static inline unsigned long pm_env_w(const wchar_t* name, wchar_t* buf, unsigned long n) { return GetEnvironmentVariableW(name, buf, n); }
static inline unsigned long pm_env_a(const char* name, char* buf, unsigned long n) { return GetEnvironmentVariableA(name, buf, n); }
static inline unsigned long pm_env_expand_w(const wchar_t* src, wchar_t* dst, unsigned long n) { return ExpandEnvironmentStringsW(src, dst, n); }
static inline int pm_env_int_a(const char* name, int def) { char b[32] = {0}; return pm_env_a(name, b, 32) ? atoi(b) : def; }
#endif
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)   /* getenv / _wgetenv: deprecated in MSVC's view; the sites read them as before */
#endif
static inline const char* pm_env(const char* name) { return getenv(name); }
#if defined(_WIN32)
static inline const wchar_t* pm_wenv(const wchar_t* name) { return _wgetenv(name); }
#endif
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
#if defined(_WIN32)
static inline int pm_env_s(size_t* len, char* buf, size_t cap, const char* name) { return getenv_s(len, buf, cap, name); }
static inline int pm_wenv_s(size_t* len, wchar_t* buf, size_t cap, const wchar_t* name) { return _wgetenv_s(len, buf, cap, name); }
#endif
#ifdef __cplusplus
}
#include <string>
inline std::string pm_env_str(const char* name) { const char* v = pm_env(name); return v ? std::string(v) : std::string(); }
#if defined(_WIN32)
inline std::wstring pm_env_wstr(const wchar_t* name) { wchar_t b[1024]; const unsigned long n = pm_env_w(name, b, 1024); return n && n < 1024 ? std::wstring(b, n) : std::wstring(); }
#endif
#endif
#endif /* RC_INVOKED */
#endif
