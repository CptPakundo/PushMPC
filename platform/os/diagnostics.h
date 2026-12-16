// What a bug report needs, in pieces: the filter's About page and the app's Help tab put their own text together from them, scrub it
// (anonymise.h) and hand it over. Moved from routes/dshow/src/about_page.cpp.
#pragma once
#include "../../logic/settings/stored.h"
#include "anonymise.h"
#include "updates.h"   // RegStr
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <cstring>
#include <format>
#include <fstream>
#include <vector>

namespace pm { namespace diag {

constexpr size_t kLogLines = 200;   // of the newest log
inline std::wstring RegDump(HKEY root, const std::wstring& path, int depth = 1)
{
    std::wstring out; HKEY k = nullptr;
    if (RegOpenKeyExW(root, path.c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return L"  (" + path + L": absent)\r\n";
    for (DWORD i = 0;; ++i) {
        wchar_t name[256]; DWORD nn = 256, type = 0, sz = 0;
        if (RegEnumValueW(k, i, name, &nn, nullptr, &type, nullptr, &sz) != ERROR_SUCCESS) break;
        out += L"  " + path.substr(path.find_last_of(L'\\') + 1) + L"\\" + name + L" = " + RegStr(k, name) + L"\r\n";
    }
    if (depth > 0)
        for (DWORD i = 0;; ++i) {
            wchar_t sub[256]; DWORD sn = 256;
            if (RegEnumKeyExW(k, i, sub, &sn, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
            out += RegDump(root, path + L"\\" + sub, depth - 1);
        }
    RegCloseKey(k);
    return out;
}
// GPUs, drivers, VRAM; displays
inline std::wstring Screens()
{
    std::wstring d = L"\r\n[GPUs and displays]\r\n";
    Microsoft::WRL::ComPtr<IDXGIFactory1> f;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> a;
        for (UINT i = 0; SUCCEEDED(f->EnumAdapters1(i, &a)); i++, a.Reset()) {
            DXGI_ADAPTER_DESC1 ad{}; a->GetDesc1(&ad);
            LARGE_INTEGER umd{}; a->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd);
            d += std::format(L"GPU {}: {} (vendor {:04X}), driver {}.{}.{}.{}, VRAM {} MB\r\n", i, ad.Description, ad.VendorId,
                             HIWORD(umd.HighPart), LOWORD(umd.HighPart), HIWORD(umd.LowPart), LOWORD(umd.LowPart), ad.DedicatedVideoMemory >> 20);
            Microsoft::WRL::ComPtr<IDXGIOutput> o;
            for (UINT j = 0; SUCCEEDED(a->EnumOutputs(j, &o)); j++, o.Reset()) {
                Microsoft::WRL::ComPtr<IDXGIOutput6> o6; DXGI_OUTPUT_DESC1 od{};
                if (FAILED(o.As(&o6)) || FAILED(o6->GetDesc1(&od))) continue;
                DEVMODEW dm{}; dm.dmSize = sizeof(dm); EnumDisplaySettingsW(od.DeviceName, ENUM_CURRENT_SETTINGS, &dm);
                d += std::format(L"  display {}: {}x{} at {} Hz, HDR {}, peak {:.0f} cd/m2, full frame {:.0f} cd/m2\r\n", j, dm.dmPelsWidth, dm.dmPelsHeight,
                                 dm.dmDisplayFrequency, od.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ? L"on" : L"off", od.MaxLuminance, od.MaxFullFrameLuminance);
            }
        }
    }
    return d;
}
// the newest log of the pattern: its errors and its last lines
inline std::wstring NewestLog(const std::wstring& dir, const wchar_t* pattern)
{
    std::wstring newest; FILETIME best{};
    WIN32_FIND_DATAW fd{}; HANDLE h = FindFirstFileW((dir + L"\\" + pattern).c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do { if (CompareFileTime(&fd.ftLastWriteTime, &best) > 0) { best = fd.ftLastWriteTime; newest = fd.cFileName; } } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (!newest.empty()) {
        std::ifstream in(dir + L"\\" + newest);
        std::vector<std::string> lines; std::string line;
        while (std::getline(in, line)) lines.push_back(line);
        std::wstring errs, tail;
        for (const auto& l : lines) if (l.find("error") != std::string::npos || l.find("failed") != std::string::npos || l.find("fallback") != std::string::npos || l.find("Fallback") != std::string::npos) errs += stored::Wide(l) + L"\r\n";
        for (size_t i = lines.size() > kLogLines ? lines.size() - kLogLines : 0; i < lines.size(); ++i) tail += stored::Wide(lines[i]) + L"\r\n";
        return L"\r\n[Errors in the log]\r\n" + errs + L"\r\n[Last 200 log lines]\r\n" + tail;
    }
    return {};
}
// kept beside the logs and put on the clipboard: copied
inline bool SaveAndCopy(HWND owner, const std::wstring& path, const std::wstring& text)
{
    if (FILE* fp = _wfopen(path.c_str(), L"wb")) { const std::string u8 = stored::Bytes(text); fwrite(u8.data(), 1, u8.size(), fp); fclose(fp); }
    if (!OpenClipboard(owner)) return false;
    EmptyClipboard(); bool copied = false;
    if (HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (text.size() + 1) * sizeof(wchar_t))) {
        std::memcpy(GlobalLock(g), text.c_str(), (text.size() + 1) * sizeof(wchar_t)); GlobalUnlock(g);
        copied = SetClipboardData(CF_UNICODETEXT, g) != nullptr;
        if (!copied) GlobalFree(g);
    }
    CloseClipboard();
    return copied;
}

} }  // namespace pm::diag
