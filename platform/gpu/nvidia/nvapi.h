// NVAPI loader and the DRS (driver profile) structures, shared by the read-only probes (routes/dshow/src/PushMpcAuto.h) and the
// profile writer (drs_profile.h). Moved here from PushMpcAuto.h (platform/gpu/nvidia per notes-arc1 architecture.md).
#pragma once
#include <windows.h>
#include <cstdint>
#include <string>
namespace pm::detail {
using NvQuery = void*(__cdecl*)(uint32_t);
inline NvQuery NvApi()
{
    static NvQuery q = [] () -> NvQuery {
        wchar_t sys[MAX_PATH]{}; GetSystemDirectoryW(sys, MAX_PATH);
        HMODULE m = LoadLibraryExW((std::wstring(sys) + L"\\nvapi64.dll").c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!m) return nullptr;
        HMODULE pinned = nullptr; GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, reinterpret_cast<LPCWSTR>(m), &pinned);
        auto qi = reinterpret_cast<NvQuery>(GetProcAddress(m, "nvapi_QueryInterface"));
        if (!qi) return nullptr;
        auto init = reinterpret_cast<int(__cdecl*)()>(qi(0x0150E828));
        return init && init() == 0 ? qi : nullptr;
    }();
    return q;
}
#pragma pack(push, 4)
union DrsValue { uint32_t dword; struct { uint32_t length; unsigned char bytes[4096]; } binary; wchar_t text[2048]; uint64_t qword; };
struct DrsSetting { uint32_t version; wchar_t name[2048]; uint32_t id, type, location, predefined, predefinedValid; DrsValue defaultValue, current; };
struct DrsApplication { uint32_t version, predefined; wchar_t name[2048], friendly[2048], launcher[2048]; };
#pragma pack(pop)
static_assert(sizeof(DrsSetting) == 12320 && sizeof(DrsApplication) == 12296, "NVAPI DRS layouts");
}  // namespace pm::detail
