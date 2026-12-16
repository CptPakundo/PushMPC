// The filter as Windows sees it: its registration (per user), the COM class table, the rundll32 entry points for the installer, and the DLL's exports.
#include "routes/dshow/src/filter.h"
#include "routes/dshow/src/ids.h"
#include "routes/dshow/src/pages.h"
#include "routes/dshow/src/version.h"
#include "routes/dshow/src/PushMpcShows.h"
#include "routes/dshow/src/page_status.h"
#include <iterator>

// PushMpcFilter.ax: the PushMPC DirectShow filter (design and measurements: docs in the repository).
//
//   LAV Video (NV12/P010) -> [this filter] -> stock MPC Video Renderer (D3D11 mode)
//
// Processed mode (MPC-VR in D3D11 mode downstream, NVIDIA, pushcore usable):
// - The filter creates its own D3D11 device and hands it to MPC-VR (ID3D11DecoderConfiguration::ActivateD3D11Decoding,
//   LAV's handshake). Output samples are IMediaSampleD3D11 textures from the filter's own allocator: BGRA (SDR) or
//   Y410 (HDR10: PushFPS's R10G10B10A2 PQ BT.2020 converted to Y'CbCr BT.2020 on the GPU, colour info in the media
//   type, the source's HDR side data on the samples), so MPC-VR does its own HDR passthrough or tone mapping.
// - Input frames are uploaded into a dynamic texture and submitted to pushcore (PushFPS's VSR + VFG). A copier thread
//   draws pushcore's outputs into the sample textures; a deliverer thread calls Deliver shortly before each frame's
//   time (stock MPC-VR then presents at once; see DelivererLoop), drops late generated frames and runs the frame
//   generation admission (PushMPC M2c).
// - While pushcore opens or reloads, the source frames are converted and delivered at the source rate.
// - The output size and format follow pushcore (dynamic media type change on the sample, QueryAccept first).
// Pass-through: anything else (not NVIDIA, pushcore missing/version skew, switch off, interlaced, Dolby Vision profile 5
// without pushcore's conversion, another renderer) connects in the source format and copies the frames through; at run
// time a fault switches to the source format on D3D11 samples. The reason is in the log, the property page and the
// status line. Dolby Vision 7 / 8 and HDR10+ are processed through their HDR10 (or HLG) base layer; profile 5 is
// converted per frame by pushcore.

// the multiplier cap has one source (VFG16 track): pushcore's PUSHCORE_MAX_MULTIPLIER; the filter's settings and Auto follow it
static_assert(pm::kMaxSmoother == int(PUSHCORE_MAX_MULTIPLIER), "kMaxSmoother (PushMpcSettings.h) must equal PUSHCORE_MAX_MULTIPLIER (pushcore_abi.h)");

