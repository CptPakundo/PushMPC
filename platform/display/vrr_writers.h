// The back ends of the one variable-refresh switch on this PC (logic/vrr/switch.h): NVIDIA's driver profiles, Intel's per-program
// feature, Windows' entry of a program; and where their records are kept. Both who switch (vrr_switch.h) and who only puts back
// (the updater's --vrr-off, for Setup's removal) take them here. A process in a settings root of its own (pm_root.h: a test, a
// trial) has none: no driver and no real registry key is reached from there.
#pragma once
#include "../gpu/nvidia/drs_profile.h"
#include "../gpu/intel/igcl.h"
#include "../../logic/vrr/nv_writer.h"
#include "../../engine/include/pushmpc/pm_data_root.h"   // UpdaterPath

namespace pm {

inline constexpr DWORD kRegNameChars = 16384;    // a value's longest name and its end (Windows' registry limits)
inline constexpr DWORD kWindowedGamesBuild = 22545;   // the first with "Optimizations for windowed games" (Microsoft, DirectX blog)
// the text values of one key: a program's entries, or a back end's records (a value name may hold a path)
class RegTexts : public vrr::RecordStore {
public:
    explicit RegTexts(std::wstring key) : m_key(std::move(key)) {}
    std::vector<std::wstring> Keys() override
    {
        std::vector<std::wstring> names; HKEY k = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, m_key.c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return names;
        std::vector<wchar_t> name(kRegNameChars);
        for (DWORD i = 0, n = DWORD(name.size()); RegEnumValueW(k, i, name.data(), &n, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS; ++i, n = DWORD(name.size())) names.emplace_back(name.data(), n);
        RegCloseKey(k);
        return names;
    }
    bool Load(const std::wstring& name, std::wstring& text) override { vrr::Value v; return Read(name, v) && v && (text = *v, true); }
    bool Save(const std::wstring& name, const std::wstring& text) override
    {
        HKEY k = nullptr;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, m_key.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS) return false;
        const bool ok = RegSetValueExW(k, name.c_str(), 0, REG_SZ, reinterpret_cast<const BYTE*>(text.c_str()), DWORD((text.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
        RegCloseKey(k);
        return ok;
    }
    bool Remove(const std::wstring& name) override
    {
        const LSTATUS e = RegDeleteKeyValueW(HKEY_CURRENT_USER, m_key.c_str(), name.c_str());
        return e == ERROR_SUCCESS || e == ERROR_FILE_NOT_FOUND;
    }
    bool Read(const std::wstring& name, vrr::Value& v) const   // none: no such value; false: unreadable, or no text
    {
        DWORD bytes = 0; v.reset();
        const LSTATUS e = RegGetValueW(HKEY_CURRENT_USER, m_key.c_str(), name.c_str(), RRF_RT_REG_SZ, nullptr, nullptr, &bytes);
        if (e == ERROR_FILE_NOT_FOUND) return true;
        std::wstring s(bytes / sizeof(wchar_t) + 1, L'\0'); bytes = DWORD(s.size() * sizeof(wchar_t));
        if (e != ERROR_SUCCESS || RegGetValueW(HKEY_CURRENT_USER, m_key.c_str(), name.c_str(), RRF_RT_REG_SZ, nullptr, s.data(), &bytes) != ERROR_SUCCESS) return false;
        s.resize(wcslen(s.c_str())); v = std::move(s);
        return true;
    }
private:
    std::wstring m_key;
};
inline constexpr wchar_t kWindowsEntries[] = L"Software\\Microsoft\\DirectX\\UserGpuPreferences";   // the name is in Windows' dxgi.dll and SettingsHandlers_Gpu.dll
struct WindowsEntries : vrr::WindowsEntry {
    explicit WindowsEntries(std::wstring key = kWindowsEntries) : at(std::move(key)) {}
    bool Read(const std::wstring& path, vrr::Value& v) override { return at.Read(path, v); }
    bool Write(const std::wstring& path, const vrr::Value& v) override { return v ? at.Save(path, *v) : at.Remove(path); }
    RegTexts at;
};
inline bool WindowedGames()   // this Windows has the setting
{
    OSVERSIONINFOEXW v{}; v.dwOSVersionInfoSize = sizeof(v); v.dwBuildNumber = kWindowedGamesBuild;
    const auto verify = reinterpret_cast<LONG(WINAPI*)(OSVERSIONINFOEXW*, ULONG, ULONGLONG)>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlVerifyVersionInfo"));   // no manifest needed
    return verify && verify(&v, VER_BUILDNUMBER, VerSetConditionMask(0, VER_BUILDNUMBER, VER_GREATER_EQUAL)) == 0;
}

// the elevated step's real start (NVIDIA's gated profiles; tests hand in their own): the updater with "runas", so Windows asks for
// permission (its prompt in front of owner), hidden, waited for; its exit code -> vrr::NvElevStart (no start: Windows' last error,
// 1223 = permission not given)
struct NvElevRunas {
    HWND owner = nullptr; std::wstring updater;
    vrr::NvElevStart operator()(vrr::NvElevOp op, const std::wstring& exe) const
    {
        const std::wstring args = std::wstring(L"--nv-gate ") + (op == vrr::NvElevOp::Apply ? L"apply" : L"restore") + L" \"" + exe + L"\"";
        SHELLEXECUTEINFOW e{ sizeof(e) };
        e.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC; e.hwnd = owner; e.lpVerb = L"runas";
        e.lpFile = updater.c_str(); e.lpParameters = args.c_str(); e.nShow = SW_HIDE;
        if (!ShellExecuteExW(&e) || !e.hProcess) return { false, GetLastError(), 0 };
        WaitForSingleObject(e.hProcess, INFINITE);
        DWORD code = DWORD(vrr::kElevStartFailed); GetExitCodeProcess(e.hProcess, &code); CloseHandle(e.hProcess);
        return { true, 0, int(code) };
    }
};

// this PC's back ends by their row's id (backends.h); null: not here, and nothing of it to put back
class WinVrrWriters {
public:
    explicit WinVrrWriters(HWND owner = nullptr)
        : m_nv([this]() -> std::unique_ptr<vrr::NvDrsIo> { return NvSession::Open(m_api); }, m_nvRecords, NvElevRunas{ owner, UpdaterPath() }) {}
    WinVrrWriters(const WinVrrWriters&) = delete;
    vrr::Writer* operator()(const std::string& id)
    {
        if (!Real()) return nullptr;
        if (id == "nvidia") return Here(m_nv, m_api.ok());
        if (id == "intel") return Here(m_intel, m_sync.Here());
        if (id == "windows") return Here(m_windows, WindowedGames());
        return nullptr;
    }
private:
    static vrr::Writer* Here(vrr::Writer& w, bool here) { return here || w.Holds() ? &w : nullptr; }
    static const vrr::SwitchRow& Row(const char* id) { for (const auto& r : vrr::kSwitchRows) if (std::string(id) == r.id) return r; return vrr::kSwitchRows[0]; }
    static std::wstring Records(const wchar_t* id) { return RegKey(names::kRegSubVrrBackup) + L"\\" + id; }
    static bool Real() { return Root() == names::kRegRoot; }
    const nvp::Api m_api = Real() ? nvp::Load() : nvp::Api{}; NvRegStore m_nvRecords; vrr::NvWriter m_nv;
    const igcl::Library m_none; igcl::WindowedSync m_sync{ Real() ? igcl::Lib() : m_none }; RegTexts m_syncRecords{ Records(L"intel") }; vrr::ValueWriter m_intel{ Row("intel"), m_sync, m_syncRecords };
    WindowsEntries m_entries; RegTexts m_entryRecords{ Records(L"windows") }; vrr::ValueWriter m_windows{ Row("windows"), m_entries, m_entryRecords };
};

}  // namespace pm
