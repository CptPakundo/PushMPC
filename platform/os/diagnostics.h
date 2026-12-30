// What a bug report needs, in pieces: the filter's About page and the app's Help tab put their own text together from them, scrub it
// (anonymise.h) and hand it over. Moved from routes/dshow/src/about_page.cpp.
#pragma once
#include "../../logic/settings/stored.h"
#include "anonymise.h"
#ifdef _WIN32
#include "updates.h"   // RegStr
#include <dxgi1_6.h>
#include <wrl/client.h>
#endif
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <vector>

namespace pm { namespace diag {

constexpr size_t kLogLines = 200;   // of the newest log
#ifdef _WIN32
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
#else
#ifdef __APPLE__
inline std::wstring Screens()   // the system's own words; its mini form leaves the serial numbers out
{
    std::string t; char part[4096];
    if (FILE* f = popen("/usr/sbin/system_profiler -detailLevel mini SPDisplaysDataType 2>/dev/null", "r")) { for (size_t n; (n = std::fread(part, 1, sizeof part, f)) > 0;) t.append(part, n); pclose(f); }
    return L"\n[GPUs and displays]\n" + stored::Wide(t);
}
#else
inline std::wstring Screens()   // from the kernel: every card with its driver, every screen that is on one with its best mode
{
    namespace fs = std::filesystem; std::error_code e; std::vector<fs::path> all; std::string d;
    const auto line = [](const fs::path& p) { std::ifstream in(p); std::string l; std::getline(in, l); return l; };
    for (const auto& x : fs::directory_iterator("/sys/class/drm", e)) all.push_back(x.path());
    std::sort(all.begin(), all.end());
    for (const fs::path& p : all) {
        const std::string name = p.filename().string(), status = line(p / "status"), vendor = line(p / "device" / "vendor");
        if (name.starts_with("card") && !vendor.empty()) d += std::format("GPU {}: {}:{}, driver {}\n", name, vendor, line(p / "device" / "device"), fs::read_symlink(p / "device" / "driver", e).filename().string());
        else if (status == "connected") d += std::format("  display {}: {}\n", name, line(p / "modes"));
    }
    if (const std::string nvidia = line("/proc/driver/nvidia/version"); !nvidia.empty()) d += nvidia + "\n";
    return L"\n[GPUs and displays]\n" + stored::Wide(d);
}
#endif
#endif
// the newest log of the pattern (one * in it): its errors and its last lines
inline std::wstring NewestLog(const std::filesystem::path& dir, std::wstring_view pattern)
{
    namespace fs = std::filesystem; std::error_code e;
    const std::wstring_view front = pattern.substr(0, pattern.find(L'*')), back = pattern.substr(front.size() + 1);
    fs::path newest; fs::file_time_type best{};
    for (const auto& f : fs::directory_iterator(dir, e)) {
        const std::wstring name = stored::Wide(stored::Text(f.path().filename())); const auto at = f.last_write_time(e);
        if (name.size() >= front.size() + back.size() && name.starts_with(front) && name.ends_with(back) && (newest.empty() || at > best)) { best = at; newest = f.path(); }
    }
    if (newest.empty()) return {};
    std::ifstream in(newest);
    std::vector<std::string> lines; std::string line;
    while (std::getline(in, line)) lines.push_back(line);
    std::wstring errs, tail;
    for (const auto& l : lines) if (l.find("error") != std::string::npos || l.find("failed") != std::string::npos || l.find("fallback") != std::string::npos || l.find("Fallback") != std::string::npos) errs += stored::Wide(l) + L"\r\n";
    for (size_t i = lines.size() > kLogLines ? lines.size() - kLogLines : 0; i < lines.size(); ++i) tail += stored::Wide(lines[i]) + L"\r\n";
    return L"\r\n[Errors in the log]\r\n" + errs + L"\r\n[Last 200 log lines]\r\n" + tail;
}
// kept beside the logs, as UTF-8
inline void Save(const std::filesystem::path& path, const std::wstring& text) { const std::string u8 = stored::Bytes(text); std::ofstream(path, std::ios::binary).write(u8.data(), std::streamsize(u8.size())); }
#ifdef _WIN32
// kept beside the logs and put on the clipboard: copied
inline bool SaveAndCopy(HWND owner, const std::wstring& path, const std::wstring& text)
{
    Save(path, text);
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
#endif

} }  // namespace pm::diag
