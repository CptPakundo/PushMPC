// The scrub of a text meant for a public bug report (the app's Help tab, the filter's About page). Moved from routes/dshow/src/PushMpcExtras.h.
#pragma once
#include "../../base/env.h"   // the one environment reader
#include "../../engine/include/pushmpc/pm_names.h"
#ifdef _WIN32
#include "win.h"
#else
#include <pwd.h>
#include <unistd.h>
#include "../../base/utf8.h"
#endif
#include <algorithm>
#include <cwchar>
#include <cwctype>
#include <string>

namespace pm {

// For public bug reports: video file names are dropped (the extension stays: "<video>.mkv"), profile paths, other
// absolute folders outside Windows' own, the user name and the computer name become placeholders.
// A linear scan (no std::regex: MSVC's backtracking matcher threw std::regex_error on a 200-line log, which crashed
// MPC-HC from the About page, RC1 F4). The steps, in order:
//   1. video files, on the raw text: an absolute path (X:\ or \\server, spaces allowed, up to \r \n " < > | * ?)
//      ending in a video extension, else a bare name (no spaces; a quoted name may have them) -> <video>.ext
//   2. %LOCALAPPDATA%, %APPDATA%, %USERPROFILE% for those folders (case-insensitive)
//   3. any other absolute drive path, except under Program Files, Windows and ProgramData -> X:\<path>
//   4. the user name -> <user>, the computer name -> <computer>
// On Linux and macOS (Names::posix) the same steps read that system's paths: an absolute path is a / behind a space, a quote or one of = ( [ , :
// with a name after it, the home folder becomes ~, and the system's own folders (kPosixKeep) stay.
namespace anon {
inline constexpr size_t kPrefix = 3;   // the length of "X:\" and of "://"
inline constexpr size_t kShortest = 3;   // a shorter name is left alone: it would hit half the text
inline bool WordCh(wchar_t c) { return iswalnum(c) || c == L'_'; }
// s has w (n characters) at p, whatever the case
inline bool SameCi(const std::wstring& s, size_t p, const wchar_t* w, size_t n)
{
    if (p + n > s.size()) return false;
    for (size_t k = 0; k < n; ++k) if (towlower(s[p + k]) != towlower(w[k])) return false;
    return true;
}
inline bool PathCh(wchar_t c) { return c != L'\r' && c != L'\n' && c != L'"' && c != L'<' && c != L'>' && c != L'|' && c != L'*' && c != L'?'; }
inline bool NameCh(wchar_t c) { return !iswspace(c) && c != L'"' && c != L'\'' && c != L'<' && c != L'>' && c != L'|' && c != L'*' && c != L'?' && c != L':'; }
inline const wchar_t* const kVideoExt[] = { L"mkv", L"mp4", L"m4v", L"avi", L"mov", L"ts", L"m2ts", L"mts", L"webm", L"wmv", L"mpg", L"mpeg", L"flv",
                                            L"vob", L"3gp", L"ogv", L"rmvb", L"hevc", L"h264", L"264", L"265" };
// the length of the video extension starting at s[p] (just after the dot), 0 = none (a whole word: ".mkv", not ".mkvx")
inline size_t VideoExt(const std::wstring& s, size_t p)
{
    size_t best = 0;
    for (const wchar_t* e : kVideoExt) {
        const size_t n = wcslen(e);
        if (n > best && SameCi(s, p, e, n) && (p + n == s.size() || !WordCh(s[p + n]))) best = n;
    }
    return best;
}
// an absolute path starts here: "X:\" (or X:/) not inside a word, or "\\server" after a separator
inline bool DriveStart(const std::wstring& s, size_t i)
{
    return i + 2 < s.size() && iswalpha(s[i]) && s[i + 1] == L':' && (s[i + 2] == L'\\' || s[i + 2] == L'/') && (i == 0 || !WordCh(s[i - 1]));
}
inline bool PosixStart(const std::wstring& s, size_t i)
{
    return i + 1 < s.size() && s[i] == L'/' && (WordCh(s[i + 1]) || s[i + 1] == L'.') && (i == 0 || iswspace(s[i - 1]) || std::wstring_view(L"=\"'([,:").find(s[i - 1]) != std::wstring_view::npos);
}
inline bool PathStart(const std::wstring& s, size_t i, bool posix)
{
    if (posix) return PosixStart(s, i);
    if (DriveStart(s, i)) return true;
    return i + 2 < s.size() && s[i] == L'\\' && s[i + 1] == L'\\' && s[i + 2] != L'\\' &&
           (i == 0 || iswspace(s[i - 1]) || s[i - 1] == L'=' || s[i - 1] == L'"' || s[i - 1] == L'\'' || s[i - 1] == L'(');
}
inline std::wstring Lower(std::wstring s) { for (auto& c : s) c = wchar_t(towlower(c)); return s; }
inline void ReplaceAllCi(std::wstring& s, const std::wstring& from, const std::wstring& to)
{
    if (from.size() < kShortest) return;
    const std::wstring ls = Lower(s), lf = Lower(from);
    std::wstring out; out.reserve(s.size());
    size_t p = 0;
    for (size_t q; (q = ls.find(lf, p)) != std::wstring::npos; p = q + from.size()) { out.append(s, p, q - p); out += to; }
    out.append(s, p, std::wstring::npos);
    s.swap(out);
}
inline std::wstring Videos(const std::wstring& s, bool posix)
{
    const size_t npos = std::wstring::npos;
    std::wstring out; out.reserve(s.size());
    size_t emitted = 0, lineStart = 0, pathStart = npos;   // pathStart: the latest path start in the current run of path characters
    for (size_t i = 0; i < s.size(); ++i) {
        const wchar_t c = s[i];
        if (c == L'\r' || c == L'\n') { pathStart = npos; lineStart = i + 1; continue; }
        if (!PathCh(c)) pathStart = npos;
        else if (PathStart(s, i, posix)) pathStart = i;
        if (c != L'.' || i == 0) continue;
        const size_t n = VideoExt(s, i + 1);
        if (!n) continue;
        // "1.264 ms" (a number) and "H.264" / "H.265" (the codecs) before a numeric extension are not file names
        if (iswdigit(s[i + 1])) {
            size_t b = i;
            while (b > lineStart && (iswdigit(s[b - 1]) || s[b - 1] == L'.' || s[b - 1] == L',')) --b;
            if (b < i && (b == lineStart || !NameCh(s[b - 1]) || s[b - 1] == L'-' || s[b - 1] == L'+')) continue;
            if (i >= 1 && (s[i - 1] == L'H' || s[i - 1] == L'h') && (i == 1 || !NameCh(s[i - 2]) || s[i - 2] == L'-')) continue;
        }
        size_t start = npos;
        // a path's file name is its last segment; "; " in it means the line went on after the path ("x.dll; VSR ...")
        if (pathStart != npos && pathStart >= emitted && pathStart < i) {
            size_t seg = i;
            while (seg > pathStart && s[seg - 1] != L'\\' && s[seg - 1] != L'/') --seg;
            if (s.substr(seg, i - seg).find(L"; ") == std::wstring::npos) start = pathStart;
        }
        if (start != npos) {}
        else {
            size_t b = i;
            while (b > emitted && b > lineStart && NameCh(s[b - 1])) --b;
            if (b >= emitted + 2 && b >= lineStart + 2 && s[b - 1] == L':' && iswalpha(s[b - 2])) b -= 2;   // "X:name.mkv"
            bool word = false;   // "1.264 ms" is a number, not a file
            for (size_t k = b; k < i && !word; ++k) word = !(iswdigit(s[k]) || s[k] == L'.' || s[k] == L',' || s[k] == L'-' || s[k] == L'+');
            if (b < i && word) {
                start = b;
                // a quoted name may hold spaces: "Some Title (2020).mkv"
                const size_t close = i + 1 + n;
                if (close < s.size() && (s[close] == L'"' || s[close] == L'\'')) {
                    for (size_t k = b; k > lineStart && k > emitted; --k)
                        if (s[k - 1] == s[close]) { start = k; break; }
                }
            }
        }
        if (start == npos) continue;
        out.append(s, emitted, start - emitted);
        out += L"<video>.";
        out.append(s, i + 1, n);
        emitted = i + 1 + n;
        i = emitted - 1;
        pathStart = npos;
    }
    out.append(s, emitted, npos);
    return out;
}
// absolute paths outside the system's own folders (a user's folders on any drive, a portable install, ...)
inline constexpr const wchar_t* kWindowsKeep[] = { L"program files", L"windows", L"programdata", nullptr };
inline constexpr const wchar_t* kPosixKeep[] = { L"usr", L"etc", L"opt", L"bin", L"sbin", L"lib", L"lib64", L"proc", L"sys", L"dev", L"snap", L"app", L"Applications", L"Library", L"System", nullptr };
inline std::wstring OtherPaths(const std::wstring& s, bool posix)
{
    std::wstring out; out.reserve(s.size());
    size_t emitted = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        if (posix ? !PosixStart(s, i) : !DriveStart(s, i)) continue;
        const size_t body = i + (posix ? 1 : kPrefix);
        bool system = false;
        for (auto k = posix ? kPosixKeep : kWindowsKeep; *k; ++k) {
            const size_t n = wcslen(*k);
            if (SameCi(s, body, *k, n) && (body + n == s.size() || !WordCh(s[body + n]))) system = true;
        }
        if (system && posix) continue;   // a command line goes on after its program
        size_t end = body;
        while (end < s.size() && PathCh(s[end]) && s[end] != L';') ++end;
        while (end > body && (s[end - 1] == L' ' || s[end - 1] == L'.' || s[end - 1] == L',' || s[end - 1] == L')')) --end;
        if (system || end == body) { if (end > i + 1) i = end - 1; continue; }
        out.append(s, emitted, body - emitted);
        out += L"<path>";
        emitted = end;
        i = end - 1;
    }
    out.append(s, emitted, std::wstring::npos);
    return out;
}
// "github.com/<owner>/<name>" from names.json kRepoUrl (scheme dropped, so http/https and sub-paths all match)
inline std::wstring RepoKey()
{
    std::wstring u;
    for (const char* p = names::kRepoUrlA; *p; ++p) u += wchar_t(static_cast<unsigned char>(*p));
    if (const size_t k = u.find(L"://"); k != std::wstring::npos) u.erase(0, k + kPrefix);
    while (!u.empty() && u.back() == L'/') u.pop_back();
    return u;
}
struct Names { std::wstring localAppData, appData, profile, user, computer; bool posix = false; };   // steps 2 and 4's inputs (a test passes made-up ones); posix: Linux and macOS, profile = the home folder
inline Names Here()   // this PC's: empty when a read fails (ReplaceAllCi skips it)
{
    Names h;
#ifdef _WIN32
    wchar_t b[MAX_PATH] = {}; DWORD n = MAX_PATH;
    if (pm_env_w(L"LOCALAPPDATA", b, MAX_PATH)) h.localAppData = b;
    if (pm_env_w(L"APPDATA", b, MAX_PATH)) h.appData = b;
    if (pm_env_w(L"USERPROFILE", b, MAX_PATH)) h.profile = b;
    if (GetUserNameW(b, &n)) h.user = b;
    n = MAX_PATH; if (GetComputerNameW(b, &n)) h.computer = b;
#else
    constexpr size_t kName = 256;   // a computer's name is at most 255 bytes (POSIX HOST_NAME_MAX)
    char b[kName] = {};
    h.posix = true; h.profile = stored::Wide(pm_env_str("HOME"));
    if (const passwd* who = getpwuid(getuid())) h.user = stored::Wide(who->pw_name);
    if (gethostname(b, sizeof b - 1) == 0) h.computer = stored::Wide(b);
    h.computer = h.computer.substr(0, h.computer.find(L'.'));   // without the network's name behind it
#endif
    return h;
}
}  // namespace anon
inline std::wstring Anonymise(std::wstring s, const anon::Names& h = anon::Here())
{
    s = anon::Videos(s, h.posix);
    anon::ReplaceAllCi(s, h.localAppData, L"%LOCALAPPDATA%");
    anon::ReplaceAllCi(s, h.appData, L"%APPDATA%");
    anon::ReplaceAllCi(s, h.profile, h.posix ? L"~" : L"%USERPROFILE%");
    s = anon::OtherPaths(s, h.posix);
    // round 2: the project's own repository (version.h; its owner name may contain the user name) is public and kept
    const std::wstring repoUrl = anon::RepoKey(), shield = L"\x1<pushmpc-repository>\x1";
    anon::ReplaceAllCi(s, repoUrl, shield);
    anon::ReplaceAllCi(s, h.user, L"<user>");
    anon::ReplaceAllCi(s, h.computer, L"<computer>");
    anon::ReplaceAllCi(s, shield, repoUrl);
    return s;
}
}  // namespace pm
