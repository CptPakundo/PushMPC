// pm_data_root.cpp: the Windows bodies of pm_data_root.h (the data root, the stored ML runtime row, the live runtime
// pick). Linked as the static library pm_data_root (cmake/pm_data_root.cmake) into each binary, never a shared DLL: the
// module walk resolves the binary that holds &StoredMlRuntime, i.e. the one that linked this file.
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "../../base/env.h"   // the one environment reader
#include <windows.h>
#include <shlobj.h>
#include <knownfolders.h>
#include "../include/pushmpc/pm_data_root.h"
#include "platform/store/registry.h"   // LoadSettings: the one reader of the stored settings

namespace pm {

static std::wstring OverrideRoot()
{
    const std::string e = PM_DATA_DIR_ENV;
    return pm_env_wstr(std::wstring(e.begin(), e.end()).c_str());
}
std::wstring DataRoot()
{
    if (std::wstring o = OverrideRoot(); !o.empty()) return o;
    PWSTR p = nullptr;
    std::wstring la;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p)) && p) la = p;
    CoTaskMemFree(p);
    if (la.empty()) la = pm_env_wstr(L"LOCALAPPDATA");
    return la.empty() ? std::wstring() : DataRootWin(la);
}

std::filesystem::path StoredMlRuntime() { return LoadSettings().mlRuntime; }   // the settings row MlRuntime, by the one reader

static std::filesystem::path OwnModule()
{
    wchar_t path[MAX_PATH]{};
    HMODULE self = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&StoredMlRuntime), &self))
        GetModuleFileNameW(self, path, MAX_PATH);
    return path;
}
static std::wstring UserValue(const std::wstring& key, const wchar_t* name)
{
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return {};
    const std::wstring v = RegReadStr(k, name);
    RegCloseKey(k);
    return v;
}
std::wstring InstallRoot()
{
    return InstallRoot(OwnModule(), OverrideRoot(), UserValue(std::wstring(L"Software\\Classes\\CLSID\\") + names::kFilterClsid + L"\\InprocServer32", nullptr), DataRoot()).wstring();
}
std::wstring InstalledPart(const std::wstring& sub, const wchar_t* override)
{
    std::wstring v = override ? UserValue(RegKey(names::kRegSubFilter), override) : std::wstring();
    while (!v.empty() && (v.back() == L'\\' || v.back() == L'/')) v.pop_back();
    if (v.empty() && !(v = InstallRoot()).empty()) v += L"\\" + sub;
    return v;
}
static std::vector<std::filesystem::path> Places(const std::wstring& sub) { return {InstalledPart(sub), DataPath(sub)}; }
std::filesystem::path InstalledFolder(const std::filesystem::path& sub, const MlMarks& marks) { return InstalledFolder(sub, OwnModule(), Places(sub.wstring()), marks); }
std::filesystem::path MlRuntimeFolder(const std::filesystem::path& stored, const MlMarks& marks)
{
    return MlRuntimeFolder(pm_env_wstr(L"PMML_RUNTIME"), stored, OwnModule(), Places(L"pmml"), marks);
}

}  // namespace pm
#endif