CUnknown* WINAPI CPushMpcFilter::CreateInstance(LPUNKNOWN pUnk, HRESULT* phr)
{
    auto* f = new CPushMpcFilter(pUnk, phr);
    if (!f) *phr = E_OUTOFMEMORY;
    return f;
}
CPushMpcFilter::CPushMpcFilter(LPUNKNOWN pUnk, HRESULT* phr) : CTransformFilter(NAME("PushMpcFilter"), pUnk, CLSID_PushMpcFilter)
{
    const pm::Settings u = m_appliedSettings.Take(UserSettings());   // S36: the owner starts from the create read; S37: ONE read for the owner, m_cfg and the line below
    m_cfg = ReadConfig(u);
    m_hWake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    m_hLease = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    m_hSubmit = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    m_hTimer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!m_hTimer) m_hTimer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    Log(std::format("filter {} created ({}); settings: enable {}, Auto preset {}, smoother {}, sharper {}, Neural Rendering {}, SDR to HDR {}, FG quality {}, upscale to {}, Neural Rendering Custom strength {}, "
        "upscale style {}, deband {} ({}), upscaler {}{}; HDR {}, lead {}, admission {}; built-in Auto policies {}",
        PUSHMPC_VERSION_STR, (void*)this, m_cfg.enable, u.preset, Narrow(pm::ChoiceStr(u.smoother)), Narrow(pm::ChoiceStr(u.sharper)),
        Narrow(pm::NrPageLabel(pm::NrPageIndex(u.cleanUp, u.nrPreset))), Narrow(pm::OnOffStr(u.sdrToHdr)), Narrow(pm::FgQualityStr(u.fgQuality)),
        Narrow(pm::TargetStr(u.target)), Narrow(pm::StrengthLabel(u.strength)),
        Narrow(pm::VsrStyleStr(u.vsrStyle)), Narrow(pm::OnOffStr(u.deband)), Narrow(pm::DebandStrengthStr(u.debandStrength)),
        Narrow(pm::UpscalerStr(u.upscaler)), u.upscaler == pm::Upscaler::Auto ? "" : " (pinned)",
        m_cfg.hdrPushFps ? "HDR to SDR by PushMPC (HdrPushFpsToneMap)" : Narrow(std::wstring(L"HDR to SDR ") + pm::HdrToSdrStr(u.hdrToSdr)), m_cfg.leadUs, m_cfg.admission, pm::LadderOrderReport()));
}
CPushMpcFilter::~CPushMpcFilter()
{
    // timed per step (RC1 F7: one close took 9.2 s; the exit helper's line says how long after these steps it ran)
    const int64_t q0 = Qpc();
    ExitMark("filter teardown started");
    m_displays.Stop();   // first: nothing that is joined below may still wait for the display
    StopContent();   // ContentDetect's worker (the image model's thread ends with m_contentModel)
    if (!m_showKey.empty() && pm::CurrentShow() == m_showKey) pm::SetCurrentShow({});   // round 5: no show playing now
    StopThreads();
    CloseScreens();
    if (m_probeHeld) pm::PresentProbe::Release();   // after the deliverer (its only poller) stopped
    const int64_t q1 = Qpc();
    StopWatcher();
    StopAuto();
    const int64_t q2 = Qpc();
    CloseCore();
    if (m_prewarmed && g_prewarmReleaseFn) g_prewarmReleaseFn();   // nothing of the prewarm outlives the filter
    const int64_t q3 = Qpc();
    for (HANDLE h : { m_hWake, m_hLease, m_hSubmit, m_hTimer }) if (h) CloseHandle(h);
    if (m_csv) fclose(m_csv);
    if (m_admCsv) fclose(m_admCsv);
    if (m_gpuCsv) fclose(m_gpuCsv);
    Log(std::format("filter destroyed: teardown {:.1f} ms (threads {:.1f}, watcher + Auto {:.1f}, pushcore {:.1f}, files {:.1f}); the D3D11 objects are released next",
        QpcMs(Qpc() - q0), QpcMs(q1 - q0), QpcMs(q2 - q1), QpcMs(q3 - q2), QpcMs(Qpc() - q3)));
    ExitMark("filter destroyed");
    m_teardownTail.q = Qpc();
    DropDevice();   // inside the tail's time
}
STDMETHODIMP CPushMpcFilter::NonDelegatingQueryInterface(REFIID riid, void** ppv)
{
    if (riid == IID_ISpecifyPropertyPages) return GetInterface(static_cast<ISpecifyPropertyPages*>(this), ppv);
    return CTransformFilter::NonDelegatingQueryInterface(riid, ppv);
}
STDMETHODIMP CPushMpcFilter::GetPages(CAUUID* pPages)
{
    if (!pPages) return E_POINTER;
    pPages->cElems = 2;
    pPages->pElems = (GUID*)CoTaskMemAlloc(2 * sizeof(GUID));
    if (!pPages->pElems) return E_OUTOFMEMORY;
    pPages->pElems[0] = CLSID_PushMpcPage;
    pPages->pElems[1] = CLSID_PushMpcAboutPage;
    return S_OK;
}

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
