// The About page: versions, updates, credits and the diagnostics text for a bug report.
#include "routes/dshow/src/pages.h"
#include "routes/dshow/src/config.h"
#include "routes/dshow/src/core_library.h"
#include "routes/dshow/src/log.h"
#include "routes/dshow/src/page_status.h"
#include "engine/include/pushmpc/pm_data_root.h"
#include "routes/dshow/src/resource.h"
#include "routes/dshow/src/version.h"
#include "routes/dshow/src/PushMpcExtras.h"
#include <dxgi1_6.h>
#include <shellapi.h>
#include <wrl/client.h>
#include <fstream>
using Microsoft::WRL::ComPtr;

static constexpr size_t kLogLines = 200;   // of the newest log, in the diagnostics
static constexpr UINT kUpdateTimer = 77, kUpdateTimerMs = 3000;
static std::wstring ComponentLine(const wchar_t* name, const std::wstring& dir)
{
    const Manifest m = ReadManifest(dir);
    if (!m.ok) return std::format(L"{}: not installed ({})", name, dir);
    std::wstring extra;
    if (!m.Get(L"engine").empty()) extra += L", engine " + m.Get(L"engine");
    else if (!m.Get(L"pushfps").empty()) extra += L", built from PushFPS " + m.Get(L"pushfps");
    if (!m.Get(L"package").empty()) extra += L", from " + m.Get(L"package");
    return std::format(L"{} {}{}", name, m.Get(L"version"), extra);
}
// ------------------------------------------------------------------------------------------------ diagnostics
static std::wstring RegDump(HKEY root, const std::wstring& path, int depth = 1)
{
    std::wstring out; HKEY k = nullptr;
    if (RegOpenKeyExW(root, path.c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return L"  (" + path + L": absent)\r\n";
    for (DWORD i = 0;; ++i) {
        wchar_t name[256]; DWORD nn = 256, type = 0, sz = 0;
        if (RegEnumValueW(k, i, name, &nn, nullptr, &type, nullptr, &sz) != ERROR_SUCCESS) break;
        out += L"  " + path.substr(path.find_last_of(L'\\') + 1) + L"\\" + name + L" = " + pm::RegStr(k, name) + L"\r\n";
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
static std::wstring FileVersionOf(const std::wstring& path)
{
    DWORD h = 0; const DWORD sz = GetFileVersionInfoSizeW(path.c_str(), &h);
    std::vector<BYTE> vi(sz); VS_FIXEDFILEINFO* f = nullptr; UINT len = 0;
    if (!sz || !GetFileVersionInfoW(path.c_str(), 0, sz, vi.data()) || !VerQueryValueW(vi.data(), L"\\", (void**)&f, &len) || !f) return L"?";
    return std::format(L"{}.{}.{}.{}", HIWORD(f->dwFileVersionMS), LOWORD(f->dwFileVersionMS), HIWORD(f->dwFileVersionLS), LOWORD(f->dwFileVersionLS));
}
// Everything a bug report needs, anonymised (user name, profile paths, computer name, video file names)
static std::wstring BuildDiagnostics(const std::wstring& versions)
{
    std::wstring d = L"PushMPC diagnostics " + Widen(PUSHMPC_VERSION_STR) + L"\r\n\r\n[Versions]\r\n" + versions + L"\r\n";
    wchar_t exe[MAX_PATH] = {}; GetModuleFileNameW(nullptr, exe, MAX_PATH);
    d += std::format(L"Host: {} {}\r\n", std::wstring(exe).substr(std::wstring(exe).find_last_of(L'\\') + 1), FileVersionOf(exe));
    // GPUs, drivers, VRAM; displays
    d += L"\r\n[GPUs and displays]\r\n";
    ComPtr<IDXGIFactory1> f;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) {
        ComPtr<IDXGIAdapter1> a;
        for (UINT i = 0; SUCCEEDED(f->EnumAdapters1(i, &a)); i++, a.Reset()) {
            DXGI_ADAPTER_DESC1 ad{}; a->GetDesc1(&ad);
            LARGE_INTEGER umd{}; a->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd);
            d += std::format(L"GPU {}: {} (vendor {:04X}), driver {}.{}.{}.{}, VRAM {} MB\r\n", i, ad.Description, ad.VendorId,
                             HIWORD(umd.HighPart), LOWORD(umd.HighPart), HIWORD(umd.LowPart), LOWORD(umd.LowPart), ad.DedicatedVideoMemory >> 20);
            ComPtr<IDXGIOutput> o;
            for (UINT j = 0; SUCCEEDED(a->EnumOutputs(j, &o)); j++, o.Reset()) {
                ComPtr<IDXGIOutput6> o6; DXGI_OUTPUT_DESC1 od{};
                if (FAILED(o.As(&o6)) || FAILED(o6->GetDesc1(&od))) continue;
                DEVMODEW dm{}; dm.dmSize = sizeof(dm); EnumDisplaySettingsW(od.DeviceName, ENUM_CURRENT_SETTINGS, &dm);
                d += std::format(L"  display {}: {}x{} at {} Hz, HDR {}, peak {:.0f} cd/m2, full frame {:.0f} cd/m2\r\n", j, dm.dmPelsWidth, dm.dmPelsHeight,
                                 dm.dmDisplayFrequency, od.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ? L"on" : L"off", od.MaxLuminance, od.MaxFullFrameLuminance);
            }
        }
    }
    const pm::Display disp = pm::QueryDisplay(pm::PlayerWindow(), pm::VrrMode::Auto, true);
    d += std::format(L"Host player: {}\r\n{}'s display: {} {:.3f} Hz, VRR {} ({}), capable {}, battery {}; G-SYNC profile for {}: {}\r\n", pm::HostName(), pm::HostName(), disp.name, disp.refreshHz,
                     disp.vrr ? L"on" : L"off", disp.vrrHow, disp.vrrCapable ? L"yes" : L"no", disp.battery ? L"yes" : L"no", pm::HostName(),
                     [] { const int s = pm::NvGsyncState(); return s == 1 ? L"set" : s == 0 ? L"not set" : L"unknown"; }());
    // what runs: the page's status (Auto's decisions and reasons, the cut guard, fallbacks)
    { std::lock_guard<std::mutex> lk(g_statusLock);
      d += L"\r\n[Status]\r\n" + g_page.state + L"\r\n" + g_page.live + L"\r\nSmoother: " + g_page.smoother + L"\r\nSharper: " + g_page.sharper +
           L"\r\nNeural Rendering: " + g_page.cleanUp + L"\r\nSDR to HDR: " + g_page.sdrToHdr + L"\r\nDeband: " + g_page.deband + L"\r\n"; }
    // settings: ours, MPC-HC's renderer and filters, LAV Video, MPC Video Renderer
    d += L"\r\n[Settings]\r\n" + RegDump(HKEY_CURRENT_USER, pm::SettingsKey());
    if (pm::HostPlayer() != pm::Host::MpcBe) d += RegDump(HKEY_CURRENT_USER, L"Software\\MPC-HC\\MPC-HC\\Settings", 0);
    if (pm::HostPlayer() == pm::Host::MpcBe || pm::MpcBeInstalled()) {   // MPC-BE: its filter entries and its decoder's hardware mode
        d += RegDump(HKEY_CURRENT_USER, L"Software\\MPC-BE\\ExternalFilters", 1);
        d += RegDump(HKEY_CURRENT_USER, L"Software\\MPC-BE\\Filters\\MPC Video Decoder", 0);
    }
    d += RegDump(HKEY_CURRENT_USER, L"Software\\LAV\\Video", 1);
    d += RegDump(HKEY_CURRENT_USER, L"Software\\MPC-BE Filters\\MPC Video Renderer", 0);
    // the newest filter log: its last 200 lines and its errors
    std::wstring newest; FILETIME best{};
    WIN32_FIND_DATAW fd{}; HANDLE h = FindFirstFileW((LogDir() + L"\\filter-*.log").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do { if (CompareFileTime(&fd.ftLastWriteTime, &best) > 0) { best = fd.ftLastWriteTime; newest = fd.cFileName; } } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (!newest.empty()) {
        std::ifstream in(LogDir() + L"\\" + newest);
        std::vector<std::string> lines; std::string line;
        while (std::getline(in, line)) lines.push_back(line);
        std::wstring errs, tail;
        for (const auto& l : lines) if (l.find("error") != std::string::npos || l.find("failed") != std::string::npos || l.find("fallback") != std::string::npos || l.find("Fallback") != std::string::npos) errs += Widen(l) + L"\r\n";
        for (size_t i = lines.size() > kLogLines ? lines.size() - kLogLines : 0; i < lines.size(); ++i) tail += Widen(lines[i]) + L"\r\n";
        d += L"\r\n[Errors in the log]\r\n" + errs + L"\r\n[Last 200 log lines]\r\n" + tail;
    }
    return pm::Anonymise(d);
}
class CPushMpcAboutPage : public CBasePropertyPage
{
public:
    static CUnknown* WINAPI CreateInstance(LPUNKNOWN pUnk, HRESULT* phr)
    {
        auto* p = new CPushMpcAboutPage(pUnk, phr);
        if (!p) *phr = E_OUTOFMEMORY;
        return p;
    }
    CPushMpcAboutPage(LPUNKNOWN pUnk, HRESULT* phr) : CBasePropertyPage(NAME("PushMPC about page"), pUnk, IDD_PUSHMPC_ABOUT, IDS_PUSHMPC_ABOUT) { (void)phr; }
    HRESULT OnActivate() override { return Guarded("About page OnActivate", E_FAIL, [&] { return ActivateImpl(); }); }
    INT_PTR OnReceiveMessage(HWND hwnd, UINT msg, WPARAM w, LPARAM l) override { return Guarded("About page message", INT_PTR(FALSE), [&] { return MessageImpl(hwnd, msg, w, l); }); }
    HRESULT ActivateImpl()
    {
        const Config cfg = ReadConfig(UserSettings());
        const std::wstring base = pm::DataRoot();
        const std::wstring core = cfg.coreFolder.empty() ? base + L"\\core" : cfg.coreFolder;
        const std::wstring run = cfg.runtimeRoot.empty() ? base + L"\\runtime" : cfg.runtimeRoot;
        const std::wstring v = std::format(L"Filter {} (this file)\r\n{}\r\n{}\r\n{}", Widen(PUSHMPC_VERSION_STR),
            ComponentLine(L"Filter (installed)", base + L"\\filter"), ComponentLine(L"Core", core), ComponentLine(L"Runtime", run));
        SetDlgItemTextW(m_Dlg, IDC_AB_VERSIONS, v.c_str());
        m_versions = v;
        FillCombo(m_Dlg, IDC_AB_CHANNEL, { L"Stable", L"Beta" });
        ShowUpdate();
        SetDlgItemTextW(m_Dlg, IDC_AB_CREDITS,
            L"PushMPC brings PushFPS's video processing into MPC-HC and MPC-BE.\r\n"
            L"PushFPS by DosukaSOL, a modified version of Veyra by Likely7; both GPL-3.0. PushMPC is GPL-3.0 too.\r\n"
            L"NVIDIA RTX Video Super Resolution, RTX Video HDR, the Video Effects SDK frame generation and the DLSS 5 Neural Rendering "
            L"runtime are NVIDIA components, used under NVIDIA's licences.\r\n"
            L"FFmpeg (avutil, swscale): LGPL/GPL, from Veyra's runtime package.\r\n"
            L"DirectShow base classes and interfaces from MPC Video Renderer (GPL).");
        SetDlgItemTextW(m_Dlg, IDC_AB_LOGDIR, LogDir().c_str());
        SetDlgItemTextW(m_Dlg, IDC_AB_REPO, Widen(PUSHMPC_REPO_URL).c_str());
        return S_OK;
    }
    std::wstring m_versions;
    bool m_loadingUpd = false;
    void ShowUpdate()
    {
        const pm::UpdateInfo u = pm::ReadUpdateInfo();
        const bool have = GetFileAttributesW(pm::UpdaterPath().c_str()) != INVALID_FILE_ATTRIBUTES;
        std::wstring s = !have ? L"The updater is not installed." : u.status.empty() ? L"Not checked yet."
                       : std::format(L"{}{}{}", u.status, u.available.empty() ? L"" : L": " + u.available, u.lastCheck.empty() ? L"" : L" (last check " + u.lastCheck + L")");
        if (!u.message.empty()) s += L"\r\n" + u.message;
        SetDlgItemTextW(m_Dlg, IDC_AB_UPDATE, s.c_str());
        m_loadingUpd = true;
        CheckDlgButton(m_Dlg, IDC_AB_AUTOUPD, u.enabled ? BST_CHECKED : BST_UNCHECKED);
        ComboSet(m_Dlg, IDC_AB_CHANNEL, _wcsicmp(u.channel.c_str(), L"Beta") == 0 ? 1 : 0);
        m_loadingUpd = false;
        EnableWindow(GetDlgItem(m_Dlg, IDC_AB_CHECKUPD), have);
    }
    INT_PTR MessageImpl(HWND hwnd, UINT msg, WPARAM w, LPARAM l)
    {
        if (msg == WM_TIMER && w == kUpdateTimer) { ShowUpdate(); return TRUE; }
        if (msg == WM_COMMAND && HIWORD(w) == BN_CLICKED && LOWORD(w) == IDC_AB_DIAG) {
            std::wstring text;
            try { text = BuildDiagnostics(m_versions); }
            catch (const std::exception& e) {
                Log(std::format("Copy diagnostics failed: {}", e.what()));
                SetDlgItemTextW(m_Dlg, IDC_AB_DIAG_NOTE, (L"Diagnostics could not be made: " + Widen(e.what())).c_str());
                return TRUE;
            }
            const std::wstring path = LogDir() + L"\\diagnostics-" + Stamp() + L".txt";
            if (FILE* fp = _wfopen(path.c_str(), L"wb")) { const std::string u8 = Narrow(text); fwrite(u8.data(), 1, u8.size(), fp); fclose(fp); }
            bool copied = false;
            if (OpenClipboard(m_Dlg)) {
                EmptyClipboard();
                if (HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (text.size() + 1) * sizeof(wchar_t))) {
                    std::memcpy(GlobalLock(g), text.c_str(), (text.size() + 1) * sizeof(wchar_t)); GlobalUnlock(g);
                    copied = SetClipboardData(CF_UNICODETEXT, g) != nullptr;
                    if (!copied) GlobalFree(g);
                }
                CloseClipboard();
            }
            SetDlgItemTextW(m_Dlg, IDC_AB_DIAG_NOTE, (copied ? L"Copied, and saved in the log folder (anonymised)" : L"Saved in the log folder (anonymised)"));
            return TRUE;
        }
        if (msg == WM_COMMAND && HIWORD(w) == BN_CLICKED && LOWORD(w) == IDC_AB_CHECKUPD) {
            const bool ok = GetFileAttributesW(pm::UpdaterPath().c_str()) != INVALID_FILE_ATTRIBUTES && pm::PostLaunch([] { pm::LaunchUpdater(L"--check"); });   // S6a: never on the UI thread
            SetDlgItemTextW(m_Dlg, IDC_AB_UPD_NOTE, ok ? L"Checking..." : L"The updater is not installed");
            if (ok) SetTimer(m_Dlg, kUpdateTimer, kUpdateTimerMs, nullptr);
            return TRUE;
        }
        if (msg == WM_COMMAND && !m_loadingUpd && ((HIWORD(w) == BN_CLICKED && LOWORD(w) == IDC_AB_AUTOUPD) || (HIWORD(w) == CBN_SELCHANGE && LOWORD(w) == IDC_AB_CHANNEL))) {
            pm::WriteUpdatePrefs(IsDlgButtonChecked(m_Dlg, IDC_AB_AUTOUPD) == BST_CHECKED, ComboSel(m_Dlg, IDC_AB_CHANNEL) == 1 ? L"Beta" : L"Stable");
            // the updater's logon task exists only while automatic updates are on
            if (HIWORD(w) == BN_CLICKED && LOWORD(w) == IDC_AB_AUTOUPD) pm::PostLaunch([] { pm::LaunchUpdater(L"--sync-task"); });
            return TRUE;
        }
        if (msg == WM_COMMAND && HIWORD(w) == BN_CLICKED && LOWORD(w) == IDC_AB_OPENLOG) {
            ShellExecuteW(m_Dlg, L"open", LogDir().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return TRUE;
        }
        return CBasePropertyPage::OnReceiveMessage(hwnd, msg, w, l);
    }
};

CUnknown* WINAPI NewAboutPage(LPUNKNOWN outer, HRESULT* phr) { return CPushMpcAboutPage::CreateInstance(outer, phr); }
