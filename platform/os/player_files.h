// What a player's table row (pm_players.h) says of this PC (Windows): where the player is, its version, whether it runs and whether an
// external filter entry of ours is switched on in it. The one detection: Setup, the updater and the companion app read it here.
#pragma once
#ifdef _WIN32
#include "win.h"   // windows.h lean, without min / max
#include <tlhelp32.h>
#pragma comment(lib, "version.lib")
#include "../../base/env.h"
#include "../../base/utf8.h"
#include "../../engine/include/pushmpc/pm_names.h"
#include "../../engine/include/pushmpc/pm_players.h"
#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace pm { namespace players {

inline std::wstring RegText(HKEY root, const std::wstring& key, const wchar_t* name)
{
    DWORD size = 0; constexpr DWORD kText = RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND;
    if (RegGetValueW(root, key.c_str(), name, kText, nullptr, nullptr, &size) != ERROR_SUCCESS) return {};
    std::wstring s(size / sizeof(wchar_t) + 1, L'\0');
    if (RegGetValueW(root, key.c_str(), name, kText, nullptr, s.data(), &size) != ERROR_SUCCESS) return {};
    s.resize(wcslen(s.c_str()));
    return s;
}
inline bool IsFile(const std::wstring& p) { const DWORD a = GetFileAttributesW(p.c_str()); return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY); }
inline std::wstring Below(const std::wstring& dir, const std::wstring& name) { return dir.empty() || dir.back() == L'\\' || dir.back() == L'/' ? dir + name : dir + L"\\" + name; }
inline std::wstring FileVersionOf(const std::wstring& exe) {
    DWORD h = 0, n = GetFileVersionInfoSizeW(exe.c_str(), &h);
    if (!n) return {};
    std::vector<char> buf(n);
    if (!GetFileVersionInfoW(exe.c_str(), 0, n, buf.data())) return {};
    VS_FIXEDFILEINFO* fi = nullptr; UINT len = 0;
    if (!VerQueryValueW(buf.data(), L"\\", reinterpret_cast<void**>(&fi), &len) || !fi) return {};
    return std::to_wstring(HIWORD(fi->dwFileVersionMS)) + L'.' + std::to_wstring(LOWORD(fi->dwFileVersionMS)) + L'.' + std::to_wstring(HIWORD(fi->dwFileVersionLS));
}
// Every player from the players table (pm_players.h, schema/players.json): one detect rule for all rows, the same as
// pushmpc-install.ps1 Find-PlayerFiles (DETECT_KEYS in schema/gen.js). Candidates in order: reg (key|value: an exe
// or its folder), uninstall (DisplayName prefix: InstallLocation, else the UninstallString's folder; both registry
// views), path (%VAR% expanded; %Programs% = Program Files, Program Files (x86), LOCALAPPDATA\Programs; %PATH% = each
// PATH folder); file-major: a candidate counts when it is that file or a folder holding it (any existing path when the
// row lists no file); skip = folders never counted. appx rows (an installed package) are left to the install script.
constexpr size_t kHive = sizeof("HKCU\\") - 1, kPrograms = sizeof("%Programs%") - 1;   // what a detect rule begins with
inline HKEY RegRootOf(std::wstring& s) {   // "HKCU\key" -> HKEY_CURRENT_USER, s = "key"
    HKEY r = s.rfind(L"HKLM\\", 0) == 0 ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER;
    s = s.substr(kHive); return r;
}
inline std::vector<std::wstring> ExpandDetectPath(const char* spec) {
    auto env = [](const std::wstring& s) { wchar_t b[32768]; DWORD n = pm_env_expand_w(s.c_str(), b, 32768); return n && n <= 32768 ? std::wstring(b) : std::wstring(); };
    const std::wstring s = stored::Wide(spec);
    std::vector<std::wstring> all, out;
    if (s == L"%PATH%") { const std::wstring p = env(L"%PATH%"); for (size_t a = 0, b; a <= p.size(); a = b + 1) { b = p.find(L';', a); if (b == std::wstring::npos) b = p.size(); all.push_back(p.substr(a, b - a)); } }
    else if (s.rfind(L"%Programs%", 0) == 0) for (auto r : { L"%ProgramFiles%", L"%ProgramFiles(x86)%", L"%LOCALAPPDATA%\\Programs" }) all.push_back(env(r) + s.substr(kPrograms));
    else all.push_back(env(s));
    for (auto& e : all) {
        std::wstring t = e; while (!t.empty() && (t.back() == L'\\' || t.back() == L'/')) t.pop_back();
        if (!t.empty() && t.find(L'%') == std::wstring::npos) out.push_back(t);
    }
    return out;
}
// is this file or folder one of these places, or inside one
inline bool Within(const char* const* places, const std::wstring& at) {
    for (auto p = places; p && *p; ++p) for (const std::wstring& s : ExpandDetectPath(*p))
        if (!_wcsnicmp(at.c_str(), s.c_str(), s.size()) && (at.size() == s.size() || at[s.size()] == L'\\')) return true;
    return false;
}
inline bool Skipped(const Row& r, const std::wstring& at) { return Within(r.skip, at); }   // where the row never counts: another program's copy
// a copy that is no player of the user's (SVP's mpv). A skipped folder inside another player's own place is that player's engine (SMPlayer's mpv)
inline bool NoPlayers(const Row& r, const std::wstring& at) {
    return Skipped(r, at) && std::none_of(std::begin(kRows), std::end(kRows), [&](const Row& o) { return std::string_view(o.os) == "win" && std::string_view(o.player) != r.player && Within(o.path, at); });   // not its own: the search path is one of mpv's places, and SVP's folder can stand on it
}
inline std::vector<std::wstring> FindPlayerFiles(const Row& r) {
    std::vector<std::wstring> cands, hits;
    for (auto g = r.reg; g && *g; ++g) {
        std::wstring k = stored::Wide(*g); const size_t bar = k.find(L'|'); const HKEY root = RegRootOf(k);
        cands.push_back(RegText(root, k.substr(0, bar - kHive), k.substr(bar - kHive + 1).c_str()));
    }
    for (auto pre = r.uninstall; pre && *pre; ++pre) {
        const std::wstring w = stored::Wide(*pre);
        for (HKEY root : { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE }) for (REGSAM view : { REGSAM(KEY_WOW64_64KEY), REGSAM(KEY_WOW64_32KEY) }) {
            HKEY u;
            if (RegOpenKeyExW(root, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall", 0, KEY_READ | view, &u) != ERROR_SUCCESS) continue;
            wchar_t name[256];
            for (DWORD i = 0, n = 256; RegEnumKeyExW(u, i, name, &n, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS; i++, n = 256) {
                auto val = [&](const wchar_t* v) { wchar_t b[1024]{}; DWORD sz = sizeof(b) - sizeof(wchar_t);
                    return RegGetValueW(u, name, v, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND | (view == KEY_WOW64_32KEY ? RRF_SUBKEY_WOW6432KEY : RRF_SUBKEY_WOW6464KEY), nullptr, b, &sz) == ERROR_SUCCESS ? std::wstring(b) : std::wstring(); };
                const std::wstring dn = val(L"DisplayName");
                if (dn.size() < w.size() || _wcsnicmp(dn.c_str(), w.c_str(), w.size())) continue;
                std::wstring loc = val(L"InstallLocation");
                if (loc.empty()) { loc = val(L"UninstallString"); while (!loc.empty() && loc.front() == L'"') loc.erase(0, 1); while (!loc.empty() && loc.back() == L'"') loc.pop_back();
                                   const size_t s = loc.find_last_of(L"\\/"); loc = s == std::wstring::npos ? std::wstring() : loc.substr(0, s); }
                cands.push_back(loc);
            }
            RegCloseKey(u);
        }
    }
    for (auto p = r.path; p && *p; ++p) for (auto& e : ExpandDetectPath(*p)) cands.push_back(e);
    auto same = [](const std::wstring& a, const std::wstring& b) { return !_wcsicmp(a.c_str(), b.c_str()); };
    auto add = [&](const std::wstring& h) { for (auto& x : hits) if (same(x, h)) return; hits.push_back(h); };
    const char* const any[] = { "", nullptr };
    for (auto f = r.file ? r.file : any; *f; ++f) for (auto& c : cands) {
        if (c.empty() || Skipped(r, c)) continue;
        const std::wstring fw = stored::Wide(*f), leaf = c.substr(c.find_last_of(L"\\/") + 1);
        if (!fw.empty() && same(leaf, fw) && IsFile(c)) add(c);
        else if (!fw.empty() && IsFile(Below(c, fw))) add(Below(c, fw));
        else if (fw.empty() && GetFileAttributesW(c.c_str()) != INVALID_FILE_ATTRIBUTES) add(c);
    }
    return hits;
}
// the Windows row whose program has this file name
inline const Row* RowOfExe(const wchar_t* exe)
{
    for (const Row& r : kRows) if (std::string_view(r.os) == "win") for (auto f = r.file; f && *f; ++f) if (!_wcsicmp(stored::Wide(*f).c_str(), exe)) return &r;
    return nullptr;
}
// that program on this PC, full path; empty: not found
inline std::wstring FindPlayer(const wchar_t* exe)
{
    if (const Row* r = RowOfExe(exe)) for (const std::wstring& at : FindPlayerFiles(*r)) if (!_wcsicmp(at.c_str() + at.find_last_of(L"\\/") + 1, exe)) return at;
    return {};
}
// the names of the programs running in this session, small letters, no ".exe"
inline std::vector<std::string> RunningPrograms()
{
    std::vector<std::string> out; DWORD mine = 0, its = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &mine);
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return out;
    PROCESSENTRY32W pe{ sizeof(pe) };
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe))
        if (ProcessIdToSessionId(pe.th32ProcessID, &its) && its == mine) { std::wstring n = pe.szExeFile; CharLowerW(n.data()); out.push_back(stored::Bytes(n.ends_with(L".exe") ? n.substr(0, n.size() - 4) : n)); }
    CloseHandle(snap);
    return out;
}
// an entry of our filter in a player's list of external filters (one subkey each, HKCU\\key) whose value reads on
inline bool FilterEntryOn(const std::wstring& key, const std::wstring& value, DWORD on)
{
    HKEY list; bool found = false; wchar_t name[256];
    if (RegOpenKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, KEY_READ, &list) != ERROR_SUCCESS) return false;
    for (DWORD i = 0, n = 256; !found && RegEnumKeyExW(list, i, name, &n, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS; i++, n = 256) {
        DWORD v = 0, size = sizeof v;
        found = !_wcsicmp(RegText(list, name, L"CLSID").c_str(), names::kFilterClsid) && RegGetValueW(list, name, value.c_str(), RRF_RT_REG_DWORD, nullptr, &v, &size) == ERROR_SUCCESS && v == on;
    }
    RegCloseKey(list);
    return found;
}

} }  // namespace pm::players
#endif
