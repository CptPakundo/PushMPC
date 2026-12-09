// pm_data_root.cpp: the Windows bodies of pm_data_root.h (the data root, the stored ML runtime setting, the live runtime
// pick). Linked as the static library pm_data_root (cmake/pm_data_root.cmake) into each binary, never a shared DLL: the
// module walk resolves the binary that holds &StoredMlRuntime, i.e. the one that linked this file.
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#include <knownfolders.h>
#include "../include/pushmpc/pm_data_root.h"

namespace pm {

std::wstring EnvW(const wchar_t* name)
{
    wchar_t b[1024];
    const DWORD n = GetEnvironmentVariableW(name, b, 1024);
    return n && n < 1024 ? std::wstring(b, n) : std::wstring();
}

std::wstring DataRoot()
{
    const std::string ovr = PM_DATA_DIR_ENV;
    if (std::wstring o = EnvW(std::wstring(ovr.begin(), ovr.end()).c_str()); !o.empty()) return o;
    PWSTR p = nullptr;
    std::wstring la;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p)) && p) la = p;
    CoTaskMemFree(p);
    if (la.empty()) la = EnvW(L"LOCALAPPDATA");
    return la.empty() ? std::wstring() : DataRootWin(la);
}

std::filesystem::path StoredMlRuntime()
{
    wchar_t buf[1024]{};
    DWORD size = sizeof(buf);
    return RegGetValueW(HKEY_CURRENT_USER, Root().c_str(), L"MlRuntime", RRF_RT_REG_SZ, nullptr, buf, &size) == ERROR_SUCCESS ? buf : L"";
}

std::filesystem::path MlRuntimeFolder(const std::filesystem::path& stored, const MlMarks& marks)
{
    wchar_t path[MAX_PATH]{};
    HMODULE self = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&StoredMlRuntime), &self))
        GetModuleFileNameW(self, path, MAX_PATH);
    return MlRuntimeFolder(EnvW(L"PMML_RUNTIME"), stored, path, {DataPath(L"pmml")}, marks);
}

}  // namespace pm
#endif
