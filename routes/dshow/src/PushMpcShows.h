// PushMPC: per-show memory of the rows a show keeps (schema/settings.json perShow). A show is the series folder: the parent of a
// "Season 1" / "S01" / "Specials" folder, else the file's own folder. It is stored only on this PC, under
// HKCU\Software\PushMPC\Shows\<key>, where <key> is a hash of the folder path (never the name itself): per row its key with
// the row's own word, as the settings key stores it (stored.h); absent = the row's default.
// Shows\Current (string) names the show of the file playing now, so the settings page can offer "this show".
#pragma once
#include <windows.h>
#include <cstdint>
#include <cwctype>
#include <filesystem>
#include <string>
#include "../../../engine/include/pushmpc/pm_root.h"
#include "../../../platform/store/registry.h"   // RegRead; stored::ReadValue / TextOf: a row's word

namespace pm {

inline bool IsSeasonFolder(const std::wstring& n)
{
    std::wstring s;
    for (wchar_t c : n) s.push_back(wchar_t(std::towlower(c)));
    if (s == L"specials" || s == L"extras" || s == L"ova" || s == L"ovas") return true;
    auto digits = [](const std::wstring& t, size_t from) { if (from >= t.size()) return false; for (size_t i = from; i < t.size(); ++i) if (!std::iswdigit(t[i])) return false; return true; };
    if (s.size() >= 2 && s[0] == L's' && digits(s, 1)) return true;                       // S01
    if (s.rfind(L"season", 0) == 0) { size_t i = 6; while (i < s.size() && (s[i] == L' ' || s[i] == L'_' || s[i] == L'.')) ++i; return digits(s, i); }
    return false;
}
// the show key of a media file: 16 hex digits of FNV-1a 64 over the lower-case series folder path; empty = no file
inline std::wstring ShowKeyFor(const std::wstring& file)
{
    if (file.empty()) return {};
    std::filesystem::path dir = std::filesystem::path(file).parent_path();
    if (dir.empty()) return {};
    if (IsSeasonFolder(dir.filename().wstring()) && dir.has_parent_path() && !dir.parent_path().filename().empty()) dir = dir.parent_path();
    uint64_t h = 1469598103934665603ull;
    for (wchar_t c : dir.wstring()) {
        const wchar_t l = c == L'/' ? L'\\' : wchar_t(std::towlower(c));
        h ^= uint64_t(l & 0xff); h *= 1099511628211ull; h ^= uint64_t(l >> 8); h *= 1099511628211ull;
    }
    wchar_t buf[17]; swprintf_s(buf, L"%016llx", static_cast<unsigned long long>(h));
    return buf;
}
inline std::wstring ShowsKey() { return RegKey(names::kRegSubShows); }
// a row's value for a show (d: its descriptor); a word the row does not take reads as its default
inline double ShowValue(const std::wstring& show, const settings::Desc& d)
{
    double v = 0; stored::ReadValue(d, stored::Value{ stored::Wide(d.def) }, v);
    HKEY k = nullptr;
    if (show.empty() || RegOpenKeyExW(HKEY_CURRENT_USER, (ShowsKey() + L"\\" + show).c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return v;
    stored::ReadValue(d, RegRead(k, stored::Wide(d.key).c_str()), v);
    RegCloseKey(k);
    return v;
}
inline void WriteShowValue(const std::wstring& show, const settings::Desc& d, double v)   // the row's default removes it
{
    HKEY k = nullptr;
    if (show.empty() || RegCreateKeyExW(HKEY_CURRENT_USER, (ShowsKey() + L"\\" + show).c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) != ERROR_SUCCESS) return;
    const std::wstring w = stored::TextOf(d, v), name = stored::Wide(d.key);
    if (w == stored::Wide(d.def)) RegDeleteValueW(k, name.c_str());
    else RegSetValueExW(k, name.c_str(), 0, REG_SZ, reinterpret_cast<const BYTE*>(w.c_str()), DWORD((w.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(k);
}
inline void SetCurrentShow(const std::wstring& key)   // empty clears it
{
    HKEY k = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, ShowsKey().c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) != ERROR_SUCCESS) return;
    if (key.empty()) RegDeleteValueW(k, L"Current");
    else RegSetValueExW(k, L"Current", 0, REG_SZ, reinterpret_cast<const BYTE*>(key.c_str()), DWORD((key.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(k);
}
inline std::wstring CurrentShow()
{
    wchar_t buf[32]{}; DWORD sz = sizeof(buf);
    if (RegGetValueW(HKEY_CURRENT_USER, ShowsKey().c_str(), L"Current", RRF_RT_REG_SZ, nullptr, buf, &sz) != ERROR_SUCCESS) return {};
    return buf;
}

}  // namespace pm
