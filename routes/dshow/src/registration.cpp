// The filter as Windows sees it: its registration (per user), the COM class table, the rundll32 entry points for the installer, and the DLL's exports.
#include "routes/dshow/src/filter.h"
#include "routes/dshow/src/ids.h"
#include "routes/dshow/src/pages.h"
#include "routes/dshow/src/version.h"
#include <iterator>

static const wchar_t* kFilterName = PM_kFilterName_W;   // the names table (version.h)

// ------------------------------------------------------------------------------------------------ registration (per user: HKCU\Software\Classes)
const AMOVIESETUP_MEDIATYPE sudInTypes[] = { { &MEDIATYPE_Video, &MEDIASUBTYPE_NV12 }, { &MEDIATYPE_Video, &MEDIASUBTYPE_P010_PM } };
const AMOVIESETUP_MEDIATYPE sudOutTypes[] = { { &MEDIATYPE_Video, &MEDIASUBTYPE_ARGB32 }, { &MEDIATYPE_Video, &MEDIASUBTYPE_Y410_PM },
    { &MEDIATYPE_Video, &MEDIASUBTYPE_NV12 }, { &MEDIATYPE_Video, &MEDIASUBTYPE_P010_PM } };
const AMOVIESETUP_PIN sudPins[] = {
    { (LPWSTR)L"Input", FALSE, FALSE, FALSE, FALSE, &CLSID_NULL, nullptr, 2, sudInTypes },
    { (LPWSTR)L"Output", FALSE, TRUE, FALSE, FALSE, &CLSID_NULL, nullptr, 4, sudOutTypes },
};
const AMOVIESETUP_FILTER sudFilter = { &CLSID_PushMpcFilter, kFilterName, MERIT_DO_NOT_USE, 2, sudPins, CLSID_LegacyAmFilterCategory };
CFactoryTemplate g_Templates[] = {
    { kFilterName, &CLSID_PushMpcFilter, CPushMpcFilter::CreateInstance, nullptr, &sudFilter },
    { PM_kFilterName_W L" page", &CLSID_PushMpcPage, NewSettingsPage, nullptr, nullptr },
    { PM_kFilterName_W L" about page", &CLSID_PushMpcAboutPage, NewAboutPage, nullptr, nullptr },
};
int g_cTemplates = int(std::size(g_Templates));

static std::wstring GuidStr(const GUID& g) { wchar_t b[64]; StringFromGUID2(g, b, 64); return b; }
static const std::wstring kClsKey = L"Software\\Classes\\CLSID\\" + GuidStr(CLSID_PushMpcFilter);
static const std::wstring kPageKey = L"Software\\Classes\\CLSID\\" + GuidStr(CLSID_PushMpcPage);
static const std::wstring kAboutKey = L"Software\\Classes\\CLSID\\" + GuidStr(CLSID_PushMpcAboutPage);
static const std::wstring kCatKey = L"Software\\Classes\\CLSID\\" + GuidStr(CLSID_LegacyAmFilterCategory);
static const wchar_t* kInproc = L"\\InprocServer32";
static const wchar_t* kInstance = L"\\Instance";

static LONG SetStr(HKEY root, const std::wstring& key, const wchar_t* name, const std::wstring& v)
{
    HKEY h; LONG r = RegCreateKeyExW(root, key.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &h, nullptr);
    if (r) return r;
    r = RegSetValueExW(h, name, 0, REG_SZ, (const BYTE*)v.c_str(), DWORD((v.size() + 1) * 2));
    RegCloseKey(h);
    return r;
}

// rundll32 entry points for the installer: rundll32.exe "<path>\PushMpcFilter.ax",RestoreNvProfile puts every player's
// NVIDIA profile (each one with a backup) back to what PushMPC found (HKCU\Software\PushMPC\NvBackup); ApplyNvProfile turns G-SYNC on
// there (windowed and full screen). Exit status through the log only (rundll32 has none).
extern "C" void CALLBACK RestoreNvProfile(HWND, HINSTANCE, LPSTR, int)
{
    Guarded("RestoreNvProfile", 0, [] { std::wstring note; pm::NvGsyncRestore({ nullptr, pm::UpdaterPath() }, &note); Log("RestoreNvProfile: " + Narrow(note)); return 0; });
}
// RestoreHdrProfiles gives Windows its earlier HDR calibration profiles back (HdrPinStore's records; one not given back stays there)
extern "C" void CALLBACK RestoreHdrProfiles(HWND, HINSTANCE, LPSTR, int)
{
    Guarded("RestoreHdrProfiles", 0, [] { bool all = false; const auto r = pm::hdr::UndoAllPins(all); Log(std::format("RestoreHdrProfiles: store result {}, every screen given back: {}", int(r), all)); return 0; });
}
extern "C" void CALLBACK ApplyNvProfile(HWND, HINSTANCE, LPSTR, int)
{
    Guarded("ApplyNvProfile", 0, [] { std::wstring detail; const std::wstring r = pm::NvGsyncApply(&detail); Log("ApplyNvProfile: " + Narrow(r) + " [" + Narrow(detail) + "]"); return 0; });
}
// the COM entry points of the base classes, exported through these (PushMpcFilter.def)
STDAPI PushMpc_DllGetClassObject(REFCLSID c, REFIID i, void** pv) { return Guarded("DllGetClassObject", HRESULT(E_UNEXPECTED), [&] { return DllGetClassObject(c, i, pv); }); }
STDAPI PushMpc_DllCanUnloadNow() { return Guarded("DllCanUnloadNow", HRESULT(S_FALSE), [] { return DllCanUnloadNow(); }); }
static HRESULT RegisterImpl();
static HRESULT UnregisterImpl();
STDAPI DllRegisterServer() { return Guarded("DllRegisterServer", HRESULT(E_UNEXPECTED), [] { return RegisterImpl(); }); }
STDAPI DllUnregisterServer() { return Guarded("DllUnregisterServer", HRESULT(E_UNEXPECTED), [] { return UnregisterImpl(); }); }
static HRESULT RegisterImpl()
{
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(g_hInst, path, MAX_PATH);
    LONG r = SetStr(HKEY_CURRENT_USER, kClsKey, nullptr, kFilterName);
    r |= SetStr(HKEY_CURRENT_USER, kClsKey + kInproc, nullptr, path);
    r |= SetStr(HKEY_CURRENT_USER, kClsKey + kInproc, L"ThreadingModel", L"Both");
    r |= SetStr(HKEY_CURRENT_USER, kPageKey, nullptr, g_Templates[1].m_Name);
    r |= SetStr(HKEY_CURRENT_USER, kPageKey + kInproc, nullptr, path);
    r |= SetStr(HKEY_CURRENT_USER, kPageKey + kInproc, L"ThreadingModel", L"Both");
    r |= SetStr(HKEY_CURRENT_USER, kAboutKey, nullptr, g_Templates[2].m_Name);
    r |= SetStr(HKEY_CURRENT_USER, kAboutKey + kInproc, nullptr, path);
    r |= SetStr(HKEY_CURRENT_USER, kAboutKey + kInproc, L"ThreadingModel", L"Both");
    const std::wstring inst = kCatKey + kInstance + L"\\" + GuidStr(CLSID_PushMpcFilter);
    r |= SetStr(HKEY_CURRENT_USER, inst, L"FriendlyName", kFilterName);
    r |= SetStr(HKEY_CURRENT_USER, inst, L"CLSID", GuidStr(CLSID_PushMpcFilter));
    return r ? HRESULT_FROM_WIN32(r) : S_OK;
}

static HRESULT UnregisterImpl()
{
    RegDeleteTreeW(HKEY_CURRENT_USER, kClsKey.c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, kPageKey.c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, kAboutKey.c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, (kCatKey + kInstance + L"\\" + GuidStr(CLSID_PushMpcFilter)).c_str());
    // the per-user category keys did not exist before the registration: remove them when empty
    RegDeleteKeyW(HKEY_CURRENT_USER, (kCatKey + kInstance).c_str());
    RegDeleteKeyW(HKEY_CURRENT_USER, kCatKey.c_str());
    return S_OK;
}

extern "C" BOOL WINAPI DllEntryPoint(HINSTANCE, ULONG, LPVOID);
BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID r) { return DllEntryPoint(h, reason, r); }
