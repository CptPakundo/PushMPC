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
#include <streams.h>
#include <initguid.h>
#include <dvdmedia.h>
#include <d3d9.h>
#include <dxva2api.h>
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <shlobj.h>
#include <KnownFolders.h>
#include <mmsystem.h>
#include <avrt.h>
#include <tlhelp32.h>
#include <array>
#include <atomic>
#include <algorithm>
#include <condition_variable>
#include <deque>
#include <format>
#include <map>
#include <set>
#include <type_traits>
#ifndef WM_DPICHANGED_AFTERPARENT
#define WM_DPICHANGED_AFTERPARENT 0x02E3
#endif
#include <utility>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <cmath>
#include <cstdio>
#include <cstring>
#include "ID3DVideoMemoryConfiguration.h"
#include "IMediaSideData.h"
#include "pushmpc/pushcore_abi.h"
#include "pushmpc/unlocks.h"            // T5b: vendor unlocks (off switches, self-test results)
#include "pushmpc/content_detect.h"     // what the picture is (class per shot), interlacing and the frame interval, measured
#include "pushmpc/interlace_verdict.h"  // interlacing and telecine (2:3 pulldown) on the same frames
#include "pushmpc/content_model.h"      // the optional image model behind ContentDetect (pmml, its own thread)
#include "pushmpc/artifact_meter.h"     // compression damage measured in the picture (shadow mode: logged, decides nothing)
#include "resource.h"
#include "version.h"
#include "PushMpcSettings.h"
#include "PushMpcShows.h"
#include "PushMpcAuto.h"
#include "PushMpcOsdText.h"         // P814: the on-screen status text (full names, versions, the change line) and its box layout
#include "PushMpcOsdAtlas.h"        // P814b: the OSD glyph atlas (GDI), shared with the picture tool
#include <commctrl.h>
#include <shellapi.h>
#include <fstream>
#include "PushMpcExtras.h"
#include "PushMpcFastStart.h"
#include "PushMpcLearned.h"         // what Auto keeps between sessions (rules against foreign GPU load)
#include "PushMpcLogs.h"            // old logs go (filter logs and the per-process engine log)
#include "PushMpcPassConvert.h"     // pass-through CPU conversions (YUY2, RGB32) for renderers that refuse NV12 / P010
#include "PushMpcReload.h"          // F-T1: the settings reload on its own thread, bounded, never beside a close
#include "PushMpcAdmission.h"       // round 6: FG admission and a hold compose (HoldExcuse)
#include "PushMpcSideTraceWire.h"    // the per-sample side data trace (PUSHMPC_SIDE_TRACE) and the Dolby Vision RPU rule
#include "PushMpcNrWire.h"          // Neural Rendering's Auto presets: the dials to pushcore, SameGraph's NR part
#include "PushMpcPacing.h"          // P71: the Deliver lead from the window's display, the late rule per pair
#include "PushMpcRouteCost.h"       // the hosts' one reader of the route's measured work (with the mpv engine)
#include <VersionHelpers.h>
#include <IVideoRenderer.h>   // MPC Video Renderer's settings interface (live HDR settings)
#include "../../platform/renderer/mpcvr.h"   // MPC Video Renderer adapter: identity, proven layouts, session-only settings
#include <sstream>
// LAV Video's settings interface (LAVFilters' include/LAVVideoSettings.h, GPL-2.0-or-later): the double-rate
// deinterlacer for a file measured interlaced. The header comes from the pinned LAVFilters tag at configure time
// (scripts/lav-pin.json, -DPUSHMPC_FETCH_LAV=ON in CI); without it the filter keeps stepping aside for such files.
#if __has_include(<LAVVideoSettings.h>)
#include <LAVVideoSettings.h>
#define PM_HAVE_LAV 1
#pragma message("PushMpcFilter: compiled with LAV Video's settings interface (LAVVideoSettings.h): the double-rate deinterlacer path is in")
#else
#define PM_HAVE_LAV 0
#pragma message("PushMpcFilter: compiled WITHOUT LAVVideoSettings.h: interlaced files pass through for the renderer to deinterlace")
#endif

using Microsoft::WRL::ComPtr;

// {798D4EC3-E59C-4A4E-A2EE-C804AEAE04CC}
DEFINE_GUID(CLSID_PushMpcFilter, 0x798d4ec3, 0xe59c, 0x4a4e, 0xa2, 0xee, 0xc8, 0x04, 0xae, 0xae, 0x04, 0xcc);
// {798D4EC4-E59C-4A4E-A2EE-C804AEAE04CC}
DEFINE_GUID(CLSID_PushMpcPage, 0x798d4ec4, 0xe59c, 0x4a4e, 0xa2, 0xee, 0xc8, 0x04, 0xae, 0xae, 0x04, 0xcc);
// {798D4EC5-E59C-4A4E-A2EE-C804AEAE04CC}: the About page
DEFINE_GUID(CLSID_PushMpcAboutPage, 0x798d4ec5, 0xe59c, 0x4a4e, 0xa2, 0xee, 0xc8, 0x04, 0xae, 0xae, 0x04, 0xcc);
DEFINE_GUID(MEDIASUBTYPE_P010_PM, 0x30313050, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71);
DEFINE_GUID(MEDIASUBTYPE_Y410_PM, 0x30313459, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71);
DEFINE_GUID(MEDIASUBTYPE_Y416_PM, 0x36313459, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71);
static const wchar_t* kFilterName = PM_kFilterName_W;   // the names table (version.h)

// ------------------------------------------------------------------------------------------------ small helpers
static int64_t Qpc() { LARGE_INTEGER v; QueryPerformanceCounter(&v); return v.QuadPart; }
static double QpcFreq() { static const double f = [] { LARGE_INTEGER q; QueryPerformanceFrequency(&q); return double(q.QuadPart); }(); return f; }
static double QpcMs(int64_t v) { return double(v) * 1000.0 / QpcFreq(); }
// P374: the FG admission's held-on-time exemption (pm::AdmissionLateGenerated) is the default (P298 r8 on-screen runs);
// PUSHMPC_TEST_HOLD_EXEMPT=0 restores the old rule. Both counts are logged either way.
static bool HoldExempt() { static const bool on = pm::HoldExemptFromEnv(std::getenv("PUSHMPC_TEST_HOLD_EXEMPT")); return on; }
// P504 TEST ONLY (PushMpcAdmission.h LateLoadFromEnv): PUSHMPC_TEST_LATE_LOAD counts a share of generated frames late in a time window
static const pm::LateLoadCfg& LateLoad() { static const pm::LateLoadCfg c = pm::LateLoadFromEnv(std::getenv("PUSHMPC_TEST_LATE_LOAD")); return c; }

static std::string Narrow(const std::wstring& w)
{
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}
static std::wstring Widen(const std::string& s)
{
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), w.data(), n);
    return w;
}
static bool FileExists(const std::wstring& p) { const DWORD a = GetFileAttributesW(p.c_str()); return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY); }
static bool DirExists(const std::wstring& p) { const DWORD a = GetFileAttributesW(p.c_str()); return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY); }
static std::wstring TrimSlashes(std::wstring s) { while (!s.empty() && (s.back() == L'\\' || s.back() == L'/')) s.pop_back(); return s; }
static std::wstring ParentDir(const std::wstring& p) { const auto i = p.find_last_of(L"\\/"); return i == std::wstring::npos ? std::wstring() : p.substr(0, i); }
static bool ValidPushFpsFolder(const std::wstring& d) { return !d.empty() && FileExists(d + L"\\PushFPS.exe") && DirExists(d + L"\\shaders"); }
static std::wstring Version3(const std::wstring& v)
{
    int a = 0, b = 0, c = 0;
    if (swscanf_s(v.c_str(), L"%d.%d.%d", &a, &b, &c) >= 2) return std::format(L"{}.{}.{}", a, b, c);
    return v;
}
static std::wstring LocalAppData()
{
    PWSTR p = nullptr;
    std::wstring d;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p)) && p) { d = p; CoTaskMemFree(p); }
    return d;
}

// ------------------------------------------------------------------------------------------------ log
// Old logs go: PushMpcLogs.h (the filter's own files, the last 20 sessions within 50 MB; the engine log too since F-T1)
static void PruneLogs(const std::wstring& dir) { pm::logs::PruneLogs(dir); }
static std::wstring LogDir()
{
    static const std::wstring dir = [] {
        std::wstring d = LocalAppData();
        if (d.empty()) d = L"C:\\Temp";
        d = pm::DataRootWin(d); CreateDirectoryW(d.c_str(), nullptr);
        d += L"\\logs"; CreateDirectoryW(d.c_str(), nullptr);
        PruneLogs(d);
        return d;
    }();
    return dir;
}
static std::wstring Stamp()
{
    SYSTEMTIME st; GetLocalTime(&st);
    return std::format(L"{:04}{:02}{:02}-{:02}{:02}{:02}-{}", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, GetCurrentProcessId());
}
static std::mutex g_logLock;
static FILE* g_log = nullptr;
static void Log(const std::string& s)
{
    std::lock_guard<std::mutex> lk(g_logLock);
    if (!g_log) {
        const std::wstring path = LogDir() + L"\\filter-" + Stamp() + L".log";
        g_log = _wfsopen(path.c_str(), L"a", _SH_DENYWR);
    }
    if (!g_log) return;
    SYSTEMTIME st; GetLocalTime(&st);
    fprintf(g_log, "%02d:%02d:%02d.%03d [%lu] qpc %.3f %s\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, GetCurrentThreadId(), QpcMs(Qpc()), s.c_str());
    fflush(g_log);
}
static void LogW(const std::wstring& s) { Log(Narrow(s)); }

// PushMpcExit.dll (next to this .ax): (re)loaded after every pushcore open so that it is initialised after pushcore,
// NGX and CUDA, and its DLL_PROCESS_DETACH runs before theirs at process exit, where it ends the process without
// the NGX shutdown that runs from the NGX DLLs' detach (see src/PushMpcExit.cpp). Unload + load moves it to the end
// of the loader's initialisation order; nothing else loads it.
using ExitMarkFn = void (*)(const char*);
static std::atomic<ExitMarkFn> g_exitMark = nullptr;
static std::mutex g_exitLock;   // the helper is unloaded and loaded again here: ExitMark takes it too
static void ArmExitHelper(const char* why = "loaded after pushcore and NGX")
{
    std::lock_guard<std::mutex> lk(g_exitLock);
    g_exitMark = nullptr;
    wchar_t self[MAX_PATH] = {};
    GetModuleFileNameW(g_hInst, self, MAX_PATH);
    std::wstring path = self;
    path = path.substr(0, path.find_last_of(L'\\') + 1) + L"PushMpcExit.dll";
    for (int i = 0; i < 16; i++) { HMODULE h = GetModuleHandleW(path.c_str()); if (!h) break; FreeLibrary(h); }
    HMODULE h = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!h) { Log(std::format("exit helper {} not loaded (error {}): an exit with the warm NGX cache alive runs NGX's own shutdown", Narrow(path), GetLastError())); return; }
    using SetLogFn = void (*)(const wchar_t*);
    if (auto f = reinterpret_cast<SetLogFn>(GetProcAddress(h, "PushMpcExit_SetLog")))
        f((LogDir() + std::format(L"\\filter-exit-{}.log", GetCurrentProcessId())).c_str());
    g_exitMark.store(reinterpret_cast<ExitMarkFn>(GetProcAddress(h, "PushMpcExit_Mark")));
    Log(std::format("exit helper armed ({})", why));
}
static bool ExitHelperArmed() { std::lock_guard<std::mutex> lk(g_exitLock); return g_exitMark.load() != nullptr; }
// the exit helper's timeline (F7): the last teardown step it is told about goes into its exit line ("N ms after ...")
static void ExitMark(const char* what)
{
    std::lock_guard<std::mutex> lk(g_exitLock);
    if (auto f = g_exitMark.load()) f(what);
}

// RC2 F2: slow closes with the DLSS-G fallback (one 10.3-s close ended by MPC-HC's 0xDEADBEEF watchdog with no line after
// "pushcore closed"; one 6.8-s close with 4.35 s between "filter members released" and the exit helper). Neither
// reproduced in 15 later closes, so a stuck close now explains itself: a watchdog thread, started when the input pin
// disconnects, samples the stack of the thread doing the teardown when it is not done after 3, 6 and 9 s, and, when
// the player window is gone 2.5 s after the teardown but the process still lives (a slow exit before the exit helper),
// the stack of the player's UI thread. Sampling: suspend, walk with the x64 unwind data (RtlVirtualUnwind; no
// allocation or lock while suspended), resume, then name the frames (module + offset) and log them.
static int WalkStackNoAlloc(HANDLE th, DWORD64* pcs, int max)
{
    int n = 0;
    __try {
        CONTEXT c = {}; c.ContextFlags = CONTEXT_FULL;
        if (!GetThreadContext(th, &c)) return 0;
        for (; n < max && c.Rip; ++n) {
            pcs[n] = c.Rip;
            DWORD64 base = 0;
            PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(c.Rip, &base, nullptr);
            if (!rf) { if (!c.Rsp) { ++n; break; } c.Rip = *reinterpret_cast<DWORD64*>(c.Rsp); c.Rsp += 8; continue; }   // leaf
            PVOID hd = nullptr; DWORD64 ef = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, rf, &c, &hd, &ef, nullptr);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return n;
}
static std::string SampleThreadStack(DWORD tid)
{
    HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tid);
    if (!th) return std::format("(thread {} not opened: error {})", tid, GetLastError());
    DWORD64 pcs[40] = {};
    int n = 0;
    if (SuspendThread(th) != DWORD(-1)) { n = WalkStackNoAlloc(th, pcs, 40); ResumeThread(th); }
    CloseHandle(th);
    std::string out;
    for (int i = 0; i < n; ++i) {
        HMODULE m = nullptr; wchar_t path[MAX_PATH] = {};
        std::string name = "?";
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(pcs[i]), &m) && m
            && GetModuleFileNameW(m, path, MAX_PATH)) {
            std::wstring w = path; w = w.substr(w.find_last_of(L'\\') + 1); name = Narrow(w);
        }
        out += std::format("{}{}+0x{:X}", i ? " < " : "", name, m ? pcs[i] - reinterpret_cast<DWORD64>(m) : pcs[i]);
    }
    return out.empty() ? std::string("(no frames)") : out;
}
struct TeardownWatch { HANDLE done = nullptr; DWORD tid = 0; HMODULE self = nullptr; };
static std::string DescribePhase(PushCore* c);   // pushcore's step (pushcore_debugPhase), below
// the thread that owns the process's loader lock now (0 = free): PEB->LoaderLock (x64 offset 0x110), a CRITICAL_SECTION
static DWORD LoaderLockOwner()
{
    __try {
        const auto* peb = reinterpret_cast<const BYTE*>(__readgsqword(0x60));   // TEB->ProcessEnvironmentBlock (x64)
        const auto* cs = *reinterpret_cast<RTL_CRITICAL_SECTION* const*>(peb + 0x110);
        return cs ? DWORD(ULONG_PTR(cs->OwningThread)) : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}
static HANDLE StartTeardownWatch()
{
    auto* w = new TeardownWatch;
    w->done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    w->tid = GetCurrentThreadId();
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&StartTeardownWatch), &w->self);   // the .ax stays loaded while it runs
    HANDLE mine = nullptr;
    DuplicateHandle(GetCurrentProcess(), w->done, GetCurrentProcess(), &mine, 0, FALSE, DUPLICATE_SAME_ACCESS);
    HANDLE th = CreateThread(nullptr, 0, [](LPVOID p) -> DWORD {
        auto* w = static_cast<TeardownWatch*>(p);
        const int64_t q0 = Qpc();
        bool done = false;
        for (int i = 1; i <= 3 && !done; ++i) {
            done = WaitForSingleObject(w->done, 3000) == WAIT_OBJECT_0;
            if (!done) Log(std::format("teardown watchdog: not done {:.0f} ms after the input disconnect; teardown thread {} at {}", QpcMs(Qpc() - q0), w->tid, SampleThreadStack(w->tid)));
        }
        // F-T1 follow-up: after the teardown the player may still not exit (one run: 8.7 s, ending when a detached pushcore
        // close ended); up to 5 samples 2.5 s apart while its window is hidden or gone: the UI thread, the teardown (graph)
        // thread, the loader lock's owner, our pushcore work on threads of its own and pushcore's graph lock
        for (int n = 0; n < 5 && done && WaitForSingleObject(w->done, 0) == WAIT_OBJECT_0; ++n) {
            Sleep(2500);
            HWND wnd = pm::PlayerWindow();
            if (wnd && IsWindowVisible(wnd)) break;   // still playing (another file): not an exit
            {
                // the player is closing (its window gone or hidden) but the process still runs: where its threads are
                DWORD ui = wnd ? GetWindowThreadProcessId(wnd, nullptr) : 0;
                if (!ui) {   // the window is destroyed: the process's first thread (the UI thread of MFC players)
                    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0); THREADENTRY32 te = { sizeof(te) };
                    FILETIME best = { 0xFFFFFFFF, 0x7FFFFFFF };
                    for (BOOL ok = snap != INVALID_HANDLE_VALUE && Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
                        if (te.th32OwnerProcessID != GetCurrentProcessId() || te.th32ThreadID == GetCurrentThreadId()) continue;
                        HANDLE t = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, te.th32ThreadID); FILETIME c, e, k, u;
                        if (t && GetThreadTimes(t, &c, &e, &k, &u) && CompareFileTime(&c, &best) < 0) { best = c; ui = te.th32ThreadID; }
                        if (t) CloseHandle(t);
                    }
                    if (snap != INVALID_HANDLE_VALUE) CloseHandle(snap);
                }
                const DWORD ll = LoaderLockOwner();
                Log(std::format("exit watchdog: the player window is {} {:.1f} s after the teardown and the process still runs; UI thread {} at {}; teardown thread {} at {}; "
                                "loader lock: {}; our pushcore work: {} close(s), {} reload(s) {}; pushcore graph lock: {}",
                                wnd ? "hidden" : "gone", 2.5 * (n + 1), ui, ui ? SampleThreadStack(ui) : std::string("(not found)"), w->tid, SampleThreadStack(w->tid),
                                ll ? std::format("thread {}{}", ll, ll == ui ? " (the UI thread)" : ll == w->tid ? " (the teardown thread)" : "") : std::string("free"),
                                pm::reload::Busy().Closes(), pm::reload::Busy().Reloads(), pm::reload::Busy().Threads(), DescribePhase(nullptr)));
                if (pm::reload::Busy().Idle() && n >= 1) break;   // nothing of ours runs: two samples are enough
            }
        }
        CloseHandle(w->done);
        HMODULE self = w->self; delete w;
        if (self) FreeLibraryAndExitThread(self, 0);
        return 0;
    }, w, 0, nullptr);
    if (th) CloseHandle(th);
    else { if (w->self) FreeLibrary(w->self); CloseHandle(w->done); delete w; if (mine) CloseHandle(mine); return nullptr; }
    return mine;
}

// status for the property page (one process, one DLL): the latest filter's state, refreshed about once a second
struct PageStatus {
    std::wstring state = std::wstring(L"Not used yet in this ") + pm::HostName() + L" session.";
    std::wstring live;                                   // fps, GPU time, display, drops
    std::wstring smoother, sharper, cleanUp, sdrToHdr;   // "Now: ..." notes
    std::wstring deband;                                 // Advanced: "Deband now: ..."
};
static std::mutex g_statusLock;
// files this MPC-HC process found interlaced (CheckInterlace): their next connection is the source format
static std::mutex g_ilLock;
static std::set<std::wstring> g_interlacedFiles;
static std::set<std::wstring> g_telecineFiles;     // measured telecine (2:3 pulldown): passed through, never LAV-deinterlaced
static PageStatus g_page;
static std::atomic<uint32_t> g_reloadSerial = 0;   // forced rebuild (debug)
static std::atomic<uint32_t> g_settingsSerial = 0; // the page saved new settings: re-read them now
// Round 2 (F8): the NGX core key of the graph that last held pushcore's process-wide warm cache. PushFPS's
// NgxCoreCache::Key is device + runtime folder (fixed within a process) + FG on + FG backend + multiplier; a graph
// with another key closes the warm core (NGX Shutdown + Init: ~2 s of a cold 2.6-s open).
struct NgxKey { bool fg = false; uint32_t backend = 0; uint32_t mult = 1; bool operator==(const NgxKey&) const = default; };
static NgxKey NgxKeyOf(const PushCoreSettings& p) { const bool fg = p.multiplier > 1 && p.fgBackend == PUSHCORE_FG_DLSSG; return { fg, fg ? p.fgBackend : 0u, fg ? p.multiplier : 1u }; }   // as pushcore: only DLSS-G keys the NGX core
static std::mutex g_ngxLock;
static NgxKey g_lastNgx;
static bool g_haveNgx = false;
static pm::Gpu g_gpu;            // the GPU the last filter runs on (the page greys out what it cannot run); g_statusLock
static bool g_gpuKnown = false;
static void SetStatus(const std::wstring& s) { { std::lock_guard<std::mutex> lk(g_statusLock); g_page.state = s; } LogW(L"status: " + s); }
static void SetLive(const std::wstring& s) { std::lock_guard<std::mutex> lk(g_statusLock); g_page.live = s; }
static void SetNotes(const std::wstring& a, const std::wstring& b, const std::wstring& c, const std::wstring& d, const std::wstring& e = {})
{
    std::lock_guard<std::mutex> lk(g_statusLock);
    g_page.smoother = a; g_page.sharper = b; g_page.cleanUp = c; g_page.sdrToHdr = d; g_page.deband = e;
}
static PageStatus PageSnapshot() { std::lock_guard<std::mutex> lk(g_statusLock); return g_page; }

// ------------------------------------------------------------------------------------------------ config
// User settings: HKCU\Software\PushMPC (PushMpcSettings.h). Debug and test values: HKCU\Software\PushMPC\Filter
// (absent = default); every value can also be overridden for one process with the environment variable
// PUSHMPC_FILTER_<NAME> (tests).
static std::wstring FilterKey() { return pm::RegKey(pm::names::kRegSubFilter); }
struct Config {
    pm::Settings user;         // HKCU\Software\PushMPC
    bool enable = true;        // user.enable (PUSHMPC_FILTER_Enable overrides it for tests)
    bool hdrPushFps = false;   // HdrPushFpsToneMap (debug): PushMPC (PushFPS) tone-maps HDR to SDR (BGRA) whatever HdrToSdr Auto says
    int leadUs = -1;           // LeadUs: Deliver this long before the frame's time; -1 = auto (half a refresh period - 0.4 ms)
    bool admission = true, watch = true, frameLog = true, preroll = true, reopenOnLost = true, warmCache = true; // WarmCache 0 moves the NGX release into the graph teardown (3-5 s, MPC-HC watchdog): see "Fixes"
    std::wstring runtimeRoot;  // RuntimeRoot: the runtime folder (default %LOCALAPPDATA%\PushMPC\runtime)
    std::wstring coreFolder;   // CoreFolder: pushcore.dll and shaders (default %LOCALAPPDATA%\PushMPC\core)
    std::wstring folder;       // PushFpsFolder (developer): run on a PushFPS folder as the runtime root (its own shaders)
    std::wstring dataDir;      // DataDir (developer): use a PushFPS chain session instead of PushMPC's settings
    int simulateLostSec = 0, simulateLostMode = 1;
    int fullOpenDelayMs = 700;   // FullOpenDelayMs: quick start, the full graph opens this long after the quick one
    int simulateNoOutputSec = 0; // debug SimulateNoOutput: the copier stops taking pushcore's frames this long after activation (tests the no-output guard)
    int reloadTimeoutMs = 0;     // debug ReloadTimeoutMs: the settings reload's bound instead of 20 s (e.g. 200: every rebuild is taken over late)
    std::wstring forceFallback; // debug: pass-through with this reason
    bool forceP010 = false;     // debug ForceP010: skip Y416/Y410 (tests the P010 HDR output)
    bool skipY416 = false;      // debug SkipY416: no Y416 at all
    bool skipManifest = false;  // debug SkipManifestCheck: do not check the runtime manifest
    bool itmBypass = false;     // debug ItmBypass: SDR to HDR by the plain 203 cd/m2 mapping (A/B timing of the curve)
    bool prewarm = true;        // Prewarm 0: no pushcore_prewarm at the input connection (fast start)
    bool quickStart = true;     // QuickStart 0: no quick-start graph while the full one opens (fast start)
    bool seamlessReload = true; // SeamlessReload 0 (debug): a mid-play settings rebuild tears the graph down (source frames meanwhile) instead of the swap
    // QuickVsr 1 (debug, for A/B only): the quick graph upscales with the driver's RTX VSR through the D3D11 video processor.
    // Ships off (round 10, the user's "Use NIS"): NVIDIA Image Scaling, the flash protection on; the full graph's RTX VSR
    // takes over at the handover. Window 3 (-Step mpcstart, 1992338): the median of the generated frames dropped late in the
    // quick phase per 0.5 s was 0.0 % with NIS against 6.7 / 10.5 % with the driver's RTX VSR, both with the flash test on.
    bool quickVsr = false;
    bool paceWarmup = true;     // PaceWarmup 0: the source frames shown during the open are taken as fast as the decoder sends them
    // QuickTransients 0: TEST ONLY (the start-up A/B, harness -Step mpcqt): the quick graph opens without the live flash /
    // impact hold (PUSHCORE_HOLD_LIVE_TRANSIENTS), the full graph keeps it. Ships on: the full graph's holds pass unchanged
    // (the protection itself is off unless Flash protection is On, P51).
    bool quickTransients = true;
};
static bool EnvStr(const wchar_t* name, std::wstring& out)
{
    wchar_t buf[1024];
    const std::wstring n = std::wstring(L"PUSHMPC_FILTER_") + name;
    const DWORD r = GetEnvironmentVariableW(n.c_str(), buf, 1024);
    if (r == 0 || r >= 1024) return false;
    out = buf;
    return true;
}
// P293: when the parked quick graph is released: PUSHMPC_PARKED_RELEASE = retire (default: right after the swap's retire) |
// quiet (only at a quiet moment: pause, seek, file close, low video memory, device loss). Read once.
static bool ParkedReleaseQuiet()
{
    static const bool q = [] {
        wchar_t b[32]; const DWORD r = GetEnvironmentVariableW(L"PUSHMPC_PARKED_RELEASE", b, 32);
        return r > 0 && r < 32 && _wcsicmp(b, L"quiet") == 0; }();
    return q;
}
static void ReadDw(HKEY k, const wchar_t* name, int& v)
{
    DWORD d = 0, sz = sizeof(d), type = 0;
    if (k && RegQueryValueExW(k, name, nullptr, &type, (BYTE*)&d, &sz) == ERROR_SUCCESS && type == REG_DWORD) v = int(d);
    std::wstring e;
    if (EnvStr(name, e)) v = _wtoi(e.c_str());
}
static void ReadB(HKEY k, const wchar_t* name, bool& v) { int i = v ? 1 : 0; ReadDw(k, name, i); v = i != 0; }
static void ReadS(HKEY k, const wchar_t* name, std::wstring& v)
{
    wchar_t buf[1024] = {};
    DWORD sz = sizeof(buf) - 2, type = 0;
    if (k && RegQueryValueExW(k, name, nullptr, &type, (BYTE*)buf, &sz) == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ)) v = buf;
    std::wstring e;
    if (EnvStr(name, e)) v = e;
}
static Config ReadConfig()
{
    Config c;
    c.user = pm::LoadSettings();
    c.enable = c.user.enable;
    c.frameLog = c.user.frameLog;
    HKEY k = nullptr;
    RegOpenKeyExW(HKEY_CURRENT_USER, FilterKey().c_str(), 0, KEY_READ, &k);
    { std::wstring e; if (EnvStr(L"Enable", e)) c.enable = _wtoi(e.c_str()) != 0; }
    // HdrPushFpsToneMap: PushFPS's SDR tone map now encodes for the SDR display's 2.2 (was piecewise sRGB, retired then on
    // 2026-11-23); the user setting HdrToSdr (Auto | Player | PushMPC) picks the route, this forces PushMPC's for A/B runs
    ReadB(k, L"HdrPushFpsToneMap", c.hdrPushFps);
    ReadDw(k, L"LeadUs", c.leadUs);
    ReadB(k, L"Admission", c.admission);
    ReadB(k, L"WatchSettings", c.watch);
    { std::wstring e; if (EnvStr(L"FrameLog", e)) c.frameLog = _wtoi(e.c_str()) != 0; }
    ReadB(k, L"PrerollLead", c.preroll);
    ReadB(k, L"ReopenOnDeviceLost", c.reopenOnLost);
    ReadB(k, L"WarmCache", c.warmCache);
    ReadB(k, L"Prewarm", c.prewarm);
    ReadB(k, L"QuickStart", c.quickStart);
    ReadB(k, L"SeamlessReload", c.seamlessReload);
    ReadB(k, L"QuickVsr", c.quickVsr);
    ReadB(k, L"PaceWarmup", c.paceWarmup);
    ReadB(k, L"QuickTransients", c.quickTransients);
    ReadS(k, L"RuntimeRoot", c.runtimeRoot);
    ReadS(k, L"CoreFolder", c.coreFolder);
    ReadS(k, L"PushFpsFolder", c.folder);
    ReadS(k, L"DataDir", c.dataDir);
    ReadDw(k, L"SimulateDeviceLost", c.simulateLostSec);
    ReadDw(k, L"SimulateNoOutput", c.simulateNoOutputSec);
    ReadDw(k, L"ReloadTimeoutMs", c.reloadTimeoutMs);
    ReadDw(k, L"FullOpenDelayMs", c.fullOpenDelayMs);
    ReadDw(k, L"SimulateDeviceLostMode", c.simulateLostMode);
    ReadS(k, L"ForceFallback", c.forceFallback);
    ReadB(k, L"ForceP010", c.forceP010);
    ReadB(k, L"SkipY416", c.skipY416);
    ReadB(k, L"SkipManifestCheck", c.skipManifest);
    ReadB(k, L"ItmBypass", c.itmBypass);
    if (k) RegCloseKey(k);
    return c;
}

// ------------------------------------------------------------------------------------------------ runtime (as the fork, PushFps.cpp)
static std::wstring FileVersionString(const std::wstring& path, const wchar_t* keyName)
{
    DWORD dummy = 0;
    const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &dummy);
    if (!size) return {};
    std::vector<BYTE> buf(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, buf.data())) return {};
    if (!keyName) {
        for (const wchar_t* k : { L"ProductVersion", L"FileVersion" }) {
            const std::wstring v = FileVersionString(path, k);
            if (!v.empty()) return v;
        }
        return {};
    }
    struct LangCp { WORD lang, cp; };
    LangCp* tr = nullptr;
    UINT trLen = 0;
    std::vector<std::wstring> blocks;
    if (VerQueryValueW(buf.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void**>(&tr), &trLen) && tr) {
        for (UINT i = 0; i < trLen / sizeof(LangCp); ++i) blocks.push_back(std::format(L"{:04x}{:04x}", tr[i].lang, tr[i].cp));
    }
    blocks.push_back(L"040904b0");
    for (const auto& b : blocks) {
        wchar_t* val = nullptr;
        UINT len = 0;
        const std::wstring q = L"\\StringFileInfo\\" + b + L"\\" + keyName;
        if (VerQueryValueW(buf.data(), q.c_str(), reinterpret_cast<void**>(&val), &len) && val && len) return val;
    }
    return {};
}
static std::wstring RegStr(HKEY root, const std::wstring& key, const wchar_t* name, REGSAM view)
{
    wchar_t buf[MAX_PATH] = {};
    DWORD sz = sizeof(buf);
    if (RegGetValueW(root, key.c_str(), name, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | (view == KEY_WOW64_32KEY ? RRF_SUBKEY_WOW6432KEY : view == KEY_WOW64_64KEY ? RRF_SUBKEY_WOW6464KEY : 0),
            nullptr, buf, &sz) != ERROR_SUCCESS) return {};
    return buf;
}
static std::wstring DetectInstalledPushFps(std::wstring* how)
{
    const struct { HKEY root; REGSAM view; const wchar_t* name; } keys[] = {
        { HKEY_CURRENT_USER, 0, L"HKCU uninstall key" },
        { HKEY_LOCAL_MACHINE, KEY_WOW64_64KEY, L"HKLM uninstall key" },
        { HKEY_LOCAL_MACHINE, KEY_WOW64_32KEY, L"HKLM (32-bit) uninstall key" },
    };
    const std::wstring un = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall";
    for (const auto& k : keys) {
        HKEY h = nullptr;
        if (RegOpenKeyExW(k.root, un.c_str(), 0, KEY_READ | k.view, &h) != ERROR_SUCCESS) continue;
        for (DWORD i = 0;; ++i) {
            wchar_t sub[256] = {};
            DWORD subLen = 256;
            if (RegEnumKeyExW(h, i, sub, &subLen, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
            const std::wstring sk = un + L"\\" + sub;
            const std::wstring name = RegStr(k.root, sk, L"DisplayName", k.view);
            if (_wcsnicmp(name.c_str(), L"PushFPS", 7) != 0) continue;
            for (const wchar_t* v : { L"InstallLocation", L"DisplayIcon" }) {
                std::wstring s = RegStr(k.root, sk, v, k.view);
                if (s.empty()) continue;
                s.erase(std::remove(s.begin(), s.end(), L'"'), s.end());
                if (const auto comma = s.find(L','); comma != std::wstring::npos) s.resize(comma);
                if (s.size() > 4 && _wcsicmp(s.c_str() + s.size() - 4, L".exe") == 0) s = ParentDir(s);
                s = TrimSlashes(s);
                if (ValidPushFpsFolder(s)) { if (how) *how = std::format(L"{} \"{}\"", k.name, name); RegCloseKey(h); return s; }
            }
        }
        RegCloseKey(h);
    }
    for (HKEY root : { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE }) {
        std::wstring s = RegStr(root, L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\PushFPS.exe", nullptr, 0);
        if (s.empty()) continue;
        s.erase(std::remove(s.begin(), s.end(), L'"'), s.end());
        s = ParentDir(s);
        if (ValidPushFpsFolder(s)) { if (how) *how = L"App Paths"; return s; }
    }
    PWSTR p = nullptr;
    std::wstring def;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_UserProgramFiles, 0, nullptr, &p)) && p) { def = std::wstring(p) + L"\\PushFPS"; CoTaskMemFree(p); }
    if (ValidPushFpsFolder(def)) { if (how) *how = L"default install path"; return def; }
    if (how) *how = L"not found (no uninstall entry, no App Paths entry, nothing in " + def + L")";
    return {};
}
// The deployed layout (pushmpc-install.ps1), one versioned component per folder, each with a manifest.txt:
//   %LOCALAPPDATA%\PushMPC\filter\   PushMpcFilter.ax, PushMpcExit.dll
//   %LOCALAPPDATA%\PushMPC\core\     pushcore.dll, shaders\*.dxil (built from the engine named in its manifest)
//   %LOCALAPPDATA%\PushMPC\runtime\  the subset of Veyra's official runtime package (FFmpeg, NVIDIA components)
// manifest.txt: "key=value" lines (component, version, engine, engine-version, requires-runtime, package, package-sha256, ...), then one
// "file <sha256> <size> <relative path>" line per file. Here only presence and size are checked (a full hash check of
// ~0.5 GB is the installer's "status"); core's requires-runtime must equal the runtime's version.
struct Manifest {
    std::map<std::wstring, std::wstring> kv;
    struct File { std::wstring sha, rel; uint64_t size = 0; };
    std::vector<File> files;
    bool ok = false;
    std::wstring Get(const wchar_t* k) const { auto it = kv.find(k); return it == kv.end() ? std::wstring() : it->second; }
};
static Manifest ReadManifest(const std::wstring& dir)
{
    Manifest m;
    std::ifstream f(dir + L"\\manifest.txt");
    if (!f) return m;
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() >= 3 && (unsigned char)line[0] == 0xEF) line.erase(0, 3); // UTF-8 BOM
        if (line.empty() || line[0] == '#') continue;
        if (line.rfind("file ", 0) == 0) {
            std::istringstream is(line.substr(5));
            Manifest::File fl; std::string sha, rel; uint64_t size = 0;
            is >> sha >> size; std::getline(is, rel);
            while (!rel.empty() && rel[0] == ' ') rel.erase(0, 1);
            fl.sha = Widen(sha); fl.size = size; fl.rel = Widen(rel);
            if (!fl.rel.empty()) m.files.push_back(fl);
        } else if (const auto eq = line.find('='); eq != std::string::npos) {
            m.kv[Widen(line.substr(0, eq))] = Widen(line.substr(eq + 1));
        }
    }
    m.ok = !m.kv.empty();
    return m;
}
// missing or wrong-size files (at most a few named)
static std::wstring CheckManifestFiles(const std::wstring& dir, const Manifest& m)
{
    std::wstring bad; int n = 0;
    for (const auto& f : m.files) {
        WIN32_FILE_ATTRIBUTE_DATA a = {};
        const std::wstring p = dir + L"\\" + f.rel;
        const bool present = GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &a) && !(a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
        const uint64_t size = present ? (uint64_t(a.nFileSizeHigh) << 32) | a.nFileSizeLow : 0;
        if (present && size == f.size) continue;
        if (++n <= 3) bad += (bad.empty() ? L"" : L", ") + f.rel + (present ? L" (size differs)" : L" (missing)");
    }
    if (n > 3) bad += std::format(L" and {} more", n - 3);
    return bad;
}
struct Runtime {
    std::wstring root, shaderDir, corePath, coreFolder, coreVersion, engineName, runtimeVersion, dataDir, source, error;
    std::wstring pushfpsLayer;   // P846: the core manifest's pushfps-layer= (the PushFPS layer inside a Veyra engine), when named
    std::wstring Describe() const
    {
        if (!error.empty()) return error;
        return std::format(L"runtime {} at {} ({}); core {} (engine {}) at {}; settings {}", runtimeVersion, root, source, coreVersion,
            engineName, corePath, dataDir.empty() ? std::wstring(L"PushMPC") : L"PushFPS chain session " + dataDir);
    }
};
static Runtime ResolveRuntime(const Config& cfg)
{
    Runtime rt;
    const std::wstring base = pm::DataRootWin(LocalAppData());
    rt.coreFolder = cfg.coreFolder.empty() ? base + L"\\core" : TrimSlashes(cfg.coreFolder);
    rt.corePath = rt.coreFolder + L"\\pushcore.dll";
    if (!FileExists(rt.corePath)) { rt.error = L"PushMPC's core is not installed (no pushcore.dll in " + rt.coreFolder + L"): run pushmpc-install.ps1 install"; return rt; }
    const Manifest core = ReadManifest(rt.coreFolder);
    rt.coreVersion = core.ok ? core.Get(L"version") : L"(no manifest)";
    // the engine the core is built against: the manifest's engine= ("Veyra x.y.z with PushMPC changes"), else the DLL's
    // EngineName; an older core (manifest pushfps= / PushFPSVersion only) is named as PushFPS x.y.z
    rt.engineName = core.ok ? core.Get(L"engine") : std::wstring();
    rt.pushfpsLayer = core.ok ? core.Get(L"pushfps-layer") : std::wstring();
    if (rt.engineName.empty()) rt.engineName = FileVersionString(rt.corePath, L"EngineName");
    if (rt.engineName.empty()) {
        const std::wstring pf = core.ok ? core.Get(L"pushfps") : Version3(FileVersionString(rt.corePath, L"PushFPSVersion"));
        if (!pf.empty()) rt.engineName = L"PushFPS " + pf;
    }
    rt.dataDir = cfg.dataDir;
    if (!cfg.folder.empty()) {
        // developer route: a PushFPS folder as the root, with its own shaders (no manifest check)
        rt.root = TrimSlashes(cfg.folder);
        if (!ValidPushFpsFolder(rt.root)) { rt.error = L"PushFpsFolder " + rt.root + L" holds no PushFPS (PushFPS.exe and shaders)"; return rt; }
        rt.source = L"PushFpsFolder override";
        rt.runtimeVersion = L"PushFPS " + Version3(FileVersionString(rt.root + L"\\PushFPS.exe", nullptr));
        return rt;
    }
    rt.root = cfg.runtimeRoot.empty() ? base + L"\\runtime" : TrimSlashes(cfg.runtimeRoot);
    rt.source = cfg.runtimeRoot.empty() ? L"default" : L"RuntimeRoot override";
    rt.shaderDir = DirExists(rt.coreFolder + L"\\shaders") ? rt.coreFolder + L"\\shaders" : std::wstring();
    if (rt.shaderDir.empty() && !DirExists(rt.root + L"\\shaders")) { rt.error = L"no shaders in " + rt.coreFolder + L"\\shaders: reinstall PushMPC"; return rt; }
    const Manifest run = ReadManifest(rt.root);
    if (!run.ok) { rt.error = L"PushMPC's runtime is not installed (no manifest.txt in " + rt.root + L"): run pushmpc-install.ps1 install"; return rt; }
    rt.runtimeVersion = run.Get(L"version");
    // a graphics card swapped to the other vendor: the runtime is still the old vendor's package (PushMPC's next update or
    // Setup's Repair installs the right one, pushmpc-install.ps1 Resolve-GpuVendor). One plain log line, no message box.
    if (static std::atomic<bool> said{ false }; !said.exchange(true)) {
        const std::wstring rv = run.Get(L"vendor");
        bool any = false, nv = false, amd = false;
        ComPtr<IDXGIFactory1> f;
        if (!rv.empty() && SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) {
            ComPtr<IDXGIAdapter1> a;
            for (UINT i = 0; SUCCEEDED(f->EnumAdapters1(i, &a)); i++, a.Reset()) {
                DXGI_ADAPTER_DESC1 d = {};
                // known cards only (NVIDIA, AMD, Intel), as pushmpc-install.ps1 Resolve-GpuVendor: a remote or virtual adapter alone says nothing
                if (FAILED(a->GetDesc1(&d)) || (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) || (d.VendorId != 0x10DE && d.VendorId != 0x1002 && d.VendorId != 0x8086)) continue;
                any = true; nv = nv || d.VendorId == 0x10DE; amd = amd || d.VendorId == 0x1002;
            }
        }
        if (any && ((rv == L"NVIDIA" && !nv) || (rv == L"AMD" && nv && !amd)))
            LogW(std::format(L"the installed runtime is the {} package and this PC has no {} graphics card now: PushMPC's next update or a "
                             L"Repair in PushMPC setup installs the {} package", rv, rv, nv ? L"NVIDIA" : L"AMD"));
    }
    // requires-runtime: one version, or several separated by '|' (the NVIDIA and the AMD package of one Veyra release)
    const std::wstring need = core.ok ? core.Get(L"requires-runtime") : std::wstring();
    bool runtimeMatches = need.empty();
    for (size_t p = 0; !runtimeMatches && p <= need.size();) {
        const size_t e = std::min(need.find(L'|', p), need.size());
        if (_wcsicmp(need.substr(p, e - p).c_str(), rt.runtimeVersion.c_str()) == 0) runtimeMatches = true;
        p = e + 1;
    }
    if (!runtimeMatches) {
        rt.error = std::format(L"runtime version skew: the core needs runtime {}, {} has {}: run pushmpc-install.ps1 update", need, rt.root, rt.runtimeVersion);
        return rt;
    }
    if (!cfg.skipManifest) {
        const std::wstring bad = CheckManifestFiles(rt.root, run);
        if (!bad.empty()) { rt.error = L"PushMPC's runtime is incomplete: " + bad + L": run pushmpc-install.ps1 install"; return rt; }
    }
    return rt;
}
// The installed PushFPS (only for "Import my PushFPS settings"; never written to)
static std::wstring PushFpsDataDir()
{
    const std::wstring d = DetectInstalledPushFps(nullptr);
    if (d.empty()) return {};
    const std::wstring data = d + L"\\runtime_local\\user-data-2.0.0";
    return FileExists(data + L"\\chain-session.v1") ? data : std::wstring();
}
static std::mutex g_libLock;
static const PushCoreApi* g_api = nullptr;
static uint32_t g_coreFeatures = 0; // pushcore_features() of the loaded pushcore.dll (0 = an older build)
static uint32_t g_coreFeatures2 = 0; // pushcore_features2() (the second feature word; 0 = an older build)
static std::wstring g_libRoot;
static PushCoreCapabilitiesFn g_capsFn = nullptr;   // pushcore_capabilities (PUSHCORE_FEATURE_FG_METHODS)
static PushCoreFlowBenchFn g_benchFn = nullptr;     // pushcore_pushFlowBench
static PushCorePrewarmFn g_prewarmFn = nullptr;     // pushcore_prewarm (fast start; absent in older cores)
static PushCorePrewarmReleaseFn g_prewarmReleaseFn = nullptr;   // pushcore_prewarmRelease
using PushCoreDebugPhaseFn = int (*)(PushCore*, char*, uint32_t);   // pushcore_debugPhase (F-T1 diagnostics; optional export)
static PushCoreDebugPhaseFn g_phaseFn = nullptr;
// P271: the native upscaler's hand-over at a seamless swap (optional exports, no feature bit; absent = not available: the
// new graph stays on its stand-in upscaler). release on the old graph: 1 released, 0 nothing, <0 error; upgrade on the
// new graph after a release of 1: 1 switched or scheduled, 0 n/a, <0 failed (it stays on the stand-in)
using PushCoreVideoSrFn = int (*)(PushCore*);
static PushCoreVideoSrFn g_releaseSrFn = nullptr;   // pushcore_release_video_sr
static PushCoreVideoSrFn g_upgradeSrFn = nullptr;   // pushcore_upgrade_video_sr
static int (*g_shareSrFn)(int) = nullptr;            // P273: pushcore_video_sr_share_next_open
static int (*g_swapOpenFn)(int) = nullptr;           // P290: pushcore_swap_next_open (the swap's open warms up light)
static PushCorePrewarm2Fn g_prewarm2Fn = nullptr;   // pushcore_prewarm2 (with the NGX core)
static PushCoreDrainFn g_drainFn = nullptr;         // pushcore_drain (PUSHCORE_FEATURE_DRAIN: a reload that drops nothing; absent in older cores)
// pushcore_routeHandover (PUSHCORE_FEATURE_QUICK_GRAPH, round 8: the held-frame route never arms on the quick graph; the
// full graph takes its gate at the handover). Absent in older cores: the quick graph opens without PUSHCORE_FLAG_QUICK_GRAPH
// and arms by its own evidence, as before
static PushCoreRouteHandoverFn g_routeHandoverFn = nullptr;
static const PushCoreApi* LoadApi(const Runtime& rt, std::wstring& err)
{
    std::lock_guard<std::mutex> lk(g_libLock);
    if (g_api) {
        if (!rt.root.empty() && _wcsicmp(g_libRoot.c_str(), rt.root.c_str()) != 0) { err = L"pushcore is already loaded with the runtime root " + g_libRoot; return nullptr; }
        return g_api;
    }
    DLL_DIRECTORY_COOKIE cookie = AddDllDirectory(rt.root.c_str());
    HMODULE h = LoadLibraryExW(rt.corePath.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_USER_DIRS | LOAD_LIBRARY_SEARCH_SYSTEM32);
    const DWORD le = GetLastError();
    if (cookie) RemoveDllDirectory(cookie);
    if (!h) { err = std::format(L"LoadLibraryEx({}) failed, error {}", rt.corePath, le); return nullptr; }
    auto getApi = reinterpret_cast<PushCoreGetApiFn>(GetProcAddress(h, "pushcore_getApi"));
    const PushCoreApi* api = getApi ? getApi(PUSHCORE_ABI_VERSION) : nullptr;
    if (!api || api->structSize < sizeof(PushCoreApi) || !api->submit2 || !api->setSettings || !api->importChainSession) { err = L"pushcore ABI mismatch in " + rt.corePath + L" (the filter and the core must be the same release)"; return nullptr; }
    g_api = api; g_libRoot = rt.root;
    if (auto feat = reinterpret_cast<uint32_t(*)(void)>(GetProcAddress(h, "pushcore_features"))) g_coreFeatures = feat();
    if (auto feat2 = reinterpret_cast<uint32_t(*)(void)>(GetProcAddress(h, "pushcore_features2"))) g_coreFeatures2 = feat2();
    pm::VfgCeiling() = (g_coreFeatures & PUSHCORE_FEATURE_VFG16) ? int(PUSHCORE_MAX_MULTIPLIER) : 8;
    pm::PushFlowCeiling() = (g_coreFeatures & PUSHCORE_FEATURE_PUSHFLOW16) ? int(PUSHCORE_MAX_MULTIPLIER) : 4;   // PushFlow above 4x (flow once) only with a core that has it
    g_capsFn = reinterpret_cast<PushCoreCapabilitiesFn>(GetProcAddress(h, "pushcore_capabilities"));
    g_benchFn = reinterpret_cast<PushCoreFlowBenchFn>(GetProcAddress(h, "pushcore_pushFlowBench"));
    g_prewarmFn = reinterpret_cast<PushCorePrewarmFn>(GetProcAddress(h, "pushcore_prewarm"));
    g_prewarmReleaseFn = reinterpret_cast<PushCorePrewarmReleaseFn>(GetProcAddress(h, "pushcore_prewarmRelease"));
    g_prewarm2Fn = reinterpret_cast<PushCorePrewarm2Fn>(GetProcAddress(h, "pushcore_prewarm2"));
    g_phaseFn = reinterpret_cast<PushCoreDebugPhaseFn>(GetProcAddress(h, "pushcore_debugPhase"));
    g_releaseSrFn = reinterpret_cast<PushCoreVideoSrFn>(GetProcAddress(h, "pushcore_release_video_sr"));
    g_upgradeSrFn = reinterpret_cast<PushCoreVideoSrFn>(GetProcAddress(h, "pushcore_upgrade_video_sr"));
    g_shareSrFn = reinterpret_cast<int (*)(int)>(GetProcAddress(h, "pushcore_video_sr_share_next_open"));
    g_swapOpenFn = reinterpret_cast<int (*)(int)>(GetProcAddress(h, "pushcore_swap_next_open"));
    if (g_coreFeatures & PUSHCORE_FEATURE_DRAIN) g_drainFn = reinterpret_cast<PushCoreDrainFn>(GetProcAddress(h, "pushcore_drain"));
    if (g_coreFeatures & PUSHCORE_FEATURE_QUICK_GRAPH) g_routeHandoverFn = reinterpret_cast<PushCoreRouteHandoverFn>(GetProcAddress(h, "pushcore_routeHandover"));
    Log(std::format("loaded {} (ABI {}, core {}, engine {}), runtime root {}", Narrow(rt.corePath), api->abiVersionFn(), Narrow(rt.coreVersion), Narrow(rt.engineName), Narrow(rt.root)));
    return api;
}
// F-T1 diagnostics: pushcore's reload / close step (optional export pushcore_debugPhase; nullptr = the holder of its
// graph lock), for the log when a settings reload is abandoned
static void SehPhase(PushCore* c, char* b, uint32_t n)
{
    __try { g_phaseFn(c, b, n); } __except (EXCEPTION_EXECUTE_HANDLER) { strcpy_s(b, n, "(phase report raised an exception)"); }
}
// P271: one call of a hand-over export; an exception counts as an error (-1000)
static int SehVideoSr(PushCoreVideoSrFn fn, PushCore* c)
{
    __try { return fn(c); } __except (EXCEPTION_EXECUTE_HANDLER) { return -1000; }
}
static void SehShareSr(int on)
{
    __try { g_shareSrFn(on); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
static void SehSwapOpen(int on)
{
    __try { g_swapOpenFn(on); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
static std::string DescribePhase(PushCore* c)
{
    if (!g_phaseFn) return "(this pushcore.dll has no phase report)";
    char b[512] = {};
    SehPhase(c, b, sizeof(b));
    return std::string(b);
}
static void SehCaps(uint64_t luid, const wchar_t* root, PushCoreCaps* c)
{
    __try { g_capsFn(luid, root, c); } __except (EXCEPTION_EXECUTE_HANDLER) { c->available = 0; }
}
// What this GPU can run (pushcore_capabilities), as Auto and the page see it. luid 0 = DXGI's first hardware adapter.
static pm::Gpu QueryGpu(const Runtime& rt, uint64_t luid, std::wstring* log)
{
    pm::Gpu g;
    g.available = 0;
    std::wstring err;
    if (!rt.error.empty() || !LoadApi(rt, err) || !g_capsFn) {
        g.family = pm::kFamUnknown;
        for (auto& r : g.reason) r = L"PushMPC's core is not available";
        if (log) *log = L"capabilities unknown: " + (rt.error.empty() ? err : rt.error);
        return g;
    }
    PushCoreCaps c = {};
    c.structSize = sizeof(c);
    SehCaps(luid, rt.root.c_str(), &c);
    g.family = c.family; g.available = c.available; g.hardware = c.hardware; g.name = Widen(c.adapter);
    for (uint32_t i = 0; i < pm::kCapCount && i < PUSHCORE_CAP_COUNT; ++i) g.reason[i] = Widen(c.reason[i]);
    pm::ReadMeasured(g);   // the Intel methods' self-test numbers (reason[] of an available capability)
    g.nrDials = (g_coreFeatures2 & PUSHCORE_FEATURE2_NR_DIALS) != 0;   // W3d: LoadApi read pushcore_features2 above
    // NIS: pushcore_capabilities looks for the NIS shaders in PushFPS's shader folder, which pushcore's FIRST open in a
    // process sets (RuntimePaths override): before that open it looked next to mpc-hc64.exe and said "missing", after it
    // in core\shaders (RC1 F5: "not on this GPU" in the first filter of a process, available in a later one). Checked
    // here in the folder every open uses, so the answer no longer depends on what ran before. NIS is a shader: every
    // DirectX 12 GPU runs it.
    {
        const std::wstring dir = !rt.shaderDir.empty() ? rt.shaderDir : rt.root + L"\\shaders";
        auto has = [&](const wchar_t* f) { const DWORD a = GetFileAttributesW((dir + L"\\" + f).c_str()); return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY); };
        g.hardware |= 1u << pm::kCapNis;
        if (has(L"NisScalerSdr.dxil") && has(L"NisColor.dxil")) { g.available |= 1u << pm::kCapNis; g.reason[pm::kCapNis].clear(); }
        else { g.available &= ~(1u << pm::kCapNis); g.reason[pm::kCapNis] = L"the NIS shaders are missing in " + dir; }
    }
    if (log) {
        std::wstring s = std::format(L"GPU {} ({}, vendor {:04X} device {:04X}): available", g.name, pm::FamilyName(g.family), c.vendorId, c.deviceId);
        static const wchar_t* names[] = { L"VFG", L"DLSS-G", L"PushFlow", L"FSR FG", L"FSR 4 FG", L"AMD FRC", L"RTX VSR", L"VSR styles", L"FSR SR", L"NIS", L"RTX HDR", L"Neural Rendering", L"DLSS-G Lite", L"NVOF FG",
                                          L"XeSS FG", L"Intel VPL FI", L"XeSS SR", L"Intel VSR", L"ZLUDA VSR",
                                          L"HelixSR FG", L"HLX FSR 4", L"anime upscalers" };
        static_assert(std::size(names) >= pm::kCapCount, "a name per capability");
        for (uint32_t i = 0; i < pm::kCapCount; ++i) if (g.has(i)) s += std::wstring(L" ") + names[i];
        s += L"; not:";
        for (uint32_t i = 0; i < pm::kCapCount; ++i) if (!g.has(i)) s += std::format(L" {} ({});", names[i], g.reason[i]);
        if (c.nrRuntime[0]) s += L" Neural Rendering runtime " + Widen(c.nrRuntime);
        *log = s;
    }
    return g;
}
// pushcore calls that may raise (an NVIDIA stack failure): SEH, in functions without C++ unwinding
static PushCore* SehOpen(const PushCoreApi* a, const PushCoreConfig* c, const PushCoreStreamInfo* s, ID3D11Device* d, char* e, uint32_t n)
{
    __try { return a->open(c, s, d, e, n); } __except (EXCEPTION_EXECUTE_HANDLER) { strcpy_s(e, n, "pushcore_open raised an exception"); return nullptr; }
}
static int SehBench(uint64_t luid, const wchar_t* root, PushCoreFlowBench* b)
{
    __try { return g_benchFn ? g_benchFn(luid, root, b) : PUSHCORE_ERROR; } __except (EXCEPTION_EXECUTE_HANDLER) { return PUSHCORE_ERROR; }
}
static void SehClose(const PushCoreApi* a, PushCore* c)
{
    __try { a->close(c); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
static std::wstring SettingsSignature(const std::wstring& dir)
{
    std::wstring sig;
    WIN32_FIND_DATAW fd = {};
    HANDLE h = FindFirstFileW((dir + L"\\chain-session.v1*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return sig;
    do {
        sig += std::format(L"{}|{}|{:08X}{:08X};", fd.cFileName, (uint64_t(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow, fd.ftLastWriteTime.dwHighDateTime, fd.ftLastWriteTime.dwLowDateTime);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return sig;
}

// ------------------------------------------------------------------------------------------------ colour enums (as the fork)
static int FfRange(UINT v) { return v == DXVA2_NominalRange_16_235 ? 1 : v == DXVA2_NominalRange_0_255 ? 2 : 0; }
static int FfMatrix(UINT v) { switch (v) { case 1: return 1; case 2: return 6; case 3: return 7; case 4: case 5: return 9; default: return 2; } }
static int FfPrimaries(UINT v) { switch (v) { case 2: return 1; case 3: return 4; case 4: return 5; case 5: return 6; case 6: return 7; case 9: return 9; default: return 2; } }
static int FfTransfer(UINT v) { switch (v) { case 4: return 4; case 5: return 1; case 6: return 7; case 7: return 13; case 15: return 16; case 16: return 18; default: return 2; } }
static constexpr UINT kTransPQ = 15, kTransHLG = 16; // MFVideoTransFunc_2084 / _HLG

// ------------------------------------------------------------------------------------------------ HEVC SPS colour
// The colour description in an HEVC sequence parameter set's VUI (ITU-T H.265 7.3.2.2 / E.2.1), for streams whose
// container carries none: the splitter's type holds the SPS (hvcC arrays or Annex B), so the HDR10 output format can be
// chosen at connect time, before LAV's first sample. Returns false when no complete SPS with a colour description parses.
struct SpsColour { int primaries = 2, transfer = 2, matrix = 2; bool full = false; uint32_t w = 0, h = 0; };
class BitReader
{
public:
    BitReader(const BYTE* p, size_t n) { rbsp.reserve(n); for (size_t i = 0; i < n; i++) { if (i >= 2 && p[i] == 3 && p[i - 1] == 0 && p[i - 2] == 0 && rbsp.size() >= 2 && rbsp[rbsp.size() - 1] == 0 && rbsp[rbsp.size() - 2] == 0) continue; rbsp.push_back(p[i]); } }
    uint32_t u(int n) { uint32_t v = 0; while (n-- > 0) { if (pos >= rbsp.size() * 8) { bad = true; return 0; } v = (v << 1) | ((rbsp[pos >> 3] >> (7 - (pos & 7))) & 1); pos++; } return v; }
    uint32_t ue() { int z = 0; while (!bad && u(1) == 0) { if (++z > 31) { bad = true; return 0; } } return z ? ((1u << z) - 1 + u(z)) : 0; }
    int32_t se() { const uint32_t v = ue(); return (v & 1) ? int32_t((v + 1) / 2) : -int32_t(v / 2); }
    bool bad = false;
private:
    std::vector<BYTE> rbsp;
    size_t pos = 0;
};
static bool ParseHevcSps(const BYTE* p, size_t n, SpsColour& c)
{
    BitReader b(p, n);
    if (b.u(1) != 0 || b.u(6) != 33) return false; // forbidden zero, nal_unit_type SPS
    b.u(6); b.u(3);                               // nuh_layer_id, temporal_id_plus1
    b.u(4);
    const uint32_t maxSub = b.u(3);
    b.u(1);
    b.u(32); b.u(32); b.u(32); // general profile_tier_level: 88 bits + level_idc 8
    std::vector<int> prof(maxSub), lev(maxSub);
    for (uint32_t i = 0; i < maxSub; i++) { prof[i] = b.u(1); lev[i] = b.u(1); }
    if (maxSub > 0) for (uint32_t i = maxSub; i < 8; i++) b.u(2);
    for (uint32_t i = 0; i < maxSub; i++) { if (prof[i]) { b.u(32); b.u(32); b.u(24); } if (lev[i]) b.u(8); }
    b.ue();
    const uint32_t chroma = b.ue();
    if (chroma == 3) b.u(1);
    c.w = b.ue(); c.h = b.ue();
    if (b.u(1)) { b.ue(); b.ue(); b.ue(); b.ue(); }
    b.ue(); b.ue();
    const uint32_t log2PocLsb = b.ue() + 4;
    const uint32_t ordering = b.u(1);
    for (uint32_t i = ordering ? 0 : maxSub; i <= maxSub; i++) { b.ue(); b.ue(); b.ue(); }
    b.ue(); b.ue(); b.ue(); b.ue(); b.ue(); b.ue();
    if (b.u(1) && b.u(1)) { // scaling_list_enabled, sps_scaling_list_data_present
        for (int sizeId = 0; sizeId < 4; sizeId++)
            for (int m = 0; m < 6; m += sizeId == 3 ? 3 : 1) {
                if (!b.u(1)) b.ue();
                else { const int num = std::min(64, 1 << (4 + (sizeId << 1))); if (sizeId > 1) b.se(); for (int k = 0; k < num && !b.bad; k++) b.se(); }
            }
    }
    b.u(1); b.u(1);
    if (b.u(1)) { b.u(4); b.u(4); b.ue(); b.ue(); b.u(1); } // pcm
    const uint32_t numSets = b.ue();
    if (numSets > 64) return false;
    std::vector<uint32_t> numDelta(numSets, 0);
    for (uint32_t i = 0; i < numSets && !b.bad; i++) {
        if (i != 0 && b.u(1)) { // inter_ref_pic_set_prediction_flag
            b.u(1); b.ue();
            uint32_t cnt = 0;
            for (uint32_t j = 0; j <= numDelta[i - 1] && !b.bad; j++) { const uint32_t used = b.u(1); const uint32_t useDelta = used ? 1 : b.u(1); if (used || useDelta) cnt++; }
            numDelta[i] = cnt;
        } else {
            const uint32_t neg = b.ue(), pos = b.ue();
            if (neg > 16 || pos > 16) return false;
            for (uint32_t k = 0; k < neg + pos && !b.bad; k++) { b.ue(); b.u(1); }
            numDelta[i] = neg + pos;
        }
    }
    if (b.u(1)) { const uint32_t lt = b.ue(); if (lt > 32) return false; for (uint32_t i = 0; i < lt && !b.bad; i++) { b.u(int(log2PocLsb)); b.u(1); } }
    b.u(1); b.u(1);
    if (!b.u(1)) return false; // no VUI
    if (b.u(1)) { if (b.u(8) == 255) { b.u(16); b.u(16); } }
    if (b.u(1)) b.u(1);
    if (!b.u(1)) return false; // no video_signal_type
    b.u(3);
    c.full = b.u(1) != 0;
    if (!b.u(1)) return false; // no colour description
    c.primaries = int(b.u(8)); c.transfer = int(b.u(8)); c.matrix = int(b.u(8));
    return !b.bad;
}
// scans a format block for an HEVC SPS NAL (hvcC: 16-bit length before it; Annex B: start code before it)
static bool FindHevcSpsColour(const BYTE* p, size_t n, SpsColour& c)
{
    for (size_t i = 2; i + 4 < n; i++) {
        if (p[i] != 0x42 || p[i + 1] != 0x01) continue; // nal_unit_type 33, layer 0, tid 1
        size_t len = 0;
        const size_t l16 = (size_t(p[i - 2]) << 8) | p[i - 1];
        if (l16 >= 8 && i + l16 <= n) len = l16;
        else if (i >= 3 && p[i - 1] == 1 && p[i - 2] == 0 && p[i - 3] == 0) { len = n - i; for (size_t k = i + 2; k + 2 < n; k++) if (p[k] == 0 && p[k + 1] == 0 && (p[k + 2] == 1 || p[k + 2] == 0)) { len = k - i; break; } }
        if (!len) continue;
        if (ParseHevcSps(p + i, len, c)) return true;
    }
    return false;
}
// H.273 code points -> the DXVA2_ExtendedFormat fields the media types carry
static DWORD CtrlFromH273(const SpsColour& c)
{
    DXVA2_ExtendedFormat ex; ex.value = 0;
    ex.SampleFormat = AMCONTROL_USED | AMCONTROL_COLORINFO_PRESENT;
    ex.NominalRange = c.full ? DXVA2_NominalRange_0_255 : DXVA2_NominalRange_16_235;
    ex.VideoTransferMatrix = c.matrix == 9 || c.matrix == 10 ? 4 : c.matrix == 5 || c.matrix == 6 ? 2 : c.matrix == 7 ? 3 : 1;
    ex.VideoPrimaries = c.primaries == 9 ? 9 : c.primaries == 5 ? 4 : c.primaries == 6 ? 5 : c.primaries == 7 ? 6 : 2;
    ex.VideoTransferFunction = c.transfer == 16 ? kTransPQ : c.transfer == 18 ? kTransHLG : c.transfer == 8 ? 1 : 5;
    return ex.value;
}

// ------------------------------------------------------------------------------------------------ shaders
static const char* kHlsl = R"(
Texture2D t0 : register(t0);
Texture2D t1 : register(t1);
SamplerState s0 : register(s0);
// yuv: Y offset, Y scale, C offset, C scale (UNORM units, warm-up pixel shader); mtx: Cr->R, Cb->G, Cr->G, Cb->B;
// flags.x = 1: the source is HDR (PQ, BT.2020) and the output SDR BGRA: tone-mapped (warm-up frames only)
// flags.w = 1: the source is HLG (BT.2100): converted to PQ first (warm-up, reload and fallback frames)
cbuffer P : register(b0) { float4 yuv; float4 mtx; float4 flags; };
// on-screen status (OSD): a glyph atlas (R8, white on black) and its layout; drawn into every output frame after frame
// generation (never interpolated). osdBox: the box in output pixels; osdText: text origin x / y, output pixels per atlas
// pixel, visible; osdParams: characters, atlas width / height, lines; osdGlyph: atlas x and width per glyph; osdLines:
// per line its first character and count (P867: up to 10 lines, one atlas cell each); osdChars: per character its start
// within its line (atlas pixels) and glyph + 256 x colour, two per float4 (sizes as the filter's OsdCb: kOsdAtlasGlyphs 102,
// kOsdCbLines 10, 10 x 160 / 2); P864: osdPal: the colour palette (SDR sRGB; entry 0 = the text white, drawn exactly as before)
Texture2D osdAtlas : register(t2);
cbuffer O : register(b5) { float4 osdBox; float4 osdText; float4 osdParams; float4 osdGlyph[102]; float4 osdLines[10]; float4 osdChars[800]; float4 osdPal[8]; float4 osdStyle; float4 osdGraphA; float4 osdGraphScale; float4 osdGraphStyle; float4 osdGraphA2; float4 osdGraphScale2; float4 osdGraphStyle2; float4 osdRuns[8]; };
// G5 (stacked Stats box): a second graph (osdGraphA2 / Scale2 / Style2, same meaning; Scale2.w = 0 = none) drawn in its own rect; its
// t3 elements follow graph 1's (from element 3 x osdGraphScale.z). The graph functions read the cur* copies OsdApply sets per graph.
static float4 curGraphA, curGraphScale, curGraphStyle; static int curGraphOff;
// P879 (graph R2a-1): osdGraphA = graph A rect (l, t, r, b px); osdGraphScale = { topMs, targetMs, cols, on }; osdGraphStyle = { line
// width px, y inset px, px scale, mode (G3 / G4: 0 column graph, 1 = 90 s fps line, 2 = per-frame frame time) }; osdGraphCols = THREE float4 per A column: { heldMs, minMs, maxMs, lastMs }, { stepFrac, targetMs, meanMs,
// bits: 1 data, 2 count >= 1, 4 count >= 2, 8 amber, 16 purple, 32 step, 64 busy, 128 clipped }, P901 { floorMs, 0, 0, 0 } (PushMpcOsdGraph.h OsdGraphGpuCol, the
// CPU mirror OsdGraphLine with the same names and statement order). SDR (PS_RGB) only this round; on = 0 = no graph (the filter today).
Buffer<float4> osdGraphCols : register(t3);
// P871: osdStyle = headline pitch, row pitch (atlas px), panel corner radius (output px), 0 (PushMpcOsdText.h OsdRowAt / OsdInRoundedBox)
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
VSOut VS(uint id : SV_VertexID) {
    VSOut o; float2 uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1); o.uv = uv; return o;
}
// --- colour helpers. SDR content in an HDR10 output: BT.1886 (gamma 2.4) -> linear -> BT.2020 -> PQ with SDR white at
// 203 cd/m2 (BT.2408). HDR source in an SDR output (warm-up only, until PushFPS's own tone map runs): PQ -> linear
// (203 cd/m2 = 1.0) -> BT.709 -> extended Reinhard on the max channel (1000 cd/m2 to white) -> gamma 1/2.2 (the SDR display's).
static const float3x3 M709to2020 = { 0.6274, 0.3293, 0.0433, 0.0691, 0.9195, 0.0114, 0.0164, 0.0880, 0.8956 };
static const float3x3 M2020to709 = { 1.6605, -0.5876, -0.0728, -0.1246, 1.1329, -0.0083, -0.0182, -0.1006, 1.1187 };
float3 PqOetf(float3 y) { float3 p = pow(max(y, 0.0), 0.1593017578125); return pow((0.8359375 + 18.8515625 * p) / (1.0 + 18.6875 * p), 78.84375); }
float3 PqEotf(float3 e) { float3 p = pow(saturate(e), 1.0 / 78.84375); return pow(max(p - 0.8359375, 0.0) / (18.8515625 - 18.6875 * p), 1.0 / 0.1593017578125); }
float3 SdrToPq(float3 c) { return PqOetf(mul(M709to2020, pow(saturate(c), 2.4)) * (203.0 / 10000.0)); }
float3 PqToSdr(float3 e) {
    float3 l = max(mul(M2020to709, PqEotf(e) * (10000.0 / 203.0)), 0.0);
    float m = max(max(l.r, l.g), l.b);
    const float w2 = (1000.0 / 203.0) * (1000.0 / 203.0);
    l *= m > 0.0 ? (1.0 + m / w2) / (1.0 + m) : 1.0;
    return pow(saturate(l), 1.0 / 2.2);   // the SDR display's 2.2 (as the SDR to HDR path decodes)
}
// HLG (BT.2100, BT.2020) -> PQ: the reference transcode (BT.2408): inverse OETF, OOTF for a 1000 cd/m2 display with
// system gamma 1.2 (HLG 75 % = 203 cd/m2), PQ; the same formulas as PushFPS's YuvToLinearRgb for pushcore's frames
float3 HlgToPq(float3 e) {
    e = saturate(e);
    const float a = 0.17883277, b = 0.28466892, c = 0.55991073;
    const float3 s = float3(e.r <= 0.5 ? e.r * e.r / 3.0 : (exp((e.r - c) / a) + b) / 12.0,
                            e.g <= 0.5 ? e.g * e.g / 3.0 : (exp((e.g - c) / a) + b) / 12.0,
                            e.b <= 0.5 ? e.b * e.b / 3.0 : (exp((e.b - c) / a) + b) / 12.0);
    const float ys = dot(s, float3(0.2627, 0.6780, 0.0593));
    return PqOetf(s * (ys > 0.0 ? pow(ys, 0.2) : 0.0) * (1000.0 / 10000.0));
}
float3 YuvToRgb(float y, float2 c) { return float3(y + mtx.x * c.y, y - mtx.y * c.x - mtx.z * c.y, y + mtx.w * c.x); }
// Dolby Vision profile 5 base layer (IPT-PQ-C2) -> PQ BT.2020 R'G'B', for the warm-up/reload frames only (pushcore
// converts its own frames). The same chain and constant layout as PushFPS's YuvToLinearRgb.hlsl DoviP5ToPqBt2020 /
// DolbyVisionP5.h: per-component reshaping on {1, sqrt(x), x}, chroma centred on 0.5, the RPU's ycc_to_rgb, PQ EOTF,
// rgb_to_lms folded with the HPE LMS->BT.2020 matrix, PQ OETF. dv6.w = 1 when live.
cbuffer D : register(b3) { float4 dv0; float4 dv1; float4 dv2; float4 dv3; float4 dv4; float4 dv5; float4 dv6; };
float DvReshape(float3 curve, float x) { x = saturate(x); return curve.x + curve.y * sqrt(x) + curve.z * x; }
// the exact reshaping (DvPackExact's layout; dvx[177].x = 1 when present): the same evaluators as PushFPS's
// YuvToLinearRgb.hlsl (PickSegment, PolyEvaluate, MmrEvaluate), reading a cbuffer instead of the curve texture
cbuffer DX : register(b4) { float4 dvx[178]; };
float DvMmr(int component, int segment, float3 sig, float constant, int order) {
    const int base = component * 59 + segment * 7;
    float4 sigX; sigX.xyz = sig.xxy * sig.yzz; sigX.w = sigX.x * sig.z;
    float s = constant + dot(dvx[base + 0].xyz, sig) + dot(dvx[base + 1], sigX);
    if (order >= 2) {
        const float3 sig2 = sig * sig; const float4 sigX2 = sigX * sigX;
        s += dot(dvx[base + 2].xyz, sig2) + dot(dvx[base + 3], sigX2);
        if (order >= 3) s += dot(dvx[base + 4].xyz, sig2 * sig) + dot(dvx[base + 5], sigX2 * sigX);
    }
    return saturate(s);
}
float DvPoly(int component, int segment, float s) {
    const float code = s * 1023.0; const float3 coef = dvx[component * 59 + segment * 7].xyz;
    return saturate((coef.x + coef.y * code + coef.z * code * code) / 1023.0);
}
int DvSegment(int component, float s) {
    const int base = component * 59;
    const float pivots[9] = { dvx[base + 56].x, dvx[base + 56].y, dvx[base + 56].z, dvx[base + 56].w, dvx[base + 57].x, dvx[base + 57].y, dvx[base + 57].z, dvx[base + 57].w, dvx[base + 58].x };
    const int pieces = int(dvx[base + 58].w + 0.5);
    int seg = 0;
    [unroll] for (int i = 0; i < 8; ++i) if (i < pieces && s >= pivots[i]) seg = i;
    return min(seg, max(pieces - 1, 0));
}
float3 DvReshapeExact(float3 code) {
    float3 r = code;
    [unroll] for (int c = 0; c < 3; ++c) {
        const float mode = dvx[c * 59 + 58].y;
        if (mode < 0.5) continue;
        const float s0 = c == 0 ? code.x : (c == 1 ? code.y : code.z);
        const int seg = mode > 1.5 ? DvSegment(c, s0) : 0;
        const float4 info = dvx[c * 59 + seg * 7 + 6];
        const float s = info.x > 0.5 ? DvMmr(c, seg, code, info.z, int(info.y + 0.5)) : DvPoly(c, seg, s0);
        if (c == 0) r.x = s; else if (c == 1) r.y = s; else r.z = s;
    }
    return r;
}
float3 DoviP5ToPq(float3 code) { // code: full-range normalised Y, Cb, Cr of the base layer
    float3 ipt = float3(DvReshape(float3(dv0.w, dv1.w, dv2.w), code.x),
                              DvReshape(float3(dv3.w, dv4.w, dv5.w), code.y) - 0.5,
                              DvReshape(dv6.xyz, code.z) - 0.5);
    if (dvx[177].x > 0.5) { const float3 r = DvReshapeExact(saturate(code)); ipt = float3(r.x, r.y - 0.5, r.z - 0.5); }
    const float3 pq = saturate(mul(float3x3(dv0.xyz, dv1.xyz, dv2.xyz), ipt));
    return PqOetf(mul(float3x3(dv3.xyz, dv4.xyz, dv5.xyz), PqEotf(pq)));
}
// P869: the panel in LINEAR light: x0.10, the brightest channel capped at 3 % of the text white (SDR: gamma 2.2 like the palette
// path, cap 0.03 x 0.93^2.2; PQ: cap 0.03 x 203 cd/m2), re-encoded; PushMpcOsdText.h kOsdPanelGain / OsdPanelSdr mirror it
float3 OsdPanel(float3 rgb, bool pq) {
    float3 lin = (pq ? PqEotf(rgb) : pow(saturate(rgb), 2.2)) * 0.10;
    const float cap = 0.03 * (pq ? 203.0 / 10000.0 : pow(0.93, 2.2)), m = max(max(lin.r, lin.g), lin.b);
    if (m > cap) lin *= cap / m;
    return pq ? PqOetf(lin) : pow(lin, 1.0 / 2.2);
}
// P879: graph A's line: 1-px analytic AA of axis-aligned stroke segments (coverage = saturate(half width + 0.5 - distance))
float OsdSegCov(float2 p, float2 a, float2 b, float hw) { const float2 c = (a + b) * 0.5, e = abs(b - a) * 0.5; return saturate(hw + 0.5 - length(max(abs(p - c) - e, 0.0))); }
float OsdGraphY(float ms) { return curGraphA.w - curGraphStyle.y - min(max(ms, 0.0), curGraphScale.x) / curGraphScale.x * (curGraphA.w - curGraphA.y - 2.0 * curGraphStyle.y); }
// P890: a CONNECTED line, column-owned: column k draws one segment from (x0, yS) to (x0 + 1, yE); yE = Y(mean) when dense, else
// Y(last); yS = Y(held), or Y(mean of column k - 1) when that column is dense (its line ends at the mean). Shared by line + fill clip.
float2 OsdGraphSegY(int k) {
    const float4 c0 = osdGraphCols[curGraphOff + 3 * k], c1 = osdGraphCols[curGraphOff + 3 * k + 1];
    const uint bits = uint(c1.w);
    const bool dense = (bits & 4u) != 0u && (bits & 8u) == 0u;
    float vS = c0.x;
    if (k > 0) {
        const float4 p1 = osdGraphCols[curGraphOff + 3 * k - 2];
        const uint pb = uint(p1.w);
        if ((pb & 1u) != 0u && (pb & 4u) != 0u && (pb & 8u) == 0u) vS = p1.z;
    }
    return float2(OsdGraphY(vS), OsdGraphY(dense ? c1.z : c0.w));
}
// AA capsule coverage of the segment a-b (any direction): saturate(half width + 0.5 - distance)
float OsdCapCov(float2 p, float2 a, float2 b, float hw) { const float2 ab = b - a, ap = p - a; const float t = saturate(dot(ap, ab) / max(dot(ab, ab), 1e-6)); return saturate(hw + 0.5 - length(ap - ab * t)); }
// per column k and its two neighbours: the connected segment; an amber count >= 2 column keeps its riser over held / min / max / last
// P884: white and amber coverage apart (amber over white): no tie picks a colour (PushMpcOsdGraph.h OsdGraphLineWA)
float OsdGraphLineWA(float2 pix, out float covA) {
    covA = 0.0; float covW = 0.0;
    const int i = int(floor(pix.x - curGraphA.x));
    [unroll] for (int d = -1; d <= 1; ++d) {
        const int k = i + d;
        if (k < 0 || k >= int(curGraphScale.z)) continue;
        const float4 c0 = osdGraphCols[curGraphOff + 3 * k], c1 = osdGraphCols[curGraphOff + 3 * k + 1];
        const uint bits = uint(c1.w);
        if ((bits & 1u) == 0u) continue;
        const bool ah = (bits & 256u) != 0u, ac = (bits & 8u) != 0u;
        const float x0 = curGraphA.x + float(k), xs = x0 + c1.x, hw = curGraphStyle.x * 0.5;
        const float2 ys = OsdGraphSegY(k);
        const float cvS = OsdCapCov(pix, float2(x0, ys.x), float2(x0 + 1.0, ys.y), hw);
        if (ah || ac) covA = max(covA, cvS); else covW = max(covW, cvS);
        if (ac && (bits & 4u) != 0u) {
            const float ylo = OsdGraphY(max(max(c0.x, c0.z), c0.w)), yhi = OsdGraphY(min(min(c0.x, c0.y), c0.w));
            covA = max(covA, OsdSegCov(pix, float2(xs, ylo), float2(xs, yhi), hw));
        }
        // P898: a spike (amber) column is SOLID: amber from its line down to the floor, + half the line width (no notch at the foot)
        // P901: the floor is the column's latched run floor (c2.x = the run's start level, data): no column walk, no fallback
        if ((ah || ac) && d == 0) {
            const float yb = OsdGraphY(osdGraphCols[curGraphOff + 3 * k + 2].x);
            const float yf = lerp(ys.x, ys.y, saturate(pix.x - x0));
            covA = max(covA, saturate(pix.y + 0.5 - yf) * saturate(yb + hw + 0.5 - pix.y));
        }
    }
    return covW;
}
// P884 / P886: one graph A pixel (PushMpcOsdGraph.h OsdGraphDraw mirrors it): faint 2x / 3x (Dim 30 %, skipped within 2 px x scale of
// the top), fill (P886: vertical gradient in the line colour, strongest just under the line, fading to 0 at A's bottom) + band 30 % in
// LINEAR light (gamma 2.2), dashed target (Dim 85 %, 4 on / 4 off x px scale curGraphStyle.z; P886: on the line's own y, masked by 2 x
// the line's coverage so the line hides it where it lies on it), then the line; 2x / 3x snapped to a pixel centre; held amber = bit 256
// P888: the fill's depth r has ONE reference for every column (the target's y, else half the top), not the column's own line, and the
// fill is always the text colour: a spike column's fill equals its neighbours' (P886's darker stripe under each spike is gone)
// P905: pq = HDR10 output: inks encoded as the box text (white 203 cd/m2; others gamma 2.2 -> linear at the white's scale -> BT.2020 -> PQ),
// fill / band blended in linear light through PqEotf / PqOetf; the 2x / 3x lines, the dashed target and the line lerp in the signal
// domain (encoded PQ), as the glyph edges of OsdApply. The SDR branch (pq = false) is the P884-P901 text, unchanged.
float3 OsdGraphInkPq(uint c) { return c == 0u ? PqOetf(float3(203.0, 203.0, 203.0) / 10000.0) : PqOetf(mul(M709to2020, pow(saturate(osdPal[c].rgb / 0.93), 2.2)) * (203.0 / 10000.0)); }
// G3 (layout A): the 90 s fps line, curGraphStyle.w = 1 (PushMpcOsdGraph.h OsdGraphSecGR / OsdGraphDrawSec mirror it): t3 element 3 j =
// { fps (clamped to the top), red, 0, 0 } per second j (oldest first, n = curGraphScale.z; newest at the right: slot j + 90 - n),
// x = A.x + (slot + 0.5) x width / 90, y = OsdGraphY(fps) (curGraphScale.x = the top fps); green = capsules between neighbouring
// seconds, red = a full-height tick (line width) at a red second's x; coverage kept apart, red over green, signal-domain lerp
float OsdGraphSecX(int j) { return curGraphA.x + (float(j) + 90.0 - curGraphScale.z + 0.5) * (curGraphA.z - curGraphA.x) / 90.0; }
float OsdGraphSecGR(float2 pix, out float covR) {
    covR = 0.0; float covG = 0.0;
    const float hw = curGraphStyle.x * 0.5, dx = (curGraphA.z - curGraphA.x) / 90.0;
    const int n = int(curGraphScale.z), i = int(floor((pix.x - curGraphA.x) / dx)) - 90 + n;
    [unroll] for (int d = -1; d <= 1; ++d) {
        const int j = i + d;
        if (j < 0 || j >= n) continue;
        const int k = min(j + 1, n - 1);
        const float4 c0 = osdGraphCols[curGraphOff + 3 * j];
        const float x = OsdGraphSecX(j), y = OsdGraphY(c0.x);
        covG = max(covG, OsdCapCov(pix, float2(x, y), float2(OsdGraphSecX(k), OsdGraphY(osdGraphCols[curGraphOff + 3 * k].x)), hw));
        if (c0.y > 0.5) covR = max(covR, OsdSegCov(pix, float2(x, OsdGraphY(curGraphScale.x)), float2(x, OsdGraphY(0.0)), hw));
    }
    return covG;
}
// G10: curGraphScale.y = 1 (the stacked box's graph 2 only; OsdGraphBuildSec baseline = true): a solid 0 baseline under the line (Dim
// 85 %, 1 px x scale, snapped, masked by 2 x the line / tick as the mode-2 guides); weight 0 when off (one-graph mode 1 byte-identical)
float3 OsdGraphDrawSec(float3 rgb, float2 pix, float3 kG, float3 kR, float3 kD) {
    float covR; const float covG = OsdGraphSecGR(pix, covR);
    const float tw = max(1.0, round(curGraphStyle.z)), yb = floor(OsdGraphY(0.0)) + 0.5;
    const float cb = (curGraphScale.y > 0.5 ? 1.0 : 0.0) * saturate(saturate(tw * 0.5 + 0.5 - abs(pix.y - yb)) - 2.0 * max(covG, covR)) * 0.85;
    rgb = lerp(rgb, kD, cb);
    rgb = lerp(rgb, kG, covG);
    return lerp(rgb, kR, covR);
}
// G4 (layout C): the per-frame frame-time line, curGraphStyle.w = 2 (PushMpcOsdGraph.h OsdGraphFrmLo / OsdGraphDrawFrm mirror it): t3
// element 3 j = { ms (clamped to the top), x px of the interval end, 0, 0 } oldest first; binary search for the first x >= pix.x - (hw + 1),
// capsules (j - 1, j) while x(j - 1) <= pix.x + hw + 1 (<= 64); amber when the larger end > 1.5 x target; dashed target / 2x guides under
int OsdGraphFrmLo(int n, float xl) {
    int lo = 0, hi = n;
    [loop] for (int s = 0; s < 11; ++s) {
        if (lo < hi) { const int m = (lo + hi) / 2; if (osdGraphCols[curGraphOff + 3 * m].y < xl) lo = m + 1; else hi = m; }
    }
    return lo;
}
float3 OsdGraphDrawFrm(float3 rgb, float2 pix, float3 kG, float3 kA, float3 kD) {
    const int n = int(curGraphScale.z);
    const float hw = curGraphStyle.x * 0.5, r = hw + 1.0, am = 1.5 * curGraphScale.y, s = curGraphStyle.z, tw = max(1.0, round(s));
    const int lo = OsdGraphFrmLo(n, pix.x - r);
    float covG = 0.0, covA = 0.0; bool go = true;
    [loop] for (int d = 0; d < 64; ++d) {
        const int j = max(lo, 1) + d;
        if (go && j < n) {
            const float4 p = osdGraphCols[curGraphOff + 3 * (j - 1)], q = osdGraphCols[curGraphOff + 3 * j];
            if (p.y > pix.x + r) go = false;
            else {
                const float c = OsdCapCov(pix, float2(p.y, OsdGraphY(p.x)), float2(q.y, OsdGraphY(q.x)), hw);
                if (max(p.x, q.x) > am) covA = max(covA, c); else covG = max(covG, c);
            }
        }
    }
    [unroll] for (int m = 1; m <= 2; ++m) {
        const float yt = floor(OsdGraphY(float(m) * curGraphScale.y)) + 0.5;
        const float ct = (fmod(pix.x - curGraphA.x, 8.0 * s) < 4.0 * s ? 1.0 : 0.0) * saturate(saturate(tw * 0.5 + 0.5 - abs(pix.y - yt)) - 2.0 * max(covG, covA)) * 0.85;
        rgb = lerp(rgb, kD, ct);
    }
    rgb = lerp(rgb, kG, covG);
    return lerp(rgb, kA, covA);
}
float3 OsdGraphDrawPq(float3 rgb, float2 pix) {
    if (curGraphStyle.w > 1.5) return OsdGraphDrawFrm(rgb, pix, OsdGraphInkPq(6u), OsdGraphInkPq(2u), OsdGraphInkPq(1u));
    if (curGraphStyle.w > 0.5) return OsdGraphDrawSec(rgb, pix, OsdGraphInkPq(6u), OsdGraphInkPq(7u), OsdGraphInkPq(1u));
    const int i = int(floor(pix.x - curGraphA.x));
    if (i < 0 || i >= int(curGraphScale.z)) return rgb;
    const float4 c0 = osdGraphCols[curGraphOff + 3 * i], c1 = osdGraphCols[curGraphOff + 3 * i + 1];
    const uint bits = uint(c1.w);
    const float s = curGraphStyle.z, tw = max(1.0, round(s));
    const float3 k0 = OsdGraphInkPq(0u), k1 = OsdGraphInkPq(1u), k2 = OsdGraphInkPq(2u);
    float covA; const float covW = OsdGraphLineWA(pix, covA);
    if ((bits & 1u) != 0u) {
        [unroll] for (int m = 2; m <= 3; ++m) {
            const float ym = floor(OsdGraphY(float(m) * c1.y)) + 0.5;
            if (ym - OsdGraphY(curGraphScale.x) < 2.0 * s) continue;
            rgb = lerp(rgb, k1, saturate(tw * 0.5 + 0.5 - abs(pix.y - ym)) * 0.3);
        }
        const bool ac = (bits & 8u) != 0u;
        const float2 ys = OsdGraphSegY(i);
        const float yf = lerp(ys.x, ys.y, saturate(pix.x - curGraphA.x - float(i))), yr = OsdGraphY(c1.y > 0.0 ? c1.y : 0.5 * curGraphScale.x);
        const float rf = saturate((curGraphA.w - pix.y) / max(curGraphA.w - yr, 1.0));
        const float cf = saturate(pix.y + 0.5 - yf) * rf * rf * 0.03;
        const float cb = (bits & 4u) != 0u ? saturate(min(pix.y + 0.5, OsdGraphY(c0.y)) - max(pix.y - 0.5, OsdGraphY(c0.z))) * 0.3 : 0.0;
        if (cf + cb > 0.0) {
            float3 lin = PqEotf(rgb);
            lin = lerp(lin, PqEotf(k0), cf);
            lin = lerp(lin, PqEotf(ac ? k2 : k0), cb);
            rgb = PqOetf(lin);
        }
        const float yt = OsdGraphY(c1.y);
        const float ct = (fmod(pix.x - curGraphA.x, 8.0 * s) < 4.0 * s ? 1.0 : 0.0) * saturate(saturate(tw * 0.5 + 0.5 - abs(pix.y - yt)) - 2.0 * max(covW, covA)) * 0.85;
        rgb = lerp(rgb, k1, ct);
    }
    rgb = lerp(rgb, k0, covW);
    return lerp(rgb, k2, covA);
}
float3 OsdGraphDraw(float3 rgb, float2 pix) {
    if (curGraphStyle.w > 1.5) return OsdGraphDrawFrm(rgb, pix, osdPal[6].rgb, osdPal[2].rgb, osdPal[1].rgb);
    if (curGraphStyle.w > 0.5) return OsdGraphDrawSec(rgb, pix, osdPal[6].rgb, osdPal[7].rgb, osdPal[1].rgb);
    const int i = int(floor(pix.x - curGraphA.x));
    if (i < 0 || i >= int(curGraphScale.z)) return rgb;
    const float4 c0 = osdGraphCols[curGraphOff + 3 * i], c1 = osdGraphCols[curGraphOff + 3 * i + 1];
    const uint bits = uint(c1.w);
    const float s = curGraphStyle.z, tw = max(1.0, round(s));
    float covA; const float covW = OsdGraphLineWA(pix, covA);
    if ((bits & 1u) != 0u) {
        [unroll] for (int m = 2; m <= 3; ++m) {
            const float ym = floor(OsdGraphY(float(m) * c1.y)) + 0.5;
            if (ym - OsdGraphY(curGraphScale.x) < 2.0 * s) continue;
            rgb = lerp(rgb, osdPal[1].rgb, saturate(tw * 0.5 + 0.5 - abs(pix.y - ym)) * 0.3);
        }
        const bool ac = (bits & 8u) != 0u;
        const float2 ys = OsdGraphSegY(i);
        const float yf = lerp(ys.x, ys.y, saturate(pix.x - curGraphA.x - float(i))), yr = OsdGraphY(c1.y > 0.0 ? c1.y : 0.5 * curGraphScale.x);
        const float rf = saturate((curGraphA.w - pix.y) / max(curGraphA.w - yr, 1.0));
        const float cf = saturate(pix.y + 0.5 - yf) * rf * rf * 0.03;
        const int fc = 0, bc = ac ? 2 : 0;
        const float cb = (bits & 4u) != 0u ? saturate(min(pix.y + 0.5, OsdGraphY(c0.y)) - max(pix.y - 0.5, OsdGraphY(c0.z))) * 0.3 : 0.0;
        if (cf + cb > 0.0) {
            float3 lin = pow(saturate(rgb), 2.2);
            lin = lerp(lin, pow(osdPal[fc].rgb, 2.2), cf);
            lin = lerp(lin, pow(osdPal[bc].rgb, 2.2), cb);
            rgb = pow(lin, 1.0 / 2.2);
        }
        const float yt = OsdGraphY(c1.y);
        const float ct = (fmod(pix.x - curGraphA.x, 8.0 * s) < 4.0 * s ? 1.0 : 0.0) * saturate(saturate(tw * 0.5 + 0.5 - abs(pix.y - yt)) - 2.0 * max(covW, covA)) * 0.85;
        rgb = lerp(rgb, osdPal[1].rgb, ct);
    }
    rgb = lerp(rgb, osdPal[0].rgb, covW);
    return lerp(rgb, osdPal[2].rgb, covA);
}
// the OSD over one output pixel: a dark translucent box, white text (HDR10 outputs: 203 cd/m2 white, in the PQ signal)
float3 OsdApply(float3 rgb, float2 pix, bool pq) {
    if (osdText.w < 0.5 || pix.x < osdBox.x || pix.y < osdBox.y || pix.x >= osdBox.z || pix.y >= osdBox.w) return rgb;
    const float2 cc = clamp(pix, osdBox.xy + osdStyle.z, osdBox.zw - osdStyle.z);   // P871: rounded corners, outside = the picture
    if (dot(pix - cc, pix - cc) > osdStyle.z * osdStyle.z) return rgb;
    const float3 white = pq ? PqOetf(float3(203.0, 203.0, 203.0) / 10000.0) : float3(0.93, 0.93, 0.93);
    rgb = OsdPanel(rgb, pq);
    // P879: graph A (the rect lies below the last text row, so the text path never sees graph pixels); P905: on PQ outputs too
    // G5: graph 1 or the stacked box's graph 2; ONE draw call site (two inlined copies broke CS_RGB2P010_UV's unrolled 6-tap loop)
    const bool g1 = osdGraphScale.w > 0.5 && pix.x >= osdGraphA.x && pix.x < osdGraphA.z && pix.y >= osdGraphA.y && pix.y < osdGraphA.w;
    const bool g2 = !g1 && osdGraphScale2.w > 0.5 && pix.x >= osdGraphA2.x && pix.x < osdGraphA2.z && pix.y >= osdGraphA2.y && pix.y < osdGraphA2.w;
    if (g1 || g2) {
        curGraphA = g2 ? osdGraphA2 : osdGraphA; curGraphScale = g2 ? osdGraphScale2 : osdGraphScale; curGraphStyle = g2 ? osdGraphStyle2 : osdGraphStyle;
        curGraphOff = g2 ? 3 * int(osdGraphScale.z) : 0;
        return pq ? OsdGraphDrawPq(rgb, pix) : OsdGraphDraw(rgb, pix);
    }
    // G6: label runs (the stacked graphs' text, PushMpcOsdText.h OsdStackLabels): osdRuns[r] = (x, y of the cell top, first glyph +
    // 2048 x count, right edge) in output px, right > x = on; of the runs whose cell holds the pixel the one whose cell centre is
    // nearest in y wins (close guide labels); none = the row path below, unchanged; ONE glyph loop for both
    const float cellPx = osdParams.z * osdText.z;
    float rd = 1e9; float4 rs = float4(0.0, 0.0, 0.0, 0.0);
    [unroll] for (int r = 0; r < 8; ++r) {
        const float4 ru = osdRuns[r];
        const float dy = abs(pix.y - ru.y - 0.5 * cellPx);
        if (ru.w > ru.x && pix.x >= ru.x && pix.x < ru.w && pix.y >= ru.y && pix.y < ru.y + cellPx && dy < rd) { rd = dy; rs = ru; }
    }
    float lx = (pix.x - osdText.x) / osdText.z, ly = 0.0;
    const float lyAll = (pix.y - osdText.y) / osdText.z;
    uint first = 0u, last = 0u;
    if (rd < 1e8) {
        const uint pk = uint(rs.z);
        lx = (pix.x - rs.x) / osdText.z; ly = (pix.y - rs.y) / osdText.z;
        first = pk & 2047u; last = first + (pk >> 11);
    } else {
        if (lyAll < 0.0 || lx < 0.0) return rgb;
        // P871: the pitch split: row 0 = the headline (osdStyle.x), then one row pitch (osdStyle.y) each; the gap below a cell = panel only
        const uint row = lyAll < osdStyle.x ? 0u : 1u + uint((lyAll - osdStyle.x) / osdStyle.y);
        if (row >= uint(osdParams.w) || row >= 10u) return rgb;
        ly = row == 0u ? lyAll : lyAll - osdStyle.x - float(row - 1u) * osdStyle.y;
        if (ly >= osdParams.z) return rgb;
        first = uint(osdLines[row].x); last = first + uint(osdLines[row].y);
    }
    float cov = 0.0; uint col = 0u;
    for (uint i = first; i < last; ++i) {
        const float4 cp = osdChars[i / 2];
        const float start = (i & 1u) ? cp.z : cp.x, code = (i & 1u) ? cp.w : cp.y;
        const uint c = uint(code);   // P864: glyph + 256 x colour
        const float4 g = osdGlyph[min(c & 255u, 101u)];
        if (lx >= start && lx < start + g.y) { cov = osdAtlas.SampleLevel(s0, float2((g.x + lx - start) / osdParams.y, ly / osdParams.z), 0).r; col = min(c >> 8, 7u); break; }
    }
    // colour 0 = the white above, unchanged; other colours on PQ: sRGB-ish (gamma 2.2) -> linear at the white's scale
    // (0.93 -> 203 cd/m2) -> BT.2020 -> PQ (never raw sRGB values in a PQ signal)
    float3 ink = white;
    if (col != 0u) ink = pq ? PqOetf(mul(M709to2020, pow(saturate(osdPal[col].rgb / 0.93), 2.2)) * (203.0 / 10000.0)) : osdPal[col].rgb;
    return lerp(rgb, ink, cov);
}
// pushcore RGBA8 (sRGB-encoded) -> the BGRA render target (the format swizzles), scaled when the sizes differ
float4 PS_RGB(VSOut i) : SV_Target { return float4(OsdApply(t0.Sample(s0, i.uv).rgb, i.pos.xy, false), 1); }
// source NV12/P010 -> RGB (warm-up and reload frames into a BGRA output); flags.y: Dolby Vision profile 5 base
// layer (flags.z: sample -> full-range normalised code)
float4 PS_YUV(VSOut i) : SV_Target {
    float3 rgb;
    if (flags.y > 0.5 && dv6.w > 0.5) {
        rgb = DoviP5ToPq(saturate(float3(t0.Sample(s0, i.uv).r, t1.Sample(s0, i.uv).rg) * flags.z));
    } else {
        float y = (t0.Sample(s0, i.uv).r - yuv.x) * yuv.y;
        float2 c = (t1.Sample(s0, i.uv).rg - yuv.z) * yuv.w;
        rgb = saturate(YuvToRgb(y, c));
    }
    if (flags.x > 0.5) rgb = PqToSdr(flags.w > 0.5 ? HlgToPq(rgb) : rgb);
    return float4(rgb, 1);
}
// --- HDR10 outputs (compute; Y410 has no render target support on this GPU, but typed UAVs)
RWTexture2D<uint> uOut : register(u0);            // Y410 through an R32_UINT view: U 0-9, Y 10-19, V 20-29, A 30-31
RWTexture2D<unorm float> uY : register(u1);       // P010 luma plane (R16_UNORM, 10-bit code in the high bits)
RWTexture2D<unorm float2> uUV : register(u2);     // P010 chroma plane (R16G16_UNORM)
cbuffer C : register(b1) { uint2 outSize; uint2 pad; };
// srcSize: the source (upload) texture; codeScale: source sample -> 10-bit code (P010 65535/64, NV12 255*4);
// sdrIn: pushcore's output is SDR RGB8 (converted to PQ); srcSdr: the source frames are SDR (warm-up, converted to PQ)
// dvP5: the source is a Dolby Vision profile 5 base layer (dvNorm: sample -> full-range normalised code)
// itmOn: PushMPC's SDR to HDR curve; itm0 = (decode power, paper white cd/m2, k = M - 1 after the limiter, shoulder start
// t); itm1 = (shoulder power p, per-channel share, dither on, unused)
// itm2 = (RTX Video HDR limiter on, its gain g on the light above paper white, paper white cd/m2, unused)
cbuffer S : register(b2) { uint2 srcSize; float codeScale; float sdrIn; float srcSdr; float dvP5; float dvNorm; float itmOn; float4 itm0; float4 itm1; float4 itm2; };
// PushMPC's SDR to HDR curve: a display-referred, hue-preserving highlight shoulder.
// Pumbo's AutoHDR form (github.com/Filoppi/PumboAutoHDR; Luma's PumboAutoHDR()): the extra light k * pow((x - t) / (1 - t), p)
// above the shoulder start t, nothing below it (the low range stays at plain SDR levels, as ITU-R BT.2446 method B's
// protected range); paper white per ITU-R BT.2408 (203 cd/m2 unless the display is dim). Decode: a pure power (2.2; never
// piecewise sRGB). The gain is taken on s = lerp(max(R,G,B), Y, 2/3) and blended 15 % towards the same curve per channel
// (a little highlight saturation); BT.709 primaries are kept (no gamut expansion). k = 0 is BT.2408's direct mapping.
float ItmExtra(float x) { return itm0.z * pow(saturate((x - itm0.w) / (1.0 - itm0.w)), itm1.x); }
float ItmGain(float x) { return x > 1e-6 ? 1.0 + ItmExtra(x) / x : 1.0; }
float3 ItmPushMpc(float3 c) {
    const float3 L = pow(saturate(c), itm0.x);
    const float Y = dot(L, float3(0.2126, 0.7152, 0.0722));
    const float s = lerp(max(L.r, max(L.g, L.b)), Y, 2.0 / 3.0);
    const float3 g = lerp(ItmGain(s).xxx, float3(ItmGain(L.r), ItmGain(L.g), ItmGain(L.b)), itm1.y);
    return PqOetf(max(mul(M709to2020, L * g * itm0.y), 0.0) / 10000.0);
}
float3 SdrToHdr10(float3 c) { return itmOn > 0.5 ? ItmPushMpc(c) : SdrToPq(c); }
// the bright-scene limiter on RTX Video HDR's output (an SDR source only): the light above paper white x g, on the
// BT.2020 luminance with the colour ratios kept (the same cap as PushMPC's curve, on the expansion only)
float3 RtxLimit(float3 pq) {
    const float3 L = PqEotf(pq) * 10000.0;
    const float Y = dot(L, float3(0.2627, 0.6780, 0.0593));
    if (Y <= itm2.z) return pq;
    return PqOetf(L * ((itm2.z + itm2.y * (Y - itm2.z)) / Y) / 10000.0);
}
// the final 10-bit quantisation of PushMPC's SDR to HDR output: triangular (TPDF) dither of +-1 LSB, a fixed pattern
// (the same on a real frame and its generated frames); never on an HDR or pass-through stream (those stay exact)
static float3 g_dither = 0;
float Hash01(uint2 p, uint k) { uint h = p.x * 1973u + p.y * 9277u + k * 26699u; h = (h ^ 61u) ^ (h >> 16); h *= 9u; h ^= h >> 4; h *= 0x27d4eb2du; h ^= h >> 15; return float(h) * (1.0 / 4294967296.0); }
float Tpdf(uint2 p, uint k) { return Hash01(p, k) + Hash01(p, k + 101u) - 1.0; }
void SetDither(uint2 p, bool on) { g_dither = on && itm1.z > 0.5 ? float3(Tpdf(p, 1u), Tpdf(p, 2u), Tpdf(p, 3u)) : 0.0; }
uint Code10(float v, float d) { return (uint)clamp(round(v + d), 0.0, 1023.0); }
uint PackY410(float3 yuvCodes) { return Code10(yuvCodes.y, g_dither.y) | (Code10(yuvCodes.x, g_dither.x) << 10) | (Code10(yuvCodes.z, g_dither.z) << 20) | (3u << 30); }
float P16(float code10, float d) { return clamp(round(code10 + d), 0.0, 1023.0) * (64.0 / 65535.0); }
// R'G'B' (PQ, BT.2020) -> Y'CbCr BT.2020 non-constant luminance, 10-bit studio codes (Y, Cb, Cr), float, unrounded
float3 Enc2020(float3 c) {
    float y = dot(c, float3(0.2627, 0.6780, 0.0593));
    return float3(64.0 + 876.0 * y, 512.0 + 896.0 * (c.b - y) / 1.8814, 512.0 + 896.0 * (c.r - y) / 1.4746);
}
float3 PushRgb(float2 uv) { float3 c = saturate(t0.SampleLevel(s0, uv, 0).rgb); return sdrIn > 0.5 ? SdrToHdr10(c) : itm2.x > 0.5 ? RtxLimit(c) : c; }
// source codes (Y, Cb, Cr) at a luma/chroma position; an SDR source is converted to the HDR10 signal
float3 SrcCodes(float2 uvY, float2 uvC) {
    const float ys = t0.SampleLevel(s0, uvY, 0).r;
    const float2 cs = t1.SampleLevel(s0, uvC, 0).rg;
    float3 codes = float3(ys, cs) * codeScale;
    if (dvP5 > 0.5 && dv6.w > 0.5) codes = Enc2020(DoviP5ToPq(saturate(float3(ys, cs) * dvNorm)));
    else if (srcSdr > 0.5) codes = Enc2020(SdrToHdr10(saturate(YuvToRgb((codes.x - 64.0) / 876.0, (codes.yz - 512.0) / 896.0))));
    else if (flags.w > 0.5) codes = Enc2020(HlgToPq(YuvToRgb((codes.x - 64.0) / 876.0, (codes.yz - 512.0) / 896.0)));
    return codes;
}
// the source's chroma is left-sited (MPEG-2): at output position uv, its texture coordinate is +0.5 source luma pixel
float2 SrcChromaUv(float2 uv) { return uv + float2(0.5 / srcSize.x, 0.0); }
// pushcore HDR10 (R'G'B' PQ, BT.2020, full range) -> Y410: float maths, one rounding to the 10-bit codes
[numthreads(8, 8, 1)] void CS_RGB2Y410(uint3 id : SV_DispatchThreadID) {
    if (id.x >= outSize.x || id.y >= outSize.y) return;
    SetDither(id.xy, true);   // RGB -> Y'CbCr: new codes, dithered
    uOut[id.xy] = PackY410(Enc2020(OsdApply(PushRgb((float2(id.xy) + 0.5) / float2(outSize)), float2(id.xy) + 0.5, true)));
}
// source NV12/P010 -> Y410 (warm-up/reload frames): chroma upsampled, scaled
[numthreads(8, 8, 1)] void CS_P0102Y410(uint3 id : SV_DispatchThreadID) {
    if (id.x >= outSize.x || id.y >= outSize.y) return;
    SetDither(id.xy, (srcSdr > 0.5 && itmOn > 0.5) || dvP5 > 0.5 || flags.w > 0.5);   // converted source; a pass-through stays exact
    float2 uv = (float2(id.xy) + 0.5) / float2(outSize);
    uOut[id.xy] = PackY410(SrcCodes(uv, SrcChromaUv(uv)));
}
// Y416 (16-bit 4:4:4, preferred): R16G16B16A16_UNORM view: R = Cb, G = Y', B = Cr, A = alpha. The 10-bit studio
// codes are scaled to 16 bits (x 64) without rounding, so pushcore's 10-bit RGB passes the matrix without the rounding
// to 10-bit codes that Y410 needs; a P010 source passes exactly (its 10-bit codes x 64).
RWTexture2D<unorm float4> uOut16 : register(u3);
float4 Y416Of(float3 yuvCodes) { return float4(saturate(yuvCodes.y * 64.0 / 65535.0), saturate(yuvCodes.x * 64.0 / 65535.0), saturate(yuvCodes.z * 64.0 / 65535.0), 1); }
[numthreads(8, 8, 1)] void CS_RGB2Y416(uint3 id : SV_DispatchThreadID) {
    if (id.x >= outSize.x || id.y >= outSize.y) return;
    uOut16[id.xy] = Y416Of(Enc2020(OsdApply(PushRgb((float2(id.xy) + 0.5) / float2(outSize)), float2(id.xy) + 0.5, true)));
}
[numthreads(8, 8, 1)] void CS_P0102Y416(uint3 id : SV_DispatchThreadID) {
    if (id.x >= outSize.x || id.y >= outSize.y) return;
    float2 uv = (float2(id.xy) + 0.5) / float2(outSize);
    uOut16[id.xy] = Y416Of(SrcCodes(uv, SrcChromaUv(uv)));
}
// P010 output (4:2:0, when MPC-VR refuses Y416 and Y410): same matrix and range as Y410. Chroma left-sited (MPEG-2/HDR10:
// co-sited with the even luma column, between the two luma rows): [1 2 1] horizontal x [1 1] vertical average of the
// Cb/Cr of the six luma positions around it.
float3 RgbAt(int2 p) { p = clamp(p, int2(0, 0), int2(outSize) - 1); return OsdApply(PushRgb((float2(p) + 0.5) / float2(outSize)), float2(p) + 0.5, true); }
[numthreads(8, 8, 1)] void CS_RGB2P010_Y(uint3 id : SV_DispatchThreadID) {
    if (id.x >= outSize.x || id.y >= outSize.y) return;
    SetDither(id.xy, true);   // RGB -> Y'CbCr: new codes, dithered
    uY[id.xy] = P16(Enc2020(RgbAt(int2(id.xy))).x, g_dither.x);
}
[numthreads(8, 8, 1)] void CS_RGB2P010_UV(uint3 id : SV_DispatchThreadID) {
    if (id.x >= outSize.x / 2 || id.y >= outSize.y / 2) return;
    float2 cc = 0;
    [unroll] for (int dy = 0; dy < 2; dy++) {
        [unroll] for (int dx = -1; dx <= 1; dx++) {
            cc += (dx == 0 ? 2.0 : 1.0) * Enc2020(RgbAt(int2(id.x * 2 + dx, id.y * 2 + dy))).yz;
        }
    }
    cc /= 8.0;
    SetDither(id.xy + 0x8000u, true);
    uUV[id.xy] = float2(P16(cc.x, g_dither.y), P16(cc.y, g_dither.z));
}
// source NV12/P010 -> P010 at the output size (warm-up/reload frames): luma resampled; chroma resampled at the output's
// left-sited chroma position (luma x = 2i, between rows 2j and 2j+1)
[numthreads(8, 8, 1)] void CS_P0102P010_Y(uint3 id : SV_DispatchThreadID) {
    if (id.x >= outSize.x || id.y >= outSize.y) return;
    float2 uv = (float2(id.xy) + 0.5) / float2(outSize);
    SetDither(id.xy, (srcSdr > 0.5 && itmOn > 0.5) || dvP5 > 0.5 || flags.w > 0.5);   // converted source; a pass-through stays exact
    uY[id.xy] = P16(SrcCodes(uv, SrcChromaUv(uv)).x, g_dither.x);
}
[numthreads(8, 8, 1)] void CS_P0102P010_UV(uint3 id : SV_DispatchThreadID) {
    if (id.x >= outSize.x / 2 || id.y >= outSize.y / 2) return;
    float2 uv = float2((2.0 * id.x + 0.5) / outSize.x, (2.0 * id.y + 1.0) / outSize.y);
    float3 c = SrcCodes(uv, SrcChromaUv(uv));
    SetDither(id.xy + 0x8000u, (srcSdr > 0.5 && itmOn > 0.5) || dvP5 > 0.5 || flags.w > 0.5);
    uUV[id.xy] = float2(P16(c.y, g_dither.y), P16(c.z, g_dither.z));
}
// The Auto limiter's statistics of a real SDR frame (pushcore's RGB8, before the curve), on a 1/8 x 1/8 grid: sums of
// Y * E(s) / s (the extra light at k = 1, E = the shoulder term), Y (linear) and Y' (the signal, for scene changes), x 1024
RWByteAddressBuffer uStats : register(u4);
groupshared uint gsA, gsB, gsM, gsN;
[numthreads(8, 8, 1)] void CS_ItmStats(uint3 id : SV_DispatchThreadID, uint gi : SV_GroupIndex) {
    if (gi == 0) { gsA = 0; gsB = 0; gsM = 0; gsN = 0; }
    GroupMemoryBarrierWithGroupSync();
    const uint2 p = id.xy * 8u + 4u;
    if (p.x < outSize.x && p.y < outSize.y && sdrIn < 0.5) {
        // RTX Video HDR's output (PQ BT.2020): light above paper white and up to it, in paper-white units
        const float3 c = saturate(t0.SampleLevel(s0, (float2(p) + 0.5) / float2(outSize), 0).rgb);
        const float Y = dot(PqEotf(c) * 10000.0, float3(0.2627, 0.6780, 0.0593)) / itm2.z;
        uint o;
        InterlockedAdd(gsA, uint(min(max(Y - 1.0, 0.0), 8.0) * 1024.0 + 0.5), o);
        InterlockedAdd(gsB, uint(min(Y, 1.0) * 1024.0 + 0.5), o);
        InterlockedAdd(gsM, uint(dot(c, float3(0.2627, 0.6780, 0.0593)) * 1024.0 + 0.5), o);
        InterlockedAdd(gsN, 1u, o);
    } else if (p.x < outSize.x && p.y < outSize.y) {
        const float3 c = saturate(t0.SampleLevel(s0, (float2(p) + 0.5) / float2(outSize), 0).rgb);
        const float3 L = pow(c, itm0.x);
        const float Y = dot(L, float3(0.2126, 0.7152, 0.0722));
        const float s = lerp(max(L.r, max(L.g, L.b)), Y, 2.0 / 3.0);
        const float e = s > 1e-6 ? Y * pow(saturate((s - itm0.w) / (1.0 - itm0.w)), itm1.x) / s : 0.0;
        uint o;
        InterlockedAdd(gsA, uint(min(e, 4.0) * 1024.0 + 0.5), o);
        InterlockedAdd(gsB, uint(Y * 1024.0 + 0.5), o);
        InterlockedAdd(gsM, uint(dot(c, float3(0.2126, 0.7152, 0.0722)) * 1024.0 + 0.5), o);
        InterlockedAdd(gsN, 1u, o);
    }
    GroupMemoryBarrierWithGroupSync();
    if (gi == 0 && gsN) { uStats.InterlockedAdd(0, gsA); uStats.InterlockedAdd(4, gsB); uStats.InterlockedAdd(8, gsM); uStats.InterlockedAdd(12, gsN); }
}
)";

static HRESULT Compile(const char* entry, const char* target, ComPtr<ID3DBlob>& out)
{
    if (fs::Shaders().Get(entry, target, out)) return S_OK;   // fast start: compiled at the input connection or read from the cache
    ComPtr<ID3DBlob> err;
    HRESULT hr = D3DCompile(kHlsl, strlen(kHlsl), "pushmpcfilter", nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &out, &err);
    if (FAILED(hr) && err) Log(std::string("shader compile: ") + (const char*)err->GetBufferPointer());
    return hr;
}
// fast start: every entry point the filter compiles, compiled in parallel once per process and kept in a cache file
static void StartShaderCache()
{
    static const std::vector<fs::ShaderCache::Entry> entries = {
        { "VS", "vs_5_0" }, { "PS_RGB", "ps_5_0" }, { "PS_YUV", "ps_5_0" }, { "CS_RGB2Y410", "cs_5_0" }, { "CS_P0102Y410", "cs_5_0" },
        { "CS_RGB2Y416", "cs_5_0" }, { "CS_P0102Y416", "cs_5_0" }, { "CS_RGB2P010_Y", "cs_5_0" }, { "CS_RGB2P010_UV", "cs_5_0" },
        { "CS_P0102P010_Y", "cs_5_0" }, { "CS_P0102P010_UV", "cs_5_0" }, { "CS_ItmStats", "cs_5_0" } };
    const std::wstring base = LocalAppData();
    fs::Shaders().Start(kHlsl, entries, base.empty() ? std::wstring() : pm::DataRootWin(base) + L"\\cache", PUSHMPC_VERSION_STR, &Log);
}
// ------------------------------------------------------------------------------------------------ output formats
// NV12/P010 = the source format (pass-through); Y416/Y410/P010H = processed HDR10 output (in that order of preference)
enum class Fmt { None, BGRA, Y410, NV12, P010, P010H, Y416 };
static const char* FmtName(Fmt f) { switch (f) { case Fmt::BGRA: return "ARGB32 (BGRA)"; case Fmt::Y410: return "Y410"; case Fmt::Y416: return "Y416"; case Fmt::NV12: return "NV12"; case Fmt::P010: return "P010"; case Fmt::P010H: return "P010 (HDR10 output)"; default: return "none"; } }
static DXGI_FORMAT Dxgi(Fmt f) { switch (f) { case Fmt::BGRA: return DXGI_FORMAT_B8G8R8A8_UNORM; case Fmt::Y410: return DXGI_FORMAT_Y410; case Fmt::Y416: return DXGI_FORMAT_Y416; case Fmt::NV12: return DXGI_FORMAT_NV12; case Fmt::P010: case Fmt::P010H: return DXGI_FORMAT_P010; default: return DXGI_FORMAT_UNKNOWN; } }
static bool IsHdrFmt(Fmt f) { return f == Fmt::Y410 || f == Fmt::Y416 || f == Fmt::P010H; }
// the multiplier cap has one source (VFG16 track): pushcore's PUSHCORE_MAX_MULTIPLIER; the filter's settings and Auto follow it
static_assert(pm::kMaxSmoother == int(PUSHCORE_MAX_MULTIPLIER), "kMaxSmoother (PushMpcSettings.h) must equal PUSHCORE_MAX_MULTIPLIER (pushcore_abi.h)");
// MPC Video Renderer's SDR "display nits" (HKCU\Software\MPC-BE Filters\MPC Video Renderer, DisplayNits, 25..400, default
// 125: IVideoRenderer.h SDR_NITS_*): the SDR white its own HDR to SDR tone map uses. Read only; PushMPC's tone map uses the
// same white, so the picture does not change brightness with the route.
static int MpcVrSdrNits()
{
    DWORD v = 0, sz = sizeof(v), type = 0;
    HKEY k = nullptr;
    int nits = 125;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\MPC-BE Filters\\MPC Video Renderer", 0, KEY_READ, &k) == ERROR_SUCCESS) {
        if (RegQueryValueExW(k, L"DisplayNits", nullptr, &type, (BYTE*)&v, &sz) == ERROR_SUCCESS && type == REG_DWORD && v >= 25 && v <= 400) nits = int(v);
        RegCloseKey(k);
    }
    return nits;
}
struct OutFmt {
    Fmt fmt = Fmt::None;
    UINT w = 0, h = 0;
    bool operator==(const OutFmt& o) const { return fmt == o.fmt && w == o.w && h == o.h; }
    bool operator!=(const OutFmt& o) const { return !(*this == o); }
    std::string Str() const { return std::format("{} {}x{}", FmtName(fmt), w, h); }
};

class CPushMpcFilter;

// ------------------------------------------------------------------------------------------------ D3D11 sample + allocator
// Side data (IMediaSideData, LAV's contract) travels with the sample: HDR mastering metadata and content light level
// for MPC-VR's HDR passthrough/tone mapping; HDR10+ and the Dolby Vision RPU go on every processed sample (a generated
// frame carries the earlier source frame's), except where the RPU no longer fits the picture: profile 5 (converted,
// ToP5Output) and an HLG base converted to PQ (pm::DvRpuRule); the 3D offset as it came.
static const GUID* const kSideGuids[] = { &IID_MediaSideDataHDR, &IID_MediaSideDataHDRContentLightLevel, &IID_MediaSideDataHDR10Plus,
    &IID_MediaSideDataDOVIMetadataV2, &IID_MediaSideDataDOVIRPU, &IID_MediaSideData3DOffset };
struct SideData {
    std::map<GUID, std::vector<BYTE>, bool(*)(const GUID&, const GUID&)> m{ [](const GUID& a, const GUID& b) { return memcmp(&a, &b, sizeof(GUID)) < 0; } };
    void CopyFrom(IUnknown* src, bool all)
    {
        m.clear();
        ComPtr<IMediaSideData> sd;
        if (!src || FAILED(src->QueryInterface(__uuidof(IMediaSideData), (void**)&sd))) return;
        for (const GUID* g : kSideGuids) {
            if (!all && *g != IID_MediaSideDataHDR && *g != IID_MediaSideDataHDRContentLightLevel) continue;
            const BYTE* p = nullptr; size_t n = 0;
            if (SUCCEEDED(sd->GetSideData(*g, &p, &n)) && p && n) m[*g] = std::vector<BYTE>(p, p + n);
        }
    }
};


// ------------------------------------------------------------------------------------------------ Dolby Vision profile 5
// PushFPS's own player converts a profile-5 base layer per frame from its RPU (include/veyra/source/DolbyVisionRpu.h,
// buildDolbyVisionP5, from FFmpeg's AVDOVIMetadata). LAV hands the same parsed RPU as MediaSideDataDOVIMetadata
// (field for field the FFmpeg structure, matrices already as doubles), so this is that function on LAV's layout:
// same 64-sample least-squares projection of each reshaping curve on {1, sqrt(x), x}, same placeholder rule, same
// fixed HPE LMS->BT.2020 matrix folded with the RPU's rgb_to_lms. The result goes to pushcore with each submit and is
// applied on the GPU by PushFPS's YUV pass (and by this filter's warm-up shaders).
struct DvP5 {
    bool active = false, usable = false, unsupported = false, placeholder = false;
    float ycc[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
    float lms[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
    float curve[3][3] = { { 0, 0, 1 }, { 0, 0, 1 }, { 0, 0, 1 } };
    bool exact = false;                 // the exact reshaping below (pushcore PUSHCORE_FEATURE_DV_P5_EXACT, the warm-up shader)
    float exactCurve[3][59][4] = {};    // PushFPS's P7 curve-texture layout, see DvPackExact
};
static constexpr double kDvP5LmsToRgb[9] = { 3.06441879, -2.16597676, 0.10155818, -0.65612108, 1.78554118, -0.12943749, 0.01736321, -0.04725154, 1.03004253 };
using DvCurve = std::remove_reference_t<decltype(std::declval<MediaSideDataDOVIMetadata>().Mapping.curves[0])>;
static int DvPiece(const DvCurve& c, double maxCode, double x)
{
    if (c.num_pivots < 2) return -1;
    for (int i = 0; i + 1 < int(c.num_pivots); ++i) if (x <= double(c.pivots[i + 1]) / maxCode) return i;
    return int(c.num_pivots) - 2;
}
static bool DvFit(const MediaSideDataDOVIMetadata& m, int component, float coeffs[3])
{
    const DvCurve& c = m.Mapping.curves[component];
    if (c.num_pivots < 2 || c.num_pivots > LAV_DOVI_MAX_PIECES + 1) return false;
    if (m.Header.bl_bit_depth == 0 || m.Header.bl_bit_depth > 16) return false;
    const double maxCode = double((1u << m.Header.bl_bit_depth) - 1u);
    const double denom = std::ldexp(1.0, int(m.Header.coef_log2_denom));
    double normal[3][3] = {}, rhs[3] = {};
    for (int s = 0; s < 64; ++s) {
        const double x = double(s) / 63.0;
        const int piece = DvPiece(c, maxCode, x);
        if (piece < 0 || c.mapping_idc[piece] != 0 /* polynomial */ || c.poly_order[piece] > 2) return false;
        double y = 0.0;
        for (int k = int(c.poly_order[piece]); k >= 0; --k) y = y * x + double(c.poly_coef[piece][k]) / denom;
        const double basis[3] = { 1.0, std::sqrt(x), x };
        for (int a = 0; a < 3; ++a) { for (int b = 0; b < 3; ++b) normal[a][b] += basis[a] * basis[b]; rhs[a] += basis[a] * y; }
    }
    double mm[3][4] = {};
    for (int a = 0; a < 3; ++a) { for (int b = 0; b < 3; ++b) mm[a][b] = normal[a][b]; mm[a][3] = rhs[a]; }
    for (int col = 0; col < 3; ++col) {
        int pivot = col;
        for (int row = col + 1; row < 3; ++row) if (std::fabs(mm[row][col]) > std::fabs(mm[pivot][col])) pivot = row;
        if (std::fabs(mm[pivot][col]) < 1e-12) return false;
        if (pivot != col) for (int k = col; k <= 3; ++k) std::swap(mm[col][k], mm[pivot][k]);
        for (int row = col + 1; row < 3; ++row) { const double f = mm[row][col] / mm[col][col]; for (int k = col; k <= 3; ++k) mm[row][k] -= f * mm[col][k]; }
    }
    double sol[3] = {};
    for (int row = 2; row >= 0; --row) {
        double v = mm[row][3];
        for (int k = row + 1; k < 3; ++k) v -= mm[row][k] * sol[k];
        sol[row] = v / mm[row][row];
    }
    for (int k = 0; k < 3; ++k) { if (!std::isfinite(sol[k])) return false; coeffs[k] = float(sol[k]); }
    return true;
}
// The exact reshaping of one RPU (piece-wise polynomial order 1-2 and MMR order 1-3, up to 8 pieces) in PushFPS's P7
// curve-texture layout, evaluated by its PickSegment / PolyEvaluate / MmrEvaluate (and the same code in the warm-up
// shader): per component 8 segments x 7 vec4 + 3 pivot vec4; segment row 6 = (kind 0 poly / 1 MMR, order, MMR
// constant, 0); row 58 = (9th pivot, mode 0 identity / 1 single MMR / 2 segmented, 0, pieces). The polynomial is the
// RPU's on the normalised signal (as libplacebo and MPC-VR evaluate it); PolyEvaluate works on 0..1023 codes, so the
// coefficients are stored as (c0 x 1023, c1, c2 / 1023). False: a mapping outside the specification (a broken RPU).
static bool DvPackExact(const MediaSideDataDOVIMetadata& m, float out[3][59][4])
{
    if (m.Header.bl_bit_depth < 8 || m.Header.bl_bit_depth > 16 || m.Header.coef_log2_denom > 32) return false;
    const double maxCode = double((1u << m.Header.bl_bit_depth) - 1u), scale = std::ldexp(1.0, -int(m.Header.coef_log2_denom));
    std::memset(out, 0, sizeof(float) * 3 * 59 * 4);
    for (int comp = 0; comp < 3; ++comp) {
        const DvCurve& c = m.Mapping.curves[comp];
        const int pieces = int(c.num_pivots) - 1;
        if (pieces < 1 || pieces > LAV_DOVI_MAX_PIECES) return false;
        for (int i = 1; i < int(c.num_pivots); ++i) if (c.pivots[i] < c.pivots[i - 1]) return false;
        bool anyPoly = false, identity = pieces == 1;
        for (int seg = 0; seg < pieces; ++seg) {
            const int base = seg * 7;
            if (c.mapping_idc[seg] == 0) {
                const int order = c.poly_order[seg];
                if (order < 1 || order > 2) return false;
                const double c0 = double(c.poly_coef[seg][0]) * scale, c1 = double(c.poly_coef[seg][1]) * scale, c2 = order >= 2 ? double(c.poly_coef[seg][2]) * scale : 0.0;
                out[comp][base][0] = float(c0 * 1023.0); out[comp][base][1] = float(c1); out[comp][base][2] = float(c2 / 1023.0);
                out[comp][base + 6][0] = 0.0f; out[comp][base + 6][1] = float(order);
                identity = identity && std::fabs(c0) < 1e-9 && std::fabs(c1 - 1.0) < 1e-9 && std::fabs(c2) < 1e-9;
                anyPoly = true;
            } else if (c.mapping_idc[seg] == 1) {
                const int order = c.mmr_order[seg];
                if (order < 1 || order > 3) return false;
                out[comp][base + 6][0] = 1.0f; out[comp][base + 6][1] = float(order); out[comp][base + 6][2] = float(double(c.mmr_constant[seg]) * scale);
                for (int j = 0; j < order; ++j) {
                    for (int k = 0; k < 3; ++k) out[comp][base + j * 2][k] = float(double(c.mmr_coef[seg][j][k]) * scale);
                    for (int k = 0; k < 4; ++k) out[comp][base + j * 2 + 1][k] = float(double(c.mmr_coef[seg][j][3 + k]) * scale);
                }
                identity = false;
            } else return false;
        }
        for (int i = 0; i < int(c.num_pivots); ++i) out[comp][56 + i / 4][i % 4] = float(double(c.pivots[i]) / maxCode);
        out[comp][58][3] = float(pieces);
        out[comp][58][1] = identity ? 0.0f : (pieces > 1 || anyPoly) ? 2.0f : 1.0f;
    }
    return true;
}
static DvP5 BuildDvP5(const MediaSideDataDOVIMetadata& m)
{
    DvP5 out;
    double yccEnergy = 0, lmsEnergy = 0;
    for (int i = 0; i < 9; ++i) { yccEnergy += std::fabs(m.ColorMetadata.ycc_to_rgb_matrix[i]); lmsEnergy += std::fabs(m.ColorMetadata.rgb_to_lms_matrix[i]); }
    if (yccEnergy < 1e-6 || lmsEnergy < 1e-6) return out; // no colour block: not usable
    out.active = true;
    for (int i = 0; i < 9; ++i) out.ycc[i] = float(m.ColorMetadata.ycc_to_rgb_matrix[i]);
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) {
            double sum = 0;
            for (int k = 0; k < 3; ++k) sum += kDvP5LmsToRgb[r * 3 + k] * m.ColorMetadata.rgb_to_lms_matrix[k * 3 + c];
            out.lms[r * 3 + c] = float(sum);
        }
    bool placeholder = true;
    int described = 0;
    for (int comp = 0; comp < 3; ++comp) {
        float p[3] = { 0, 0, 1 };
        if (!DvFit(m, comp, p)) { if (m.Mapping.curves[comp].num_pivots >= 2) out.unsupported = true; placeholder = false; continue; }
        ++described;
        if (std::fabs(p[1]) < 1e-4f && std::fabs(p[2]) < 1e-4f) continue; // flat placeholder: identity
        placeholder = false;
        for (int k = 0; k < 3; ++k) out.curve[comp][k] = p[k];
    }
    out.placeholder = placeholder;
    out.usable = described == 3;
    // the exact reshaping: every valid RPU (MMR included); only a broken one falls back to the projection / holding
    out.exact = DvPackExact(m, out.exactCurve);
    if (out.exact) { out.usable = true; out.unsupported = false; out.placeholder = false; }
    return out;
}
// One HDR10 static metadata builder for every path that makes its own (Dolby Vision P5, SDR to HDR, HLG): mastering
// display (primaries: 0 = P3-D65, 1 = BT.2020; max / min cd/m2, min never 0: MPC-VR then ignores MaxCLL) and content
// light levels (cll 0 = none)
static void SetHdr10Side(SideData& s, int primaries, double maxLum, double minLum, unsigned cll, unsigned fall)
{
    MediaSideDataHDR h = {};
    if (primaries == 1) { h.display_primaries_x[0] = 0.170; h.display_primaries_y[0] = 0.797; h.display_primaries_x[1] = 0.131; h.display_primaries_y[1] = 0.046;
                          h.display_primaries_x[2] = 0.708; h.display_primaries_y[2] = 0.292; }   // G, B, R
    else { h.display_primaries_x[0] = 0.265; h.display_primaries_y[0] = 0.690; h.display_primaries_x[1] = 0.150; h.display_primaries_y[1] = 0.060;
           h.display_primaries_x[2] = 0.680; h.display_primaries_y[2] = 0.320; }
    h.white_point_x = 0.3127; h.white_point_y = 0.3290;
    h.max_display_mastering_luminance = maxLum; h.min_display_mastering_luminance = minLum > 0.0 ? minLum : 0.0001;
    s.m[IID_MediaSideDataHDR] = std::vector<BYTE>((const BYTE*)&h, (const BYTE*)&h + sizeof(h));
    if (cll) { MediaSideDataHDRContentLightLevel l = { cll, fall }; s.m[IID_MediaSideDataHDRContentLightLevel] = std::vector<BYTE>((const BYTE*)&l, (const BYTE*)&l + sizeof(l)); }
}
// a source's mastering metadata with min 0 ("unknown"): 0.0001, so MPC-VR uses its MaxCLL (it skips MaxCLL when min is 0)
static void FixHdrMin(SideData& s)
{
    auto it = s.m.find(IID_MediaSideDataHDR);
    if (it == s.m.end() || it->second.size() != sizeof(MediaSideDataHDR)) return;
    auto* h = reinterpret_cast<MediaSideDataHDR*>(it->second.data());
    if (h->min_display_mastering_luminance <= 0.0) h->min_display_mastering_luminance = 0.0001;
}
static double PqToNits(double e)
{
    const double p = std::pow(std::clamp(e, 0.0, 1.0), 1.0 / 78.84375);
    return 10000.0 * std::pow(std::max(p - 0.8359375, 0.0) / (18.8515625 - 18.6875 * p), 1.0 / 0.1593017578125);
}
// Dolby Vision level 6 (static HDR10 metadata in the RPU): mastering max/min luminance, MaxCLL, MaxFALL; false = absent
static bool DvLevel6(const MediaSideDataDOVIMetadata& m, double& maxLum, double& minLum, unsigned& cll, unsigned& fall)
{
    for (int i = 0; i < LAV_DOVI_MAX_EXTENSIONS; ++i) {
        if (m.Extensions[i].level != 6) continue;
        const auto& l6 = m.Extensions[i].Level6;
        maxLum = l6.max_luminance; minLum = l6.min_luminance / 10000.0; cll = l6.max_cll; fall = l6.max_fall;
        return l6.max_luminance > 0;
    }
    return false;
}
// Input side: LAV attaches side data (HDR mastering metadata, content light level, Dolby Vision RPU) only to samples
// that implement IMediaSideData, i.e. samples of the downstream pin's allocator. The input pin's allocator is a memory
// allocator whose samples carry it; the filter clears it after each frame (samples are recycled).
interface __declspec(uuid("6D3A6E2B-5B0B-4C9E-9F43-2B3C8B6C1A71")) IPushMpcSideClear : public IUnknown { STDMETHOD_(void, ClearSide)() PURE; };
class CSideSample : public CMediaSample, public IMediaSideData, public IPushMpcSideClear
{
public:
    CSideSample(CBaseAllocator* a, HRESULT* phr, LPBYTE buf, LONG len) : CMediaSample(NAME("PushMpc input sample"), a, phr, buf, len) {}
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override
    {
        if (riid == __uuidof(IMediaSideData)) { *ppv = static_cast<IMediaSideData*>(this); AddRef(); return S_OK; }
        if (riid == __uuidof(IPushMpcSideClear)) { *ppv = static_cast<IPushMpcSideClear*>(this); AddRef(); return S_OK; }
        return CMediaSample::QueryInterface(riid, ppv);
    }
    STDMETHODIMP_(ULONG) AddRef() override { return CMediaSample::AddRef(); }
    STDMETHODIMP_(ULONG) Release() override { return CMediaSample::Release(); }
    STDMETHODIMP SetSideData(GUID g, const BYTE* p, size_t n) override { if (!p || !n) return E_POINTER; side.m[g] = std::vector<BYTE>(p, p + n); return S_OK; }
    STDMETHODIMP GetSideData(GUID g, const BYTE** pp, size_t* pn) override
    {
        if (!pp || !pn) return E_POINTER;
        auto it = side.m.find(g);
        if (it == side.m.end()) return E_FAIL;
        *pp = it->second.data(); *pn = it->second.size();
        return S_OK;
    }
    STDMETHODIMP_(void) ClearSide() override { side.m.clear(); }
    SideData side;
};
class CSideMemAllocator : public CMemAllocator
{
public:
    CSideMemAllocator(HRESULT* phr) : CMemAllocator(NAME("PushMpc input allocator"), nullptr, phr) {}
protected:
    HRESULT Alloc() override
    {
        // CMemAllocator::Alloc with CSideSample instead of CMediaSample
        CAutoLock lck(this);
        HRESULT hr = CBaseAllocator::Alloc();
        if (FAILED(hr)) return hr;
        if (hr == S_FALSE) return NOERROR;
        if (m_pBuffer) ReallyFree();
        if (m_lSize < 0 || m_lPrefix < 0 || m_lCount < 0) return E_OUTOFMEMORY;
        LONG aligned = m_lSize + m_lPrefix;
        if (m_lAlignment > 1 && aligned % m_lAlignment) aligned += m_lAlignment - aligned % m_lAlignment;
        const LONGLONG total = LONGLONG(m_lCount) * aligned;
        if (total > MAXLONG) return E_OUTOFMEMORY;
        m_pBuffer = (PBYTE)VirtualAlloc(nullptr, SIZE_T(total), MEM_COMMIT, PAGE_READWRITE);
        if (!m_pBuffer) return E_OUTOFMEMORY;
        LPBYTE next = m_pBuffer;
        for (long i = 0; i < m_lCount; i++, next += aligned) {
            auto* s = new CSideSample(this, &hr, next + m_lPrefix, m_lSize);
            if (FAILED(hr)) { delete s; return hr; }
            m_lFree.Add(s);
            m_lAllocated++;
        }
        m_bChanged = FALSE;
        return NOERROR;
    }
};
class CPushInPin : public CTransformInputPin
{
public:
    CPushInPin(CTransformFilter* f, HRESULT* phr) : CTransformInputPin(NAME("PushMpc input"), f, phr, L"Input") {}
    STDMETHODIMP GetAllocator(IMemAllocator** pp) override
    {
        CheckPointer(pp, E_POINTER);
        CAutoLock lck(m_pLock);
        if (!m_pAllocator) {
            HRESULT hr = S_OK;
            auto* a = new CSideMemAllocator(&hr);
            if (FAILED(hr)) { delete a; return hr; }
            a->NonDelegatingQueryInterface(IID_IMemAllocator, (void**)&m_pAllocator);
        }
        m_pAllocator->AddRef();
        *pp = m_pAllocator;
        return S_OK;
    }
};

class CD3D11Sample : public CMediaSample, public IMediaSampleD3D11, public IMediaSideData
{
public:
    CD3D11Sample(CBaseAllocator* a, HRESULT* phr) : CMediaSample(NAME("PushMpc D3D11 sample"), a, phr, nullptr, 0) {}
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override
    {
        if (riid == __uuidof(IMediaSampleD3D11)) { *ppv = static_cast<IMediaSampleD3D11*>(this); AddRef(); return S_OK; }
        if (riid == __uuidof(IMediaSideData)) { *ppv = static_cast<IMediaSideData*>(this); AddRef(); return S_OK; }
        return CMediaSample::QueryInterface(riid, ppv);
    }
    STDMETHODIMP_(ULONG) AddRef() override { return CMediaSample::AddRef(); }
    STDMETHODIMP_(ULONG) Release() override { return CMediaSample::Release(); }
    STDMETHODIMP GetD3D11Texture(int nView, ID3D11Texture2D** ppTexture, UINT* pArraySlice) override
    {
        if (nView != 0 || !ppTexture || !tex) return E_INVALIDARG;
        *ppTexture = tex.Get(); tex->AddRef();
        if (pArraySlice) *pArraySlice = 0;
        return S_OK;
    }
    STDMETHODIMP SetSideData(GUID g, const BYTE* p, size_t n) override { if (!p || !n) return E_POINTER; side.m[g] = std::vector<BYTE>(p, p + n); return S_OK; }
    STDMETHODIMP GetSideData(GUID g, const BYTE** pp, size_t* pn) override
    {
        if (!pp || !pn) return E_POINTER;
        auto it = side.m.find(g);
        if (it == side.m.end()) return E_FAIL;
        *pp = it->second.data(); *pn = it->second.size();
        return S_OK;
    }
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11UnorderedAccessView> uav; // Y410 (R32_UINT view)
    OutFmt fmt;
    SideData side;
    int index = 0;
};

class CD3D11Allocator : public CBaseAllocator
{
public:
    CD3D11Allocator(HRESULT* phr) : CBaseAllocator(NAME("PushMpc D3D11 allocator"), nullptr, phr, TRUE, FALSE) {}
    ~CD3D11Allocator() override { Decommit(); ReallyFree(); }
    ComPtr<ID3D11Device> device;
    OutFmt fmt;
    // (re)creates the sample's texture for a format/size; only for a sample that is not in use (just taken from the free list)
    static HRESULT EnsureTexture(ID3D11Device* dev, CD3D11Sample* s, const OutFmt& f)
    {
        if (s->tex && s->fmt == f) return S_OK;
        s->tex.Reset(); s->rtv.Reset(); s->uav.Reset(); s->fmt = {};
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = f.w; td.Height = f.h; td.MipLevels = 1; td.ArraySize = 1; td.Format = Dxgi(f.fmt);
        td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
        const bool yuv420 = f.fmt == Fmt::NV12 || f.fmt == Fmt::P010 || f.fmt == Fmt::P010H;
        // P010H: bound like decoder textures (MPC-VR's D3D11 VP takes them as input; an NV12 texture without
        // BIND_DECODER crashed stock MPC-VR's VP input setup, one with it played). Filled by a copy from a UAV scratch.
        td.BindFlags = f.fmt == Fmt::P010H ? (D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE)
            : yuv420 ? D3D11_BIND_SHADER_RESOURCE /* source-format samples: not used (see Fallback) */
            : (f.fmt == Fmt::Y410 || f.fmt == Fmt::Y416) ? (D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE) : (D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
        HRESULT hr = dev->CreateTexture2D(&td, nullptr, &s->tex);
        if (SUCCEEDED(hr) && (f.fmt == Fmt::Y410 || f.fmt == Fmt::Y416)) {
            D3D11_UNORDERED_ACCESS_VIEW_DESC ud = {};
            ud.Format = f.fmt == Fmt::Y416 ? DXGI_FORMAT_R16G16B16A16_UNORM : DXGI_FORMAT_R32_UINT;
            ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
            hr = dev->CreateUnorderedAccessView(s->tex.Get(), &ud, &s->uav);
        } else if (SUCCEEDED(hr) && !yuv420) {
            D3D11_RENDER_TARGET_VIEW_DESC rd = {};
            rd.Format = td.Format;
            rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            hr = dev->CreateRenderTargetView(s->tex.Get(), &rd, &s->rtv);
        }
        if (FAILED(hr)) { Log(std::format("sample texture {} failed 0x{:08X}", f.Str(), uint32_t(hr))); s->tex.Reset(); s->rtv.Reset(); s->uav.Reset(); return hr; }
        s->fmt = f;
        return S_OK;
    }
protected:
    void Free() override { ReallyFree(); }
    HRESULT Alloc() override
    {
        CAutoLock lck(this);
        HRESULT hr = CBaseAllocator::Alloc();
        if (FAILED(hr)) return hr;
        // S_FALSE = requirements unchanged; the samples still exist only if a decommit has not freed them (Free() deletes
        // them, so a Stop -> Pause, e.g. a rate change, recommits with none: allocate again then)
        if (hr == S_FALSE && m_lAllocated == m_lCount) return S_OK;
        ReallyFree();
        if (!device) return E_FAIL;
        for (long i = 0; i < m_lCount; i++) {
            HRESULT hrs = S_OK;
            auto* s = new CD3D11Sample(this, &hrs);
            hr = EnsureTexture(device.Get(), s, fmt);
            if (FAILED(hr)) { delete s; return hr; }
            s->index = int(i);
            m_lFree.Add(s);
            m_lAllocated++;
        }
        m_bChanged = FALSE;
        Log(std::format("allocator: {} samples {} allocated", m_lCount, fmt.Str()));
        return S_OK;
    }
    void ReallyFree()
    {
        CMediaSample* s;
        while ((s = m_lFree.RemoveHead()) != nullptr) delete s;
        m_lAllocated = 0;
    }
};

// ------------------------------------------------------------------------------------------------ pins
class CPushOutPin : public CTransformOutputPin
{
public:
    CPushOutPin(CTransformFilter* f, HRESULT* phr) : CTransformOutputPin(NAME("PushMpc output"), f, phr, L"Output") {}
    HRESULT InitAllocator(IMemAllocator** ppAlloc) override;
    CD3D11Allocator* ours = nullptr; // set by InitAllocator in processed mode (the pin's m_pAllocator holds the reference)
    void SetMt(const CMediaType& mt) { CAutoLock lck(m_pLock); m_mt = mt; }
};

// ------------------------------------------------------------------------------------------------ filter
struct ReadyItem {
    CD3D11Sample* sample = nullptr; // AddRef'd
    REFERENCE_TIME start = 0, stop = 0;
    int kind = 0;                   // 0 real, 1 generated, 2 source (warm-up, reload, pass-through), 3 EOS marker
    uint64_t src = 0;
    uint32_t gen = 0;               // flush generation
    int64_t copiedQpc = 0;
};

class CPushMpcFilter : public CTransformFilter, public ISpecifyPropertyPages
{
public:
    DECLARE_IUNKNOWN
    static CUnknown* WINAPI CreateInstance(LPUNKNOWN pUnk, HRESULT* phr)
    {
        auto* f = new CPushMpcFilter(pUnk, phr);
        if (!f) *phr = E_OUTOFMEMORY;
        return f;
    }
    CPushMpcFilter(LPUNKNOWN pUnk, HRESULT* phr) : CTransformFilter(NAME("PushMpcFilter"), pUnk, CLSID_PushMpcFilter)
    {
        m_cfg = ReadConfig();
        m_hWake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        m_hLease = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        m_hSubmit = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        m_hTimer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!m_hTimer) m_hTimer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
        m_settingsSeen = g_settingsSerial.load();
        Log(std::format("filter {} created ({}); settings: enable {}, Auto preset {}, smoother {}, sharper {}, Neural Rendering {}, SDR to HDR {}, FG quality {}, upscale to {}, Neural Rendering Custom strength {}, "
            "upscale style {}, deband {} ({}), upscaler {}{}; HDR {}, lead {}, admission {}",
            PUSHMPC_VERSION_STR, (void*)this, m_cfg.enable, Narrow(pm::AutoPresetStr(m_cfg.user.preset)), Narrow(pm::ChoiceStr(m_cfg.user.smoother)), Narrow(pm::ChoiceStr(m_cfg.user.sharper)),
            Narrow(pm::NrPageLabel(pm::NrPageIndex(m_cfg.user.cleanUp, m_cfg.user.nrPreset))), Narrow(pm::OnOffStr(m_cfg.user.sdrToHdr)), Narrow(pm::FgQualityStr(m_cfg.user.fgQuality)),
            Narrow(pm::TargetStr(m_cfg.user.target)), Narrow(pm::StrengthLabel(m_cfg.user.strength)),
            Narrow(pm::VsrStyleStr(m_cfg.user.vsrStyle)), Narrow(pm::OnOffStr(m_cfg.user.deband)), Narrow(pm::DebandStrengthStr(m_cfg.user.debandStrength)),
            Narrow(pm::UpscalerStr(m_cfg.user.upscaler)), m_cfg.user.upscaler == pm::Upscaler::Auto ? "" : " (pinned)",
            m_cfg.hdrPushFps ? "HDR to SDR by PushMPC (HdrPushFpsToneMap)" : Narrow(std::wstring(L"HDR to SDR ") + pm::HdrToSdrStr(m_cfg.user.hdrToSdr)), m_cfg.leadUs, m_cfg.admission));
    }
    ~CPushMpcFilter() override
    {
        // timed per step (RC1 F7: one close took 9.2 s; the exit helper's line says how long after these steps it ran)
        const int64_t q0 = Qpc();
        ExitMark("filter teardown started");
        StopContent();   // ContentDetect's worker (the image model's thread ends with m_contentModel)
        if (!m_showKey.empty() && pm::CurrentShow() == m_showKey) pm::SetCurrentShow({});   // round 5: no show playing now
        StopThreads();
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
    }
    STDMETHODIMP NonDelegatingQueryInterface(REFIID riid, void** ppv) override
    {
        if (riid == IID_ISpecifyPropertyPages) return GetInterface(static_cast<ISpecifyPropertyPages*>(this), ppv);
        return CTransformFilter::NonDelegatingQueryInterface(riid, ppv);
    }
    STDMETHODIMP GetPages(CAUUID* pPages) override
    {
        if (!pPages) return E_POINTER;
        pPages->cElems = 2;
        pPages->pElems = (GUID*)CoTaskMemAlloc(2 * sizeof(GUID));
        if (!pPages->pElems) return E_OUTOFMEMORY;
        pPages->pElems[0] = CLSID_PushMpcPage;
        pPages->pElems[1] = CLSID_PushMpcAboutPage;
        return S_OK;
    }

    CBasePin* GetPin(int n) override
    {
        HRESULT hr = S_OK;
        if (!m_pInput) {
            m_pInput = new CPushInPin(this, &hr);
            m_pOutput = new CPushOutPin(this, &hr);
        }
        return n == 0 ? (CBasePin*)m_pInput : n == 1 ? (CBasePin*)m_pOutput : nullptr;
    }
    CPushOutPin* Out() { return static_cast<CPushOutPin*>(m_pOutput); }

    // --- media types
    static bool ParseVideo(const AM_MEDIA_TYPE* mt, BITMAPINFOHEADER& bih, REFERENCE_TIME& atpf, DWORD& ctrl, DWORD& interlace, DWORD& arx, DWORD& ary, RECT* src = nullptr)
    {
        ctrl = interlace = arx = ary = 0;
        if (src) *src = {};
        if (mt->formattype == FORMAT_VideoInfo2 && mt->cbFormat >= sizeof(VIDEOINFOHEADER2)) {
            auto* v = (const VIDEOINFOHEADER2*)mt->pbFormat;
            bih = v->bmiHeader; atpf = v->AvgTimePerFrame; ctrl = v->dwControlFlags; interlace = v->dwInterlaceFlags;
            arx = v->dwPictAspectRatioX; ary = v->dwPictAspectRatioY;
            if (src) *src = v->rcSource;
            return true;
        }
        if (mt->formattype == FORMAT_VideoInfo && mt->cbFormat >= sizeof(VIDEOINFOHEADER)) {
            auto* v = (const VIDEOINFOHEADER*)mt->pbFormat;
            bih = v->bmiHeader; atpf = v->AvgTimePerFrame;
            if (src) *src = v->rcSource;
            return true;
        }
        return false;
    }
    HRESULT CheckInputType(const CMediaType* mt) override
    {
        if (mt->majortype != MEDIATYPE_Video) return VFW_E_TYPE_NOT_ACCEPTED;
        if (mt->subtype != MEDIASUBTYPE_NV12 && mt->subtype != MEDIASUBTYPE_P010_PM) return VFW_E_TYPE_NOT_ACCEPTED;
        BITMAPINFOHEADER bih; REFERENCE_TIME atpf; DWORD c, il, ax, ay;
        if (!ParseVideo(mt, bih, atpf, c, il, ax, ay)) return VFW_E_TYPE_NOT_ACCEPTED;
        if (bih.biWidth <= 0 || bih.biHeight == 0 || (bih.biWidth & 1) || (labs(bih.biHeight) & 1)) return VFW_E_TYPE_NOT_ACCEPTED;
        return S_OK;
    }
    void GuessOutSize(UINT& w, UINT& h) const
    {
        // the 4K-fit guess at connect time (pushcore's real size is known after the open; a dynamic type change follows)
        const double s = std::min(3840.0 / m_visW, 2160.0 / m_visH);
        w = UINT(m_visW * s + 0.5) & ~1u; h = UINT(m_visH * s + 0.5) & ~1u;
    }
    bool InputHdr() const { DXVA2_ExtendedFormat ex; ex.value = m_inCtrl; return (m_inCtrl & AMCONTROL_COLORINFO_PRESENT) && (ex.VideoTransferFunction == kTransPQ || ex.VideoTransferFunction == kTransHLG); }
    // declared first, so destroyed last: how long releasing the members (D3D11 device, textures, shaders) took
    struct TeardownTail {
        int64_t q = 0; HANDLE watch = nullptr;
        ~TeardownTail()
        {
            if (q) {
                Log(std::format("filter members released in {:.1f} ms", QpcMs(Qpc() - q)));
                // RC2 F2: re-armed here, so that every DLL loaded since the last open (an Auto rebuild, a method switch, the
                // property page) is initialised before the helper and its detach runs after the helper's at process exit
                if (ExitHelperArmed()) ArmExitHelper("re-armed at the end of the teardown");
                ExitMark("filter members released");
            }
            if (watch) { SetEvent(watch); CloseHandle(watch); }
        }
    } m_teardownTail;
    // --- Dolby Vision profile 5 (pushcore converts it; see DvP5)
    bool m_dvP5 = false;          // the stream is a profile 5 base layer, converted per frame
    DvP5 m_dvCur;                 // the conversion of the latest source frame (the warm-up shaders use it)
    DvP5 m_dvLastGood;            // the last usable conversion (held for a frame whose RPU cannot be converted)
    uint32_t m_dvUnusable = 0;    // consecutive source frames whose RPU could not be converted
    bool CoreSupportsDvP5()
    {
        std::wstring err;
        if (!m_rt.error.empty() || m_rt.root.empty()) m_rt = ResolveRuntime(m_cfg);
        if (!m_rt.error.empty() || !LoadApi(m_rt, err)) return false;
        return (g_coreFeatures & PUSHCORE_FEATURE_DV_P5) != 0;
    }
    // the signal pushcore converts a profile 5 base layer into, as PushFPS pins it (MediaFileSource: PQ, BT.2020 NCL,
    // BT.2020); IPT-PQ-C2 is full range by definition
    void SetDvP5Colour()
    {
        DXVA2_ExtendedFormat ex; ex.value = 0;
        ex.SampleFormat = AMCONTROL_USED | AMCONTROL_COLORINFO_PRESENT;
        ex.NominalRange = DXVA2_NominalRange_0_255;
        ex.VideoTransferMatrix = 4;
        ex.VideoPrimaries = 9;
        ex.VideoTransferFunction = kTransPQ;
        m_inCtrl = ex.value;
    }
    static DvP5 DvOf(IUnknown* sample)
    {
        ComPtr<IMediaSideData> sd;
        const BYTE* p = nullptr; size_t n = 0;
        if (sample && SUCCEEDED(sample->QueryInterface(__uuidof(IMediaSideData), (void**)&sd))
            && SUCCEEDED(sd->GetSideData(IID_MediaSideDataDOVIMetadataV2, &p, &n)) && p && n == sizeof(MediaSideDataDOVIMetadata))
            return BuildDvP5(*reinterpret_cast<const MediaSideDataDOVIMetadata*>(p));
        return {};
    }
    // Side data for frames converted from profile 5: the RPU is removed (they are HDR10 now; MPC-VR with "prefer
    // Dolby Vision" would otherwise reshape them a second time) and HDR10 static metadata from the RPU's level 6 is
    // added where the stream has none (mastering primaries: P3 D65, as level 6 has none)
    void ToP5Output(SideData& s) const
    {
        auto dovi = s.m.find(IID_MediaSideDataDOVIMetadataV2);
        if (dovi != s.m.end() && dovi->second.size() == sizeof(MediaSideDataDOVIMetadata) && !s.m.count(IID_MediaSideDataHDR)) {
            double maxLum = 0, minLum = 0; unsigned cll = 0, fall = 0;
            const auto& md = *reinterpret_cast<const MediaSideDataDOVIMetadata*>(dovi->second.data());
            if (!DvLevel6(md, maxLum, minLum, cll, fall) && md.ColorMetadata.source_max_pq > 0) {
                // no level 6: the mastering range from the RPU's source_min_pq / source_max_pq (12-bit PQ), as MPC-VR does
                maxLum = std::round(PqToNits(md.ColorMetadata.source_max_pq / 4095.0)); minLum = PqToNits(md.ColorMetadata.source_min_pq / 4095.0);
            }
            if (maxLum > 0) {
                SetHdr10Side(s, 0, maxLum, minLum, cll, fall);
            }
        }
        if (m_sceneCll.load() && dovi != s.m.end()) SceneMaxCll(s);   // L1 while the RPU is still here
        s.m.erase(IID_MediaSideDataDOVIMetadataV2);
        s.m.erase(IID_MediaSideDataDOVIRPU);
    }
    // Builds the media type for an output format. Pass-through formats copy the input type (with its colour info).
    void BuildMediaType(const OutFmt& f, CMediaType* pmt) const
    {
        if (f.fmt == Fmt::NV12 || f.fmt == Fmt::P010) {
            *pmt = m_inMt;
            return;
        }
        const bool y410 = f.fmt == Fmt::Y410, y416 = f.fmt == Fmt::Y416, p010 = f.fmt == Fmt::P010H, hdr = y410 || y416 || p010;
        pmt->InitMediaType();
        pmt->SetType(&MEDIATYPE_Video);
        pmt->SetSubtype(y410 ? &MEDIASUBTYPE_Y410_PM : y416 ? &MEDIASUBTYPE_Y416_PM : p010 ? &MEDIASUBTYPE_P010_PM : &MEDIASUBTYPE_ARGB32);
        pmt->SetFormatType(&FORMAT_VideoInfo2);
        pmt->SetTemporalCompression(FALSE);
        const ULONG size = p010 ? f.w * f.h * 3 : y416 ? f.w * f.h * 8 : f.w * f.h * 4;
        pmt->SetSampleSize(size);
        auto* v = (VIDEOINFOHEADER2*)pmt->AllocFormatBuffer(sizeof(VIDEOINFOHEADER2));
        ZeroMemory(v, sizeof(*v));
        v->rcSource = { 0, 0, LONG(f.w), LONG(f.h) };
        v->rcTarget = v->rcSource;
        v->AvgTimePerFrame = m_atpf / std::max<uint32_t>(1u, m_mult.load());
        // display aspect ratio of the source picture
        const DWORD ax = m_inArX ? m_inArX : m_visW, ay = m_inArY ? m_inArY : m_visH;
        v->dwPictAspectRatioX = ax; v->dwPictAspectRatioY = ay;
        if (hdr) {
            // pushcore's HDR output is always HDR10 (PQ, BT.2020), also for an HLG source (PushFPS converts it)
            DXVA2_ExtendedFormat ex; ex.value = 0;
            ex.SampleFormat = AMCONTROL_USED | AMCONTROL_COLORINFO_PRESENT;
            ex.VideoChromaSubsampling = p010 ? DXVA2_VideoChromaSubsampling_MPEG2 : DXVA2_VideoChromaSubsampling_Unknown;
            ex.NominalRange = DXVA2_NominalRange_16_235;
            ex.VideoTransferMatrix = 4;   // MFVideoTransferMatrix_BT2020_10
            ex.VideoLighting = DXVA2_VideoLighting_dim;
            ex.VideoPrimaries = 9;        // MFVideoPrimaries_BT2020
            ex.VideoTransferFunction = kTransPQ;
            v->dwControlFlags = ex.value;
        }
        v->bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        v->bmiHeader.biWidth = LONG(f.w);
        v->bmiHeader.biHeight = hdr ? LONG(f.h) : -LONG(f.h); // top-down for BI_RGB; FOURCC types use positive heights
        v->bmiHeader.biPlanes = 1;
        v->bmiHeader.biBitCount = p010 ? 24 : y416 ? 64 : 32;
        v->bmiHeader.biCompression = y410 ? MAKEFOURCC('Y', '4', '1', '0') : y416 ? MAKEFOURCC('Y', '4', '1', '6') : p010 ? MAKEFOURCC('P', '0', '1', '0') : BI_RGB;
        v->bmiHeader.biSizeImage = size;
    }
    // The colour description of the stream LAV decodes, from the type on LAV's own input (the splitter's VIDEOINFOHEADER2
    // or MPEG2VIDEOINFO): LAV's output type at connect time often has none (it attaches it to the first sample), but
    // the output format (SDR BGRA or HDR10 Y410/P010) must be chosen at connect time.
    DWORD UpstreamCtrl() const
    {
        IPin* lavOut = m_pInput->GetConnected();
        if (!lavOut) return 0;
        PIN_INFO pi = {};
        if (FAILED(lavOut->QueryPinInfo(&pi)) || !pi.pFilter) return 0;
        ComPtr<IBaseFilter> f;
        f.Attach(pi.pFilter);
        ComPtr<IEnumPins> e;
        if (FAILED(f->EnumPins(&e))) return 0;
        DWORD r = 0;
        ComPtr<IPin> p;
        while (!r && e->Next(1, &p, nullptr) == S_OK) {
            PIN_DIRECTION d = PINDIR_OUTPUT;
            p->QueryDirection(&d);
            AM_MEDIA_TYPE mt = {};
            if (d == PINDIR_INPUT && SUCCEEDED(p->ConnectionMediaType(&mt))) {
                const VIDEOINFOHEADER2* v = nullptr;
                if (mt.formattype == FORMAT_VideoInfo2 && mt.cbFormat >= sizeof(VIDEOINFOHEADER2)) v = (const VIDEOINFOHEADER2*)mt.pbFormat;
                else if (mt.formattype == FORMAT_MPEG2Video && mt.cbFormat >= sizeof(MPEG2VIDEOINFO)) v = &((const MPEG2VIDEOINFO*)mt.pbFormat)->hdr;
                if (v && (v->dwControlFlags & AMCONTROL_COLORINFO_PRESENT)) r = v->dwControlFlags;
                FreeMediaType(mt);
            }
            p.Reset();
        }
        return r;
    }
    // The colour description in the stream itself (HEVC SPS VUI in the splitter's type), or from a Dolby Vision
    // configuration record whose base layer signals HDR10 (compatibility id 1 or 6) or HLG (4); 0 = not found.
    DWORD UpstreamBitstreamCtrl() const
    {
        IPin* lavOut = m_pInput->GetConnected();
        if (!lavOut) return 0;
        PIN_INFO pi = {};
        if (FAILED(lavOut->QueryPinInfo(&pi)) || !pi.pFilter) return 0;
        ComPtr<IBaseFilter> f;
        f.Attach(pi.pFilter);
        ComPtr<IEnumPins> e;
        if (FAILED(f->EnumPins(&e))) return 0;
        DWORD r = 0;
        ComPtr<IPin> p;
        while (!r && e->Next(1, &p, nullptr) == S_OK) {
            PIN_DIRECTION d = PINDIR_OUTPUT;
            p->QueryDirection(&d);
            AM_MEDIA_TYPE mt = {};
            if (d == PINDIR_INPUT && SUCCEEDED(p->ConnectionMediaType(&mt))) {
                SpsColour c;
                if (mt.pbFormat && FindHevcSpsColour(mt.pbFormat, mt.cbFormat, c)) {
                    r = CtrlFromH273(c);
                    Log(std::format("colour description from the HEVC SPS in the splitter's type: {}x{}, primaries {} transfer {} matrix {} {} range",
                        c.w, c.h, c.primaries, c.transfer, c.matrix, c.full ? "full" : "limited"));
                }
                for (ULONG i = 0; !r && mt.pbFormat && i + 9 <= mt.cbFormat; i++) {
                    const BYTE* b = mt.pbFormat + i;
                    if (b[0] == 'd' && b[1] == 'v' && (b[2] == 'c' || b[2] == 'v' || b[2] == 'w') && b[3] == 'C') {
                        const int profile = b[6] >> 1, compat = b[8] >> 4;
                        if (compat == 1 || compat == 6 || compat == 4) {
                            SpsColour dc; dc.primaries = 9; dc.matrix = 9; dc.transfer = compat == 4 ? 18 : 16;
                            r = CtrlFromH273(dc);
                            Log(std::format("colour from the Dolby Vision configuration record: profile {}, base layer compatibility {} ({})", profile, compat, compat == 4 ? "HLG" : "HDR10"));
                        }
                        break;
                    }
                }
                FreeMediaType(mt);
            }
            p.Reset();
        }
        return r;
    }
    // A file measured interlaced (CheckInterlace) is reopened; when the decoder is LAV Video, its own double-rate
    // deinterlacer (one frame per field, forced: the picture said combed, whatever the flags say) gives this filter
    // 50/60p progressive frames, and frame generation runs on them instead of stepping aside. LAV's settings are taken
    // back to what they were when the input disconnects (a standalone LAV saves every change it is given). The mode:
    // YADIF, the best on average of the deinterlacers scored against 60p masters (deint-probe, run 46133199291:
    // 38.2 dB; bwdif 38.0, w3fdif 37.9). Returns true when LAV now deinterlaces.
    bool LavDeinterlace()
    {
#if PM_HAVE_LAV
        if (m_lav) return true;
        ComPtr<ILAVVideoSettings> lav = UpstreamLav();
        if (!lav) {
            Log("interlaced: the decoder is not LAV Video (no ILAVVideoSettings): the file passes through for the renderer to deinterlace");
            return false;
        }
        LavRecover(lav.Get());   // a session that died with LAV changed: its settings back first
        m_lavWas.mode = lav->GetDeinterlacingMode();
        m_lavWas.sw = lav->GetSWDeintMode();
        m_lavWas.swOut = lav->GetSWDeintOutput();
        m_lavWas.hwMode = lav->GetHWAccelDeintMode();
        m_lavWas.hwOut = lav->GetHWAccelDeintOutput();
        // the journal first: a standalone LAV saves every change at once, so a player killed before the restore below
        // would keep them; the next filter that finds this file puts them back (LavRecover)
        if (FILE* jf = _wfopen(LavJournal().c_str(), L"w")) {
            std::fprintf(jf, "%d %d %d %d %d\n", int(m_lavWas.mode), int(m_lavWas.sw), int(m_lavWas.swOut), int(m_lavWas.hwMode), int(m_lavWas.hwOut));
            std::fclose(jf);
        }
        // software decoding: LAV's YADIF; LAV's own hardware decoding with copy-back (DXVA2 / D3D11 / NVDEC copy-back): the
        // decoder's own hardware deinterlacer, also one frame per field. LAV's native hardware modes hand the decoder's
        // surfaces on untouched (no deinterlacer of LAV's runs there), so this path covers software decoding and
        // copy-back; the filter takes system-memory samples anyway
        const bool ok = SUCCEEDED(lav->SetDeinterlacingMode(DeintMode_Force)) && SUCCEEDED(lav->SetSWDeintMode(SWDeintMode_YADIF)) &&
                        SUCCEEDED(lav->SetSWDeintOutput(DeintOutput_FramePerField)) && SUCCEEDED(lav->SetHWAccelDeintMode(HWDeintMode_Hardware)) &&
                        SUCCEEDED(lav->SetHWAccelDeintOutput(DeintOutput_FramePerField));
        m_lav = lav;
        Log(std::format("interlaced: LAV Video deinterlaces this file (forced, YADIF in software, its hardware deinterlacer with copy-back; one frame "
                        "per field; it was mode {} software {} output {} hardware {} output {}): {}", int(m_lavWas.mode), int(m_lavWas.sw), int(m_lavWas.swOut),
                        int(m_lavWas.hwMode), int(m_lavWas.hwOut), ok ? "frame generation runs on its 50/60p frames" : "LAV refused a setting"));
        if (!ok) LavRestore();
        return ok;
#else
        Log("interlaced: this build has no LAV settings interface (LAVVideoSettings.h): the file passes through for the renderer to deinterlace");
        return false;
#endif
    }
    void LavRestore()
    {
#if PM_HAVE_LAV
        if (!m_lav) return;
        m_lav->SetDeinterlacingMode(m_lavWas.mode);
        m_lav->SetSWDeintMode(m_lavWas.sw);
        m_lav->SetSWDeintOutput(m_lavWas.swOut);
        m_lav->SetHWAccelDeintMode(m_lavWas.hwMode);
        m_lav->SetHWAccelDeintOutput(m_lavWas.hwOut);
        m_lav.Reset();
        _wremove(LavJournal().c_str());
        Log("LAV Video's deinterlacing settings restored");
#endif
    }
#if PM_HAVE_LAV
    // %LOCALAPPDATA%\PushMPC\lav-restore.txt: LAV's deinterlacing settings as they were before this filter changed them
    static std::wstring LavJournal()
    {
        wchar_t b[MAX_PATH] = {};
        const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", b, MAX_PATH);
        std::wstring d = n && n < MAX_PATH ? pm::DataRootWin(std::wstring(b, n)) : std::wstring(L".");
        CreateDirectoryW(d.c_str(), nullptr);
        return d + L"\\lav-restore.txt";
    }
    ComPtr<ILAVVideoSettings> UpstreamLav() const
    {
        ComPtr<ILAVVideoSettings> lav;
        IPin* up = m_pInput->GetConnected();
        if (!up) return lav;
        PIN_INFO pi = {};
        if (FAILED(up->QueryPinInfo(&pi)) || !pi.pFilter) return lav;
        ComPtr<IBaseFilter> f;
        f.Attach(pi.pFilter);
        f->QueryInterface(__uuidof(ILAVVideoSettings), reinterpret_cast<void**>(lav.GetAddressOf()));
        return lav;
    }
    // a journal left by a session that ended before LavRestore (a killed player): those values back into LAV (a
    // standalone LAV saves them), then the journal goes. Called whenever the input connects behind LAV
    void LavRecover(ILAVVideoSettings* lav)
    {
        if (!lav || m_lav) return;
        FILE* jf = _wfopen(LavJournal().c_str(), L"r");
        if (!jf) return;
        int mode = 0, sw = 0, swOut = 0, hwMode = 0, hwOut = 0;
        const bool read = std::fscanf(jf, "%d %d %d %d %d", &mode, &sw, &swOut, &hwMode, &hwOut) == 5;
        std::fclose(jf);
        if (read) {
            lav->SetDeinterlacingMode(LAVDeintMode(mode));
            lav->SetSWDeintMode(LAVSWDeintModes(sw));
            lav->SetSWDeintOutput(LAVDeintOutput(swOut));
            lav->SetHWAccelDeintMode(LAVHWDeintModes(hwMode));
            lav->SetHWAccelDeintOutput(LAVDeintOutput(hwOut));
            Log(std::format("LAV Video's deinterlacing settings from an earlier session that ended before its restore: put back (mode {} software {} output {} hardware {} output {})",
                            mode, sw, swOut, hwMode, hwOut));
        }
        _wremove(LavJournal().c_str());
    }
#endif
    // Dolby Vision profile from the stream's configuration record (dvcC/dvvC/dvwC: version major, minor, then
    // profile(7) level(6) rpu(1) el(1) bl(1)) if the splitter's type carries it; -1 = not found.
    int UpstreamDvProfile() const
    {
        IPin* lavOut = m_pInput->GetConnected();
        if (!lavOut) return -1;
        PIN_INFO pi = {};
        if (FAILED(lavOut->QueryPinInfo(&pi)) || !pi.pFilter) return -1;
        ComPtr<IBaseFilter> f;
        f.Attach(pi.pFilter);
        ComPtr<IEnumPins> e;
        if (FAILED(f->EnumPins(&e))) return -1;
        int profile = -1;
        ComPtr<IPin> p;
        while (profile < 0 && e->Next(1, &p, nullptr) == S_OK) {
            PIN_DIRECTION d = PINDIR_OUTPUT;
            p->QueryDirection(&d);
            AM_MEDIA_TYPE mt = {};
            if (d == PINDIR_INPUT && SUCCEEDED(p->ConnectionMediaType(&mt))) {
                const BYTE* b = mt.pbFormat;
                for (ULONG i = 0; b && i + 9 <= mt.cbFormat; i++) {
                    if (b[i] == 'd' && b[i + 1] == 'v' && (b[i + 2] == 'c' || b[i + 2] == 'v' || b[i + 2] == 'w') && b[i + 3] == 'C') {
                        profile = b[i + 6] >> 1;
                        Log(std::format("Dolby Vision configuration record upstream: version {}.{}, profile {}", b[i + 4], b[i + 5], profile));
                        break;
                    }
                }
                FreeMediaType(mt);
            }
            p.Reset();
        }
        return profile;
    }
    // The processed formats offered at connect time, in order, or the reason why the stream passes through.
    // HDR10 stream (PQ/HLG): Y410 (4:4:4), then P010 (4:2:0), then BGRA (PushFPS tone-maps to SDR). SDR: BGRA.
    // The format is fixed for the session: a later colour change on the first sample does not switch it (a runtime
    // type change into the stock renderer crashed it once); the content is converted into the connected signal.
    std::wstring Eligibility(std::vector<OutFmt>& fmts)
    {
        fmts.clear();
        if (!m_cfg.forceFallback.empty()) return L"ForceFallback: " + m_cfg.forceFallback;
        if (!m_cfg.enable) return L"PushMPC is switched off (Enable PushMPC on its property page)";
        if (m_inInterlaced) return L"interlaced input (one field per sample)";
        {   // a file whose frames this process already found interlaced (it was reopened for that): LAV Video deinterlaces it
            // at double rate (LavDeinterlace), or the source format goes on, so MPC Video Renderer deinterlaces it
#if PM_HAVE_LAV
            if (!m_lav) if (ComPtr<ILAVVideoSettings> l = UpstreamLav()) LavRecover(l.Get());   // a killed session's LAV settings back
#endif
            const std::wstring f = SourceFile();
            bool known = false, film = false;
            { std::lock_guard<std::mutex> lk(g_ilLock); known = !f.empty() && g_interlacedFiles.count(f) != 0; film = !f.empty() && g_telecineFiles.count(f) != 0; }
            if (film) return std::wstring(L"film in a TV signal (2:3 pulldown measured on this file before): ") + pm::HostName() + L" shows it as it does without PushMPC";
            if (known && !LavDeinterlace() && m_typeInterlaced) return L"interlaced input (the decoder marks its frames interlaced)";
        }
        if (!HasHardwareAdapter()) return L"no DirectX 12 hardware adapter";
        m_rt = ResolveRuntime(m_cfg);
        if (!m_rt.error.empty()) return m_rt.error;
        Prewarm();
        if (const int dv = UpstreamDvProfile(); dv == 5 || dv == 4) {
            // IPT-PQ-C2 base layer: converted per frame from its RPU, as PushFPS's own player does (pushcore's
            // Dolby Vision profile 5 path), then processed as HDR10. Without that pushcore feature: MPC-VR's own Dolby
            // Vision path through the pass-through (the decoded YCbCr plus the RPU, untouched).
            if (!CoreSupportsDvP5()) return std::format(L"Dolby Vision profile {} and this pushcore.dll has no profile 5 conversion: MPC Video Renderer's own Dolby Vision path", dv);
            if (!m_dvP5) { m_dvP5 = true; SetDvP5Colour(); Log(std::format("Dolby Vision profile {} (from the stream's configuration record): converted by pushcore, output HDR10", dv)); }
        }
        if (!m_inCtrl) {
            if (const DWORD up = UpstreamCtrl()) {
                m_inCtrl = up;
                DXVA2_ExtendedFormat ex; ex.value = up;
                Log(std::format("colour description from the upstream type: range {} matrix {} primaries {} transfer {}", (int)ex.NominalRange,
                    (int)ex.VideoTransferMatrix, (int)ex.VideoPrimaries, (int)ex.VideoTransferFunction));
            } else if (const DWORD bs = UpstreamBitstreamCtrl()) {
                m_inCtrl = bs;
            } else if (!m_loggedNoColour) {
                m_loggedNoColour = true;
                Log("no colour description at connect time (LAV, its upstream type, the HEVC SPS, a Dolby Vision record): SDR output; an HDR stream is then tone-mapped by PushFPS");
            }
        }
        UINT w, h; GuessOutSize(w, h);
        ProbeBitrate();
        bool sdrToHdr = false;
        if (!LegacyMode() && !InputHdr()) {
            // SDR to HDR (RTX Video HDR) needs an HDR10 output: decided now, from the window's display (the format
            // cannot change while playing)
            EnsureGpu(0);
            // only Windows HDR matters here: no VRR probe (NVAPI and the driver profile take ~200 ms; the open asks again)
            m_display = pm::QueryDisplay(pm::PlayerWindow(), pm::VrrMode::Off, m_gpu.nvidia());
            m_leadHz = m_display.refreshHz;
            const pm::Choice c = DecideNow(m_cfg.user, m_display);
            sdrToHdr = c.hdr;
            SetItm(c, c.hdr);
            Log(std::format("connect-time Auto: display {} {:.3f} Hz {}x{} Windows HDR {}; SDR to HDR {}", Narrow(m_display.name), m_display.refreshHz,
                m_display.width, m_display.height, m_display.hdr ? "on" : "off", Narrow(c.hdrNote)));
        }
        m_coreToneMap = InputHdr() && m_cfg.hdrPushFps;   // the legacy (PushFPS session) route: only the debug switch
        if (!LegacyMode() && InputHdr()) {
            // HDR to SDR (Windows HDR off): PushMPC tone-maps (BGRA out) or the renderer does (HDR10 out). Decided now, as
            // the output format cannot change while playing: Auto's plan for this display (HdrToSdr Auto: the cheaper one)
            EnsureGpu(0);
            m_display = pm::QueryDisplay(pm::PlayerWindow(), m_cfg.user.vrr, m_gpu.nvidia());
            m_leadHz = m_display.refreshHz;
            const pm::Choice c = DecideNow(m_cfg.user, m_display);
            m_coreToneMap = !m_display.hdr && (m_cfg.hdrPushFps || c.coreToneMap);
            Log(std::format("connect-time Auto: display {} {:.3f} Hz {}x{} Windows HDR {} {}; HDR to SDR {}{}", Narrow(m_display.name), m_display.refreshHz,
                m_display.width, m_display.height, m_display.hdr ? "on" : "off", m_display.fullscreen ? "fullscreen" : "windowed", Narrow(c.toneMapNote),
                m_cfg.hdrPushFps && !m_display.hdr ? " -> PushMPC (HdrPushFpsToneMap)" : ""));
        }
        if ((InputHdr() && !m_coreToneMap) || sdrToHdr) {
            // Y410 before Y416 (R-HDR1): MPC Video Renderer draws Y416 sheared, with green blocks, in some small windows
            // (3840x2160 or 1920x1080 into ~590x330 in a tall window); Y410 and P010 are clean there. Both are 4:4:4, and
            // the Y410 pass dithers its 10-bit codes
            if (!m_cfg.forceP010) { fmts.push_back({ Fmt::Y410, w, h }); if (!m_cfg.skipY416) fmts.push_back({ Fmt::Y416, w, h }); }
            fmts.push_back({ Fmt::P010H, w, h });
        }
        fmts.push_back({ Fmt::BGRA, w, h });
        return {};
    }
    HRESULT GetMediaType(int pos, CMediaType* pmt) override
    {
        if (!m_pInput->IsConnected()) return E_UNEXPECTED;
        if (pos < 0) return E_INVALIDARG;
        if (pos == 0) {
            const int64_t q0 = Qpc();
            const std::wstring why = Eligibility(m_offered);
            Log(std::format("connect: output types decided in {:.0f} ms", QpcMs(Qpc() - q0)));
            if (why != m_passWhy) { m_passWhy = why; if (!why.empty()) LogW(L"pass-through offered: " + why); }
            if (!why.empty()) m_offered.clear();
            m_offeredP010H.InitMediaType();
            for (const auto& f : m_offered) if (f.fmt == Fmt::P010H) BuildMediaType(f, &m_offeredP010H);
        }
        if (pos < int(m_offered.size())) { BuildMediaType(m_offered[pos], pmt); return S_OK; }
        if (pos == int(m_offered.size())) { *pmt = m_inMt; return S_OK; } // the pass-through type
        // then the decoder's usual fallbacks, converted on the CPU, for renderers that refuse NV12 / P010 (EVR without a
        // hardware video processor took only YUY2): pass-through all the same, no PushFPS
        if (pos == int(m_offered.size()) + 1) { BuildConvType(pm::pass::Conv::Yuy2, pmt); return S_OK; }
        if (pos == int(m_offered.size()) + 2) { BuildConvType(pm::pass::Conv::Rgb32, pmt); return S_OK; }
        return VFW_S_NO_MORE_ITEMS;
    }
    // the processed P010 output is told from the pass-through type (both P010) by being the exact type offered
    bool IsOfferedP010H(const AM_MEDIA_TYPE* out) const
    {
        return out->subtype == MEDIASUBTYPE_P010_PM && m_offeredP010H.subtype == MEDIASUBTYPE_P010_PM && out->cbFormat == m_offeredP010H.cbFormat
            && out->pbFormat && memcmp(out->pbFormat, m_offeredP010H.pbFormat, out->cbFormat) == 0;
    }
    static pm::pass::Conv ConvOf(const AM_MEDIA_TYPE* out) { return out->subtype == MEDIASUBTYPE_YUY2 ? pm::pass::Conv::Yuy2 : out->subtype == MEDIASUBTYPE_RGB32 ? pm::pass::Conv::Rgb32 : pm::pass::Conv::None; }
    // the source picture in system memory: the decoder's own type, or one of the CPU conversions of it
    bool IsPassType(const AM_MEDIA_TYPE* out) const { return (out->subtype == m_inMt.subtype && !IsOfferedP010H(out)) || ConvOf(out) != pm::pass::Conv::None; }
    // the decoder's type turned into YUY2 or RGB32 (same size, frame rate, aspect ratio and interlace flags)
    void BuildConvType(pm::pass::Conv c, CMediaType* pmt) const
    {
        *pmt = m_inMt;
        const bool yuy2 = c == pm::pass::Conv::Yuy2;
        pmt->SetSubtype(yuy2 ? &MEDIASUBTYPE_YUY2 : &MEDIASUBTYPE_RGB32);
        BITMAPINFOHEADER* bih = pmt->formattype == FORMAT_VideoInfo2 && pmt->cbFormat >= sizeof(VIDEOINFOHEADER2) ? &((VIDEOINFOHEADER2*)pmt->pbFormat)->bmiHeader
            : pmt->formattype == FORMAT_VideoInfo && pmt->cbFormat >= sizeof(VIDEOINFOHEADER) ? &((VIDEOINFOHEADER*)pmt->pbFormat)->bmiHeader : nullptr;
        if (!bih) return;
        const LONG w = bih->biWidth, h = labs(bih->biHeight);
        bih->biBitCount = WORD(8 * pm::pass::BytesPerPixel(c));
        bih->biCompression = yuy2 ? MAKEFOURCC('Y', 'U', 'Y', '2') : BI_RGB;
        bih->biHeight = yuy2 ? h : -h;   // FOURCC types positive; RGB top-down
        bih->biSizeImage = DWORD(w) * DWORD(h) * pm::pass::BytesPerPixel(c);
        pmt->SetSampleSize(bih->biSizeImage);
        if (!yuy2 && pmt->formattype == FORMAT_VideoInfo2) ((VIDEOINFOHEADER2*)pmt->pbFormat)->dwControlFlags = 0;   // RGB: no Y'CbCr description
    }
    HRESULT CheckTransform(const CMediaType* in, const CMediaType* out) override
    {
        if (FAILED(CheckInputType(in))) return VFW_E_TYPE_NOT_ACCEPTED;
        if (out->majortype != MEDIATYPE_Video) return VFW_E_TYPE_NOT_ACCEPTED;
        BITMAPINFOHEADER bi, bo; REFERENCE_TIME a; DWORD c, il, ax, ay;
        if (!ParseVideo(in, bi, a, c, il, ax, ay) || !ParseVideo(out, bo, a, c, il, ax, ay)) return VFW_E_TYPE_NOT_ACCEPTED;
        if (IsOfferedP010H(out)) return S_OK;
        if (ConvOf(out) != pm::pass::Conv::None) {
            // pass-through converted on the CPU: same picture, the downstream may ask for a wider row
            if (labs(bo.biHeight) != labs(bi.biHeight) || bo.biWidth < bi.biWidth) return VFW_E_TYPE_NOT_ACCEPTED;
            return S_OK;
        }
        if (out->subtype == in->subtype) {
            // pass-through: same picture; the downstream allocator may ask for a wider stride
            if (labs(bo.biHeight) != labs(bi.biHeight) || bo.biWidth < bi.biWidth) return VFW_E_TYPE_NOT_ACCEPTED;
            return S_OK;
        }
        if (out->subtype != MEDIASUBTYPE_ARGB32 && out->subtype != MEDIASUBTYPE_Y410_PM && out->subtype != MEDIASUBTYPE_Y416_PM && out->subtype != MEDIASUBTYPE_P010_PM) return VFW_E_TYPE_NOT_ACCEPTED;
        if (bo.biWidth <= 0 || bo.biHeight == 0) return VFW_E_TYPE_NOT_ACCEPTED;
        return S_OK;
    }
    HRESULT SetMediaType(PIN_DIRECTION dir, const CMediaType* mt) override
    {
        BITMAPINFOHEADER bih; REFERENCE_TIME atpf; DWORD c, il, ax, ay; RECT rs;
        ParseVideo(mt, bih, atpf, c, il, ax, ay, &rs);
        if (dir == PINDIR_INPUT) {
            m_inMt = *mt;
            m_inP010 = (mt->subtype == MEDIASUBTYPE_P010_PM);
            m_inW = UINT(bih.biWidth); m_inH = UINT(labs(bih.biHeight));
            m_inStride = m_inW * (m_inP010 ? 2 : 1);
            m_visW = m_inW; m_visH = m_inH;
            if (rs.right > 0 && rs.bottom > 0) { m_visW = UINT(rs.right - rs.left); m_visH = UINT(rs.bottom - rs.top); }
            m_atpf = atpf > 0 ? atpf : 417083;
            m_inCtrl = (c & AMCONTROL_COLORINFO_PRESENT) ? c : 0;
            // AMINTERLACE_IsInterlaced only says the stream may hold interlaced frames (LAV sets it, with
            // DisplayModeWeaveOnly 0x80 or BobOrWeave 0x40, wherever the codec can code fields, e.g. MPEG-4 ASP in
            // AVI: RC1 F6). The samples' AM_VIDEO_FLAG_WEAVE / field flags decide (CheckInterlace); only one field
            // per sample is refused here.
            m_typeInterlaced = (il & AMINTERLACE_IsInterlaced) != 0;
            FastStartKick();
            m_typeIlFlags = il;
            m_inInterlaced = m_typeInterlaced && (il & AMINTERLACE_1FieldPerSample) != 0;
            m_ilDecided = false; m_ilSeen = m_ilCount = 0; m_comb.Reset();   // interlacing: measured in the picture (CheckInterlace)
            StopContent(); m_content.Reset(); m_contentClass = 0; m_contentConf = 0.f; m_contentCg = false; m_contentLogged = -1; m_cgFollowLogged = true; { std::lock_guard<std::mutex> g(m_settleMx); m_settle.Reset(); }
            m_nrCut = 0; m_nrNewFile = true;   // W3c-2: the NR cut hold starts again (the Auto tick resets its NrCutHold)
            m_art.Reset(); m_artNext = -1; m_artSeq = 0; m_artLogT = -1e18; m_artSkipped = 0;   // the worker is stopped: safe
            m_baseStepMs = 0; m_ptsStepMs = 0; m_tracker = pm::StepTracker{}; m_trackReset = false; m_openFps = 0; m_reopenForRate = false; m_openDeferred = false;   // a new stream: measured again
            m_inArX = ax; m_inArY = ay;
            DXVA2_ExtendedFormat ex; ex.value = m_inCtrl;
            Log(std::format("input type: {} {}x{} (visible {}x{}), atpf {}, colour {} (range {} matrix {} primaries {} transfer {}), interlace 0x{:X}", m_inP010 ? "P010" : "NV12",
                m_inW, m_inH, m_visW, m_visH, m_atpf, m_inCtrl ? "present" : "absent", (int)ex.NominalRange, (int)ex.VideoTransferMatrix, (int)ex.VideoPrimaries,
                (int)ex.VideoTransferFunction, il));
        } else {
            if (IsPassType(mt)) {
                m_passConv = ConvOf(mt);
                m_outFmt = { m_inP010 ? Fmt::P010 : Fmt::NV12, UINT(bih.biWidth), UINT(labs(bih.biHeight)) };
                m_outStride = PassStride(UINT(bih.biWidth));
                if (m_passConv != pm::pass::Conv::None) Log(std::format("output type: {} (the source picture converted on the CPU)", m_passConv == pm::pass::Conv::Yuy2 ? "YUY2" : "RGB32"));
            } else {
                m_outFmt = { IsOfferedP010H(mt) ? Fmt::P010H : mt->subtype == MEDIASUBTYPE_Y410_PM ? Fmt::Y410 : mt->subtype == MEDIASUBTYPE_Y416_PM ? Fmt::Y416 : Fmt::BGRA, UINT(bih.biWidth), UINT(labs(bih.biHeight)) };
            }
            m_deliveredFmt = m_outFmt;
            Log(std::format("output type: {}", m_outFmt.Str()));
        }
        return S_OK;
    }

    // --- connection: the D3D11 handshake with MPC-VR (processed types), or pass-through
    HRESULT CompleteConnect(PIN_DIRECTION dir, IPin* pReceivePin) override
    {
        if (dir == PINDIR_INPUT && m_teardownTail.watch) { SetEvent(m_teardownTail.watch); CloseHandle(m_teardownTail.watch); m_teardownTail.watch = nullptr; }
        if (dir == PINDIR_INPUT) { m_ladCostClear = true; m_ladMultHoldClear = true; }   // P683: a (re)connected source clears the cost rung's memory (taken / dead are per source); P707: and Auto's multiplier hold
        if (dir != PINDIR_OUTPUT) return S_OK;
        const CMediaType& mt = m_pOutput->CurrentMediaType();
        if (IsPassType(&mt)) {
            m_mode = Mode::PassSys;
            const std::wstring why = m_passWhy.empty() ? m_lastRefusal : m_passWhy;
            SetStatus(std::wstring(m_passConv == pm::pass::Conv::None ? L"pass-through (source format, no PushFPS): " : m_passConv == pm::pass::Conv::Yuy2 ? L"pass-through (converted to YUY2 for the renderer, no PushFPS): "
                      : L"pass-through (converted to RGB32 for the renderer, no PushFPS): ") + (why.empty() ? std::wstring(L"the downstream filter took the source format") : why));
            return S_OK;
        }
        ComPtr<ID3D11DecoderConfiguration> cfg;
        HRESULT hr = pReceivePin->QueryInterface(__uuidof(ID3D11DecoderConfiguration), (void**)&cfg);
        if (FAILED(hr)) {
            m_lastRefusal = DownstreamName(pReceivePin) + L" is not MPC Video Renderer in D3D11 mode (no ID3D11DecoderConfiguration)";
            LogW(L"processed type refused: " + m_lastRefusal + L"; the source format is tried next");
            return VFW_E_TYPE_NOT_ACCEPTED;
        }
        const UINT idx = cfg->GetD3D11AdapterIndex();
        if (!m_device) {
            hr = CreateDevice(idx);
            if (FAILED(hr)) { m_lastRefusal = L"no D3D11 device on MPC Video Renderer's adapter"; return VFW_E_TYPE_NOT_ACCEPTED; }
        }
        if (m_outFmt.fmt == Fmt::Y416 && !m_y416Uav) { Log("Y416 refused: no typed UAV for Y416 on this GPU; Y410 next"); return VFW_E_TYPE_NOT_ACCEPTED; }
        hr = cfg->ActivateD3D11Decoding(m_device.Get(), m_ctx.Get(), nullptr, 0);
        Log(std::format("ActivateD3D11Decoding(our device, adapter index from MPC-VR {}) -> 0x{:08X}", idx, uint32_t(hr)));
        if (FAILED(hr)) { m_lastRefusal = L"MPC Video Renderer refused ActivateD3D11Decoding"; return VFW_E_TYPE_NOT_ACCEPTED; }
        m_mode = Mode::Warmup;
        { PIN_INFO pi = {}; m_down.Reset(); if (SUCCEEDED(pReceivePin->QueryPinInfo(&pi)) && pi.pFilter) m_down.Attach(pi.pFilter); } // its state: see DelivererLoop
        m_lastRefusal.clear();
        if (!InputHdr()) StartOpen(nullptr); // HDR waits for the first sample's static metadata
        SetStatus(L"opening pushcore (source frames shown meanwhile)");
        return S_OK;
    }
    static std::wstring DownstreamName(IPin* p)
    {
        PIN_INFO pi = {};
        std::wstring n = L"the downstream filter";
        if (p && SUCCEEDED(p->QueryPinInfo(&pi)) && pi.pFilter) {
            FILTER_INFO fi = {};
            if (SUCCEEDED(pi.pFilter->QueryFilterInfo(&fi))) { n = fi.achName; if (fi.pGraph) fi.pGraph->Release(); }
            CLSID cls = {};
            if (SUCCEEDED(pi.pFilter->GetClassID(&cls))) { wchar_t g[64]; StringFromGUID2(cls, g, 64); n += std::wstring(L" ") + g; }
            pi.pFilter->Release();
        }
        return n;
    }
    HRESULT BreakConnect(PIN_DIRECTION dir) override
    {
        if (dir == PINDIR_INPUT) {
            if (!m_teardownTail.watch && m_openStarted) m_teardownTail.watch = StartTeardownWatch();   // RC2 F2: a stuck close explains itself
            StopThreads(); StopWatcher(); StopAuto(); StopContent(); CloseCore(); m_openStarted = false; m_openDeferred = false; m_mode = Mode::None; m_bitrateProbed = false;
            LavRestore();   // LAV's deinterlacer back to the user's settings
        }
        if (dir == PINDIR_OUTPUT) {   // the renderer's VP back as the user had it (logged once the output was connected: failed type attempts break too)
            if (const pm::mpcvr::VpEnd e = m_rendererVp.End(); m_down) Log(std::string("MPC Video Renderer video processor at disconnect: ") + pm::mpcvr::VpEndText(e));
            Out()->ours = nullptr; m_down.Reset();
        }
        return S_OK;
    }
    HRESULT DecideBufferSize(IMemAllocator* pAlloc, ALLOCATOR_PROPERTIES* req) override
    {
        auto* pin = Out();
        ALLOCATOR_PROPERTIES p = {}, act = {};
        if (m_mode == Mode::PassSys || IsPassType(&m_pOutput->CurrentMediaType())) {
            p.cBuffers = std::max<long>(3, req->cBuffers);
            p.cbBuffer = std::max<long>(long(m_pOutput->CurrentMediaType().GetSampleSize()), long(m_outStride * m_outFmt.h * (m_passConv == pm::pass::Conv::None ? 3 : 2) / 2));
            p.cbAlign = std::max<long>(1, req->cbAlign);
            HRESULT hr = pAlloc->SetProperties(&p, &act);
            Log(std::format("DecideBufferSize (pass-through): {} x {} bytes -> 0x{:08X}", act.cBuffers, act.cbBuffer, uint32_t(hr)));
            return FAILED(hr) ? hr : (act.cbBuffer < p.cbBuffer ? E_FAIL : S_OK);
        }
        if (!pin->ours || static_cast<IMemAllocator*>(pin->ours) != pAlloc) {
            Log("DecideBufferSize: downstream offered its own (system memory) allocator: refused");
            return E_FAIL;
        }
        pin->ours->device = m_device;
        pin->ours->fmt = m_outFmt;
        p.cBuffers = kRing; p.cbBuffer = 1; p.cbAlign = 1;
        HRESULT hr = pAlloc->SetProperties(&p, &act);
        Log(std::format("DecideBufferSize: {} D3D11 samples -> 0x{:08X}", act.cBuffers, uint32_t(hr)));
        return hr;
    }

    // --- quality messages from MPC-VR (every sample it schedules): kept as a lateness signal; in processed modes the
    //     filter handles quality itself (it drops late generated frames), so MPC-VR is told not to drop frames itself
    HRESULT AlterQuality(Quality q) override
    {
        if (m_mode == Mode::PassSys) return S_FALSE; // LAV's business
        m_qLateSum += q.Late; m_qN++;
        return S_OK;
    }

    // --- streaming state
    HRESULT StartStreaming() override
    {
        m_quit = false; m_stopReq = false; m_needPreroll = true; m_discNext = true; m_coreDisc = true; m_eos = false; m_eosSeen = false;
        StartThreads();
        return S_OK;
    }
    HRESULT StopStreaming() override
    {
        const int64_t q0 = Qpc();
        StopThreads();
        ReleaseLate();   // a late reload is adopted only while this file plays
        DrainCore(true);
        Log(std::format("StopStreaming: threads joined, pushcore drained in {:.1f} ms", QpcMs(Qpc() - q0)));
        return S_OK;
    }
    STDMETHODIMP Stop() override
    {
        const int64_t q0 = Qpc();
        Log("Stop requested");
        m_stopReq = true; m_stepMode = false; WakeAll();
        HRESULT hr = CTransformFilter::Stop();
        Log(std::format("Stop done in {:.1f} ms -> 0x{:08X}", QpcMs(Qpc() - q0), uint32_t(hr)));
        return hr;
    }
    STDMETHODIMP Pause() override
    {
        const FILTER_STATE was = m_State;
        if (was == State_Stopped) m_osdFileSerial.fetch_add(1);   // P846: the status box's per-file counters start over
        if (was == State_Running) { m_stepMode = true; m_stepSkips = 0; m_pauseFromRunQpc = Qpc(); }
        Log(std::format("P419 Pause entry (from {}): {}", was == State_Stopped ? "stopped" : was == State_Running ? "running" : "paused", CopierWhere()));
        bool p419Busy = false;
        if (was == State_Running) { std::unique_lock<std::mutex> lk(m_coreLock, std::try_to_lock); if (lk.owns_lock()) CloseRetired("the player paused"); else p419Busy = true; }
        if (p419Busy) Log("P419 Pause: the core lock was BUSY at entry (the retired graph is not closed now)");
        HRESULT hr = CTransformFilter::Pause();
        m_stopReq = false;
        WakeAll();
        Log(std::format("Pause (from {})", was == State_Stopped ? "stopped" : was == State_Running ? "running" : "paused"));
        if (was == State_Stopped && !m_graphLogged) { m_graphLogged = true; LogGraph(); }
        // a PushMPC player starts: once per process, the Plex proxy / libmpv swaps are re-checked after an app update
        // (hidden, not elevated; a UAC prompt only when one must go back in). Replaces the elevated logon tasks.
        if (was == State_Stopped && pm::MaybeRecheckRoutes(LocalAppData())) Log("route re-check started (pushmpc-install.ps1 recheck)");
        return hr;
    }
    // the playback graph once per connection (filters, their CLSIDs and pin connections): what really sits upstream
    bool m_graphLogged = false;
    int64_t m_segQpc = 0; std::atomic<int> m_segSamples = 0;
    // the filters upstream of our input, nearest first (LAV Video, then the splitter, ...)
    std::wstring UpstreamChain()
    {
        std::wstring s; IPin* p = m_pInput ? m_pInput->GetConnected() : nullptr; ComPtr<IPin> hold;
        for (int i = 0; p && i < 6; ++i) {
            PIN_INFO pi = {}; if (FAILED(p->QueryPinInfo(&pi)) || !pi.pFilter) break;
            ComPtr<IBaseFilter> f; f.Attach(pi.pFilter);
            FILTER_INFO fi = {}; f->QueryFilterInfo(&fi); if (fi.pGraph) fi.pGraph->Release();
            s += (s.empty() ? L"" : L" <- ") + std::wstring(fi.achName);
            ComPtr<IEnumPins> e; ComPtr<IPin> in, up; p = nullptr;
            if (FAILED(f->EnumPins(&e))) break;
            while (e->Next(1, &in, nullptr) == S_OK) { PIN_DIRECTION d; in->QueryDirection(&d); if (d == PINDIR_INPUT && SUCCEEDED(in->ConnectedTo(&up)) && up) break; in.Reset(); }
            if (!up) break;
            hold = up; p = hold.Get();
        }
        return s.empty() ? std::wstring(L"(not connected)") : s;
    }
    void LogGraph()
    {
        if (!m_pGraph) return;
        ComPtr<IEnumFilters> ef;
        if (FAILED(m_pGraph->EnumFilters(&ef))) return;
        ComPtr<IBaseFilter> f;
        while (ef->Next(1, &f, nullptr) == S_OK) {
            FILTER_INFO fi = {}; f->QueryFilterInfo(&fi); if (fi.pGraph) fi.pGraph->Release();
            CLSID cls = {}; f->GetClassID(&cls); wchar_t g[64] = {}; StringFromGUID2(cls, g, 64);
            std::wstring line = std::wstring(L"graph: ") + fi.achName + L" " + g;
            ComPtr<IEnumPins> ep;
            if (SUCCEEDED(f->EnumPins(&ep))) {
                ComPtr<IPin> p;
                while (ep->Next(1, &p, nullptr) == S_OK) {
                    PIN_DIRECTION d = PINDIR_INPUT; p->QueryDirection(&d);
                    ComPtr<IPin> peer; p->ConnectedTo(&peer);
                    PIN_INFO pi = {}; FILTER_INFO pf = {};
                    if (peer && SUCCEEDED(peer->QueryPinInfo(&pi)) && pi.pFilter) { pi.pFilter->QueryFilterInfo(&pf); if (pf.pGraph) pf.pGraph->Release(); pi.pFilter->Release(); }
                    line += std::wstring(d == PINDIR_INPUT ? L" | in<-" : L" | out->") + (peer ? pf.achName : L"(none)");
                    p.Reset();
                }
            }
            LogW(line);
            f.Reset();
        }
    }
    STDMETHODIMP Run(REFERENCE_TIME t) override
    {
        HRESULT hr = CTransformFilter::Run(t);
        m_resumedQpc = Qpc();
        m_osdResumeQpc.store(m_resumedQpc);   // P903: before the bump: the deliverer skips frames handed over before the resume
        m_osdRunSerial.fetch_add(1);   // P903: the deliverer restarts graph A (no single huge pause interval plotted)
        m_admGrace = std::max(m_admGrace.load(), 2);
        WakeAll();
        Log(std::format("Run (tStart {})", t));
        return hr;
    }
    HRESULT NewSegment(REFERENCE_TIME start, REFERENCE_TIME stop, double rate) override
    {
        Log(std::format("NewSegment start {:.3f} s rate {}", start / 1e7, rate));
        m_segQpc = Qpc(); m_segSamples = 0;
        // the playback rate (F9): the splitter's timestamps are divided by it, so the source interval is the measured
        // interval at 1.0x divided by the rate, set at once (one Auto decision per change, no estimate converging)
        const double r = rate > 0 ? rate : 1.0, was = m_rate.load();
        m_rate = r;
        m_trackReset = true; m_contentDisc = true;
        if (std::fabs(r - was) > 1e-6) {
            const double base = m_baseStepMs.load();
            if (base > 0) m_ptsStepMs = base / r;
            m_rateQpc = Qpc();         // R-RATE1: the GPU timings of the next 3 s are not learned from
            m_rateSerial++;            // the Auto thread wakes on it (round 2, F9)
            m_admRateChanged = true;   // FG admission re-decides at once against the new interval (round 2, F9)
            Log(std::format("playback rate {} -> {}: source interval {:.3f} ms ({:.3f} fps){}", was, r, base > 0 ? base / r : double(m_atpf) / 1e4 / r,
                base > 0 ? 1000.0 / (base / r) : 1e7 / double(m_atpf) * r, base > 0 ? "" : " (from the media type until the timestamps are measured)"));
        }
        ClearSeekStep("NewSegment");
        return CTransformFilter::NewSegment(start, stop, rate);
    }
    // A seek is Pause (from running) -> flush -> NewSegment -> Run within a few ms; a frame step has no flush. Step mode
    // from that Pause is dropped at the flush, so generated frames flow again right after the seek (RC1 F2: ~330 ms of
    // real frames only after every seek). A pause by the user that is followed by a seek much later keeps step mode,
    // so frame steps after it still show real frames.
    void ClearSeekStep(const char* why)
    {
        if (!m_stepMode || !m_pauseFromRunQpc || QpcMs(Qpc() - m_pauseFromRunQpc) > 1000.0) return;
        m_stepMode = false;
        Log(std::format("{} {:.0f} ms after the pause: a seek, not a frame step: step mode off ({} generated frames skipped)", why, QpcMs(Qpc() - m_pauseFromRunQpc), m_stepSkips));
    }
    HRESULT BeginFlush() override
    {
        m_flushing = true; m_flushGen++;
        m_flushStartQpc = Qpc();
        ClearSeekStep("BeginFlush");
        m_trackReset = true; m_contentDisc = true;
        WakeAll();
        Log("BeginFlush");
        return CTransformFilter::BeginFlush(); // downstream first wakes a Deliver waiting inside MPC-VR
    }
    HRESULT EndFlush() override
    {
        {
            CAutoLock lck(&m_csReceive);
            // the copier returns every lease it holds when it sees the flush; the deliverer is out of Deliver
            const uint32_t gen = m_flushGen;
            for (int i = 0; i < 1000 && (m_copierAck.load() != gen || m_inDeliver) && m_threadsRunning; i++) Sleep(1);
            ClearReady();
            DrainCore(true);
            m_coreDisc = true; m_eos = false; m_eosSeen = false; m_needPreroll = true; m_discNext = true; m_firstAfterFlush = true;
            m_lastSubmitPts = INT64_MIN;
            m_admFlushed = true;
            { std::lock_guard<std::mutex> sl(m_sideLock); m_sideByPts.clear(); }
        }
        HRESULT hr = CTransformFilter::EndFlush(); // downstream EndFlush before anything new is delivered
        m_flushing = false;
        WakeAll();
        Log("EndFlush");
        return hr;
    }
    HRESULT EndOfStream() override
    {
        Log("EndOfStream from upstream");
        m_eosSeen = true;
        if (m_segQpc && m_segSamples.load() == 0) {
            // the decoder ended the video without one frame since the segment started: the audio plays on over a black
            // picture. Not ours to fix (no frame came in), but it must not be silent: say it in the log and the status.
            Log(std::format("WARNING: the video stream ended {:.0f} ms after NewSegment with NO video frame from upstream (audio may play on over a black picture); the upstream chain: {}",
                QpcMs(Qpc() - m_segQpc), Narrow(UpstreamChain())));
            SetStatus(L"the video decoder sent no frames (end of stream right after the start); see the log");
        }
        if (m_mode == Mode::PassSys) return CTransformFilter::EndOfStream();
        if (m_mode == Mode::Active) { m_eos = true; SetEvent(m_hSubmit); return S_OK; }
        PushReady(ReadyItem{ nullptr, 0, 0, 3, 0, m_flushGen.load(), Qpc() });
        return S_OK;
    }

    HRESULT Receive(IMediaSample* pIn) override;
    GUID InputSubtype() const { return m_inMt.subtype; }

private:
    static constexpr int kRing = 8;
    enum class Mode { None, PassSys, Warmup, Active, PassD3D };

    // --- device and helpers
    // any hardware adapter (PushMPC 0.6: NVIDIA, AMD and Intel; what each can run comes from pushcore_capabilities)
    static bool HasHardwareAdapter()
    {
        ComPtr<IDXGIFactory1> f;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) return false;
        ComPtr<IDXGIAdapter1> a;
        for (UINT i = 0; SUCCEEDED(f->EnumAdapters1(i, &a)); i++) {
            DXGI_ADAPTER_DESC1 d = {};
            if (SUCCEEDED(a->GetDesc1(&d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && d.VendorId != 0x1414) return true;
            a.Reset();
        }
        return false;
    }
    // the GPU's capabilities (once per adapter): luid 0 = before our device exists (the first hardware adapter)
    void EnsureGpu(uint64_t luid)
    {
        if (m_gpuKnown && (luid == 0 || luid == m_gpuLuid)) return;
        if (m_rt.root.empty() && m_rt.error.empty()) m_rt = ResolveRuntime(m_cfg);
        std::wstring log;
        pm::Gpu g = QueryGpu(m_rt, luid, &log);
        { std::lock_guard<std::mutex> lk(m_autoLock); m_gpu = g; m_costs.card = pm::CardFactor(g.name, g.family); }
        m_gpuKnown = g.family != pm::kFamUnknown; m_gpuLuid = luid;
        LogW(log);
        { std::lock_guard<std::mutex> lk(g_statusLock); g_gpu = g; g_gpuKnown = m_gpuKnown; }
    }
    // The display's own reported peak and full-frame luminance (DXGI_OUTPUT_DESC1 MaxLuminance / MaxFullFrameLuminance of
    // the output showing MPC-HC's window, from the EDID / DisplayID HDR metadata Windows reads); false = not reported
    bool ItmDisplay(float& peak, float& fullFrame)
    {
        peak = 0.0f; fullFrame = 0.0f;
        ComPtr<IDXGIFactory1> f;
        HMONITOR mon = MonitorFromWindow(pm::PlayerWindow(), MONITOR_DEFAULTTONEAREST);
        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) {
            ComPtr<IDXGIAdapter1> a;
            for (UINT i = 0; SUCCEEDED(f->EnumAdapters1(i, &a)); i++, a.Reset()) {
                ComPtr<IDXGIOutput> o;
                for (UINT j = 0; SUCCEEDED(a->EnumOutputs(j, &o)); j++, o.Reset()) {
                    ComPtr<IDXGIOutput6> o6; DXGI_OUTPUT_DESC1 d = {};
                    if (SUCCEEDED(o.As(&o6)) && SUCCEEDED(o6->GetDesc1(&d)) && d.Monitor == mon && d.MaxLuminance >= 100.0f && d.MaxLuminance <= 10000.0f) {
                        peak = d.MaxLuminance;
                        fullFrame = d.MaxFullFrameLuminance >= 50.0f && d.MaxFullFrameLuminance <= d.MaxLuminance ? d.MaxFullFrameLuminance : 0.0f;
                    }
                }
            }
        }
        dxgiPeak_ = peak; dxgiFull_ = fullFrame;
        // the user's display peak (a QD-OLED "True Black 400" mode reports what its 1000-nit mode reports)
        if (m_cfg.user.displayPeak > 0) { peak = float(m_cfg.user.displayPeak); if (fullFrame > peak) fullFrame = peak; return true; }
        return peak > 0.0f;
    }
    float dxgiPeak_ = 0.0f, dxgiFull_ = 0.0f;
    int64_t m_peakCheckQpc = 0;
    // MPC Video Renderer's HDR settings for an HDR display (user-approved, ManageMpcVr = 1, the default): its local tone
    // mapping on, type Spline (7), HdrDisplayNits = the display peak (the user's Display peak, else DXGI); one tone mapping,
    // only above the display's peak. The values found first are kept in HKCU\Software\PushMPC\MpcVrBackup (uninstall puts
    // back the tone mapping on/off and type, never HdrDisplayNits). MPC-VR reads them at start: next playback.
    void ConfigureMpcVr()
    {
        HKEY pk = nullptr; DWORD manage = 1, sz = sizeof(manage), type = 0;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, pm::SettingsKey().c_str(), 0, KEY_READ, &pk) == ERROR_SUCCESS) {
            if (RegQueryValueExW(pk, L"ManageMpcVr", nullptr, &type, (BYTE*)&manage, &sz) != ERROR_SUCCESS || type != REG_DWORD) manage = 1;
            RegCloseKey(pk);
        }
        if (!manage) return;
        float peak = 0, full = 0;
        if (!ItmDisplay(peak, full)) return;   // no peak known: leave MPC-VR's nits alone
        const DWORD nits = DWORD(std::clamp(std::lround(peak), 100L, 10000L));
        HKEY vr = nullptr;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\MPC-BE Filters\\MPC Video Renderer", 0, nullptr, 0, KEY_READ | KEY_WRITE, nullptr, &vr, nullptr) != ERROR_SUCCESS) return;
        HKEY bk = nullptr; DWORD disp = 0;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, pm::RegKey(pm::names::kRegSubMpcVrBackup).c_str(), 0, nullptr, 0, KEY_READ | KEY_WRITE, nullptr, &bk, &disp) == ERROR_SUCCESS) {
            if (disp == REG_CREATED_NEW_KEY) {   // first time: keep what MPC-VR had ("absent" = the value did not exist)
                for (const wchar_t* n : { L"HdrLocalToneMapping", L"HdrLocalToneMappingType", L"HdrDisplayNits" }) {
                    DWORD v = 0, s = sizeof(v), ty = 0;
                    if (RegQueryValueExW(vr, n, nullptr, &ty, (BYTE*)&v, &s) == ERROR_SUCCESS && ty == REG_DWORD) RegSetValueExW(bk, n, 0, REG_DWORD, (const BYTE*)&v, sizeof(v));
                    else { const wchar_t a[] = L"absent"; RegSetValueExW(bk, n, 0, REG_SZ, (const BYTE*)a, sizeof(a)); }
                }
            }
            RegCloseKey(bk);
        }
        std::string changed;
        auto set = [&](const wchar_t* n, DWORD want) {
            DWORD v = 0, s = sizeof(v), ty = 0;
            if (RegQueryValueExW(vr, n, nullptr, &ty, (BYTE*)&v, &s) == ERROR_SUCCESS && ty == REG_DWORD && v == want) return;
            RegSetValueExW(vr, n, 0, REG_DWORD, (const BYTE*)&want, sizeof(want));
            changed += std::format("{}{}={}", changed.empty() ? "" : " ", Narrow(n), want);
        };
        set(L"HdrLocalToneMapping", 1); set(L"HdrLocalToneMappingType", 7); set(L"HdrDisplayNits", nits);
        RegCloseKey(vr);
        if (!changed.empty()) Log("MPC Video Renderer HDR settings written: " + changed);
        ApplyMpcVrLive(nits);
    }
    // PushMPC's SDR to HDR curve for this choice: the peak from the display (clamped to
    // 300-1500; not reported: 600), paper white min(203, 0.45 x peak), M = High min(5, peak / paper white), Medium 3.2,
    // Low 2.0 (never above peak / paper white), Off 1; the limiter's frame-average target 0.6 x the full-frame luminance
    // (not reported: 0.5 x peak). Logged when it changes; the HDR10 static metadata of the output follows it.
    // on: SDR shown as HDR10 (PushMPC's curve, or RTX Video HDR in pushcore: then only the limiter is ours)
    void SetItm(const pm::Choice& c, bool active)
    {
        Itm n; n.boost = c.hdrBoost; n.limit = c.hdrLimit;
        n.on = active && c.hdrItm; n.rtx = active && !c.hdrItm && c.hdrLimit;
        const bool on = n.on;
        if (n.on || n.rtx) {
            float peak = 0, full = 0;
            n.reported = ItmDisplay(peak, full);
            n.peak = n.reported ? std::clamp(peak, 300.0f, 1500.0f) : 600.0f;
            n.fullFrame = full;
            n.gamma = m_cfg.user.sdrGamma24 ? 2.4f : 2.2f;
            n.pw = std::min(203.0f, 0.45f * n.peak);
            const float room = n.peak / n.pw;
            const float m = c.hdrBoost == pm::HdrBoost::High ? std::min(5.0f, room) : c.hdrBoost == pm::HdrBoost::Medium ? std::min(3.2f, room)
                          : c.hdrBoost == pm::HdrBoost::Low ? std::min(2.0f, room) : 1.0f;
            n.kUser = std::max(0.0f, m - 1.0f);
            n.target = full > 0.0f ? 0.6f * full : 0.5f * n.peak;
            if (n.rtx) { n.pw = 203.0f; n.kUser = 1.0f; }   // RTX Video HDR's mid-grey 44 = paper white ~200 cd/m2
        }
        bool changed;
        {
            std::lock_guard<std::mutex> lk(m_itmLock);
            changed = !(n == m_itm);
            m_itm = n;
            if (changed) {
                m_itmSide.m.clear();
                if (on) {
                    const float cll = std::min(n.peak, n.pw * (1.0f + n.kUser));
                    // the usual convention for SDR shown as HDR10: P3-D65 mastering, BT.709 content
                    SetHdr10Side(m_itmSide, 0, std::round(cll), 0.0001, unsigned(std::lround(cll)), n.limit ? unsigned(std::lround(std::min(n.target, cll))) : 0u);
                }
            }
        }
        m_itmOn = on; m_rtxLim = n.rtx;
        if (changed && n.rtx)
            Log(std::format("SDR to HDR: RTX Video HDR, PushMPC's bright-scene limiter on its output (light above {:.0f} cd/m2 scaled down; frame average {:.0f} cd/m2)", n.pw, n.target));
        if (changed && on)
            Log(std::format("SDR to HDR: PushMPC's curve, boost {} (M {:.2f}), paper white {:.0f} cd/m2, peak {:.0f} cd/m2 ({}{}), decode power {:.1f}, "
                            "limiter {} frame average {:.0f} cd/m2 ({}); HDR10 metadata MaxCLL {:.0f}{}", Narrow(pm::HdrBoostStr(n.boost)), 1.0f + n.kUser, n.pw, n.peak,
                            m_cfg.user.displayPeak > 0 ? "the user's display peak" : n.reported ? "the display's reported peak" : "not reported: 600",
                            std::format("; DXGI MaxLuminance {:.0f}, MaxFullFrameLuminance {:.0f}", dxgiPeak_, dxgiFull_), n.gamma, n.limit ? "on," : "OFF (would be", n.target, n.fullFrame > 0 ? "0.6 x the reported full-frame luminance" : "0.5 x peak",
                            std::min(n.peak, n.pw * (1.0f + n.kUser)), m_cfg.itmBypass ? "; ItmBypass: the curve is skipped (timing A/B)" : ""));
    }
    HRESULT CreateDevice(UINT preferredIndex);
    HRESULT EnsureUpload();
    HRESULT Upload(IMediaSample* pIn);
    CD3D11Sample* GetFree(const OutFmt& f, bool streaming);
    void Draw(ID3D11DeviceContext* def, CD3D11Sample* s, ID3D11PixelShader* ps, ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b);
    void DrawSource(CD3D11Sample* s);
    void SetYuvConstants(ID3D11DeviceContext* def, bool hdrToSdr);
    void SetComputeConstants(ID3D11DeviceContext* def, CD3D11Sample* s, bool sdrIn, bool srcSdr, bool graph = true);   // P905: false = the ITM statistics pass (no OsdApply)
    // --- pushcore
    void StartOpen(IMediaSample* first);
    bool ShouldDeferOpen();
    bool m_openDeferred = false;    // F8 (round 2): the open waits for the measured frame rate
    int64_t m_deferQpc = 0;
    void DrainCore(bool flush);
    void CloseCore();
    bool TryActivate(REFERENCE_TIME pts);
    uint32_t Fallback(const std::wstring& why);   // returns the adoption veto's generation it set (always bumps it)
    void RequestOutFmt(const OutFmt& want, const char* why);
    bool DeviceGone();
    void DeviceLost(int where, const std::string& what);
    bool RequestReopen();
    // --- threads
    void StartThreads();
    void StopThreads();
    void WakeAll() { if (m_hWake) SetEvent(m_hWake); if (m_hLease) SetEvent(m_hLease); if (m_hSubmit) SetEvent(m_hSubmit); m_readyCv.notify_all(); }
    void PushReady(const ReadyItem& it) { std::lock_guard<std::mutex> lk(m_readyLock); m_ready.push_back(it); m_readyCv.notify_all(); }
    void ClearReady()
    {
        std::deque<ReadyItem> old;
        { std::lock_guard<std::mutex> lk(m_readyLock); old.swap(m_ready); }
        for (auto& it : old) if (it.sample) it.sample->Release();
    }
    size_t ReadySize() { std::lock_guard<std::mutex> lk(m_readyLock); return m_ready.size(); }
    ID3D11ShaderResourceView* SrvFor(ID3D11Texture2D* t);
    void CopierLoop();
    void DelivererLoop();
    bool WaitUntil(REFERENCE_TIME due, uint32_t gen);
    bool StreamNow(REFERENCE_TIME& t)
    {
        if (m_State != State_Running || !m_pClock) return false;
        REFERENCE_TIME c = 0;
        if (FAILED(m_pClock->GetTime(&c))) return false;
        t = c - m_tStart;
        return true;
    }
    void AdmissionTick();
    void DoReload(bool forced);
    bool TryApplyLive(int64_t t0);
    // the drain before a rebuild (copier thread; DrainBeforeReload, pm::reload::DrainVerdict)
    bool DrainBeforeReload();
    int64_t m_drainQpc = 0;                       // when this drain started (0 = none)
    REFERENCE_TIME m_drainLastPts = INT64_MIN;    // the last source frame given to pushcore when it started
    uint64_t m_drainFrom = 0;                     // pushcore's pending frames then
    std::atomic<bool> m_liveApplied = false;      // the live path took the change: no reload follows
    // F-T1 follow-up: a reload abandoned after 20 s that later succeeds is adopted (AdoptLate, on the copier) while this
    // file still plays on the source frames; given up at Stop, close and a lost device
    // m_late and m_lateGen belong to the copier (and to whoever runs after the copier was joined)
    std::shared_ptr<pm::reload::Late> m_late;
    uint32_t m_lateGen = 0;                       // the adoption veto's generation the late slot was kept with
    pm::reload::Veto m_veto;                      // bumped by every fallback, a lost device, an interlaced verdict
    std::atomic<int64_t> m_lateAdoptQpc = 0;      // when a late reload was taken over (Auto re-arms its upgrade check)
    pm::reload::Hooks ReloadHooks();
    void AdoptLate();
    void ReleaseLate() { if (m_late) { pm::reload::ReleaseLate(m_late, m_api, ReloadHooks()); m_late.reset(); } }
    // --- Auto (PushMpcAuto.h): decided at connect/open, re-evaluated once a second on its own thread
    bool LegacyMode() const { return !m_rt.dataDir.empty(); }
    pm::Source SourceInfo();
    void ProbeBitrate();
    pm::Choice DecideNow(const pm::Settings& s, const pm::Display& d);
    PushCoreSettings ToCore(const pm::Settings& s, const pm::Choice& c);
    void PublishNotes(const pm::Settings& s, const pm::Choice& c);
    void LogChoice(const char* why, const pm::Choice& c);
    void StartAuto();
    void StopAuto();
    void ShowChoiceOnce();
    void AutoLoop();
    void LearnCosts();
    void LoadLearned();
    void MaybeBenchPushFlow(UINT w, UINT h);
    void SaveLearned();
    void StartWatcher();
    void StopWatcher();
    void WatcherLoop();
    int LeadUs();
    REFERENCE_TIME PairStep(REFERENCE_TIME pts, int kind);   // P71: the pair's own span (VFR), else the median step
    HRESULT PassSysmem(IMediaSample* pIn);

    Config m_cfg;
    Runtime m_rt;
    std::atomic<Mode> m_mode = Mode::None;
    std::wstring m_passWhy, m_lastRefusal;
    std::vector<OutFmt> m_offered;   // processed formats offered at connect time, in order
    ComPtr<IBaseFilter> m_down;      // the renderer (processed mode): its state is checked before each Deliver
    CMediaType m_offeredP010H;       // the exact P010 HDR10 type offered (told from the P010 pass-through type)
    bool m_loggedNoColour = false;
    // device
    ComPtr<ID3D11Device> m_device;
    ComPtr<ID3D11DeviceContext> m_ctx;
    ComPtr<ID3D11DeviceContext4> m_ctx4;
    ComPtr<ID3D11DeviceContext> m_defRecv;
    ComPtr<ID3D11VertexShader> m_vs;
    ComPtr<ID3D11PixelShader> m_psRgb, m_psYuv;
    ComPtr<ID3D11ComputeShader> m_csRgb2Y410, m_csP0102Y410, m_csRgb2Y416, m_csP0102Y416;
    bool m_y416Uav = false; // typed UAV support of Y416 on our device (else Y416 is refused at connection)
    ComPtr<ID3D11Buffer> m_cbSize;
    void Dispatch(ID3D11DeviceContext* def, CD3D11Sample* s, ID3D11ComputeShader* cs, ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b, bool sdrIn, bool srcSdr);
    // P010 HDR output: written through plane UAVs into a scratch texture, then copied into the sample's decoder-bound texture
    struct P010Scratch { ComPtr<ID3D11Texture2D> tex; ComPtr<ID3D11UnorderedAccessView> y, uv; UINT w = 0, h = 0; };
    P010Scratch m_scrCopier, m_scrRecv;   // one per drawing thread (copier, streaming thread)
    ComPtr<ID3D11ComputeShader> m_csRgb2P010Y, m_csRgb2P010UV, m_csP0102P010Y, m_csP0102P010UV;
    ComPtr<ID3D11Buffer> m_cbOsd;   // the OSD (b5) and its glyph atlas (t2)
    ComPtr<ID3D11ShaderResourceView> m_osdSrv;
    // P902 (R4b): graph A live: t3 = Buffer<float4> 3 x kOsdGraphGpuColsMax (OsdGraphGpuCol), uploaded only while the box shows the
    // graph; the ring the deliverer feeds (floor latch at Push) and the drawing thread snapshots (OsdGraphLive, ~360 KB, heap)
    ComPtr<ID3D11Buffer> m_osdGraphBuf; ComPtr<ID3D11ShaderResourceView> m_osdGraphSrv;
    std::unique_ptr<OsdGraphLive<>> m_osdGraph = std::make_unique<OsdGraphLive<>>();
    double m_osdGraphTgtUs = 0.0; OsdGraphResetKeys m_osdGraphKeys;   // deliverer only: last non-zero target, reset keys (file, seek, resume)
    std::atomic<uint32_t> m_osdRunSerial = 0;   // P903: bumped by Run(): pause -> resume restarts graph A (the deliverer resets the ring)
    pm::OsdWidthLatch m_osdWidthLatch;          // P907: FillOsd only (the drawing thread): the Stats box width only grows per playback
    pm::OsdStackSnap m_osdStack;                // G8: FillOsd only (the drawing thread): the stacked box's throttled ring snapshot
    std::atomic<int64_t> m_osdResumeQpc = 0;    // P903: Run()'s QPC, stored before the bump (frames handed over before it are not fed)
    float m_osdGlyph[pm::kOsdAtlasGlyphs][2] = {};   // atlas x, width (pixels)
    float m_osdAtlasW = 1.0f, m_osdCellH = 1.0f;
    std::mutex m_osdLock; std::wstring m_osdText, m_osdKey;   // what the OSD says (the status thread composes it; lines joined by '\n'; P867: plain text, marks stripped; key = with marks)
    // P814b: the composed lines as segments (the Auto loop) and their width-guarded text for the last output size (FillOsd,
    // refit only when the serial or the size changes); all under m_osdLock
    std::vector<std::vector<pm::OsdSeg>> m_osdSegs; uint32_t m_osdSerial = 0;
    std::vector<std::wstring> m_osdFit; uint32_t m_osdFitSerial = ~0u; UINT m_osdFitW = 0, m_osdFitH = 0;
    // the cbuffer (b5): box, text, params (glyphs, atlas w, cell h, lines), glyph atlas table, per-line (first, count), glyphs (2 per float4)
    // P864: the palette, P871: the style, P879: graph params last; P882: the struct and its packing (OsdCbFill) live in PushMpcOsdText.h,
    // shared with osd_picture's GPU path (the real PS_RGB)
    using OsdCb = pm::OsdCb;
    static_assert(sizeof(OsdCb) / 16 == 938, "the HLSL cbuffer O: 3 + 102 + 10 + 800 + 8 + osdStyle + osdGraphA / Scale / Style + G5's A2 / Scale2 / Style2 + G6's osdRuns[8] = 938 float4s");
    static_assert(sizeof(OsdGraphGeom) == 3 * 16, "OsdCb graphA / graphScale / graphStyle = OsdGraphGeom (PushMpcOsdGraph.h)");
    // P879: the last 64 osdChars glyph slots were reserved for the graph's axis labels (R3a; Stats uses about 9 x 80 of 1600); G6: the
    // stacked box's labels (OsdStackLabels, ~130 glyphs) follow the text glyphs and are dropped whole if they would pass the 1600 slots
    static constexpr int kOsdGraphLabelSlots = 64;
    static_assert(pm::kOsdCbLines * pm::kOsdLineChars - kOsdGraphLabelSlots >= 9 * 80, "the label slots leave the Stats text its room");
    static_assert(sizeof(OsdCb) % 16 == 0 && sizeof(OsdCb) / 16 <= 4096, "the OSD cbuffer: whole float4s, within D3D11's 4096");
    static_assert(pm::kOsdCbLines == 10 && pm::kOsdCbLines * pm::kOsdLineChars / 2 == 800, "the HLSL cbuffer O declares osdLines[10] and osdChars[800]");
    static_assert(pm::kOsdAtlasGlyphs == 102 && int(pm::OsdCol::Count) == 8, "the HLSL cbuffer O declares osdGlyph[102] and osdPal[8] (and clamps to 101 / 7)");
    // the change line (Auto loop only): the shown state before the switch, its reason, until when it shows
    pm::OsdState m_osdShown; bool m_osdShownSet = false;
    pm::OsdState m_osdWas; pm::OsdWhy m_osdWhy = pm::OsdWhy::None; std::wstring m_osdWhyNote; double m_osdChangeUntil = 0.0;
    pm::OsdWhy m_osdChangeWhy = pm::OsdWhy::None; std::wstring m_osdChangeNote; double m_osdWhyMs = 0.0;
    void OsdWhyIs(pm::OsdWhy w, std::wstring note = {}) { m_osdWhy = w; m_osdWhyNote = std::move(note); m_osdWhyMs = QpcMs(Qpc()); }
    pm::OsdVersions m_osdVer; bool m_osdVerRead = false;
    std::wstring m_osdFgVer, m_osdSrVer; int m_osdVerFor = -1;   // the loaded DLL's version for the running method (read on a method change)
    // line 2, once per session: PushMPC, the engine (manifest / EngineName), the core's version string, the adapter's driver
    void ReadOsdVersions()
    {
        if (m_osdVerRead) return;
        m_osdVer.pushmpc = Widen(PUSHMPC_VERSION_STR);
        m_osdVer.engine = m_rt.engineName; m_osdVer.runtime = m_rt.runtimeVersion;
        m_osdVer.pushfpsLayer = m_rt.pushfpsLayer;
        m_osdVer.engineCore.clear();   // pushcore reports no version string of its own beyond the manifest (shown as the engine)
        uint64_t luid = 0; pm::Gpu g; { std::lock_guard<std::mutex> lk(m_autoLock); luid = m_gpuLuid; g = m_gpu; }
        if (!luid) return;             // the adapter is not known yet: the driver on a later tick (once)
        m_osdVerRead = true;
        ComPtr<IDXGIFactory1> f;
        if (luid && SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) {
            ComPtr<IDXGIAdapter1> a;
            for (UINT i = 0; SUCCEEDED(f->EnumAdapters1(i, &a)); i++, a.Reset()) {
                DXGI_ADAPTER_DESC1 ad{}; a->GetDesc1(&ad);
                if ((uint64_t(uint32_t(ad.AdapterLuid.HighPart)) << 32 | ad.AdapterLuid.LowPart) != luid) continue;
                LARGE_INTEGER umd{};
                if (SUCCEEDED(a->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd))) {
                    // NVIDIA's own numbering is the last five digits of the Windows driver version (32.0.15.9144 -> 591.44)
                    const unsigned v3 = LOWORD(umd.LowPart), v2 = HIWORD(umd.LowPart);
                    m_osdVer.driver = ad.VendorId == 0x10DE ? std::format(L"{}.{:02}", (v2 % 10) * 100 + v3 / 100, v3 % 100)
                                                            : std::format(L"{}.{}.{}.{}", HIWORD(umd.HighPart), LOWORD(umd.HighPart), v2, v3);
                }
                m_osdVer.driverVendor = ad.VendorId == 0x10DE ? L"NVIDIA" : ad.VendorId == 0x1002 ? L"AMD" : ad.VendorId == 0x8086 ? L"Intel" : L"";
                break;
            }
        }
        (void)g;
    }
    // the running method's own DLL version: the module this process loaded (never a guess from a folder); read again only when the
    // method changes, and while not yet loaded (a module lookup, no file read until it is there)
    static std::wstring LoadedDllVersion(const wchar_t* name)
    {
        HMODULE m = name ? GetModuleHandleW(name) : nullptr;
        wchar_t path[MAX_PATH] = {};
        if (!m || !GetModuleFileNameW(m, path, MAX_PATH)) return {};
        return FileVersionString(path, nullptr);
    }
    void ReadOsdMethodVersions(const pm::OsdState& st)
    {
        const int key = (st.fg ? int(st.fgMethod) + 1 : 0) * 64 + (st.sr ? int(st.srMethod) + 1 : 0);
        if (key != m_osdVerFor) { m_osdVerFor = key; m_osdFgVer.clear(); m_osdSrVer.clear(); }
        if (st.fg && m_osdFgVer.empty())
            m_osdFgVer = LoadedDllVersion(st.fgMethod == pm::FgMethod::Dlssg ? L"nvngx_dlssg.dll" : st.fgMethod == pm::FgMethod::Fsr ? L"amd_fidelityfx_framegeneration_dx12.dll" : nullptr);
        if (st.sr && m_osdSrVer.empty())
            m_osdSrVer = LoadedDllVersion(st.srMethod == pm::Upscaler::Rtx ? L"nvngx_vsr.dll" : st.srMethod == pm::Upscaler::Xess ? L"libxess.dll"
                                          : st.srMethod == pm::Upscaler::Fsr ? L"amd_fidelityfx_upscaler_dx12.dll" : nullptr);
    }
    std::atomic<double> m_osdUntilMs = 0.0;          // Brief: shown until this QpcMs
    std::atomic<bool> m_updateTried = false;         // the automatic update check ran in this playback
    void BuildOsdAtlas(ID3D11Device* dev);
    void FillOsd(ID3D11DeviceContext* def, UINT w, UINT h, bool draw, bool graph);
    void OsdBrief() { m_osdUntilMs = QpcMs(Qpc()) + 3000.0; }
    void ApplyMpcVrLive(DWORD nits);
    pm::mpcvr::VpSession<Settings_t, ComPtr<IVideoRenderer>> m_rendererVp;   // its video processor off for our format, this session
    ComPtr<ID3D11Buffer> m_cbSrc, m_cbDv, m_cbDvx;   // m_cbDvx: the exact Dolby Vision P5 reshaping (b4)
    void SetDvConstants(ID3D11DeviceContext* def);
    HRESULT EnsureScratch(P010Scratch& s, UINT w, UINT h);
    void DispatchP010(ID3D11DeviceContext* def, CD3D11Sample* s, P010Scratch& scr, bool fromRgb, ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b, bool sdrIn, bool srcSdr);
    ComPtr<ID3D11SamplerState> m_sampler;
    ComPtr<ID3D11Buffer> m_cb;
    ComPtr<ID3D11Texture2D> m_upload;
    ComPtr<ID3D11ShaderResourceView> m_uploadY, m_uploadUV;
    std::mutex m_srvLock;
    std::map<ID3D11Texture2D*, ComPtr<ID3D11ShaderResourceView>> m_srvs;
    // formats
    CMediaType m_inMt;
    bool m_inP010 = false, m_inInterlaced = false;
    bool m_coreToneMap = false;   // HDR source on an SDR display: PushMPC tone-maps (BGRA connection), decided at connect time
    UINT m_inW = 0, m_inH = 0, m_inStride = 0, m_visW = 0, m_visH = 0, m_outStride = 0;
    DWORD m_inCtrl = 0, m_inArX = 0, m_inArY = 0;
    REFERENCE_TIME m_atpf = 417083, m_lastInPts = 0;
    std::mutex m_fmtLock;
    OutFmt m_outFmt;          // what new output samples are drawn as (the type MPC-VR is switched to on the next one)
    OutFmt m_deliveredFmt;    // the type of the last delivered sample (the connection's type before the first)
    std::atomic<double> m_rate = 1.0;
    // the source frame interval (F8/F9): measured from the timestamps (median of the first steps, at 1.0x), divided
    // by the playback rate; m_ptsStepMs = m_baseStepMs / m_rate is what delivery and Auto use
    std::atomic<double> m_baseStepMs = 0;
    std::atomic<bool> m_trackReset = false;
    std::atomic<uint32_t> m_rateSerial = 0;
    std::atomic<int64_t> m_rateQpc = 0;   // when the playback rate last changed
    // R-RATE1: the graph each playback rate ran last (Auto's own choice, held), with what it was decided for: a rate change
    // back to a rate seen before takes that graph again instead of a decision on costs learned at the other rate
    struct RateGraph { PushCoreSettings graph; pm::Choice choice; pm::Settings settings; pm::Display display; };
    std::map<int, RateGraph> m_rateGraphs;   // key: the rate in hundredths; Auto thread only
    pm::StepTracker m_tracker;        // streaming thread only
    double m_openFps = 0;             // the source rate the open's Auto decision used
    bool m_reopenForRate = false;     // the running open was for another frame rate: reopen when it is done
    void TrackPts(REFERENCE_TIME pts, bool disc);
    void OnSourceRateMeasured();
    // interlacing (F6): the type's flag only says the stream MAY be interlaced; the samples' flags decide
    bool m_typeInterlaced = false, m_ilDecided = false;
    DWORD m_typeIlFlags = 0;
    uint32_t m_ilSeen = 0, m_ilCount = 0;
    void CheckInterlace(IMediaSample* pIn);
    std::wstring SourceFile();
    int64_t m_pauseFromRunQpc = 0;
    SideData m_hdrSide;       // HDR10 static metadata of the source (the default for processed samples)
    std::mutex m_sideLock;
    std::map<REFERENCE_TIME, SideData> m_sideByPts; // per submitted source frame: all its side data (see CopierLoop)
    bool m_sideChecked = false;
    // pushcore
    std::mutex m_coreLock;
    const PushCoreApi* m_api = nullptr;
    PushCore* m_core = nullptr;
    PushCoreOutputInfo m_oi = {};
    // pushcore_open runs on its own thread (3-16 s); a close while it runs abandons it instead of waiting: the thread
    // holds a reference on this DLL and closes the instance it opened when it finishes
    struct OpenJob {
        std::mutex lock;
        bool abandoned = false, done = false;
        const PushCoreApi* api = nullptr;
        PushCore* core = nullptr;
        std::string err;
        double ms = 0;
        // fast start: core is the quick-start graph and the full graph follows on the same thread (next*)
        bool quick = false, nextDone = false;
        PushCore* next = nullptr;
        std::string nextErr;
        double nextMs = 0;
    };
    std::shared_ptr<OpenJob> m_job;
    // fast start, quick-start handover: the quick graph (oldCore) delivers up to and including the real frame at handoverPts,
    // the full graph (m_core) got that same source frame as its first one, and its outputs up to it are dropped
    PushCore* m_oldCore = nullptr;
    REFERENCE_TIME m_handoverPts = 0, m_discardUpTo = INT64_MIN;
    std::atomic<bool> m_quickPhase = false;   // the quick graph runs (Auto and reloads wait until the full graph took over)
    int64_t m_quickQpc = 0;
    bool m_sizeAfterHandover = false;          // the full graph's output size differs (Receive asks downstream for it)
    // no-output guard: the first submit that no output followed yet (0 = none pending). Should pushcore take frames and give
    // none back for 2 s (a graph that stopped producing, a handover gone wrong), the source frames are shown instead, never
    // a black or frozen picture.
    std::atomic<int64_t> m_waitOutQpc = 0;
    PushCore* m_retired = nullptr;   // the quick graph (or a swap's old graph) after the handover, idle until CloseRetired (under m_coreLock)
    // P291: the idle quick graph parked through a seamless swap (pm::ParkedGraph, PushMpcAdmission.h; under m_coreLock):
    // released after the swap's retire (RetireOld), or here with the retired slot
    pm::ParkedGraph<PushCore> m_parkedQuick;
    // P302 (P299 review 6b): after a swap the retired slot holds the swap's old graph, not a quick graph: the lines name it
    bool m_retiredSwapOld = false, m_parkedSwapOld = false;
    static const char* IdleGraphName(bool swapOld) { return swapOld ? "the previous swap's old graph" : "the quick graph"; }
    void CloseRetired(const char* why)
    {
        while (m_parkedQuick.Has()) {
            const bool older = m_parkedQuick.core == nullptr;   // Take: the newest parked first, then an older one
            const char* name = older ? "an older parked graph (from an earlier swap)" : IdleGraphName(m_parkedSwapOld);
            PushCore* q = m_parkedQuick.Take();
            CloseAsync(m_api, q, "an idle graph (parked through a swap)");
            MarkTeardown("a parked idle graph is released");   // P455
            Log(std::format("parked graph released now: {}, parked through the swap ({}{})", name, why, ParkedReleaseQuiet() ? "; release mode quiet" : ""));
        }
        if (!m_retired) return;
        MarkTeardown(m_retiredSwapOld ? "the previous swap's idle old graph closes" : "the idle quick graph closes");   // P455
        CloseAsync(m_api, m_retired, m_retiredSwapOld ? "the previous swap's old graph" : "the quick graph");
        m_retired = nullptr;
        if (m_retiredSwapOld) Log(std::format("seamless swap: the previous swap's idle old graph is closed now ({})", why));
        else Log(std::format("quick start: the idle quick graph is closed now ({})", why));
        m_retiredSwapOld = false;
    }
    bool VideoMemoryShort()
    {
        ComPtr<IDXGIDevice> dd; ComPtr<IDXGIAdapter> a; ComPtr<IDXGIAdapter3> a3; DXGI_QUERY_VIDEO_MEMORY_INFO mi = {};
        if (!m_device || FAILED(m_device.As(&dd)) || FAILED(dd->GetAdapter(&a)) || FAILED(a.As(&a3)) || FAILED(a3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &mi))) return false;
        return mi.CurrentUsage + (1024ull << 20) > mi.Budget;
    }
    bool QuickStartWanted(const PushCoreSettings& ps, std::string& why);
    void TryHandover(REFERENCE_TIME pts, const PushCoreSubmitTiming& t);   // under m_coreLock
    void RetireOld(const char* why);                                       // under m_coreLock
    // P259, seamless settings reload (pm::reload::SwapVerdict): the new graph opens on its own thread (m_swapJob, under
    // m_coreLock) while the running one keeps playing; m_quickPhase is set meanwhile (Auto and further reloads wait, as at
    // the quick start), and the new graph takes over at a source frame like the quick start's full graph (TrySwapHandover)
    std::shared_ptr<OpenJob> m_swapJob;
    bool m_swap = false;                       // the handover in progress is a swap, not the quick start (under m_coreLock)
    int64_t m_swapQpc = 0;
    uint32_t m_swapMult = 0;                   // the new graph's multiplier: m_mult changes once the old graph sent its last frame
    PushCoreSettings m_swapPs = {};            // the settings the new graph opens with
    std::atomic<bool> m_noSwapOnce = false;    // the next settings rebuild tears down (display / rate change, step back, failed swap)
    PushCoreSettings m_runSettings = {};       // what the running graph was built with (put back on it while a swap builds)
    bool m_haveRunSettings = false;
    PushCoreStreamInfo m_si = {};              // the stream as opened (a swap opens with the same)
    bool TryStartSwap(bool noSwap);                                        // copier, after the live path said rebuild
    bool m_swapDrainErrLogged = false;         // P260: a failed pushcore_drain on the swap's old graph was logged (under m_coreLock)
    std::atomic<bool> m_holdsOnlyPending = false;   // P260: the pending change is Auto's hold flags alone (a refused swap keeps them as they run)
    std::atomic<bool> m_holdsSwapRefused = false;   // P260: a holds-only swap was refused since the last input change: holds wait for the next rebuild
    bool HoldsSwapRefused();                   // copier, no lock held: a refused holds-only swap; true = the rest went live
    // P260 (under m_coreLock): the swap's old graph after the handover: its queued source frames go to its graph (never the
    // running graph: the drain gate would stop its source frames); an error is logged once per swap, nothing faults
    void SwapDrainOld()
    {
        if (!m_swap || !m_oldCore || !g_drainFn) return;
        const int r = g_drainFn(m_oldCore, 1);
        if (r != PUSHCORE_OK && r != PUSHCORE_BUSY && !m_swapDrainErrLogged) {
            m_swapDrainErrLogged = true;
            const char* e = m_api->lastError(m_oldCore);
            Log(std::format("settings reload: pushcore_drain on the swap's old graph -> {} {}", r, e ? e : ""));
        }
    }
    void TrySwapHandover(REFERENCE_TIME pts, const PushCoreSubmitTiming& t);   // under m_coreLock
    void AbandonSwap(const char* why, bool retryAsRebuild);                // under m_coreLock
    void HandOverVideoSr(PushCore* old);                                   // P271, under m_coreLock: RetireOld's swap tail
    static pm::reload::SpawnFn DetachSpawn() { return [](std::function<void()> f) { fs::Detach(std::move(f)); }; }
    static void CloseAsync(const PushCoreApi* api, PushCore* core, const char* what, DWORD delayMs = 0)
    {
        // counted (pm::reload::Busy): a settings reload waits until no close runs (F-T1: a close beside a reload hung both)
        pm::reload::CloseDetached(DetachSpawn(), api, core, &SehClose, &Log, what, delayMs);
    }
    bool m_openStarted = false;
    // fast start (PushMpcFastStart.h): work that every connection needs, started at the input connection on other threads
    bool m_prewarmed = false;
    // our D3D11 device, created at the input connection on the first hardware adapter; CreateDevice takes it when MPC-VR
    // asks for that same adapter (~70 ms less at the output connection)
    struct SpecDevice { std::mutex lock; std::condition_variable cv; bool done = false; ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx; LUID luid = {}; double ms = 0; };
    std::shared_ptr<SpecDevice> m_spec;
    void FastStartKick()
    {
        StartShaderCache();
        if (!m_spec && !m_device) {
            auto spec = std::make_shared<SpecDevice>();
            m_spec = spec;
            fs::Detach([spec] {
                const int64_t q0 = Qpc();
                ComPtr<IDXGIFactory1> f; ComPtr<IDXGIAdapter1> a; DXGI_ADAPTER_DESC1 d = {};
                ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
                if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) {
                    for (UINT i = 0; SUCCEEDED(f->EnumAdapters1(i, &a)); i++, a.Reset())
                        if (SUCCEEDED(a->GetDesc1(&d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && d.VendorId != 0x1414) break;
                    const D3D_FEATURE_LEVEL fl[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
                    if (a && FAILED(D3D11CreateDevice(a.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                                      fl, 2, D3D11_SDK_VERSION, &dev, nullptr, &ctx))) { dev.Reset(); ctx.Reset(); }
                }
                std::lock_guard<std::mutex> lk(spec->lock);
                spec->dev = dev; spec->ctx = ctx; spec->luid = d.AdapterLuid; spec->ms = QpcMs(Qpc() - q0); spec->done = true;
                spec->cv.notify_all();
            });
        }
        // the window's display (NVAPI start, the driver profile read): ready, and cached, before the connection asks for it
        fs::Detach([] { const int64_t q0 = Qpc(); const pm::Display d = pm::QueryDisplay(pm::PlayerWindow(), pm::VrrMode::Auto, true);
                        Log(std::format("fast start: display probed in {:.0f} ms ({} {:.3f} Hz)", QpcMs(Qpc() - q0), Narrow(d.name), d.refreshHz)); });
    }
    void Prewarm()
    {
        if (m_prewarmed || LegacyMode() || !m_cfg.prewarm) return;
        m_prewarmed = true;
        std::wstring err;
        if (!LoadApi(m_rt, err)) return;
        if (g_prewarm2Fn) {
            // with the NGX core for the settings Auto picks now (no VRR probe: the core does not depend on the multiplier)
            EnsureGpu(0);
            const pm::Display d = pm::QueryDisplay(pm::PlayerWindow(), pm::VrrMode::Off, m_gpu.nvidia());
            PushCoreSettings ps = ToCore(m_cfg.user, DecideNow(m_cfg.user, d));
            PushCoreConfig pc = {};
            pc.structSize = sizeof(pc); pc.abiVersion = PUSHCORE_ABI_VERSION;
            pc.pushfpsDir = m_rt.root.c_str();
            pc.shaderDir = m_rt.shaderDir.empty() ? nullptr : m_rt.shaderDir.c_str();
            pc.settings = &ps;
            pc.sr = pc.fg = pc.multiplier = pc.vfgQuality = -1;
            const int r = g_prewarm2Fn(&pc, &ps, 0);
            Log(std::format("fast start: pushcore prewarm started (NGX core {}) -> {}", (ps.sr && ps.srMethod == PUSHCORE_SR_METHOD_RTX) || ps.nr ? "too" : "not needed", r));
        } else if (g_prewarmFn) { const int r = g_prewarmFn(0); Log(std::format("fast start: pushcore prewarm started -> {}", r)); }
    }
    std::atomic<bool> m_reloading = false, m_faulted = false, m_deviceLostSeen = false;
    std::string m_openError;
    bool OpenFinished(); // takes the opened instance from the job
    bool m_coreDisc = true, m_firstAfterFlush = false;
    std::atomic<uint32_t> m_mult = 4;
    int64_t m_openQpc = 0, m_activeQpc = 0, m_flushStartQpc = 0, m_lastSubmitQpc = 0;
    std::atomic<int64_t> m_lastCoreOutQpc = 0;   // the last pushcore frame copied for delivery (the no-output guard)
    int m_submitsSinceOut = 0; int64_t m_seenOutQpc = 0;
    int m_capKeepFor = 0; bool m_capKeepLogged = false;   // P461: the cap whose step kept the quality / VSR level (Auto loop)
    pm::DeliveryCap m_capState; int m_autoCap = 0; int64_t m_capWinQpc = 0; uint64_t m_capLate = 0, m_capGen = 0;   // the delivery check (Auto loop)
    REFERENCE_TIME m_lastSubmitPts = INT64_MIN;
    std::atomic<double> m_ptsStepMs = 0;
    double m_uploadMs = 0, m_submitMs = 0;
    uint64_t m_inFrames = 0, m_uploads = 0, m_skippedIngest = 0;
    uint32_t m_reloads = 0;
    // threads
    std::thread m_copier, m_deliverer, m_watcher;
    std::atomic<bool> m_quit = false, m_stopReq = false, m_flushing = false, m_eos = false, m_needPreroll = true, m_threadsRunning = false, m_inDeliver = false;
    std::atomic<bool> m_reloadWanted = false, m_discNext = true;
    std::atomic<uint32_t> m_flushGen = 0, m_copierAck = 0, m_reloadSeen = 0;
    std::atomic<uint64_t> m_delivered = 0;
    HANDLE m_hWake = nullptr, m_hLease = nullptr, m_hSubmit = nullptr, m_hTimer = nullptr, m_hWatchStop = nullptr;
    std::mutex m_readyLock;
    std::condition_variable m_readyCv;
    // P419 (log-only): the copier's breadcrumb (stage + qpc + frame pts) and the core lock's last blocking taker (source line,
    // thread, qpc), read by the deliverer ("copier stuck"), StopThreads and Pause. Stages: 1 loop top, 2 core lock wait (poll),
    // 3 SwapDrainOld + pushcore_poll, 12 frame: discard-check lock, 4 frame: GetFree, 5 frame: core lock wait, 6 frame: ctx4->Wait,
    // 7 frame: draw/dispatch, 8 frame: pushcore_presented, 9 frame: side data + PushReady, 10 1-s stats block, 11 idle wait, 14 reload.
    std::atomic<int> m_cpStage{ 0 }; std::atomic<int64_t> m_cpStageQpc{ 0 }, m_cpPts{ 0 }; bool m_cpStuckLogged = false;
    std::atomic<int> m_coSite{ 0 }; std::atomic<uint32_t> m_coTid{ 0 }; std::atomic<int64_t> m_coQpc{ 0 };
    void CpStage(int st) { m_cpStage.store(st, std::memory_order_relaxed); m_cpStageQpc.store(Qpc(), std::memory_order_relaxed); }
    void CoreOwn(int line) { m_coSite.store(line, std::memory_order_relaxed); m_coTid.store(GetCurrentThreadId(), std::memory_order_relaxed); m_coQpc.store(Qpc(), std::memory_order_relaxed); }
    std::string CopierWhere() {
        const int64_t sq = m_cpStageQpc.load(), oq = m_coQpc.load(), now = Qpc();
        return std::format("copier stage {} for {:.1f} ms (since qpc {:.3f}), frame pts {:.3f} ms; core lock last taken at line {} by thread {} {:.1f} ms ago",
            m_cpStage.load(), sq ? QpcMs(now - sq) : -1.0, QpcMs(sq), m_cpPts.load() / 1e4, m_coSite.load(), m_coTid.load(), oq ? QpcMs(now - oq) : -1.0);
    }
    // slow-step threshold (20 ms); TEST ONLY: PUSHMPC_TEST_STALL_LOG_MS lowers it (0 = every step logs)
    static double StallLogMs() { static const double t = [] { const char* e = std::getenv("PUSHMPC_TEST_STALL_LOG_MS"); return e && *e ? std::atof(e) : 20.0; }(); return t; }
    std::deque<ReadyItem> m_ready;
    std::wstring m_settingsSig;
    std::mutex m_sigLock;
    FILE* m_csv = nullptr;
    FILE* m_gpuCsv = nullptr;
    HRESULT m_lastDeliverHr = S_OK;
    int64_t m_resumedQpc = 0;
    std::atomic<bool> m_stepMode = false; // paused from playing: deliver real frames only (frame step)
    uint64_t m_stepSkips = 0;
    // delivery statistics and admission (deliverer thread)
    std::atomic<int64_t> m_qLateSum = 0, m_qN = 0;
    uint64_t m_delReal = 0, m_delGen = 0, m_delSrc = 0, m_dropGen = 0, m_dropReal = 0, m_lateDelivered = 0;
    uint64_t m_lateDeliveredRaw = 0;   // P370: generated frames late by the old stamp (after Deliver returns)
    // P836 (the status box's Detailed + stats): when each output frame's Deliver started (a ring the Auto loop reads), the
    // output queue's depth then, and the renderer's own drawn / dropped counters at its last IQualProp read (-1 = not read)
    static constexpr uint32_t kFtRing = 1024;
    std::array<std::atomic<int64_t>, kFtRing> m_ftQpc{};
    std::atomic<uint32_t> m_ftN = 0;
    std::atomic<int> m_osdQueue = -1;
    std::atomic<long long> m_rdrDrawn = -1, m_rdrDropped = -1;
    // P846: per file (bumped when the graph starts from Stopped): the Auto loop re-takes its baselines (the counters themselves are
    // never zeroed: the deliverer's IQualProp deltas and the Auto loop's late sums are unsigned differences of them)
    std::atomic<uint32_t> m_osdFileSerial = 0;
    uint32_t m_osdFileSeen = ~0u, m_osdFtBase = 0;              // Auto loop only
    double m_osdOpenMs = -1e18;                                  // P867: when this file's status box started (Basic shows Versions the first 5 s)
    uint64_t m_osdBaseLate = 0, m_osdBaseGen = 0, m_osdBaseReal = 0, m_osdBaseSkip = 0;
    pm::OsdRecent m_osdRecentGen, m_osdRecentReal, m_osdRecentLate;   // P869: + late (the headline's 10 s warning)
    uint64_t m_heldOnTime = 0;         // P370: of those, started on time and held <= 1.5 refreshes by the renderer (P368 rule)
    uint64_t m_admRawAtLast = 0, m_admHeldAtLast = 0;   // P370: both counts at the last admission window
    // P376: the held-on-time rule's safety net (delivery thread; m_heldNetOn mirrors it for the counting and the Auto thread)
    pm::HeldShareNet m_heldNet; std::atomic<bool> m_heldNetOn = false; int64_t m_heldNetQpc = 0; uint64_t m_heldNetRawAt = 0, m_heldNetHeldAt = 0;
    // P376 (P375 critic a): the old rule's counterfactual step-down (a shadow history fed with the old count) and Auto cap
    pm::AdmWin m_admHistOld[4] = {}; int m_admHistOldN = 0; uint64_t m_oldWouldStep = 0, m_oldWouldCap = 0, m_capLateOld = 0;
    pm::LogGate m_oldStepGate, m_oldCapGate;
    std::atomic<bool> m_qpPollReq = false;   // P370: read the renderer's IQualProp now (an arm / disarm, log-only)
    std::atomic<int> m_admGrace = 2;
    // P659: the ladder's published state is ONE word (pm::LadderWord: graph epoch, cap, level, half, rung 2). Writers: the
    // admission tick (LadderStore: compare-exchange against the word it read) and the copier's new graph (Rung2NewGraph: epoch + 1).
    // The read-only views below keep the old names for the readers (a write through them does not compile)
    std::atomic<uint64_t> m_ladWord = 0;
    uint64_t m_ladSeen = 0;   // the admission tick's view of m_ladWord (delivery thread only)
    struct LadView {
        const std::atomic<uint64_t>* w; int (*get)(uint64_t);
        int load() const { return get(w->load()); }
        operator int() const { return load(); }
    };
    LadView m_fgLevel{ &m_ladWord, [](uint64_t v) { return pm::LadderUnpack(v).pos.level; } };
    // P497 (the filter ladder, rung 2): level 0 on the VFG fast model (sent as level 3, rate held) and whether the core
    // reports it loaded (pm::Rung2Available; polled by AdmissionTick, read by the submit under m_coreLock)
    LadView m_rung2On{ &m_ladWord, [](uint64_t v) { return pm::LadderUnpack(v).pos.rung2On ? 1 : 0; } };
    std::atomic<bool> m_rung2Avail = false;
    // P659 (critic): readers that combine fields take them from ONE load of the word
    pm::LadderWord LadNow() const { return pm::LadderUnpack(m_ladWord.load()); }
    bool LadLiveOn() const { const pm::LadderWord w = LadNow(); return w.pos.rung2On || w.pos.level > 0 || w.pos.halfOn; }   // P648 LadderLiveRungOn
    int64_t m_lateLoadT0 = 0;    // P504 TEST ONLY: the first admission tick that saw a delivered generated frame
    int64_t m_rung2Change = 0;   // P497: the last ladder change into or out of rung 2 (delivery thread)
    int64_t m_rung2ReturnAt = 0; int m_rung2Retrips = 0;   // P508 flip damping: the last return from rung 2; re-trips since (delivery thread)
    // P498 (c): a new graph (swap retire, quick retire, handover, live multiplier, reload) starts on the normal model at full
    // groups like every other admission state; rung 2 availability is re-read from the new graph's next locked window
    // P659: one atomic step: epoch + 1, rung 2 / half / cap cleared, the level set (level < 0 keeps it: handover without a change)
    void Rung2NewGraph(const char* where, int level)
    {
        m_rung2Avail = false;
        m_ladderReset = true;   // P645: m_ladder at the next admission tick top (raised before the word, so the tick re-reads)
        m_capAtLastLiveApply = 0; m_halfEvenFor = 0; m_ladderCostNext = 0;   // P667: no carried cap and no evenness from the old graph; P676: no cost step either
        // P721: the new graph keeps the cost ask + pending unless a source change is pending (closes the one-tick gap where Auto read ask 0
        // between the landing swap's retire and the next admission tick's re-seed; the re-seed brought the same bits back)
        if (pm::LadderUnpack(pm::LadderWordNewGraph(m_ladWord, level, !m_ladCostClear.load())).pos.rung2On) Log(std::format("FG ladder: rung 2 -> normal model ({}: the new graph starts at full groups on the normal model) [P498]", where));
        m_ladLandQpc = Qpc();   // P749: the landing clock first, then the serial (the delivery side reads them the other way round)
        m_ladWakeSerial++;   // P745: Auto republishes the cost code within ~50 ms (not up to 1 s)
    }
    // P699 (orchestrator 12-06): the per-frame-cost step's live landing keeps the FG graph: the epoch only (no ladder reset, rung 2
    // availability, the half-dead flag, the carried cap and the half's evenness kept); Auto republishes its next cost code
    std::atomic<uint32_t> m_ladEpochOnlyTo = 0;
    void LadderEpochOnly()
    {
        m_ladderCostNext = 0;
        pm::LadderWordEpochOnly(m_ladWord, m_ladEpochOnlyTo);
        m_ladLandQpc = Qpc();   // P749: the landing clock first, then the serial
        m_ladWakeSerial++;   // P745: Auto republishes the cost code within ~50 ms (not up to 1 s)
    }
    std::atomic<uint32_t> m_ladWakeSerial = 0;   // P745: bumped at every ladder new graph / epoch-only landing; wakes Auto's tick (as m_rateSerial does)
    std::atomic<int64_t> m_ladLandQpc = 0;       // P749: the last landing's clock (stored before the serial bump)
    std::atomic<uint32_t> m_ladCostPubFor = 0;   // P749: the landing serial Auto read at the top of the tick that last published the cost code
    uint32_t m_ladHoldLogged = 0;                // P749: delivery thread: the landing serial the hold line was logged for (once per landing)
    // P640 (part 8b-1): the ladder state on the delivery thread; the cap and the half flag are published (in m_ladWord) for the Auto tick
    pm::LadderCtl m_ladder;
    std::atomic<bool> m_ladderReset = false;     // P645: Rung2NewGraph's request, consumed at the admission tick top
    // P663: the half-step's sources (pm::LadderHalfSrc). Auto publishes what only it knows (written every Auto tick after the
    // display and source are read); the delivery tick caches its last locked stats (its stats call runs only with the lock)
    std::atomic<bool> m_autoOwnsMult = false;    // Auto: s.smoother == pm::kAuto (a pinned multiplier never half-steps)
    std::atomic<int> m_halfEvenFor = 0;          // Auto: the applied multiplier whose half is even on the display, 0 = none
    // P676 (B1): Auto's next per-frame-cost cap code (pm::LadderUpCapNext: a cheaper plan at the running multiplier, method and
    // quality), 0 = none / pinned / not running FG. Written every Auto tick; the deliverer does not read it yet (B2: RungAvail.cost)
    std::atomic<int> m_ladderCostNext = 0;
    // P683 (B2b-1): the cost rung's memory beyond a new graph (delivery thread; re-seeds m_ladder after every reset); a source change
    // (CompleteConnect on the input pin) raises the clear, consumed at the next admission tick top
    pm::LadderCostMem m_ladCostMem;
    std::atomic<bool> m_ladCostClear = false;
    std::atomic<bool> m_ladMultHoldClear = false;   // P707: a new source clears Auto's multiplier hold at once (consumed by Auto)
    pm::LadderMultHold m_ladMultHold;               // P707: Auto thread only
    // P690 (B2b-2a): Auto's view under the ask (pm::LadderCostSeen, written by the Auto thread, read by the delivery tick) + the epoch Auto
    // last applied on (Auto thread only; -1 = none): no "same" on it (the in-place / live apply clears the settings flag before the epoch moves)
    std::atomic<uint64_t> m_ladCostSeen = 0;
    int64_t m_ladAppliedEpoch = -1;
    int m_ladAppliedAsk = 0;   // P694: the pending cost ask that apply was made under (0 = none; Auto thread, with m_ladAppliedEpoch)
    int m_ladAskActed = 0;   // P690: the cost ask Auto last took as an input (Auto thread; follows a lower ask down silently)
    int m_ladHeldAsk = 0;    // P795: the pending ask Auto last answered "same only after the holds" (Auto thread; the swap latch does not yield to it)
    void LadCostRemember() { m_ladCostMem = pm::LadderCostMemOf(m_ladder, m_ladCostMem, pm::LadderUnpack(m_ladSeen).epoch); }
    int m_halfLiveMax = 0; bool m_halfHandover = false; bool m_halfStatsOk = false; uint32_t m_halfStatsEpoch = 0;   // delivery thread: the last locked stats
    int m_ladHalfPub = 0; int m_ladHalfFor = 0;  // delivery thread: the last published half (prevHalf) and the applied multiplier it came from (P667)
    std::atomic<int> m_capAtLastLiveApply = 0;   // P667: the ladder cap the last live multiplier change carried (copier; Rung2NewGraph zeroes)
    int m_pendingLadCap = 0; uint32_t m_pendingLadEpoch = 0;   // P667 (m_autoLock, with m_pending): the ladder cap that apply carried + the word's epoch
    int m_pendingLadAsk = 0; bool m_pendingLadPend = false;   // P765 (m_autoLock, with m_pending): the word's cost ask + pending bit the plan was made under
    std::atomic<uint32_t> m_planDropSerial = 0;   // P765: bumped when the copier drops a plan at the swap start (Auto's next tick clears its apply state)
    LadView m_ladderCap{ &m_ladWord, [](uint64_t v) { return pm::LadderUnpack(v).cap; } };
    LadView m_ladderHalfOn{ &m_ladWord, [](uint64_t v) { return pm::LadderUnpack(v).pos.halfOn ? 1 : 0; } };
    // P667: the half is on: Auto merges the published cap (LadderCapReadOnce), TryApplyLive keeps the ladder for its own step
    // P681 (B2a): + Auto's per-frame-cost code, behind the one switch (off: cost 0 as before)
    // P733: swapOpen = the span LadderWindowPath sees (trOpen || swapOpen): no cost code while it is open
    pm::RungAvail LadderAvailRoundA(bool swapOpen) const { return pm::LadderAvailLive(m_ladder, m_rung2Avail.load(), m_ladHalfPub, m_ladHalfFor, int(m_mult.load()), pm::LadderCostDeliverCode(pm::kLadderCostLive, m_ladderCostNext.load(), swapOpen)); }
    // the one store (P498 d: the submit never sees level 0 with rung 2 off in between): rung 2 turning on is stored before the level
    // (level 1 -> rung 2), otherwise the level first (rung 2 -> level 1); then half/cap
    // P648 (the level owner): the tick writes only what it changed against its own view (m_ladder.pos, re-read from the atomics at
    // every tick top), each by compare-exchange; a lost exchange = the copier wrote a new graph in between: its values stay, nothing
    // is published, and the reset is raised again so the next tick top starts from the atomics and republishes zeros
    // P659 (review p653 findings 1-3): ONE compare-exchange of the whole word against m_ladSeen (read at the tick top): a new graph
    // in between (epoch bumped, even with the same values: no ABA) fails it, nothing is published, m_ladder keeps its old view and
    // the reset is raised again; the caller skips the step's bookkeeping and log on false
    bool LadderStore(const pm::LadderCtl& c)
    {
        if (pm::LadderCostFreshAsk(c, m_ladCostMem)) m_ladCostSeen = 0;   // P694: before the publish (Auto may answer the fresh ask at once); a failed store: Auto republishes
        if (!pm::LadderWordStore(m_ladWord, m_ladSeen, c.pos, c.cap, c.costAsk, c.costPending)) {   // P681: + the cost ask (m_ladder owns it)
            const uint64_t now = m_ladWord.load();   // P699: word first, then the marker; an epoch-only bump keeps the ctl (the next tick redoes the step)
            if (!pm::LadderEpochOnlyMove(m_ladSeen, now, m_ladEpochOnlyTo.load())) m_ladderReset = true;
            return false;
        }
        m_ladder = c; LadCostRemember();   // P683: the cost rung's memory follows every published step
        return true;
    }
    std::atomic<double> m_leadHz{ 0.0 };   // P71: exact refresh of the window's display (LeadUs); 0 = not read yet
    std::atomic<bool> m_admFlushed = false, m_admRateChanged = false;
    int64_t m_admQpc = 0, m_admLastUp = 0, m_admLastDown = 0, m_admHoldUntil = 0, m_admLastProbe = 0;
    int64_t m_costLowerAt = 0; int m_costLowerRetrips = 0;   // P756: the last cost-ask lowering and the re-asks soon after one (damps the next lowering)
    uint64_t m_admGenPresented = 0, m_admGenLate = 0, m_admGenDropped = 0;
    pm::AdmWin m_admHist[4] = {};
    int m_admHistN = 0, m_admGood = 0, m_admChanges = 0;
    // P324: admission windows in a row whose try-lock of m_coreLock failed; from kAdmBusyJudgeAfter on the window is
    // judged from the delivery counts with the last locked window's swap state (delivery thread only)
    static constexpr int kAdmBusyJudgeAfter = 3;
    int m_admBusyRun = 0;
    bool m_admLastSwapOpen = false, m_admLastOldAttached = false;
    // P343 (trace only): the cost figures of the last window that had the lock (the busy-lock fallback's trace names them)
    double m_admLastPredictedFull = -1, m_admLastBudget = -1; int64_t m_admLastLockedQpc = 0;
    // P351: when those cost figures were taken (a locked window whose stats call succeeded; their age limits the busy-lock
    // fallback's swap excuse, PushMpcAdmission.h BusyLockSwapExcuse) and the fallback's last logged path (-1 = none yet
    // in this busy run)
    int64_t m_admLastCostQpc = 0; int m_admBusyPathLogged = -1;
    int64_t m_admLastSwapQpc = 0;
    double m_admBackoffS = 1.0;
    // round 6: windows with a hold compose in them while the measured cost fits (PushMpcAdmission.h): their late generated
    // frames, counted apart (Auto's delivery check takes them out); the route's measured work in the last prediction
    pm::HoldExcuse m_holdExcuse;
    std::atomic<uint64_t> m_lateExcused = 0;
    uint32_t m_admExcuseLogs = 0;
    uint32_t m_admSwapLogs = 0, m_admSwapWins = 0;   // P278: the swap's excused windows (lines logged, windows), per swap
    uint64_t m_admSwapLate = 0;                      // P278: late generated frames excused in this swap
    // P282: the swap admission trace (trace only; behaviour keeps reading m_swap under m_coreLock): the swap's open state
    // and times mirrored in atomics, so a tick whose try-lock is busy is still traced; two shadow histories of the normal
    // rules without the swap excuse (PushMpcAdmission.h AdmShadow), seeded at the swap's first traced window
    std::atomic<bool> m_trSwapOpen = false;
    std::atomic<int64_t> m_trSwapQpc = 0, m_trHandoverQpc = 0, m_trEndQpc = 0;
    std::atomic<uint32_t> m_trSwapId = 0;
    std::atomic<bool> m_trQuick = false;   // P289: the traced span is a quick start's overlap (quick handover -> quick retire)
    uint32_t m_trSeenId = 0, m_trLines = 0;
    uint32_t m_admOverlapCapLoggedId = 0;   // P302: the overlap cap line, once per handover
    uint32_t m_admHoldCapLoggedId = 0;      // P729: the swap hold cap line, once per swap
    bool m_trRetired = false;
    pm::AdmShadow m_trBuilt, m_trDesigned;
    void SwapTraceEnd() { if (m_trSwapOpen.exchange(false)) { m_trEndQpc = Qpc(); MarkTeardown("the swap or quick start ended (retire or abandon)"); } }   // the swap ends (retire or abandon)
    // P455: the screen-confirmed step-down gate (PushMpcAdmission.h ScreenGate; delivery thread only, except the teardown stamp)
    pm::ScreenGate m_scrGate;
    // P460: the screen evidence for Auto's delivery check (pushed on the delivery thread; the atomics are what the Auto loop reads)
    pm::CapScreen m_capScr;
    std::atomic<uint64_t> m_capScrValidA = 0, m_capScrConfA = 0, m_capScrExpA = 0, m_capScrMissA = 0;
    uint64_t m_capScrValid0 = 0, m_capScrConf0 = 0, m_capScrExp0 = 0, m_capScrMiss0 = 0, m_capUnconfirmed = 0;   // Auto loop only
    pm::LogGate m_capUnconfGate;
    std::atomic<int64_t> m_lastTeardownQpc = 0;   // a retire, quick handover, idle / parked graph close: no step-down for kScrTeardownMs
    int m_admQpDrawn = -1, m_admQpDropped = -1;   // the renderer's counts at the last admission window (-1 = no baseline)
    int64_t m_admQpQpc = 0;                       // when they were read
    int m_admQpState = -1;                        // -1 = not tried yet, 0 = the renderer has no IQualProp (today's rule decides), 1 = available
    uint64_t m_scrSuspicionsHeld = 0, m_scrCatastrophic = 0;
    pm::ScrCounters m_scrCnt;                     // P456: the renderer's counts per window, stuck / reset detection, the stream's fallback
    uint64_t m_admDelAtLast = 0;                  // P456: m_delivered at the last window (did this filter deliver frames?)
    int m_scrLastLevel = -1; uint32_t m_scrLastMult = 0;   // P456: level / multiplier at the last window (a change inside the window = straddle)
    FILE* m_admCsv = nullptr; int64_t m_admCsvFlushQpc = 0;   // P455: one line per admission window (filter-adm-<pid>.csv)
    void MarkTeardown(const char* what)
    {
        m_lastTeardownQpc = Qpc();
        Log(std::format("FG admission: teardown event: {} (no screen-confirmed step-down for {:.1f} s) [P455]", what, pm::kScrTeardownMs / 1000.0));
    }
    // P455 decision (4): the cost rung (a cheaper per-frame cost before an FG step-down: SR / VFG quality, route off) plugs in
    // here; the live hooks do not exist yet (P456/P457), so nothing is relieved and the FG step-down follows
    bool CostRungDown() { return false; }
    // P282 (A5): MPC-VR Deliver calls over 8 ms (rate cap: 20 per swap span, 1 per second outside it)
    uint32_t m_dlvSlowSpanLines = 0, m_dlvSlowSpanId = 0;
    int64_t m_dlvSlowLastQpc = 0;
    double m_admRouteMs = 0;
    // round 6: the stream's end came from upstream (EndOfStream until the next start / flush): the end drain is not steady delivery
    std::atomic<bool> m_eosSeen = false;
    std::deque<float> m_recentSr, m_recentFg;
    double m_srMedian = 0, m_fgMedian = 0;
    std::atomic<int> m_reopens = 0;
    bool m_warnedSdrIntoY410 = false, m_passMtPending = false;
    pm::pass::Conv m_passConv = pm::pass::Conv::None;   // pass-through converted on the CPU (YUY2 / RGB32), else the decoder's type
    UINT PassStride(UINT widthPixels) const { return widthPixels * UINT(m_passConv != pm::pass::Conv::None ? pm::pass::BytesPerPixel(m_passConv) : m_inP010 ? 2 : 1); }
    int64_t m_csvFlushQpc = 0;
    // Auto
    std::mutex m_autoLock;               // the members below
    pm::Choice m_choice; bool m_haveChoice = false;
    PushCoreSettings m_applied = {}, m_pending = {};
    pm::Settings m_appliedSettings; pm::Display m_display, m_appliedDisplay; double m_appliedFps = 0;
    pm::Costs m_costs; bool m_learnedLoaded = false;
    uint32_t m_learnSession = 0;                         // this filter's session number (PushMpcLearned.h), 0 = not started
    std::map<std::wstring, double> m_sessionLearned;     // what this session measured (m_autoLock): into the histories at SaveLearned
    bool m_baseLearnedHere = false;                      // base4k measured in this session with the sign hold off (pm::LearnRest's base; m_autoLock)
    struct TimedSample { PushCoreGpuTiming t; int fgLevel; int64_t qpc; };
    std::deque<TimedSample> m_autoTimings;
    uint32_t m_graphGen = 0; int64_t m_graphQpc = 0;
    std::atomic<bool> m_settingsPending = false;
    std::atomic<double> m_debandMsNow = -1.0;   // pushcore's measured deband pass (median), < 0 = off / not measured
    std::atomic<double> m_animeSrMsNow = -1.0;  // the anime upscaler's last frame (PushCoreStats.animeSrMs), < 0 = not running
    std::atomic<int> m_animeSrModelNow = -1;
    uint32_t m_settingsSeen = 0;
    std::thread m_autoThread; HANDLE m_hAutoStop = nullptr;
    int64_t m_lastCostChangeQpc = 0, m_lastUpgradeQpc = 0;
    std::map<std::wstring, int64_t> m_failedUpgrades; // graph key -> when an upgrade to it failed (admission stepped down)
    std::wstring m_lastUpgradeKey;
    double m_bitrate = -1; DWORD m_fourcc = 0; std::wstring m_bitrateHow; bool m_bitrateProbed = false;
    std::wstring m_gpuName;
    double m_gpuMsNow = -1;
    pm::Gpu m_gpu; bool m_gpuKnown = false; uint64_t m_gpuLuid = 0;   // pushcore_capabilities (m_gpu under m_autoLock)
    // PushMPC's SDR to HDR curve (set by SetItm; the output thread reads it for cbuffer S)
    struct Itm {
        bool on = false; float gamma = 2.2f, pw = 203.0f, kUser = 0.0f, t = 0.30f, p = 2.2f, mix = 0.15f;
        float peak = 1000.0f, fullFrame = 0.0f, target = 0.0f; bool reported = false; pm::HdrBoost boost = pm::HdrBoost::Off;
        bool limit = true;   // the bright-scene limiter
        bool rtx = false;    // the limiter on RTX Video HDR's output (on = false then; kUser = 1: g up to 1)
        bool operator==(const Itm&) const = default;
    };
    Itm m_itm; std::mutex m_itmLock; SideData m_itmSide;   // m_itmSide: the HDR10 static metadata of the curve's output
    std::atomic<bool> m_itmOn = false;
    std::atomic<bool> m_rtxLim = false;     // the limiter on RTX Video HDR's output
    std::atomic<bool> m_hlgOut = false;     // HLG source in an HDR10 output: explicit 1000 cd/m2 metadata
    std::atomic<bool> m_sceneCll = false;   // HDR source, SDR display: per-sample MaxCLL from HDR10+ / Dolby Vision L1
    // Scene-adaptive tone mapping on an SDR display: MPC-VR's Metadata mode follows each sample's MaxCLL, so it is set from
    // the scene peak (HDR10+ window 0 maxscl x 10000, or Dolby Vision L1 max_pq), clamped to the static MaxCLL / mastering
    // peak and to at least 100 cd/m2. Nothing changes on an HDR display (passthrough).
    static void SceneMaxCll(SideData& sd, double sceneNits = 0.0)
    {
        if (sceneNits <= 0.0) {
            if (auto p = sd.m.find(IID_MediaSideDataHDR10Plus); p != sd.m.end() && p->second.size() == sizeof(MediaSideDataHDR10Plus)) {
                const auto& h = *reinterpret_cast<const MediaSideDataHDR10Plus*>(p->second.data());
                if (h.num_windows >= 1) sceneNits = 10000.0 * std::max({ h.windows[0].maxscl[0], h.windows[0].maxscl[1], h.windows[0].maxscl[2] });
            } else if (auto d = sd.m.find(IID_MediaSideDataDOVIMetadataV2); d != sd.m.end() && d->second.size() == sizeof(MediaSideDataDOVIMetadata)) {
                const auto& m = *reinterpret_cast<const MediaSideDataDOVIMetadata*>(d->second.data());
                for (int i = 0; i < LAV_DOVI_MAX_EXTENSIONS; ++i) if (m.Extensions[i].level == 1) { sceneNits = PqToNits(m.Extensions[i].Level1.max_pq / 4095.0); break; }
            }
        }
        if (sceneNits <= 0.0) return;
        double cap = 0.0; unsigned fall = 0;
        if (auto c = sd.m.find(IID_MediaSideDataHDRContentLightLevel); c != sd.m.end() && c->second.size() == sizeof(MediaSideDataHDRContentLightLevel)) {
            cap = reinterpret_cast<const MediaSideDataHDRContentLightLevel*>(c->second.data())->MaxCLL; fall = reinterpret_cast<const MediaSideDataHDRContentLightLevel*>(c->second.data())->MaxFALL;
        }
        if (cap <= 0.0) if (auto h = sd.m.find(IID_MediaSideDataHDR); h != sd.m.end() && h->second.size() == sizeof(MediaSideDataHDR)) cap = reinterpret_cast<const MediaSideDataHDR*>(h->second.data())->max_display_mastering_luminance;
        const double v = std::max(100.0, cap > 0.0 ? std::min(sceneNits, cap) : sceneNits);
        MediaSideDataHDRContentLightLevel l = { unsigned(std::lround(v)), fall };
        sd.m[IID_MediaSideDataHDRContentLightLevel] = std::vector<BYTE>((const BYTE*)&l, (const BYTE*)&l + sizeof(l));
    }
    std::atomic<float> m_itmK = -1.0f;      // the limiter's k (< 0: none yet, the user's k)
    // the Auto limiter (output thread): statistics of each real frame on the GPU, read back a few frames later
    struct ItmLimiter {
        ComPtr<ID3D11Buffer> acc, staging[4]; ComPtr<ID3D11UnorderedAccessView> uav; ComPtr<ID3D11ComputeShader> cs;
        LONGLONG qpc[4] = {}; uint64_t written = 0, read = 0; float lastMean = -1.0f; uint64_t cuts = 0; LONGLONG lastQpc = 0; bool failed = false;
    } m_lim;
    // GPU time of the output conversion (D3D11 timestamps): the HDR10 one (the SDR to HDR curve is fused into it) and, since
    // the cost study, the SDR draw into the renderer's sample too (sdr: what the last timed frames were; its own log wording)
    struct ConvTimer { ComPtr<ID3D11Query> disjoint[4], t0[4], t1[4]; uint64_t issued = 0, done = 0; bool open = false; std::vector<float> ms; LONGLONG lastLog = 0; bool sdr = false; } m_conv;
    std::atomic<double> m_convMs = -1.0;
    void ItmLimit(ID3D11ShaderResourceView* srv, CD3D11Sample* s, bool real, bool hdrIn);
    void ConvBegin(); void ConvEnd();
    uint32_t m_fgRun = PUSHCORE_FG_NONE, m_srRun = 0; bool m_cutGuardRun = false; std::wstring m_fgRunNote;   // what pushcore runs
    uint32_t m_subtitleState = 0, m_subtitlePixels = 0;   // PushFPS Subtitle Hold as pushcore reports it (PushCoreStats)
    uint32_t m_hudState = 0, m_hudPixels = 0;             // Live HUD Lock ("Steady logos") as pushcore reports it (PushCoreStats)
    // Animation Auto from the picture only: ContentDetect's class (fed on the streaming thread from every input sample)
    // and pushcore's held-frame share (the latest, not sticky). The show key only addresses the user's own choice.
    std::atomic<double> m_heldShare = -1.0;
    // round 10: the armed route's measured work as Decide counts it (Auto thread -> SourceInfo; m_routeLock: SourceInfo runs
    // under m_autoLock too); m_routeSeen = what of it the choice Auto last settled on counted (Auto thread only; round 12:
    // its generation too, so a term that grew after it was counted is decided again)
    pm::RouteWatch m_route;
    pm::RouteSeen m_routeSeen;
    pm::RouteDwell m_routeDwell;                  // P583: the route's arm / disarm counts after pm::kRouteDwellMs in that state (Auto thread)
    bool m_routeDwellLogged = false;              // P583: the dwell wait was logged for this state (Auto thread)
    std::wstring m_lateralLoggedKey;              // P583: the lateral trade kept last logged (Auto thread)
    std::mutex m_routeLock;
    pushmpc::content::ContentDetector m_content;     // streaming thread only
    pushmpc::content::InterlaceMeter m_comb;         // streaming thread only (combing + 2:3 cadence)
#if PM_HAVE_LAV
    ComPtr<ILAVVideoSettings> m_lav;                 // the decoder told to deinterlace (LavDeinterlace); restored at disconnect
    struct { LAVDeintMode mode; LAVSWDeintModes sw; LAVDeintOutput swOut; LAVHWDeintModes hwMode; LAVDeintOutput hwOut; } m_lavWas{};
#endif
    std::atomic<int> m_contentClass = 0;
    std::atomic<bool> m_contentDisc = false;
    std::atomic<float> m_contentConf = 0.f;
    std::atomic<bool> m_contentCg = false;   // drawn and rendered 3D CG (DrawnPolicy kPolicyDrawnCg)
    bool m_contentStill = false, m_contentStillLogged = false; uint32_t m_contentStillFrom = 0;   // ContentLoop only: a still stretch is running (log)
    double m_contentStillT = 0, m_contentStillLogT = -1e18;   // ContentLoop only: when the running still stretch began; when one was last logged
    std::mutex m_settleMx; pm::ContentSettleGate m_settle;   // P264: how settled the class is (content thread pushes, Auto thread evaluates)
    uint64_t m_settleLogged[2] = { 0, 0 };        // the class change (gate stamp) last logged as withheld / passed (Auto thread)
    int m_planContent = 0;                        // the class key (class * 2 + CG) the running plan was decided with (Auto thread, m_autoLock)
    bool m_holdsDeferredLogged = false;           // the hold change kept for the next rebuild was logged (Auto thread)
    int m_contentLogged = -1;
    double m_contentLoggedT = 0;                  // stream time of the last logged class change (content thread)
    bool m_cgFollowLogged = true;                 // the 3D-rendered reading ~8 s into this class stretch was logged (content thread)
    // The artifact meter (artifact_meter.h), shadow mode (audit B12): the four bitrate-keyed Auto rules (Clean up, HDR
    // boost, the VSR style, deband) still decide from bppEq; the meter's per-shot scores are only logged beside what the
    // bitrate rule says, for calibration. Sampled lines a few times a second on the streaming thread (only while one of
    // those settings is on Auto: m_artInPlay, set by the Auto tick), measured on the content worker.
    std::atomic<bool> m_artInPlay = false;
    // W3c-2: Neural Rendering Auto's cut hold (pm::NrCutHold, run in the Auto tick): the meter's cut-closed shots (content
    // worker), the hold's state for SourceInfo (the page's Decide), a new file's reset (streaming thread -> the Auto tick)
    std::atomic<uint64_t> m_nrMeterCuts = 0;
    std::atomic<int> m_nrCut = 0;
    std::atomic<bool> m_nrNewFile = false;
    std::atomic<double> m_bppNow = -1.0;          // bppEq as SourceInfo saw it last (the log line's "bpp rule says")
    double m_artNext = -1; uint32_t m_artSeq = 0;  // streaming thread
    pushmpc::artifacts::ArtifactMeter m_art;       // content worker only
    double m_artLogT = -1e18; int m_artSkipped = 0;
    void LogArtifacts(const pushmpc::artifacts::Shot& shot);
    void MeasureContent(IMediaSample* pIn, REFERENCE_TIME pts, bool disc);
    // ContentDetect runs on its own thread (~8 ms a 1080p frame, up to ~27 ms when a window is evaluated, measured): the
    // streaming thread only makes the cell grid and hands it over (a full queue drops frames: a discontinuity there)
    struct ContentJob { pushmpc::content::Cells cells; double t = 0; bool disc = false; pushmpc::artifacts::Tiles tiles; };
    std::mutex m_cdMx; std::condition_variable m_cdCv; std::deque<ContentJob> m_cdQueue; std::thread m_cdThread; bool m_cdStop = false;
    void ContentLoop();
    void StopContent() { { std::lock_guard<std::mutex> lk(m_cdMx); m_cdStop = true; } m_cdCv.notify_all(); if (m_cdThread.joinable()) m_cdThread.join(); m_cdStop = false; m_cdQueue.clear(); }
#if defined(PUSHMPC_CONTENT_MODEL) && PUSHMPC_CONTENT_MODEL
    std::unique_ptr<pushmpc::content::ContentModel> m_contentModel;   // created at the first sample, gone with the filter
    double m_contentModelNext = -1;
#endif
    bool m_showLooked = false;
    std::wstring m_showKey;                     // round 5: this file's show (PushMpcShows.h), empty = none
    std::atomic<int> m_showChoice = -1;
    bool m_heldLogged = false;
};

// ------------------------------------------------------------------------------------------------ device
HRESULT CPushMpcFilter::CreateDevice(UINT preferredIndex)
{
    ComPtr<IDXGIFactory1> f;
    HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&f));
    if (FAILED(hr)) return hr;
    ComPtr<IDXGIAdapter1> pick, a;
    DXGI_ADAPTER_DESC1 d = {};
    // MPC-VR's adapter (the one it presents on), any vendor; else the first hardware adapter
    auto hardware = [](const DXGI_ADAPTER_DESC1& x) { return !(x.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && x.VendorId != 0x1414; };
    if (SUCCEEDED(f->EnumAdapters1(preferredIndex, &a)) && SUCCEEDED(a->GetDesc1(&d)) && hardware(d)) pick = a;
    for (UINT i = 0; !pick && SUCCEEDED(f->EnumAdapters1(i, &a)); i++) {
        if (SUCCEEDED(a->GetDesc1(&d)) && hardware(d)) pick = a;
    }
    if (!pick) { Log("no hardware adapter"); return E_FAIL; }
    pick->GetDesc1(&d);
    m_gpuName = d.Description;
    EnsureGpu((uint64_t(uint32_t(d.AdapterLuid.HighPart)) << 32) | d.AdapterLuid.LowPart);
    const D3D_FEATURE_LEVEL fl[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    const int64_t qDev = Qpc();
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
    if (auto spec = std::move(m_spec)) {
        // fast start: the device made at the input connection, when it is on the adapter MPC-VR presents on
        std::unique_lock<std::mutex> lk(spec->lock);
        spec->cv.wait_for(lk, std::chrono::milliseconds(500), [&] { return spec->done; });
        if (spec->done && spec->dev && spec->luid.LowPart == d.AdapterLuid.LowPart && spec->luid.HighPart == d.AdapterLuid.HighPart) {
            dev = spec->dev; ctx = spec->ctx;
            Log(std::format("fast start: the D3D11 device made at the input connection is used ({:.0f} ms there)", spec->ms));
        }
    }
    hr = dev ? S_OK : D3D11CreateDevice(pick.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        fl, 2, D3D11_SDK_VERSION, &dev, nullptr, &ctx);
    if (FAILED(hr)) { Log(std::format("D3D11CreateDevice failed 0x{:08X}", uint32_t(hr))); return hr; }
    const int64_t qShaders = Qpc();
    ComPtr<ID3D10Multithread> mt;
    ctx.As(&mt);
    if (mt) mt->SetMultithreadProtected(TRUE);
    m_device = dev; m_ctx = ctx;
    ctx.As(&m_ctx4);
    ComPtr<ID3DBlob> vs, p1, p2, p3, p4;
    if (FAILED(Compile("VS", "vs_5_0", vs)) || FAILED(Compile("PS_RGB", "ps_5_0", p1)) || FAILED(Compile("PS_YUV", "ps_5_0", p2))
        || FAILED(Compile("CS_RGB2Y410", "cs_5_0", p3)) || FAILED(Compile("CS_P0102Y410", "cs_5_0", p4))) return E_FAIL;
    dev->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &m_vs);
    dev->CreatePixelShader(p1->GetBufferPointer(), p1->GetBufferSize(), nullptr, &m_psRgb);
    dev->CreatePixelShader(p2->GetBufferPointer(), p2->GetBufferSize(), nullptr, &m_psYuv);
    dev->CreateComputeShader(p3->GetBufferPointer(), p3->GetBufferSize(), nullptr, &m_csRgb2Y410);
    dev->CreateComputeShader(p4->GetBufferPointer(), p4->GetBufferSize(), nullptr, &m_csP0102Y410);
    {
        ComPtr<ID3DBlob> r1, r2;
        if (FAILED(Compile("CS_RGB2Y416", "cs_5_0", r1)) || FAILED(Compile("CS_P0102Y416", "cs_5_0", r2))) return E_FAIL;
        dev->CreateComputeShader(r1->GetBufferPointer(), r1->GetBufferSize(), nullptr, &m_csRgb2Y416);
        dev->CreateComputeShader(r2->GetBufferPointer(), r2->GetBufferSize(), nullptr, &m_csP0102Y416);
        UINT y416 = 0;
        dev->CheckFormatSupport(DXGI_FORMAT_Y416, &y416);
        m_y416Uav = (y416 & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW) != 0;
        Log(std::format("Y416 support 0x{:08X} (typed UAV {})", y416, m_y416Uav ? "yes" : "no"));
    }
    D3D11_BUFFER_DESC cbd = {};
    cbd.ByteWidth = 16; cbd.Usage = D3D11_USAGE_DEFAULT; cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    dev->CreateBuffer(&cbd, nullptr, &m_cbSize);
    {
        // P010 HDR output shaders: compiled here too, so a failure shows at device creation, not on first use
        ComPtr<ID3DBlob> q1, q2, q3, q4;
        if (FAILED(Compile("CS_RGB2P010_Y", "cs_5_0", q1)) || FAILED(Compile("CS_RGB2P010_UV", "cs_5_0", q2))
            || FAILED(Compile("CS_P0102P010_Y", "cs_5_0", q3)) || FAILED(Compile("CS_P0102P010_UV", "cs_5_0", q4))) return E_FAIL;
        dev->CreateComputeShader(q1->GetBufferPointer(), q1->GetBufferSize(), nullptr, &m_csRgb2P010Y);
        dev->CreateComputeShader(q2->GetBufferPointer(), q2->GetBufferSize(), nullptr, &m_csRgb2P010UV);
        dev->CreateComputeShader(q3->GetBufferPointer(), q3->GetBufferSize(), nullptr, &m_csP0102P010Y);
        dev->CreateComputeShader(q4->GetBufferPointer(), q4->GetBufferSize(), nullptr, &m_csP0102P010UV);
        D3D11_BUFFER_DESC sbd = cbd; sbd.ByteWidth = 80;
        dev->CreateBuffer(&sbd, nullptr, &m_cbSrc);
        D3D11_BUFFER_DESC dbd = cbd; dbd.ByteWidth = 112; // 7 float4: the Dolby Vision profile 5 block
        dev->CreateBuffer(&dbd, nullptr, &m_cbDv);
        D3D11_BUFFER_DESC obd = cbd; obd.ByteWidth = UINT(sizeof(OsdCb));
        dev->CreateBuffer(&obd, nullptr, &m_cbOsd);
        BuildOsdAtlas(dev.Get());
        {   // P902: t3 (graph A columns), the same layout osd_picture binds: R32G32B32A32_FLOAT buffer SRV, 3 float4 per column
            D3D11_BUFFER_DESC gd{}; gd.ByteWidth = UINT(kOsdGraphGpuT3Max * sizeof(OsdGraphGpuCol)); gd.Usage = D3D11_USAGE_DEFAULT; gd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SHADER_RESOURCE_VIEW_DESC sv{}; sv.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; sv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
            sv.Buffer.FirstElement = 0; sv.Buffer.NumElements = UINT(kOsdGraphGpuT3Max * (sizeof(OsdGraphGpuCol) / 16));   // G5: two stacked graphs
            if (FAILED(dev->CreateBuffer(&gd, nullptr, &m_osdGraphBuf)) || FAILED(dev->CreateShaderResourceView(m_osdGraphBuf.Get(), &sv, &m_osdGraphSrv))) {
                m_osdGraphBuf.Reset(); m_osdGraphSrv.Reset(); Log("OSD: the graph column buffer could not be made: no graph in the status box");
            }
        }
        D3D11_BUFFER_DESC xbd = cbd; xbd.ByteWidth = 178 * 16;
        dev->CreateBuffer(&xbd, nullptr, &m_cbDvx);
    }
    D3D11_SAMPLER_DESC sd = {};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    dev->CreateSamplerState(&sd, &m_sampler);
    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth = 48; bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    dev->CreateBuffer(&bd, nullptr, &m_cb);
    UINT y410 = 0;
    dev->CheckFormatSupport(DXGI_FORMAT_Y410, &y410);
    Log(std::format("device setup timing: D3D11CreateDevice {:.0f} ms, shaders and the rest {:.0f} ms", QpcMs(qShaders - qDev), QpcMs(Qpc() - qShaders)));
    LUID l = d.AdapterLuid;
    Log(std::format("own D3D11 device on {} (vendor {:04X}, LUID {:08X}:{:08X}), MPC-VR preferred adapter index {}; Y410 support 0x{:08X} (render target {})",
        Narrow(d.Description), d.VendorId, uint32_t(l.HighPart), l.LowPart, preferredIndex, y410, (y410 & D3D11_FORMAT_SUPPORT_RENDER_TARGET) ? "yes" : "no"));
    return S_OK;
}
HRESULT CPushMpcFilter::EnsureUpload()
{
    if (m_upload) return S_OK;
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = m_inW; td.Height = m_inH; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = m_inP010 ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
    td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DYNAMIC; td.BindFlags = D3D11_BIND_SHADER_RESOURCE; td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    HRESULT hr = m_device->CreateTexture2D(&td, nullptr, &m_upload);
    if (FAILED(hr)) { Log(std::format("upload texture failed 0x{:08X}", uint32_t(hr))); return hr; }
    D3D11_SHADER_RESOURCE_VIEW_DESC sv = {};
    sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; sv.Texture2D.MipLevels = 1;
    sv.Format = m_inP010 ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM;
    m_device->CreateShaderResourceView(m_upload.Get(), &sv, &m_uploadY);
    sv.Format = m_inP010 ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM;
    m_device->CreateShaderResourceView(m_upload.Get(), &sv, &m_uploadUV);
    return S_OK;
}
HRESULT CPushMpcFilter::Upload(IMediaSample* pIn)
{
    if (!m_device || FAILED(EnsureUpload())) return E_FAIL;
    BYTE* src = nullptr;
    if (FAILED(pIn->GetPointer(&src)) || !src) return E_FAIL;
    const LONG len = pIn->GetActualDataLength();
    const UINT rowBytes = m_inW * (m_inP010 ? 2 : 1);
    if (len < LONG(m_inStride * m_inH * 3 / 2)) { Log(std::format("short input sample {} bytes", len)); return E_FAIL; }
    const int64_t q0 = Qpc();
    D3D11_MAPPED_SUBRESOURCE m = {};
    HRESULT hr = m_ctx->Map(m_upload.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m);
    if (FAILED(hr)) return hr;
    BYTE* dst = (BYTE*)m.pData;
    for (UINT y = 0; y < m_inH; y++) memcpy(dst + size_t(y) * m.RowPitch, src + size_t(y) * m_inStride, rowBytes);
    BYTE* dstUV = dst + size_t(m.RowPitch) * m_inH;
    const BYTE* srcUV = src + size_t(m_inStride) * m_inH;
    for (UINT y = 0; y < m_inH / 2; y++) memcpy(dstUV + size_t(y) * m.RowPitch, srcUV + size_t(y) * m_inStride, rowBytes);
    m_ctx->Unmap(m_upload.Get(), 0);
    m_uploadMs += QpcMs(Qpc() - q0);
    m_uploads++;
    return S_OK;
}
// A free output sample with its texture in format f. streaming: called on the streaming thread (Receive).
CD3D11Sample* CPushMpcFilter::GetFree(const OutFmt& f, bool streaming)
{
    auto* pin = Out();
    if (!pin->ours) return nullptr;
    for (;;) {
        if (m_flushing || m_quit || m_stopReq) return nullptr;
        IMediaSample* s = nullptr;
        HRESULT hr = pin->ours->GetBuffer(&s, nullptr, nullptr, AM_GBF_NOWAIT);
        if (SUCCEEDED(hr) && s) {
            auto* d = static_cast<CD3D11Sample*>(s);
            if (FAILED(CD3D11Allocator::EnsureTexture(m_device.Get(), d, f))) { d->Release(); return nullptr; }
            return d;
        }
        if (hr == VFW_E_NOT_COMMITTED) return nullptr;
        WaitForSingleObject(m_hWake, 1);
        (void)streaming;
    }
}
// records a full-target draw on a deferred context and executes it with the immediate context's state restored, so
// MPC-VR's pipeline state on the shared immediate context is untouched
void CPushMpcFilter::Draw(ID3D11DeviceContext* def, CD3D11Sample* s, ID3D11PixelShader* ps, ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b)
{
    D3D11_VIEWPORT vp = { 0, 0, float(s->fmt.w), float(s->fmt.h), 0, 1 };
    ID3D11RenderTargetView* rtv = s->rtv.Get();
    def->OMSetRenderTargets(1, &rtv, nullptr);
    def->RSSetViewports(1, &vp);
    def->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    def->IASetInputLayout(nullptr);
    def->VSSetShader(m_vs.Get(), nullptr, 0);
    def->PSSetShader(ps, nullptr, 0);
    ID3D11ShaderResourceView* srv[2] = { a, b };
    def->PSSetShaderResources(0, b ? 2 : 1, srv);
    ID3D11SamplerState* smp = m_sampler.Get();
    def->PSSetSamplers(0, 1, &smp);
    FillOsd(def, s->fmt.w, s->fmt.h, ps == m_psRgb.Get(), ps == m_psRgb.Get());   // P902: graph A only on the SDR draw (PS_RGB)
    ID3D11Buffer* cb[6] = { m_cb.Get(), nullptr, nullptr, m_cbDv.Get(), m_cbDvx.Get(), m_cbOsd.Get() };
    def->PSSetConstantBuffers(0, 6, cb);
    { ID3D11ShaderResourceView* o[2] = { m_osdSrv.Get(), m_osdGraphSrv.Get() }; def->PSSetShaderResources(2, 2, o); }   // t2 atlas, t3 graph
    def->OMSetBlendState(nullptr, nullptr, 0xffffffff);
    def->RSSetState(nullptr);
    def->Draw(3, 0);
    ComPtr<ID3D11CommandList> cl;
    def->FinishCommandList(FALSE, &cl);
    m_ctx->ExecuteCommandList(cl.Get(), TRUE);
}
// constants of the HDR10 compute shaders (cbuffer C: output size; cbuffer S: source size, code scale, SDR flags)
void CPushMpcFilter::SetComputeConstants(ID3D11DeviceContext* def, CD3D11Sample* s, bool sdrIn, bool srcSdr, bool graph)
{
    const UINT size[4] = { s->fmt.w, s->fmt.h, 0, 0 };
    def->UpdateSubresource(m_cbSize.Get(), 0, nullptr, size, 0, 0);
    Itm itm; { std::lock_guard<std::mutex> lk(m_itmLock); itm = m_itm; }
    const float k = m_itmK.load() >= 0.0f ? std::min(m_itmK.load(), itm.kUser) : itm.kUser;
    struct { UINT w, h; float codeScale, sdrIn, srcSdr, dvP5, dvNorm, itmOn; float itm0[4], itm1[4], itm2[4]; } src = { m_inW, m_inH, m_inP010 ? 65535.0f / 64.0f : 255.0f * 4.0f,
        sdrIn ? 1.0f : 0.0f, srcSdr ? 1.0f : 0.0f, (m_dvP5 && m_dvCur.active && !sdrIn) ? 1.0f : 0.0f, m_inP010 ? (65535.0f / 64.0f) / 1023.0f : 1.0f,
        itm.on && !m_cfg.itmBypass ? 1.0f : 0.0f, { itm.gamma, itm.pw, k, itm.t }, { itm.p, itm.mix, 1.0f, 0.0f },
        { itm.rtx && !m_cfg.itmBypass ? 1.0f : 0.0f, std::clamp(k, 0.0f, 1.0f), itm.pw, 0.0f } };
    def->UpdateSubresource(m_cbSrc.Get(), 0, nullptr, &src, 0, 0);
    FillOsd(def, s->fmt.w, s->fmt.h, sdrIn || !srcSdr, graph && (sdrIn || !srcSdr));   // P905: graph A on the compute (PQ) paths too
    ID3D11Buffer* cb[6] = { m_cb.Get(), m_cbSize.Get(), m_cbSrc.Get(), m_cbDv.Get(), m_cbDvx.Get(), m_cbOsd.Get() };
    def->CSSetConstantBuffers(0, 6, cb);
    { ID3D11ShaderResourceView* o[2] = { m_osdSrv.Get(), m_osdGraphSrv.Get() }; def->CSSetShaderResources(2, 2, o); }   // t2 atlas, t3 graph
    ID3D11SamplerState* smp = m_sampler.Get();
    def->CSSetSamplers(0, 1, &smp);
}
// the same for the compute shaders that write Y410 through its UAV
void CPushMpcFilter::Dispatch(ID3D11DeviceContext* def, CD3D11Sample* s, ID3D11ComputeShader* cs, ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b, bool sdrIn, bool srcSdr)
{
    SetComputeConstants(def, s, sdrIn, srcSdr);
    def->CSSetShader(cs, nullptr, 0);
    ID3D11ShaderResourceView* srv[2] = { a, b };
    def->CSSetShaderResources(0, b ? 2 : 1, srv);
    ID3D11UnorderedAccessView* uav = s->uav.Get();
    def->CSSetUnorderedAccessViews(s->fmt.fmt == Fmt::Y416 ? 3 : 0, 1, &uav, nullptr); // u3: Y416 (R16G16B16A16), u0: Y410 (R32_UINT)
    def->Dispatch((s->fmt.w + 7) / 8, (s->fmt.h + 7) / 8, 1);
    ComPtr<ID3D11CommandList> cl;
    def->FinishCommandList(FALSE, &cl);
    m_ctx->ExecuteCommandList(cl.Get(), TRUE);
}
HRESULT CPushMpcFilter::EnsureScratch(P010Scratch& s, UINT w, UINT h)
{
    if (s.tex && s.w == w && s.h == h) return S_OK;
    s = {};
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_P010;
    td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
    HRESULT hr = m_device->CreateTexture2D(&td, nullptr, &s.tex);
    ComPtr<ID3D11Device3> d3;
    if (SUCCEEDED(hr)) hr = m_device.As(&d3);
    for (int plane = 0; SUCCEEDED(hr) && plane < 2; plane++) {
        D3D11_UNORDERED_ACCESS_VIEW_DESC1 ud = {};
        ud.Format = plane == 0 ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R16G16_UNORM;
        ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
        ud.Texture2D.MipSlice = 0; ud.Texture2D.PlaneSlice = UINT(plane);
        ComPtr<ID3D11UnorderedAccessView1> v;
        hr = d3->CreateUnorderedAccessView1(s.tex.Get(), &ud, &v);
        if (SUCCEEDED(hr)) (plane == 0 ? s.y : s.uv) = v;
    }
    if (FAILED(hr)) { Log(std::format("P010 scratch {}x{} failed 0x{:08X}", w, h, uint32_t(hr))); s = {}; return hr; }
    s.w = w; s.h = h;
    return S_OK;
}
// The Auto limiter of PushMPC's SDR to HDR curve: a global, slow cap on the expansion
// term only. Each real frame's statistics (CS_ItmStats on pushcore's SDR RGB8) are read back a few frames later; from
// them k_lim = (target / paper white - mean Y) / mean(Y E(s) / s), clamped to 0..k, so the frame-average light stays at
// the target; k follows k_lim with attack 0.15 s (down) and release 1.5 s (up), and snaps at a scene cut (the cut guard's
// count from pushcore, or a jump of the mean signal by more than 0.10 when no guard runs). k changes on real frames only,
// so a real frame and its generated frames get the same curve.
void CPushMpcFilter::ItmLimit(ID3D11ShaderResourceView* srv, CD3D11Sample* s, bool real, bool hdrIn)
{
    if (!real || !srv || m_lim.failed || !m_ctx || !m_device) return;
    if (hdrIn ? !m_rtxLim.load() : !m_itmOn.load()) return;   // RTX Video HDR's output (HDR in) or the curve's input (SDR)
    Itm itm; { std::lock_guard<std::mutex> lk(m_itmLock); itm = m_itm; }
    if (itm.kUser <= 0.0f || !itm.limit) { m_itmK = -1.0f; return; }
    if (!m_lim.acc) {
        ComPtr<ID3DBlob> b;
        D3D11_BUFFER_DESC d = {}; d.ByteWidth = 16; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_UNORDERED_ACCESS; d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
        D3D11_UNORDERED_ACCESS_VIEW_DESC u = {}; u.Format = DXGI_FORMAT_R32_TYPELESS; u.ViewDimension = D3D11_UAV_DIMENSION_BUFFER; u.Buffer.NumElements = 4; u.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
        D3D11_BUFFER_DESC sd = {}; sd.ByteWidth = 16; sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        bool ok = SUCCEEDED(Compile("CS_ItmStats", "cs_5_0", b)) && SUCCEEDED(m_device->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &m_lim.cs))
               && SUCCEEDED(m_device->CreateBuffer(&d, nullptr, &m_lim.acc)) && SUCCEEDED(m_device->CreateUnorderedAccessView(m_lim.acc.Get(), &u, &m_lim.uav));
        for (auto& st : m_lim.staging) ok = ok && SUCCEEDED(m_device->CreateBuffer(&sd, nullptr, &st));
        if (!ok) { m_lim.failed = true; m_lim.acc.Reset(); Log("SDR to HDR limiter: GPU resources failed; the boost runs without the limiter"); return; }
    }
    // results of earlier real frames (blocking only when all four slots are in flight)
    while (m_lim.read < m_lim.written) {
        const uint32_t slot = uint32_t(m_lim.read % 4);
        D3D11_MAPPED_SUBRESOURCE mp = {};
        const HRESULT hr = m_ctx->Map(m_lim.staging[slot].Get(), 0, D3D11_MAP_READ, m_lim.written - m_lim.read >= 4 ? 0 : D3D11_MAP_FLAG_DO_NOT_WAIT, &mp);
        if (hr == DXGI_ERROR_WAS_STILL_DRAWING) break;
        m_lim.read++;
        if (FAILED(hr)) continue;
        uint32_t v[4] = {};
        std::memcpy(v, mp.pData, sizeof(v));
        m_ctx->Unmap(m_lim.staging[slot].Get(), 0);
        if (!v[3]) continue;
        const float n = float(v[3]) * 1024.0f, extra = float(v[0]) / n, meanY = float(v[1]) / n, mean = float(v[2]) / n;
        const float kLim = std::clamp((itm.target / itm.pw - meanY) / std::max(extra, 1e-5f), 0.0f, itm.kUser);
        uint64_t cuts = m_lim.cuts;
        if ((g_coreFeatures & PUSHCORE_FEATURE_CUT_COUNT) && m_core) { PushCoreStats st = { sizeof(st) }; if (m_api->stats(m_core, &st) == PUSHCORE_OK) cuts = st.cutGuardCuts; }
        const bool cut = cuts != m_lim.cuts || (m_lim.lastMean >= 0.0f && std::fabs(mean - m_lim.lastMean) > 0.10f);
        float k = m_itmK.load();
        if (k < 0.0f || cut) k = kLim;
        else {
            const double dt = std::clamp(QpcMs(m_lim.qpc[slot] - m_lim.lastQpc) / 1000.0, 0.0, 1.0);
            k += float((kLim - k) * (1.0 - std::exp(-dt / (kLim < k ? 0.15 : 1.5))));
        }
        m_itmK = k; m_lim.cuts = cuts; m_lim.lastMean = mean; m_lim.lastQpc = m_lim.qpc[slot];
    }
    // this real frame's statistics
    const UINT zero[4] = {};
    m_ctx->ClearUnorderedAccessViewUint(m_lim.uav.Get(), zero);
    SetComputeConstants(m_ctx.Get(), s, !hdrIn, false, false);   // P905: no graph fill on the statistics pass
    m_ctx->CSSetShader(m_lim.cs.Get(), nullptr, 0);
    m_ctx->CSSetShaderResources(0, 1, &srv);
    ID3D11UnorderedAccessView* uav = m_lim.uav.Get();
    m_ctx->CSSetUnorderedAccessViews(4, 1, &uav, nullptr);
    m_ctx->Dispatch(((s->fmt.w + 7) / 8 + 7) / 8, ((s->fmt.h + 7) / 8 + 7) / 8, 1);
    ID3D11UnorderedAccessView* noUav = nullptr; ID3D11ShaderResourceView* noSrv = nullptr;
    m_ctx->CSSetUnorderedAccessViews(4, 1, &noUav, nullptr);
    m_ctx->CSSetShaderResources(0, 1, &noSrv);
    const uint32_t w = uint32_t(m_lim.written % 4);
    m_ctx->CopyResource(m_lim.staging[w].Get(), m_lim.acc.Get());
    m_lim.qpc[w] = Qpc();
    m_lim.written++;
}
// D3D11 timestamps around the HDR10 output conversion of each output frame (four in flight; a frame finding them all
// busy is not timed). Median and p95 of 120 frames go to the log every 10 s (ItmBypass=1 times the same pass without
// the curve, for the A/B).
void CPushMpcFilter::ConvBegin()
{
    m_conv.open = false;
    if (!m_ctx || !m_device) return;
    if (!m_conv.disjoint[0]) {
        D3D11_QUERY_DESC dj = { D3D11_QUERY_TIMESTAMP_DISJOINT, 0 }, ts = { D3D11_QUERY_TIMESTAMP, 0 };
        for (int i = 0; i < 4; i++)
            if (FAILED(m_device->CreateQuery(&dj, &m_conv.disjoint[i])) || FAILED(m_device->CreateQuery(&ts, &m_conv.t0[i])) || FAILED(m_device->CreateQuery(&ts, &m_conv.t1[i])))
                { for (auto& q : m_conv.disjoint) q.Reset(); return; }
    }
    while (m_conv.done < m_conv.issued) {
        const uint32_t sl = uint32_t(m_conv.done % 4);
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj = {}; UINT64 a = 0, b = 0;
        if (m_ctx->GetData(m_conv.disjoint[sl].Get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) break;
        if (m_ctx->GetData(m_conv.t0[sl].Get(), &a, sizeof(a), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) break;
        if (m_ctx->GetData(m_conv.t1[sl].Get(), &b, sizeof(b), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) break;
        m_conv.done++;
        if (!dj.Disjoint && dj.Frequency && b >= a) m_conv.ms.push_back(float(double(b - a) * 1000.0 / double(dj.Frequency)));
    }
    if (m_conv.ms.size() >= 120) {
        std::vector<float> v = m_conv.ms; m_conv.ms.clear();
        std::sort(v.begin(), v.end());
        m_convMs = v[v.size() / 2];
        const LONGLONG q = Qpc();
        if (!m_conv.lastLog || QpcMs(q - m_conv.lastLog) >= 10000.0) {
            m_conv.lastLog = q;
            if (m_conv.sdr)   // the SDR draw of each output frame into the renderer's sample (the "show" side of the cost study)
                Log(std::format("SDR output conversion GPU time (pushcore's RGB into the renderer's sample): median {:.3f} ms, p95 {:.3f} ms over {} frames",
                    v[v.size() / 2], v[v.size() * 95 / 100], v.size()));
            else
            Log(std::format("HDR10 output conversion GPU time ({}): median {:.3f} ms, p95 {:.3f} ms over {} frames", !m_itmOn.load() ? "no SDR to HDR curve"
                : m_cfg.itmBypass ? "ItmBypass: the plain 203 cd/m2 mapping" : "with PushMPC's SDR to HDR curve", v[v.size() / 2], v[v.size() * 95 / 100], v.size()));
        }
    }
    if (m_conv.issued - m_conv.done >= 4) return;
    const uint32_t sl = uint32_t(m_conv.issued % 4);
    m_ctx->Begin(m_conv.disjoint[sl].Get());
    m_ctx->End(m_conv.t0[sl].Get());
    m_conv.open = true;
}
void CPushMpcFilter::ConvEnd()
{
    if (!m_conv.open) return;
    const uint32_t sl = uint32_t(m_conv.issued % 4);
    m_ctx->End(m_conv.t1[sl].Get());
    m_ctx->End(m_conv.disjoint[sl].Get());
    m_conv.issued++; m_conv.open = false;
}
// ------------------------------------------------------------------------------------------------ OSD
// The glyph atlas: Segoe UI Semibold, grayscale antialiased, printable ASCII plus the middle dot and the arrow, one row of
// 48-pixel cells (sampled bilinearly: about 1:1 at 4K, 2:1 at 1080p)
void CPushMpcFilter::BuildOsdAtlas(ID3D11Device* dev)
{
    // P814b: the GDI part lives in PushMpcOsdAtlas.h (the picture tool draws with the same atlas)
    std::vector<uint8_t> r8; int width = 0;
    if (pm::BuildOsdAtlasBits(r8, width, m_osdGlyph)) {
        const int cellH = pm::kOsdAtlasCellH;
        D3D11_TEXTURE2D_DESC td{ UINT(width), UINT(cellH), 1, 1, DXGI_FORMAT_R8_UNORM, { 1, 0 }, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE };
        D3D11_SUBRESOURCE_DATA sd{ r8.data(), UINT(width), 0 };
        ComPtr<ID3D11Texture2D> tex;
        if (SUCCEEDED(dev->CreateTexture2D(&td, &sd, &tex))) dev->CreateShaderResourceView(tex.Get(), nullptr, &m_osdSrv);
        m_osdAtlasW = float(width); m_osdCellH = float(cellH);
    }
    if (!m_osdSrv) Log("OSD: the glyph atlas could not be made: no on-screen status");
}
// the OSD's constants for one output frame of w x h (top-left, text height 2.2 % of the frame)
void CPushMpcFilter::FillOsd(ID3D11DeviceContext* def, UINT w, UINT h, bool draw, bool graph)
{
    if (!m_cbOsd) return;
    OsdCb o{};   // about 10 KB on this thread's stack
    const pm::OsdMode mode = m_cfg.user.osd;
    std::vector<std::wstring> lines;
    if (draw && m_osdSrv && m_mode == Mode::Active && mode != pm::OsdMode::Off) {
        std::lock_guard<std::mutex> lk(m_osdLock);
        // P814b: the width guard runs when the composed lines or the output size change, never per frame
        if (m_osdFitSerial != m_osdSerial || m_osdFitW != w || m_osdFitH != h) {
            const float scale = pm::OsdScale(h, m_osdCellH);
            m_osdFit = pm::FitOsdLines(m_osdSegs, [&](wchar_t ch) { return double(m_osdGlyph[pm::OsdGlyphIndex(ch)][1] * scale); },
                                       pm::OsdMaxAdvance(w, h, m_osdCellH), pm::kOsdCbLines);
            m_osdFitSerial = m_osdSerial; m_osdFitW = w; m_osdFitH = h;
        }
        lines = m_osdFit;
    }
    // no box until the status thread has composed the lines (F-UI3: an empty box for the first second)
    const bool visible = !lines.empty() && (mode == pm::OsdMode::Always || QpcMs(Qpc()) < m_osdUntilMs.load());
    if (visible) {
        // P902 (R4b): one shared body (pm::OsdCbFillLive, osd_picture's live arm and auto_test call it): Stats detail on the SDR draw
        // = G8: the stacked block (stats line + the 4 s per-frame graph + the 90 s line, one throttled ring snapshot in m_osdStack,
        // label runs every draw) and its t3 (graph 1 then graph 2); otherwise the old box exactly and no t3 upload
        const bool showGraph = graph && m_osdGraphSrv && m_cfg.user.osdDetail == pm::OsdDetail::Stats;
        std::vector<OsdGraphGpuCol> t3;
        if (pm::OsdCbFillLive(o, lines, m_osdGlyph, m_osdAtlasW, m_osdCellH, w, h, m_cfg.user.osdCorner == pm::OsdCorner::TopRight, showGraph,
                              m_osdGraph.get(), Qpc(), QpcFreq(), t3, &m_osdWidthLatch, &m_osdStack)) {   // P907: the box only grows per playback
            const D3D11_BOX bx{ 0, 0, 0, UINT(t3.size() * sizeof(OsdGraphGpuCol)), 1, 1 };   // from byte 0 (deferred-context safe)
            def->UpdateSubresource(m_osdGraphBuf.Get(), 0, &bx, t3.data(), 0, 0);
        }
    }
    def->UpdateSubresource(m_cbOsd.Get(), 0, nullptr, &o, 0, 0);
}
// MPC Video Renderer's HDR settings at once, through its own settings interface (platform/renderer/mpcvr.h: only builds
// whose Settings_t layout is proven); otherwise the registry values apply from its next start
void CPushMpcFilter::ApplyMpcVrLive(DWORD nits)
{
    ComPtr<IVideoRenderer> vr;
    if (!m_down || FAILED(m_down.As(&vr))) return;
    if (const std::string note = pm::mpcvr::ApplyHdrToneMap<Settings_t>(vr, pm::mpcvr::Identify(m_down.Get()), int(nits)); !note.empty()) Log(note);
}
// two compute passes (luma at full size, chroma at half size) into the scratch, then one copy into the sample
void CPushMpcFilter::DispatchP010(ID3D11DeviceContext* def, CD3D11Sample* s, P010Scratch& scr, bool fromRgb, ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b, bool sdrIn, bool srcSdr)
{
    if (FAILED(EnsureScratch(scr, s->fmt.w, s->fmt.h))) return;
    SetComputeConstants(def, s, sdrIn, srcSdr);
    ID3D11ShaderResourceView* srv[2] = { a, b };
    def->CSSetShaderResources(0, b ? 2 : 1, srv);
    ID3D11UnorderedAccessView* uav[2] = { scr.y.Get(), scr.uv.Get() };
    def->CSSetUnorderedAccessViews(1, 2, uav, nullptr);
    def->CSSetShader(fromRgb ? m_csRgb2P010Y.Get() : m_csP0102P010Y.Get(), nullptr, 0);
    def->Dispatch((s->fmt.w + 7) / 8, (s->fmt.h + 7) / 8, 1);
    def->CSSetShader(fromRgb ? m_csRgb2P010UV.Get() : m_csP0102P010UV.Get(), nullptr, 0);
    def->Dispatch((s->fmt.w / 2 + 7) / 8, (s->fmt.h / 2 + 7) / 8, 1);
    ComPtr<ID3D11CommandList> cl;
    def->FinishCommandList(FALSE, &cl);
    m_ctx->ExecuteCommandList(cl.Get(), TRUE);
    m_ctx->CopyResource(s->tex.Get(), scr.tex.Get());
}
// the Dolby Vision profile 5 block of the warm-up shaders, in PushFPS's lane layout (DolbyVisionP5.h)
void CPushMpcFilter::SetDvConstants(ID3D11DeviceContext* def)
{
    float c[28] = {};
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col) { c[row * 4 + col] = m_dvCur.ycc[row * 3 + col]; c[12 + row * 4 + col] = m_dvCur.lms[row * 3 + col]; }
        c[row * 4 + 3] = m_dvCur.curve[0][row];
        c[12 + row * 4 + 3] = m_dvCur.curve[1][row];
    }
    c[24] = m_dvCur.curve[2][0]; c[25] = m_dvCur.curve[2][1]; c[26] = m_dvCur.curve[2][2];
    c[27] = m_dvCur.active ? 1.0f : 0.0f;
    def->UpdateSubresource(m_cbDv.Get(), 0, nullptr, c, 0, 0);
    static float x[178][4] = {};
    std::memcpy(x, m_dvCur.exactCurve, sizeof(m_dvCur.exactCurve));
    x[177][0] = m_dvCur.active && m_dvCur.exact ? 1.0f : 0.0f;
    if (m_cbDvx) def->UpdateSubresource(m_cbDvx.Get(), 0, nullptr, x, 0, 0);
}
void CPushMpcFilter::SetYuvConstants(ID3D11DeviceContext* def, bool hdrToSdr)
{
    DXVA2_ExtendedFormat ex; ex.value = m_inCtrl;
    const bool full = m_inCtrl && ex.NominalRange == DXVA2_NominalRange_0_255;
    float c[12] = {};
    if (m_inP010) { // UNORM16 holds the 10-bit code in the high bits
        const float k = 64.0f / 65535.0f;
        c[0] = full ? 0 : 64 * k; c[1] = full ? 1.0f / (1023 * k) : 1.0f / (876 * k); c[2] = 512 * k; c[3] = full ? 1.0f / (1023 * k) : 1.0f / (896 * k);
    } else {
        c[0] = full ? 0 : 16.0f / 255; c[1] = full ? 1.0f : 255.0f / 219; c[2] = 128.0f / 255; c[3] = full ? 1.0f : 255.0f / 224;
    }
    const UINT m = m_inCtrl ? ex.VideoTransferMatrix : (m_visW <= 1024 && m_visH <= 576 ? 2 : 1);
    if (m == 2) { c[4] = 1.402f; c[5] = 0.344136f; c[6] = 0.714136f; c[7] = 1.772f; }          // BT.601
    else if (m == 4 || m == 5) { c[4] = 1.4746f; c[5] = 0.16455f; c[6] = 0.57135f; c[7] = 1.8814f; } // BT.2020
    else { c[4] = 1.5748f; c[5] = 0.1873f; c[6] = 0.4681f; c[7] = 1.8556f; }                   // BT.709
    c[8] = hdrToSdr ? 1.0f : 0.0f;
    c[9] = (m_dvP5 && m_dvCur.active) ? 1.0f : 0.0f;          // Dolby Vision profile 5 warm-up conversion
    c[10] = m_inP010 ? (65535.0f / 64.0f) / 1023.0f : 1.0f;   // sample -> full-range normalised code
    c[11] = (m_inCtrl && ex.VideoTransferFunction == kTransHLG && !(m_dvP5 && m_dvCur.active)) ? 1.0f : 0.0f;   // HLG source -> PQ
    def->UpdateSubresource(m_cb.Get(), 0, nullptr, c, 0, 0);
}
// a source frame (upload texture) into a sample, converted into the output's signal and size (warm-up, reload, fallback)
void CPushMpcFilter::DrawSource(CD3D11Sample* s)
{
    if (s->fmt.fmt == Fmt::NV12 || s->fmt.fmt == Fmt::P010) {
        m_ctx->CopyResource(s->tex.Get(), m_upload.Get());
        return;
    }
    if (!m_defRecv) m_device->CreateDeferredContext(0, &m_defRecv);
    const bool srcHdr = InputHdr();
    SetYuvConstants(m_defRecv.Get(), srcHdr && !IsHdrFmt(s->fmt.fmt));
    if (m_dvP5) SetDvConstants(m_defRecv.Get());
    if (s->fmt.fmt == Fmt::Y410 || s->fmt.fmt == Fmt::Y416) {
        Dispatch(m_defRecv.Get(), s, s->fmt.fmt == Fmt::Y416 ? m_csP0102Y416.Get() : m_csP0102Y410.Get(), m_uploadY.Get(), m_uploadUV.Get(), false, !srcHdr);
    } else if (s->fmt.fmt == Fmt::P010H) {
        DispatchP010(m_defRecv.Get(), s, m_scrRecv, false, m_uploadY.Get(), m_uploadUV.Get(), false, !srcHdr);
    } else {
        Draw(m_defRecv.Get(), s, m_psYuv.Get(), m_uploadY.Get(), m_uploadUV.Get());
    }
}
ID3D11ShaderResourceView* CPushMpcFilter::SrvFor(ID3D11Texture2D* t)
{
    std::lock_guard<std::mutex> lk(m_srvLock);
    auto it = m_srvs.find(t);
    if (it != m_srvs.end()) return it->second.Get();
    ComPtr<ID3D11ShaderResourceView> v;
    if (FAILED(m_device->CreateShaderResourceView(t, nullptr, &v))) return nullptr;
    m_srvs[t] = v;
    return v.Get();
}
// P71 (P68 compare.md #7, 4c): the source step an output is judged by (its stop time, the late rules). pushcore's outputs
// (real 0, generated 1) use their own pair's span from the submitted timestamps (PushMpcPacing.h PairSpan100ns): on VFR
// content (a 29.97-tagged file with 1/24 s frames, mixed 24/30) a long pair's frames were judged against the short median
// and dropped or counted late, and the admission reacted to it. Other items, or a span not known: the median step.
REFERENCE_TIME CPushMpcFilter::PairStep(REFERENCE_TIME pts, int kind)
{
    const REFERENCE_TIME median = m_ptsStepMs > 0 ? REFERENCE_TIME(m_ptsStepMs * 1e4) : m_atpf;
    if (kind != 0 && kind != 1) return median;
    int64_t span = 0;
    { std::lock_guard<std::mutex> sl(m_sideLock); span = pm::PairSpan100ns(m_sideByPts, pts); }
    return span > 0 ? REFERENCE_TIME(span) : median;
}
// P71: from the exact refresh rate of the display showing the player's window (PushMpcPacing.h LeadUsFor), which the Auto
// thread reads again every second (a move to another display, a mode change); before it has, the window's display once
// (VrrMode::Off: no NVAPI). Was the primary display's integer Hz, read once per process.
int CPushMpcFilter::LeadUs()
{
    if (m_cfg.leadUs >= 0) return m_cfg.leadUs;
    double hz = m_leadHz.load();
    if (!(hz > 1.0)) {
        hz = pm::QueryDisplay(pm::PlayerWindow(), pm::VrrMode::Off, false).refreshHz;
        double none = 0.0;
        m_leadHz.compare_exchange_strong(none, hz);   // a value the Auto thread wrote meanwhile wins
        hz = m_leadHz.load();
    }
    return pm::LeadUsFor(hz);
}

// ------------------------------------------------------------------------------------------------ pushcore
// Round 2 (F8): a later file in this process whose media-type frame rate gives another NGX key than the warm core
// waits for the first 8 timestamp steps (~0.33 s at 24 fps; at most 0.7 s) and opens once for the measured rate.
// Opening at once on the type's rate would close the warm core for a graph that the timestamps then replace, and the
// right graph would open cold (fix round 1: 3.3 s to active). The first file of a process and a type whose choice
// keeps the warm key open at once, as before.
bool CPushMpcFilter::ShouldDeferOpen()
{
    if (m_openDeferred || LegacyMode() || !m_cfg.warmCache || m_baseStepMs.load() > 0) return false;
    NgxKey last;
    { std::lock_guard<std::mutex> lk(g_ngxLock); if (!g_haveNgx) return false; last = g_lastNgx; }
    EnsureGpu(m_gpuLuid);
    const pm::Display d = pm::QueryDisplay(pm::PlayerWindow(), m_cfg.user.vrr, m_gpu.nvidia());
    const NgxKey want = NgxKeyOf(ToCore(m_cfg.user, DecideNow(m_cfg.user, d)));
    if (want == last) return false;
    m_openDeferred = true;
    m_deferQpc = Qpc();
    Log(std::format("open deferred: the media type's {:.3f} fps gives an NGX key ({}x) other than the warm core's ({}x); waiting for the first timestamps (at most 700 ms)",
        1e7 / double(m_atpf > 0 ? m_atpf : 417083), want.mult, last.mult));
    return true;
}
// one engine log per process (F-T1: the single pushcore-engine-filter.log was overwritten by the next start, so a hang
// run's engine log never survived); pruned with the filter's own logs (PushMpcLogs.h). The open and a swap share it.
static const std::wstring& EngineLogFile()
{
    static const std::wstring f = LogDir() + L"\\pushcore-engine-filter-" + Stamp() + L".log";
    return f;
}
void CPushMpcFilter::StartOpen(IMediaSample* first)
{
    if (m_openStarted) return;
    if (ShouldDeferOpen()) return;
    m_openStarted = true;
    ShowChoiceOnce();
    PushCoreStreamInfo si = {};
    si.structSize = sizeof(si);
    si.width = m_visW; si.height = m_visH;
    si.format = m_inP010 ? PUSHCORE_INPUT_P010 : PUSHCORE_INPUT_NV12;
    // the nominal rate pushcore starts from: the measured interval when the timestamps already gave one (a "29.97" tag on
    // a 24p body), else the media type's (a prior; pushcore measures the submitted timestamps itself as well)
    const REFERENCE_TIME atpf = m_baseStepMs.load() > 1.0 ? REFERENCE_TIME(std::llround(m_baseStepMs.load() * 1e4)) : m_atpf;
    si.fpsNum = 10000000; si.fpsDen = int32_t(atpf);
    if (atpf >= 417080 && atpf <= 417090) { si.fpsNum = 24000; si.fpsDen = 1001; }
    else if (atpf >= 333660 && atpf <= 333670) { si.fpsNum = 30000; si.fpsDen = 1001; }
    else if (atpf >= 166830 && atpf <= 166840) { si.fpsNum = 60000; si.fpsDen = 1001; }
    DXVA2_ExtendedFormat ex; ex.value = m_inCtrl;   // the media type's control flags carry DXVA2_ExtendedFormat as is
    const bool hdr = InputHdr();
    si.range = m_inCtrl ? FfRange(ex.NominalRange) : 1;
    si.matrix = m_inCtrl ? FfMatrix(ex.VideoTransferMatrix) : 2;
    si.primaries = m_inCtrl ? FfPrimaries(ex.VideoPrimaries) : 2;
    si.transfer = m_inCtrl ? FfTransfer(ex.VideoTransferFunction) : 2;
    if (si.range == 0) si.range = 1;
    // chroma siting as the engine reads a capture card's type (CaptureMediaType.h): MPEG-2 left, MPEG-1 centre, co-sited
    // top-left; anything else stays unspecified (pushcore takes left)
    if (m_inCtrl) {
        const unsigned cs = ex.VideoChromaSubsampling & ~unsigned(DXVA2_VideoChromaSubsampling_ProgressiveChroma);
        si.chromaLocation = cs == DXVA2_VideoChromaSubsampling_MPEG2 ? 1 : cs == DXVA2_VideoChromaSubsampling_MPEG1 ? 2 : cs == DXVA2_VideoChromaSubsampling_Cosited ? 3 : 0;
    }
    if (hdr) {
        if (si.matrix == 2) si.matrix = 9;
        if (si.primaries == 2) si.primaries = 9;
        const auto& m = m_hdrSide.m;
        if (auto it = m.find(IID_MediaSideDataHDR); it != m.end() && it->second.size() == sizeof(MediaSideDataHDR))
            si.masteringPeakNits = float(reinterpret_cast<const MediaSideDataHDR*>(it->second.data())->max_display_mastering_luminance);
        if (auto it = m.find(IID_MediaSideDataHDRContentLightLevel); it != m.end() && it->second.size() == sizeof(MediaSideDataHDRContentLightLevel)) {
            si.maxCllNits = float(reinterpret_cast<const MediaSideDataHDRContentLightLevel*>(it->second.data())->MaxCLL);
            si.maxFallNits = float(reinterpret_cast<const MediaSideDataHDRContentLightLevel*>(it->second.data())->MaxFALL);
        }
        // HDR10 (Y410) to MPC-VR: PushFPS's rule useHdrPreview(hdr, displayHdr = 1) gives its HDR10 output;
        // HDR to SDR by PushMPC (m_coreToneMap: a BGRA connection): an SDR presenter, so PushFPS tone-maps (BT.2390) to SDR
        // RGB8, encoded for the SDR display's 2.2, with SDR white at MPC Video Renderer's own "display nits" (DisplayNits,
        // default 125) so both routes give the same brightness
        { std::lock_guard<std::mutex> lk(m_fmtLock); si.displayHdr = (!m_coreToneMap && IsHdrFmt(m_outFmt.fmt)) ? 1 : 0; }
        if (!si.displayHdr) {
            const int nits = MpcVrSdrNits();
            SetEnvironmentVariableW(L"VEYRA_HDR_SDR_WHITE_NITS", std::to_wstring(nits).c_str());
            Log(std::format("HDR to SDR in PushMPC: BT.2390 to SDR white {} cd/m2 (MPC Video Renderer's DisplayNits), gamma 2.2", nits));
        }
    } else {
        // SDR source in an HDR10 connection (SDR to HDR): pushcore presents HDR10 when RTX Video HDR is on
        { std::lock_guard<std::mutex> lk(m_fmtLock); si.displayHdr = IsHdrFmt(m_outFmt.fmt) ? 1 : 0; }
        if (si.matrix == 2) si.matrix = 1;
        if (si.primaries == 2) si.primaries = 1;
        if (si.transfer == 2) si.transfer = 1;
    }
    (void)first;
    m_si = si;
    m_openQpc = Qpc();
    Log(std::format("opening pushcore: {}x{} {}, {}/{} fps, range {} matrix {} primaries {} transfer {}{}; {}", si.width, si.height,
        m_inP010 ? "P010" : "NV12", si.fpsNum, si.fpsDen, si.range, si.matrix, si.primaries, si.transfer,
        hdr ? std::format(" (HDR: mastering peak {} MaxCLL {} MaxFALL {}, displayHdr {})", si.masteringPeakNits, si.maxCllNits, si.maxFallNits, si.displayHdr) : std::string(),
        Narrow(m_rt.Describe())));
    // PushMPC's settings, Auto resolved for this stream and the window's display (legacy: the PushFPS chain session)
    PushCoreSettings ps = {};
    const bool legacy = LegacyMode();
    if (!legacy) {
        EnsureGpu(m_gpuLuid);
        m_display = pm::QueryDisplay(pm::PlayerWindow(), m_cfg.user.vrr, m_gpu.nvidia());
        m_leadHz = m_display.refreshHz;
        const pm::Choice c = DecideNow(m_cfg.user, m_display);
        ps = ToCore(m_cfg.user, c);
        { bool hdrFmt = false; { std::lock_guard<std::mutex> lk(m_fmtLock); hdrFmt = IsHdrFmt(m_outFmt.fmt); } SetItm(c, c.hdr && hdrFmt && !hdr); m_itmK = -1.0f;
          DXVA2_ExtendedFormat ex2; ex2.value = m_inCtrl;
          m_hlgOut = hdr && hdrFmt && m_inCtrl && ex2.VideoTransferFunction == kTransHLG;
          m_sceneCll = hdr && hdrFmt && !m_display.hdr;
          if (m_display.hdr) ConfigureMpcVr(); }
        {   // the renderer's VP off for our format, this session; one line per open either way (done, or why not)
            ComPtr<IVideoRenderer> vr; if (m_down) m_down.As(&vr);
            const pm::vrr::VpOff why = pm::vrr::RendererVpOff(m_cfg.user.vrr == pm::VrrMode::Off,
                m_display.vrr || m_display.vrrCapable ? pm::vrr::Tri::Yes : m_display.vrrKnown ? pm::vrr::Tri::No : pm::vrr::Tri::Unknown);
            const pm::mpcvr::Identity id = pm::mpcvr::Identify(m_down.Get());
            Log("MPC Video Renderer video processor: " + pm::mpcvr::VpResultText(m_rendererVp.Begin(vr, id, pm::vrr::VpSwitchFor(m_pOutput->CurrentMediaType().subtype.Data1), why), id));
        }
        {
            std::lock_guard<std::mutex> lk(m_autoLock);
            m_choice = c; m_applied = ps; m_appliedSettings = m_cfg.user; m_appliedDisplay = m_display; m_appliedFps = SourceInfo().fps;
            m_planContent = m_contentClass.load() * 2 + (m_contentCg.load() ? 1 : 0); m_holdsDeferredLogged = false; m_holdsSwapRefused = false;
            m_haveChoice = true;
            m_openFps = m_appliedFps;
        }
        PublishNotes(m_cfg.user, c);
        LogChoice("open", c);
    }
    // fast start: a quick-start graph first when the full one waits for slow NGX work (RTX VSR), see QuickStartWanted
    std::string quickWhy;
    const bool quick = !legacy && QuickStartWanted(ps, quickWhy);
    PushCoreSettings psQuick = ps;
    // the quick graph: Image Scaling for RTX VSR, no Neural Rendering, and the cut guard without NVIDIA's optical flow (its
    // session costs ~85 ms at the open; the guard's pair test still runs); everything else as the full graph
    if (quick) { psQuick.srMethod = PUSHCORE_SR_METHOD_NIS; psQuick.nr = 0; if (psQuick.cutGuard & 2) psQuick.cutGuard &= ~2; }
    if (quick && !m_cfg.quickTransients && (psQuick.holdFlags & PUSHCORE_HOLD_LIVE_TRANSIENTS)) {
        psQuick.holdFlags &= ~PUSHCORE_HOLD_LIVE_TRANSIENTS;
        Log("quick start: TEST ONLY (debug QuickTransients 0): the quick graph opens without the live flash / impact hold; the full graph keeps it");
    }
    { std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__); m_runSettings = quick ? psQuick : ps; m_haveRunSettings = !legacy; m_noSwapOnce = false; }   // TryHandover: ps once the full graph took over
    if (!legacy) Log(quick ? std::string("quick start: a quick graph (") + (m_cfg.quickVsr && (g_coreFeatures & PUSHCORE_FEATURE_QUICK_VSR) ? "debug QuickVsr 1: the driver's RTX VSR through D3D11 if it answers, else NVIDIA Image Scaling" : "NVIDIA Image Scaling")
                               + " instead of NGX RTX VSR, the same frame generation) opens first; the full graph follows and takes over"
                           : "quick start: not used (" + quickWhy + ")");
    struct Ctx { std::shared_ptr<OpenJob> job; PushCoreStreamInfo si; ComPtr<ID3D11Device> dev; Config cfg; Runtime rt; HMODULE self; int64_t q0; PushCoreSettings ps; bool legacy; bool quick; PushCoreSettings psQuick; };
    auto* ctx = new Ctx{ std::make_shared<OpenJob>(), si, m_device, m_cfg, m_rt, nullptr, m_openQpc, ps, legacy, quick, psQuick };
    m_job = ctx->job;
    // a reference on this DLL for the thread's lifetime: an abandoned open may outlive the filter
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&Log), &ctx->self);
    auto proc = [](void* p) -> DWORD {
        HMODULE self = nullptr;
        {
            std::unique_ptr<Ctx> c(static_cast<Ctx*>(p));
            self = c->self;
            CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            std::wstring err;
            const PushCoreApi* api = LoadApi(c->rt, err);
            // one engine log per process (F-T1: the single pushcore-engine-filter.log was overwritten by the next start, so a
            // hang run's engine log never survived); pruned with the filter's own logs (PushMpcLogs.h)
            const std::wstring& logFile = EngineLogFile();
            auto openOne = [&](const PushCoreSettings* settings, uint32_t flags, std::string& openErr) -> PushCore* {
                if (!api) { openErr = Narrow(err); return nullptr; }
                PushCoreConfig pc = {};
                pc.structSize = sizeof(pc); pc.abiVersion = PUSHCORE_ABI_VERSION;
                pc.pushfpsDir = c->rt.root.c_str(); pc.logFile = logFile.c_str();
                pc.dataDir = c->legacy ? c->rt.dataDir.c_str() : L"";
                pc.shaderDir = c->rt.shaderDir.empty() ? nullptr : c->rt.shaderDir.c_str();
                pc.settings = c->legacy ? nullptr : settings;
                pc.sr = pc.fg = pc.multiplier = pc.vfgQuality = -1;
                pc.flags = flags | (c->cfg.warmCache ? 0 : PUSHCORE_FLAG_NO_WARM_CACHE);
                char eb[1024] = {};
                PushCore* core = SehOpen(api, &pc, &c->si, c->dev.Get(), eb, sizeof(eb));
                if (!core) openErr = eb[0] ? eb : "pushcore_open failed";
                return core;
            };
            // the quick graph (no warm NGX cache: it has no NGX stage, and the full graph keeps the process-wide one)
            PushCore* core = nullptr;
            std::string openErr;
            bool published = false;
            if (c->quick) {
                // NVIDIA Image Scaling (round 10, "Use NIS"); Route B (the driver's RTX VSR through the D3D11 video
                // processor where it answers, pushcore checks it) only with the debug QuickVsr 1
                const uint32_t qf = c->cfg.quickVsr && (g_coreFeatures & PUSHCORE_FEATURE_QUICK_VSR) ? PUSHCORE_FLAG_QUICK_VSR : 0u;
                // round 8 ("Wait for the full setup."): the held-frame route never arms on the quick graph, its gate only
                // measures (TryHandover hands that to the full graph); a core without it arms there, as before
                const uint32_t qg = g_routeHandoverFn ? PUSHCORE_FLAG_QUICK_GRAPH : 0u;
                core = openOne(&c->psQuick, PUSHCORE_FLAG_NO_WARM_CACHE | qf | qg, openErr);
                if (core && qf && api->stats) {
                    PushCoreStats qs = {}; qs.structSize = sizeof(qs);
                    if (api->stats(core, &qs) == PUSHCORE_OK) Log(std::string("quick start: the quick graph upscales with ") + (qs.quickVsr ? "the driver's RTX VSR (D3D11 video processor; debug QuickVsr 1)" : "NVIDIA Image Scaling (the driver's RTX VSR did not answer; see quick-vsr in the engine log)"));
                } else if (core) Log("quick start: the quick graph upscales with NVIDIA Image Scaling (shipped; the driver's RTX VSR only with the debug QuickVsr 1)");
                const double ms = QpcMs(Qpc() - c->q0);
                bool abandoned = false;
                if (core) {
                    std::lock_guard<std::mutex> lk(c->job->lock);
                    abandoned = c->job->abandoned;
                    if (!abandoned) { c->job->api = api; c->job->core = core; c->job->ms = ms; c->job->quick = true; published = true; }
                    c->job->done = !abandoned;
                }
                if (abandoned) { SehClose(api, core); core = nullptr; }
                Log(std::format("quick start: quick graph open {} after {:.0f} ms{}", published ? "OK" : "FAILED", ms,
                    published ? "" : abandoned ? " (abandoned: the filter closed meanwhile)" : ": " + openErr + "; the full graph opens next"));
                if (abandoned) {
                    std::lock_guard<std::mutex> lk(c->job->lock);
                    c->job->done = true;
                }
                core = nullptr;
            }
            // the quick graph's first frames run cold: the full graph's allocations wait a moment (FullOpenDelayMs)
            if (published && c->cfg.fullOpenDelayMs > 0) Sleep(DWORD(c->cfg.fullOpenDelayMs));
            bool stop = false;   // the filter closed meanwhile: the full graph is not opened at all
            { std::lock_guard<std::mutex> lk(c->job->lock); stop = c->job->abandoned; }
            if (!stop) {
                openErr.clear();
                core = openOne(&c->ps, 0, openErr);
                const double ms = QpcMs(Qpc() - c->q0);
                bool abandoned = false;
                {
                    std::lock_guard<std::mutex> lk(c->job->lock);
                    abandoned = c->job->abandoned;
                    if (published) {
                        if (!abandoned) { c->job->next = core; c->job->nextErr = openErr; c->job->nextMs = ms; }
                        c->job->nextDone = true;
                    } else {
                        if (!abandoned) { c->job->api = api; c->job->core = core; c->job->err = openErr; c->job->ms = ms; }
                        c->job->done = true;
                    }
                }
                if (abandoned && core) SehClose(api, core);
                Log(std::format("pushcore open {} after {:.0f} ms{}{}{}", core ? "OK" : "FAILED", ms, published ? " (the full graph)" : "", openErr.empty() ? "" : ": " + openErr,
                    abandoned ? " (abandoned: the filter closed meanwhile; this instance was closed by the open thread)" : ""));
            } else {
                std::lock_guard<std::mutex> lk(c->job->lock);
                c->job->done = c->job->nextDone = true;
            }
            if (api) ArmExitHelper(); // pushcore_open loads the NGX/CUDA DLLs (also when abandoned or failed); the helper must be initialised after them
            c->dev.Reset();
            CoUninitialize();
        }
        if (self) FreeLibraryAndExitThread(self, 0);
        return 0;
    };
    HANDLE th = CreateThread(nullptr, 0, proc, ctx, 0, nullptr);
    if (th) CloseHandle(th);
    else { Log("CreateThread for the open failed"); if (ctx->self) FreeLibrary(ctx->self); std::lock_guard<std::mutex> lk(m_job->lock); m_job->done = true; m_job->err = "no open thread"; delete ctx; }
}
bool CPushMpcFilter::OpenFinished()
{
    if (!m_job) return false;
    std::lock_guard<std::mutex> lk(m_job->lock);
    if (!m_job->done) return false;
    std::lock_guard<std::mutex> l2(m_coreLock);
    m_api = m_job->api; m_core = m_job->core; m_openError = m_job->err;
    m_job->core = nullptr;
    m_quickPhase = m_core && m_job->quick;   // the full graph follows (TryHandover); it may be ready already
    if (m_quickPhase) m_quickQpc = Qpc();
    return true;
}
// Fast start: a quick-start graph is worth it when the full open is slow because of NGX (RTX VSR / Neural Rendering start the
// NGX core: ~2 s, measured 1.8-2.3 s on an RTX 5090, most of it NGX loading and checking every feature it knows) and the
// frame generation itself starts fast without NGX (NVIDIA VFG ~0.4 s, FSR / NVOF). The quick graph is the same graph with
// NVIDIA Image Scaling in place of RTX VSR (same output size, same frame generation and cut guard), so the motion is
// smooth from the first frames; the full graph opens right after it on the same thread and takes over seamlessly.
bool CPushMpcFilter::QuickStartWanted(const PushCoreSettings& ps, std::string& why)
{
    if (!m_cfg.quickStart) { why = "switched off (QuickStart 0)"; return false; }
    if (!(g_coreFeatures & PUSHCORE_FEATURE_FG_METHODS)) { why = "this pushcore.dll has no upscaler choice"; return false; }
    if (!m_gpu.nvidia()) { why = "not an NVIDIA GPU: the graph has no NGX stage"; return false; }
    if (ps.multiplier < 2) { why = "no frame generation"; return false; }
    if (ps.fgBackend != PUSHCORE_FG_VFG && ps.fgBackend != PUSHCORE_FG_NVOF && ps.fgBackend != PUSHCORE_FG_FSR) { why = "the frame generation method needs NGX or starts slowly itself"; return false; }
    if (ps.videoHdr) { why = "RTX Video HDR sets the output signal"; return false; }
    const bool ngx = (ps.sr && ps.srMethod == PUSHCORE_SR_METHOD_RTX) || ps.nr;
    if (!ngx) { why = "the full graph has no NGX stage: it opens fast"; return false; }
    if (m_cfg.warmCache) {
        std::lock_guard<std::mutex> lk(g_ngxLock);
        if (g_haveNgx && g_lastNgx == NgxKeyOf(ps)) { why = "the NGX core of the last file is still warm: the full graph opens fast"; return false; }
    }
    // two graphs live for a moment: room for both on the GPU (estimate: the graph's pools at the output size plus the
    // frame generation buffers and the SDK contexts; 1.7 GB + 0.5 GB + ~0.4 GB at 3840x2080 8x, measured)
    ComPtr<IDXGIDevice> dd; ComPtr<IDXGIAdapter> a; ComPtr<IDXGIAdapter3> a3;
    DXGI_QUERY_VIDEO_MEMORY_INFO mi = {};
    if (m_device && SUCCEEDED(m_device.As(&dd)) && SUCCEEDED(dd->GetAdapter(&a)) && SUCCEEDED(a.As(&a3)) && SUCCEEDED(a3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &mi))) {
        UINT w = 0, h = 0; { std::lock_guard<std::mutex> lk(m_fmtLock); w = m_outFmt.w; h = m_outFmt.h; }
        const double frame = double(std::max(w, 640u)) * std::max(h, 360u) * 4.0;
        const double graph = frame * (200.0 + 4.0 * ps.multiplier) + 600.0 * 1048576.0;
        const double room = mi.Budget > mi.CurrentUsage ? double(mi.Budget - mi.CurrentUsage) : 0.0;
        if (room < 2.0 * graph + 512.0 * 1048576.0) { why = std::format("not enough free video memory for two graphs ({:.1f} GB free, {:.1f} GB needed)", room / 1073741824.0, (2.0 * graph + 512.0 * 1048576.0) / 1073741824.0); return false; }
    }
    return true;
}
// Fast start handover (Receive, under m_coreLock, right after source frame pts went into the quick graph): when the full
// graph is ready it gets the SAME source frame as its first one (it then holds it as history; its own output for it, the
// real frame alone, is dropped), the quick graph still delivers the in-between frames up to and including that real
// frame, and from the next source frame on the full graph generates. No gap, no repeated or missing frame, the
// timestamps never change; only the upscaler changes (Image Scaling -> RTX VSR).
void CPushMpcFilter::TryHandover(REFERENCE_TIME pts, const PushCoreSubmitTiming& t)
{
    if (!m_quickPhase || m_oldCore) return;
    if (m_swapJob) { TrySwapHandover(pts, t); return; }
    if (!m_job) return;
    PushCore* next = nullptr; std::string err; double ms = 0;
    {
        std::lock_guard<std::mutex> lk(m_job->lock);
        if (!m_job->nextDone) return;
        next = m_job->next; err = m_job->nextErr; ms = m_job->nextMs;
        m_job->next = nullptr;
    }
    // round 8: the quick graph that stays is the graph from here (its route arms by its own evidence)
    auto stays = [&] { if (g_routeHandoverFn) g_routeHandoverFn(m_core, nullptr); };
    if (!next) { m_quickPhase = false; stays(); Log("quick start: the full graph did not open (" + err + "): the quick graph stays"); return; }
    // round 8: the full graph takes the quick graph's route gate before its first frame, so it re-times from that frame
    // when the evidence already says so (the quick graph itself never armed the route)
    const int hr = g_routeHandoverFn ? g_routeHandoverFn(m_core, next) : PUSHCORE_ERROR;
    PushCoreSubmitTiming tt = t;
    const int r = m_api->submit2(next, m_upload.Get(), 0, pts, PUSHCORE_SUBMIT_DISCONTINUITY, &tt);
    if (r != PUSHCORE_OK) {
        Log(std::format("quick start: the full graph refused its first frame ({} {}): the quick graph stays", r, m_api->lastError(next)));
        CloseAsync(m_api, next, "the full graph");
        m_quickPhase = false;
        stays();
        return;
    }
    if (g_routeHandoverFn) Log(hr == PUSHCORE_OK ? "quick start: the held-frame route's gate goes from the quick graph to the full graph (see the engine log)" : std::format("quick start: pushcore_routeHandover -> {}: the full graph measures afresh", hr));
    m_oldCore = m_core; m_core = next;
    m_handoverPts = pts; m_discardUpTo = pts;
    // P289: the admission trace covers the quick start's overlap too (quick handover -> quick retire + 2 s), times from here
    { const int64_t qh = Qpc(); m_trQuick = true; m_trSwapQpc = qh; m_trHandoverQpc = qh; m_trEndQpc = 0; ++m_trSwapId; m_trSwapOpen = true; }
    MarkTeardown("quick handover (the quick graph steps aside)");   // P455
    { std::lock_guard<std::mutex> al(m_autoLock); m_runSettings = m_applied; }   // the full graph's (Auto waits during the quick phase)
    const PushCoreOutputInfo before = m_oi;
    m_oi = {};
    m_api->outputInfo(m_core, &m_oi);
    m_mult = m_oi.multiplier ? m_oi.multiplier : 1;
    Log(std::format("quick start: handover at pts {:.3f} s, {:.0f} ms after the quick graph took over ({:.0f} ms after the open started): {} (output {}x{}, x{}; quick graph {}x{} x{})",
        pts / 1e7, QpcMs(Qpc() - m_quickQpc), ms, m_oi.description, m_oi.width, m_oi.height, m_oi.multiplier, before.width, before.height, before.multiplier));
    SetStatus(L"active: " + Widen(m_oi.description));
    m_sizeAfterHandover = m_oi.width != before.width || m_oi.height != before.height;
}
// the quick graph after its last frame (the copier) or at a flush: closed on its own thread; Auto starts measuring now
void CPushMpcFilter::RetireOld(const char* why)
{
    if (!m_oldCore) return;
    PushCore* old = m_oldCore;
    m_oldCore = nullptr;   // m_discardUpTo stays: the full graph's copy of the handover frame may still come
    { std::lock_guard<std::mutex> sl(m_srvLock); m_srvs.clear(); }
    // kept, idle, until a quiet moment (pause, seek, stop) or until video memory runs short: tearing a VFG graph down
    // while another one plays stalls the GPU for one or two frames at 8x (CUDA frees wait for the device)
    if (m_retired) CloseAsync(m_api, m_retired, m_retiredSwapOld ? "the previous swap's old graph" : "the quick graph");
    m_retired = old;
    m_retiredSwapOld = m_swap;   // P302: a swap's old graph (the swap is still open here), or the quick graph
    m_quickPhase = false;
    { std::lock_guard<std::mutex> al(m_autoLock); m_autoTimings.clear(); m_graphGen++; m_graphQpc = Qpc(); }
    m_admGrace = 8;
    if (m_swap) {
        // P259: the old graph sent its last frame: the new graph's multiplier paces from here (its frames come only now:
        // the copier polls the old graph until it retires), and the FG admission starts as after a reload
        m_swap = false; SwapTraceEnd();
        m_holdsOnlyPending = false;   // P260: a holds-only change is in (the new graph runs them)
        m_mult = m_swapMult ? m_swapMult : 1;
        const int was = m_fgLevel.load();
        const pm::AdmNewGraph ng = pm::AdmissionNewGraph(was);
        Rung2NewGraph("swap retire", ng.level);   // P498 (c)
        m_admGrace = ng.grace; m_admHistN = ng.histN; m_admGood = ng.good;
        ++m_reloads;
        m_waitOutQpc = 0;
        Log(std::format("settings reloaded seamlessly ({}): the old graph retired {:.0f} ms after the swap started; {}; output {}x{} x{}{}", why, QpcMs(Qpc() - m_swapQpc),
            m_oi.description, m_oi.width, m_oi.height, m_oi.multiplier,
            was != ng.level && m_cfg.admission ? (ng.level == 0 ? "; FG admission: the new graph starts at full groups" : "; FG admission: the new graph starts at 2X midpoints") : ""));
        SetStatus(L"active: " + Widen(m_oi.description) + std::format(L" (settings reloaded {}x)", m_reloads));
        m_lateAdoptQpc = Qpc();   // Auto's "upgrade did not hold" window counts from the take-over, as for a late reload
        // P271: the native upscaler goes from the parked old graph to the new one (which opened on the stand-in when the
        // second NGX create was refused). Here (copier, or the flush / stop thread; never Receive) under m_coreLock: the
        // old graph sent its last frame and nothing closes it meanwhile. Once per swap
        HandOverVideoSr(old);
        // P291: the quick graph kept idle through the swap goes now, on its own thread (never this one), after the hand-over
        // P302: one graph per TakeAtRetire; an older one parked from an earlier swap (quiet mode) goes here too
        while (m_parkedQuick.Has()) {
            const bool older = m_parkedQuick.HasOlder();
            const char* name = older ? "an older parked graph (from an earlier swap)" : IdleGraphName(m_parkedSwapOld);
            PushCore* q = m_parkedQuick.TakeAtRetire(ParkedReleaseQuiet());
            if (!q) break;
            CloseAsync(m_api, q, "an idle graph (parked through the swap)");
            MarkTeardown("a parked idle graph is released after the retire");   // P455
            Log(std::format("parked graph released after the swap's retire: {} (kept idle through the swap{})", name, older ? "; release mode quiet" : ""));
        }
        if (m_parkedQuick.Has()) Log(std::format("parked graph stays parked after the swap's retire: {} (release mode quiet: it goes at the next quiet moment)", IdleGraphName(m_parkedSwapOld)));
        return;
    }
    Log(std::format("quick start: the quick graph retired ({}), {:.0f} ms after it took over", why, QpcMs(Qpc() - m_quickQpc)));
    // P289 (PushMpcAdmission.h AdmissionAtQuickRetire): the full graph starts at full groups, as after a swap's retire
    // (the quick start's grace of 8 windows above stays); one line when the level changes
    const pm::AdmQuickRetire qr = pm::AdmissionAtQuickRetire(m_cfg.admission, m_fgLevel.load(), m_admHistN, int(m_admGood));
    Rung2NewGraph("quick start retire", qr.level);   // P498 (c)
    m_admHistN = qr.histN; m_admGood = qr.good;
    if (qr.changed) Log(qr.line);
    SwapTraceEnd();   // P289: the quick start's trace span ends 2 s from here
}
// P271 (under m_coreLock, RetireOld's swap tail): release the native upscaler on the old graph, then upgrade the new graph
// to it (only after a release of 1). A missing export = not available: the new graph stays on the stand-in upscaler
void CPushMpcFilter::HandOverVideoSr(PushCore* old)
{
    const int64_t q0 = Qpc();
    const bool haveR = g_releaseSrFn != nullptr && old != nullptr;
    const bool haveU = g_upgradeSrFn != nullptr && m_core != nullptr && m_core != old;
    const int r = haveR ? SehVideoSr(g_releaseSrFn, old) : 0;
    const double msR = QpcMs(Qpc() - q0);
    const bool tryU = haveR && haveU;   // P273: also after a release of 0 / < 0 (a waiting new graph then creates its own live)
    const int u = tryU ? SehVideoSr(g_upgradeSrFn, m_core) : 0;
    const double msU = QpcMs(Qpc() - q0) - msR;
    Log(std::format("settings reload: native upscaler handed over to the new graph (release {}, upgrade {}) in {:.1f} + {:.1f} ms{}{}",
        haveR ? std::to_string(r) : std::string("n/a"), tryU ? std::to_string(u) : std::string("n/a"), msR, msU,
        !g_releaseSrFn || !g_upgradeSrFn ? " (this pushcore.dll has no hand-over export)" : "",
        haveR && r < 0 ? "; the release failed, no upgrade tried" : tryU && u < 0 ? "; the new graph stays on the stand-in upscaler" : ""));
}
// P259, copier (no lock held), after the live path said rebuild: the seamless swap when pm::reload::SwapVerdict allows it.
// The running graph gets its own settings back (the new ones went in for the live path) and plays on; the new graph opens
// on its own thread with the stream as opened and the new settings. The idle quick graph (if any) stays parked through
// the swap (P291, m_parkedQuick; it was closed on that thread first) and goes after the retire. true = started (no drain, no rebuild).
bool CPushMpcFilter::TryStartSwap(bool noSwap)
{
    pm::reload::SwapIn in;
    in.enabled = m_cfg.seamlessReload;
    in.legacy = LegacyMode();
    in.settingsOnly = m_settingsPending && !noSwap && g_reloadSerial == m_reloadSeen && !m_reloadWanted;
    PushCoreSettings ps;
    { std::lock_guard<std::mutex> lk(m_autoLock); ps = m_pending; }
    {
        std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
        in.haveCore = m_core && m_api && m_mode == Mode::Active && !m_faulted && m_haveRunSettings;
        in.busy = m_oldCore || m_swapJob || m_quickPhase;
    }
    UINT w = 0, h = 0; { std::lock_guard<std::mutex> lk(m_fmtLock); w = m_outFmt.w; h = m_outFmt.h; }
    in.needBytes = pm::reload::GraphVideoBytes(w, h, uint32_t(std::max<int>(int(ps.multiplier), 1)));
    {
        ComPtr<IDXGIDevice> dd; ComPtr<IDXGIAdapter> a; ComPtr<IDXGIAdapter3> a3; DXGI_QUERY_VIDEO_MEMORY_INFO mi = {};
        if (m_device && SUCCEEDED(m_device.As(&dd)) && SUCCEEDED(dd->GetAdapter(&a)) && SUCCEEDED(a.As(&a3)) && SUCCEEDED(a3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &mi))) {
            in.memoryKnown = true;
            in.roomBytes = mi.Budget > mi.CurrentUsage ? double(mi.Budget - mi.CurrentUsage) : 0.0;
        }
    }
    const pm::reload::SwapStep v = pm::reload::SwapVerdict(in);
    if (v != pm::reload::SwapStep::Swap) {
        if (v != pm::reload::SwapStep::Off && v != pm::reload::SwapStep::Legacy)
            Log(std::format("settings reload: no seamless swap ({}{}): the graph is rebuilt in place (the source frames meanwhile)", pm::reload::SwapWhy(v),
                v == pm::reload::SwapStep::NoMemory ? std::format("; {:.1f} GB free, {:.1f} GB needed", in.roomBytes / 1073741824.0, (in.needBytes + pm::reload::kSwapMarginBytes) / 1073741824.0) : std::string()));
        return false;
    }
    // P765 (orchestrator 12-06): a cost ask (or its pending bit) moved since Auto made this plan: the plan is dropped here, at the swap
    // start (no swap, no frame-rate rung, no hold); Auto's next tick plans under the ask and swaps once. true = handled (no drain, no reload)
    {
        int planAsk = 0; bool planPend = false; { std::lock_guard<std::mutex> lk(m_autoLock); planAsk = m_pendingLadAsk; planPend = m_pendingLadPend; }
        const pm::LadderWord lw = LadNow();
        if (pm::LadderSwapStartDrop(true, planAsk, planPend, lw.costAsk, lw.costPending)) {
            {
                std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
                if (m_core) m_api->setSettings(m_core, &m_runSettings);   // the running graph plays on as it was built
                std::lock_guard<std::mutex> al(m_autoLock);
                m_pending = m_runSettings; m_applied = m_runSettings; m_pendingLadCap = 0;
            }
            m_holdsOnlyPending = false;
            ++m_planDropSerial;   // before the pending flag clears (that lets Auto tick again)
            m_settingsPending = false;
            Log(std::format("FG ladder: the plan was made before the upscaler step's ask moved (ask {}{} -> {}{}): dropped at the swap start (no swap); Auto plans again under the ask [P765]",
                            planAsk, planPend ? " pending" : "", lw.costAsk, lw.costPending ? " pending" : ""));
            return true;
        }
    }
    auto job = std::make_shared<OpenJob>();
    bool parked = false;
    {
        std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
        // P291: the idle quick graph is parked, not closed: its close at the swap's start stalled the renderer's Deliver
        // 8-13 ms (P288 onset A, 6 of 6 runs); it is released after the swap's retire (RetireOld) or with the retired slot
        // P302 (P299 review 7): quiet mode: a graph still parked from the previous swap is kept (released at this swap's
        // retire), not closed here at the swap's start
        const bool hadParked = m_parkedQuick.Has(), wasSwapOld = m_retiredSwapOld, moving = m_retired != nullptr;
        if (PushCore* prev = m_parkedQuick.Park(m_retired, ParkedReleaseQuiet())) {
            CloseAsync(m_api, prev, "an idle graph (parked before)");
            Log("settings reload: an idle graph parked before is released at the swap's start (not expected)");
        }
        if (moving) {
            if (hadParked && m_parkedQuick.HasOlder())
                Log("settings reload: release mode quiet: the graph parked through the previous swap stays parked through this one; it goes at this swap's retire (not at its start)");
            m_parkedSwapOld = wasSwapOld;
            m_retiredSwapOld = false;
        }
        parked = m_parkedQuick.Has();
        m_api->setSettings(m_core, &m_runSettings);   // the running graph plays on as it was built
        m_swapJob = job; m_swap = true; m_swapPs = ps; m_swapQpc = Qpc(); m_quickQpc = m_swapQpc;
        m_admSwapLogs = 0; m_admSwapWins = 0; m_admSwapLate = 0;   // P278: the swap's excuse counts start again
        m_trQuick = false; m_trSwapQpc = m_swapQpc; m_trHandoverQpc = 0; m_trEndQpc = 0; ++m_trSwapId; m_trSwapOpen = true;   // P282: trace only
        m_quickPhase = true;   // Auto and further reloads wait until the new graph took over (as at the quick start)
    }
    m_settingsPending = false;
    // P302 (P299 review 6c): the release mode only when something is parked
    if (parked) Log(std::format("settings reload: parked graph release mode: {}", ParkedReleaseQuiet() ? "quiet (only at pause, seek, file close, low video memory or device loss)" : "retire (right after the swap's retire)"));
    Log(std::format("settings reload: seamless swap: the running graph keeps playing while a new graph opens beside it ({:.1f} GB free, {:.1f} GB needed){}",
        in.roomBytes / 1073741824.0, (in.needBytes + pm::reload::kSwapMarginBytes) / 1073741824.0,
        !parked ? std::string() : std::format("; the idle {} stays parked through the swap (its video memory stays in use until the old graph's retire; the free figure already counts it)",
                                              m_parkedSwapOld ? "previous swap's old graph" : "quick graph")));
    const PushCoreApi* api = m_api;
    ComPtr<ID3D11Device> dev = m_device;
    const Config cfg = m_cfg;
    const Runtime rt = m_rt;
    const PushCoreStreamInfo si = m_si;
    fs::Detach([job, api, dev, cfg, rt, si, ps] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const int64_t q0 = Qpc();
        bool stop = false;
        { std::lock_guard<std::mutex> lk(job->lock); stop = job->abandoned; }
        PushCore* core = nullptr;
        std::string err;
        if (!stop) {
            PushCoreConfig pc = {};
            pc.structSize = sizeof(pc); pc.abiVersion = PUSHCORE_ABI_VERSION;
            pc.pushfpsDir = rt.root.c_str(); pc.logFile = EngineLogFile().c_str();
            pc.dataDir = L"";
            pc.shaderDir = rt.shaderDir.empty() ? nullptr : rt.shaderDir.c_str();
            pc.settings = &ps;
            pc.sr = pc.fg = pc.multiplier = pc.vfgQuality = -1;
            pc.flags = cfg.warmCache ? 0 : PUSHCORE_FLAG_NO_WARM_CACHE;
            char eb[1024] = {};
            // P273: the swap's graph takes over the running graph's native upscaler at the retire instead of creating its own
            // (a second create froze the running graph ~0.8 s); the flag holds for this thread's open only
            if (g_shareSrFn && g_releaseSrFn && g_upgradeSrFn) SehShareSr(1);
            // P290: the swap's graph warms up light (seed group only) next to the playing graph; thread-local like the above
            if (g_swapOpenFn) SehSwapOpen(1);
            core = SehOpen(api, &pc, &si, dev.Get(), eb, sizeof(eb));
            if (g_swapOpenFn) SehSwapOpen(0);
            if (g_shareSrFn && g_releaseSrFn && g_upgradeSrFn) SehShareSr(0);
            if (!core) err = eb[0] ? eb : "pushcore_open failed";
        }
        const double ms = QpcMs(Qpc() - q0);
        bool abandoned = false;
        {
            std::lock_guard<std::mutex> lk(job->lock);
            abandoned = job->abandoned;
            if (!abandoned) { job->api = api; job->core = core; job->err = err; job->ms = ms; }
            job->done = true;
        }
        if (abandoned && core) SehClose(api, core);
        Log(std::format("settings reload: the swap's new graph {} after {:.0f} ms{}{}", stop ? "was not opened (abandoned before the open)" : core ? "opened" : "did not open", ms,
            err.empty() ? "" : ": " + err,
            abandoned && core ? " (abandoned meanwhile: closed by its thread)" : ""));
        CoUninitialize();
    });
    return true;
}
// P259, Receive (under m_coreLock, right after source frame pts went into the running graph): the swap's handover, as the
// quick start's TryHandover: the new graph gets the same source frame as its first one (its own output for it is dropped),
// the old graph delivers up to and including that real frame, then retires (RetireOld: idle, closed at a quiet moment or
// when video memory runs short; never on this thread). Pts never change, no frame is repeated or skipped. Anything that
// does not fit (no graph, another output format, a refused first frame, 20 s without an open) goes back to the rebuild.
void CPushMpcFilter::TrySwapHandover(REFERENCE_TIME pts, const PushCoreSubmitTiming& t)
{
    PushCore* next = nullptr; std::string err; double ms = 0;
    bool done = false;
    {
        std::lock_guard<std::mutex> lk(m_swapJob->lock);
        done = m_swapJob->done;
        if (done) { next = m_swapJob->core; err = m_swapJob->err; ms = m_swapJob->ms; m_swapJob->core = nullptr; }
    }
    if (!done) {
        if (QpcMs(Qpc() - m_swapQpc) > 20000.0) AbandonSwap("the new graph did not open within 20 s", true);
        return;
    }
    auto fail = [&](const std::string& why) {
        if (next) CloseAsync(m_api, next, "the swap's new graph (not taken over)");
        next = nullptr;
        Log("settings reload: seamless swap not made (" + why + ")");
        AbandonSwap("not made", true);
    };
    if (!next) { fail(err.empty() ? "the new graph did not open" : "the new graph did not open: " + err); return; }
    PushCoreOutputInfo noi = {};
    if (m_api->outputInfo(next, &noi) != PUSHCORE_OK) { fail("no output info from the new graph"); return; }
    if (noi.dxgiFormat != m_oi.dxgiFormat || noi.hdrOutput != m_oi.hdrOutput) {
        fail(std::format("the new graph's output format differs: {} HDR {} (running {} HDR {})", noi.dxgiFormat, noi.hdrOutput, m_oi.dxgiFormat, m_oi.hdrOutput));
        return;
    }
    PushCoreSubmitTiming tt = t;
    // P278: the new graph starts at its own level (PushMpcAdmission.h AdmissionNewGraph: full groups) from its first frame,
    // not at the old graph's level until the retire (P275: a level-1 handover kept 2X midpoints queued past the retire);
    // RetireOld then finds the level already set (no second line) and gives the new graph its grace windows as before
    // P282: the decision is PushMpcAdmission.h AdmissionAtHandover (moved there unchanged, so auto_test drives it)
    const int levelWas = m_fgLevel.load();
    const pm::AdmHandover ho = pm::AdmissionAtHandover(m_cfg.admission, levelWas);
    if (ho.submitLevel >= 0) tt.fgLevel = ho.submitLevel;
    if (tt.fgLevel == 3) tt.fgLevel = 0;   // P498 (c): the new graph starts on the normal model (rung 2 cleared below)
    const int r = m_api->submit2(next, m_upload.Get(), 0, pts, PUSHCORE_SUBMIT_DISCONTINUITY, &tt);
    if (r != PUSHCORE_OK) { fail(std::format("the new graph refused its first frame: {} {}", r, m_api->lastError(next))); return; }
    Rung2NewGraph("handover", ho.submitLevel);   // P659: the level the handover decided, in the same atomic step (-1 = admission off: kept)
    if (ho.changed) {
        // P659: the level was stored by Rung2NewGraph above
        Log(ho.line);
    }
    m_trHandoverQpc = Qpc();   // P282: trace only (the trace's phase)
    m_swapJob.reset();
    m_oldCore = m_core; m_core = next;
    m_handoverPts = pts; m_discardUpTo = pts;
    // P260: the old graph gets no further source frame, so what its held-frame route still queues (possibly this frame)
    // goes to its graph now (pushcore_drain, as before a tear-down reload); the copier repeats it until the old graph retires
    m_swapDrainErrLogged = false;
    SwapDrainOld();
    m_runSettings = m_swapPs;
    m_swapMult = noi.multiplier ? noi.multiplier : 1;
    const PushCoreOutputInfo before = m_oi;
    m_oi = noi;   // m_mult stays the old graph's until its last frame went out (RetireOld)
    Log(std::format("settings reload: swap handover at pts {:.3f} s, {:.0f} ms after the swap started (open {:.0f} ms): {} (output {}x{} x{}; old graph {}x{} x{}); the held-frame route of the new graph measures afresh",
        pts / 1e7, QpcMs(Qpc() - m_swapQpc), ms, m_oi.description, m_oi.width, m_oi.height, m_oi.multiplier, before.width, before.height, before.multiplier));
    m_sizeAfterHandover = m_oi.width != before.width || m_oi.height != before.height;
}
// P259 (under m_coreLock): the swap ends without a handover: the new graph is closed on its own thread (or by its open
// thread when the open still runs); retry = the settings go the tear-down way once (the copier drains and rebuilds)
void CPushMpcFilter::AbandonSwap(const char* why, bool retry)
{
    if (!m_swapJob) return;
    {
        std::lock_guard<std::mutex> lk(m_swapJob->lock);
        if (!m_swapJob->done) m_swapJob->abandoned = true;   // its thread closes what it opens
        else if (m_swapJob->core) { CloseAsync(m_api, m_swapJob->core, "the swap's new graph (abandoned)"); m_swapJob->core = nullptr; }
    }
    m_swapJob.reset();
    if (!m_oldCore) { m_swap = false; SwapTraceEnd(); m_quickPhase = false; }
    // P291: no retire follows: the parked quick graph goes back to the retired slot (closed at the next quiet moment, or
    // first on a rebuild's thread, DoReload); should that slot be taken, it is closed on its own thread
    { const bool back = m_parkedQuick.core && !m_retired; const bool so = m_parkedSwapOld;   // P302: one graph per Unpark
      while (PushCore* q = m_parkedQuick.Unpark(m_retired)) CloseAsync(m_api, q, "an idle graph (parked through the swap)");
      if (back) m_retiredSwapOld = so; }
    Log(std::format("settings reload: seamless swap abandoned ({}){}", why, retry ? ": the graph is rebuilt in place instead" : ""));
    // retry: a holds-only change keeps m_holdsOnlyPending, so DrainBeforeReload keeps the holds as they run (HoldsSwapRefused)
    if (retry) { m_noSwapOnce = true; m_settingsPending = true; SetEvent(m_hSubmit); }
    else m_holdsOnlyPending = false;
}
void CPushMpcFilter::DrainCore(bool flush)
{
    std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
    if (m_oldCore) {
        // a flush during the handover: the quick graph's remaining frames go, and so does the quick graph
        PushCoreFrame of[16]; uint32_t on = 0;
        while (m_api->poll(m_oldCore, of, 16, &on, 0) == PUSHCORE_OK && on) { for (uint32_t i = 0; i < on; i++) m_api->presented(m_oldCore, of[i].lease, nullptr); on = 0; }
        RetireOld("flush");
    }
    m_discardUpTo = INT64_MIN;   // a flush: nothing of the full graph is held back any more (the next pts may be earlier)
    m_waitOutQpc = 0;
    CloseRetired("seek");
    if (!m_core || m_faulted) return;
    PushCoreFrame fr[16]; uint32_t n = 0;
    int dropped = 0;
    while (m_api->poll(m_core, fr, 16, &n, 0) == PUSHCORE_OK && n) { for (uint32_t i = 0; i < n; i++) m_api->presented(m_core, fr[i].lease, nullptr); dropped += n; n = 0; }
    if (flush) {
        const int r = m_api->flush(m_core);
        if (r != PUSHCORE_OK) Log(std::format("pushcore flush -> {} {}", r, m_api->lastError(m_core)));
    }
    if (dropped) Log(std::format("drained {} pushcore frames", dropped));
}
void CPushMpcFilter::CloseCore()
{
    // m_late is the copier's: touched here only once it was joined; while it runs, the veto makes it give the late reload up
    if (!m_threadsRunning) ReleaseLate(); else m_veto.Bump();
    bool quickPending = false;
    if (m_job) {
        std::lock_guard<std::mutex> lk(m_job->lock);
        if (!m_job->done) {
            m_job->abandoned = true; // never wait for an open: its thread closes what it opened
            Log(std::format("pushcore open still running ({:.0f} ms): abandoned, the close does not wait for it", QpcMs(Qpc() - m_openQpc)));
        } else if (m_job->core) {
            std::lock_guard<std::mutex> l2(m_coreLock);
            if (!m_core) { m_api = m_job->api; m_core = m_job->core; }
            m_job->core = nullptr;
        }
        if (m_job->done && m_job->quick) {
            // fast start: the full graph still opening is closed by its thread; one that opened but never took over, here
            if (!m_job->nextDone) { m_job->abandoned = true; Log("quick start: the full graph is still opening: abandoned, its thread closes it"); }
            else if (m_job->next) { CloseAsync(m_job->api, m_job->next, "the full graph (never took over)"); m_job->next = nullptr; }
            quickPending = !m_job->nextDone;
        }
    }
    m_job.reset();
    {
        std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
        // P259: a swap's new graph still opening is closed by its thread (the running graph then closes on its own thread
        // too, below: its close would wait for that build); one that opened but never took over closes here
        bool swapPending = false;
        if (m_swapJob) { { std::lock_guard<std::mutex> jl(m_swapJob->lock); swapPending = !m_swapJob->done; } AbandonSwap("the file closes", false); }
        m_swap = false; SwapTraceEnd();
        if (m_oldCore) { PushCore* o = m_oldCore; m_oldCore = nullptr; CloseAsync(m_api, o, "the quick graph"); }
        CloseRetired("the file closes");
        m_quickPhase = false; m_discardUpTo = INT64_MIN;
        // the quick graph while the full one still builds: pushcore_close would wait for that build (one graph build at a
        // time in a process), so it closes on its own thread and the player never waits for it
        if ((quickPending || swapPending) && m_core) { CloseAsync(m_api, m_core, swapPending ? "pushcore (a swap's new graph was still opening)" : "the quick graph"); m_core = nullptr; }
    }
    if (!LegacyMode() && m_cfg.warmCache && m_haveChoice) {
        bool have = false;
        { std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__); have = m_core != nullptr; }
        if (have) {   // F8 (round 2): this graph's NGX key is the one the warm core keeps after the close
            PushCoreSettings a; { std::lock_guard<std::mutex> al(m_autoLock); a = m_applied; }
            std::lock_guard<std::mutex> nl(g_ngxLock); g_lastNgx = NgxKeyOf(a); g_haveNgx = true;
        }
    }
    // An abandoned reload still runs (pushcore stuck), or a close started above / earlier outlives 5 s: either may hold
    // pushcore's graph lock for a long time, so the player does not wait for this close either (F-T1). Otherwise the
    // close is synchronous, as before (the warm NGX cache is free again for the next file's open).
    bool detach = false;
    { bool have = false; { std::lock_guard<std::mutex> l0(m_coreLock); have = m_core != nullptr; }
      if (have) detach = pm::reload::Busy().Reloads() > 0 || !pm::reload::Busy().WaitNoClose(5000.0); }
    std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
    if (m_core && detach) {
        Log(std::format("pushcore closes on its own thread ({} close(s), {} reload(s) still running)", pm::reload::Busy().Closes(), pm::reload::Busy().Reloads()));
        CloseAsync(m_api, m_core, "pushcore");
        m_core = nullptr;
    }
    if (m_core) { const int64_t q0 = Qpc(); SehClose(m_api, m_core); m_core = nullptr; Log(std::format("pushcore closed in {:.0f} ms", QpcMs(Qpc() - q0))); }
    { std::lock_guard<std::mutex> l2(m_srvLock); m_srvs.clear(); }
}
// Changes the output SIZE for the next samples (dynamic media type change on the sample), never the format: the format
// is chosen at connect time (a runtime switch from BGRA to NV12 D3D11 samples crashed stock MPC-VR 2638). The
// downstream pin is asked first (QueryAccept); refused: frames are drawn scaled into the current size. In MPC-VR a
// same-format size change goes PrepareReceive -> SetMediaType -> InitMediaType (source texture / VP re-created for the
// new size), then CopySample copies the new size from our texture (BGRA: CopySubresourceRegion on the shader path;
// Y410/P010: its D3D11 VP input view on our texture).
void CPushMpcFilter::RequestOutFmt(const OutFmt& want, const char* why)
{
    OutFmt cur;
    { std::lock_guard<std::mutex> lk(m_fmtLock); cur = m_outFmt; }
    if (want == cur) return;
    if (want.fmt != cur.fmt) { Log(std::format("output change to {} not made (only the size changes at run time): kept {}", want.Str(), cur.Str())); return; }
    CMediaType mt;
    BuildMediaType(want, &mt);
    IPin* peer = m_pOutput->GetConnected();
    const HRESULT hr = peer ? peer->QueryAccept(&mt) : E_FAIL;
    Log(std::format("output change {} -> {} ({}): downstream QueryAccept -> 0x{:08X}", cur.Str(), want.Str(), why, uint32_t(hr)));
    if (hr == S_OK) {
        std::lock_guard<std::mutex> lk(m_fmtLock);
        m_outFmt = want;
        return;
    }
    if (want.fmt == cur.fmt) Log("output size kept: frames are scaled into the connected size");
}
bool CPushMpcFilter::TryActivate(REFERENCE_TIME pts)
{
    std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
    if (!m_core) return false;
    m_oi = {};
    m_api->outputInfo(m_core, &m_oi);
    m_mult = m_oi.multiplier ? m_oi.multiplier : 1;
    m_activeQpc = Qpc();
    { std::lock_guard<std::mutex> ol(m_osdLock); m_osdText.clear(); m_osdKey.clear(); m_osdSegs.clear(); ++m_osdSerial; }   // the status thread composes this session's lines (P814b: no previous file's box)
    OsdBrief();
    { std::lock_guard<std::mutex> al(m_autoLock); m_graphQpc = m_activeQpc; m_autoTimings.clear(); }
    m_coreDisc = true;
    Log(std::format("pushcore ACTIVE{} at input frame {} (pts {:.3f} s) {:.0f} ms after the open started: {} (output {}x{} format {}, x{}, HDR in {} out {})",
        m_quickPhase ? " (quick graph; the full graph follows)" : "", m_inFrames, pts / 1e7, QpcMs(m_activeQpc - m_openQpc), m_oi.description, m_oi.width, m_oi.height, m_oi.dxgiFormat, m_oi.multiplier, m_oi.hdrInput, m_oi.hdrOutput));
    SetStatus(L"active: " + Widen(m_oi.description));
    return true;
}
uint32_t CPushMpcFilter::Fallback(const std::wstring& why)
{
    const uint32_t g = m_veto.Bump();   // a late reload is not taken over after this (also when already on the source frames)
    if (m_mode == Mode::PassD3D) return g;
    // The established output type is kept: the source frames are converted into it on our device (as during the
    // warm-up). A live switch to NV12 D3D11 samples is NOT done: stock MPC-VR 2638 crashed on it (access violation in
    // d3d11.dll under its D3D11 VP input setup, 2026-11-22 19:46, pid 71616), although its QueryAccept said S_OK.
    LogW(L"runtime fallback: no PushFPS, the source frames are converted into the current output type: " + why);
    m_mode = Mode::PassD3D;
    SetStatus(L"no PushFPS (source frames converted by the filter, at the source rate): " + why);
    return g;
}
bool CPushMpcFilter::DeviceGone()
{
    return m_device && FAILED(m_device->GetDeviceRemovedReason());
}
// where: 1 = pushcore reported it, 2 = our device (shared with MPC-VR) is gone
void CPushMpcFilter::DeviceLost(int where, const std::string& what)
{
    m_veto.Bump();
    if (m_deviceLostSeen.exchange(true)) return;   // a late reload (m_late) is not adopted after this (AdoptLate), released at the stop
    const bool gone = where == 2 || DeviceGone();
    Log(std::format("device lost ({}); the shared D3D11 device {}", what, gone ? "is gone: MPC-HC is asked to reopen the file" : "still works: source format"));
    m_faulted = true;
    {
        std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
        if (m_oldCore) { SehClose(m_api, m_oldCore); m_oldCore = nullptr; }
        if (m_retired) { SehClose(m_api, m_retired); m_retired = nullptr; }
        while (PushCore* q = m_parkedQuick.Take()) SehClose(m_api, q);   // P291 (P302: each parked one)
        m_retiredSwapOld = false;
        AbandonSwap("device lost", false); m_swap = false; SwapTraceEnd();
        m_quickPhase = false;
        if (m_core) { SehClose(m_api, m_core); m_core = nullptr; }
    }
    if (gone) {
        SetStatus(L"stopped: the GPU device was lost; the file is reopened");
        if (!(m_cfg.reopenOnLost && RequestReopen())) NotifyEvent(EC_ERRORABORT, DXGI_ERROR_DEVICE_REMOVED, 0);
    } else {
        Fallback(L"GPU device lost in pushcore (" + Widen(what) + L")");
    }
}
bool CPushMpcFilter::RequestReopen()
{
    static std::mutex s_lock;
    static std::deque<ULONGLONG> s_times;
    {
        std::lock_guard<std::mutex> lk(s_lock);
        const ULONGLONG now = GetTickCount64();
        while (!s_times.empty() && now - s_times.front() > 120000) s_times.pop_front();
        if (s_times.size() >= 2) { Log("not reopening again (2 reopens in the last 2 minutes)"); return false; }
        s_times.push_back(now);
    }
    const std::string host = Narrow(pm::HostName());
    if (!pm::HostCanReopen(pm::HostPlayer())) { Log(std::format("{} has no known reopen command: the file is not reopened", host)); return false; }
    const HWND wnd = pm::PlayerWindow();
    if (!wnd) { Log(std::format("no {} main window found to reopen the file", host)); return false; }
    const BOOL ok = PostMessageW(wnd, WM_COMMAND, 976 /* ID_FILE_REOPEN (MPC-HC and MPC-BE) */, 0);
    Log(std::format("asked {} to reopen the file (WM_COMMAND 976: {})", host, ok ? "posted" : "failed"));
    return !!ok;
}

// ------------------------------------------------------------------------------------------------ Receive (streaming thread)
HRESULT CPushMpcFilter::PassSysmem(IMediaSample* pIn)
{
    IMediaSample* out = nullptr;
    REFERENCE_TIME t0 = 0, t1 = 0;
    const bool timed = SUCCEEDED(pIn->GetTime(&t0, &t1));
    HRESULT hr = m_pOutput->GetDeliveryBuffer(&out, timed ? &t0 : nullptr, timed ? &t1 : nullptr, 0);
    if (FAILED(hr) || !out) return S_OK; // stopping or flushing
    AM_MEDIA_TYPE* omt = nullptr;
    if (out->GetMediaType(&omt) == S_OK && omt) {
        // the renderer asked for another stride (MPC-VR's CalcImageSize / QueryAccept)
        BITMAPINFOHEADER b; REFERENCE_TIME a; DWORD c, il, ax, ay;
        if (ParseVideo(omt, b, a, c, il, ax, ay)) {
            m_outStride = PassStride(UINT(b.biWidth));
            Out()->SetMt(CMediaType(*omt));
            Log(std::format("pass-through: downstream stride now {} bytes", m_outStride));
        }
        DeleteMediaType(omt);
    }
    BYTE *src = nullptr, *dst = nullptr;
    pIn->GetPointer(&src); out->GetPointer(&dst);
    const UINT rows = m_inH * 3 / 2, rowBytes = m_inW * (m_inP010 ? 2 : 1);
    if (m_passConv != pm::pass::Conv::None) {
        // the renderer takes YUY2 / RGB32 only: converted on the CPU (the matrix from the stream's colour description,
        // else BT.709 from 720 lines up)
        const long need = long(m_outStride) * long(m_inH);
        if (src && dst && out->GetSize() >= need && pIn->GetActualDataLength() >= long(m_inStride * rows)) {
            if (m_passConv == pm::pass::Conv::Yuy2) pm::pass::ToYuy2(src, m_inStride, int(m_inW), int(m_inH), m_inP010, dst, m_outStride);
            else {
                DXVA2_ExtendedFormat ex; ex.value = m_inCtrl;
                const bool bt709 = (m_inCtrl & AMCONTROL_COLORINFO_PRESENT) && ex.VideoTransferMatrix != DXVA2_VideoTransferMatrix_Unknown
                    ? ex.VideoTransferMatrix == DXVA2_VideoTransferMatrix_BT709 : m_inH >= 720;
                pm::pass::ToRgb32(src, m_inStride, int(m_inW), int(m_inH), m_inP010, bt709, dst, m_outStride);
            }
            out->SetActualDataLength(need);
        }
        m_passMtPending = false;   // the converted type stays (a colour change is not passed on)
    } else {
    const long need = long(m_outStride) * long(rows);
    if (src && dst && out->GetSize() >= need && pIn->GetActualDataLength() >= long(m_inStride * rows)) {
        if (m_outStride == m_inStride) memcpy(dst, src, size_t(m_inStride) * rows);
        else for (UINT y = 0; y < rows; y++) memcpy(dst + size_t(y) * m_outStride, src + size_t(y) * m_inStride, std::min(rowBytes, m_outStride));
        out->SetActualDataLength(need);
    }
    }
    if (m_passMtPending) {
        // the upstream type changed (colour description): passed on, with the stride the downstream buffers have
        m_passMtPending = false;
        CMediaType mt(m_inMt);
        BITMAPINFOHEADER* bih = mt.formattype == FORMAT_VideoInfo2 ? &((VIDEOINFOHEADER2*)mt.pbFormat)->bmiHeader
            : mt.formattype == FORMAT_VideoInfo ? &((VIDEOINFOHEADER*)mt.pbFormat)->bmiHeader : nullptr;
        if (bih) bih->biWidth = LONG(m_outStride / (m_inP010 ? 2 : 1));
        IPin* peer = m_pOutput->GetConnected();
        const HRESULT qa = peer ? peer->QueryAccept(&mt) : E_FAIL;
        Log(std::format("pass-through: upstream type change passed on: downstream QueryAccept -> 0x{:08X}", uint32_t(qa)));
        if (qa == S_OK) { out->SetMediaType(&mt); Out()->SetMt(mt); }
    }
    if (timed) out->SetTime(&t0, &t1); else out->SetTime(nullptr, nullptr);
    REFERENCE_TIME m0, m1;
    if (SUCCEEDED(pIn->GetMediaTime(&m0, &m1))) out->SetMediaTime(&m0, &m1);
    out->SetSyncPoint(pIn->IsSyncPoint() == S_OK);
    out->SetDiscontinuity(pIn->IsDiscontinuity() == S_OK);
    out->SetPreroll(pIn->IsPreroll() == S_OK);
    // side data (HDR, Dolby Vision) goes along when the downstream sample can hold it
    ComPtr<IMediaSideData> sIn, sOut;
    if (SUCCEEDED(pIn->QueryInterface(__uuidof(IMediaSideData), (void**)&sIn)) && SUCCEEDED(out->QueryInterface(__uuidof(IMediaSideData), (void**)&sOut))) {
        for (const GUID* g : kSideGuids) { const BYTE* p = nullptr; size_t n = 0; if (SUCCEEDED(sIn->GetSideData(*g, &p, &n)) && p && n) sOut->SetSideData(*g, p, n); }
    }
    hr = m_pOutput->Deliver(out);
    out->Release();
    m_delivered++;
    return hr;
}

HRESULT CPushMpcFilter::Receive(IMediaSample* pIn)
{
    ++m_segSamples;
    if (m_flushing || m_stopReq) return S_OK;
    AM_MEDIA_TYPE* pmt = nullptr;
    if (pIn->GetMediaType(&pmt) == S_OK && pmt) {
        // LAV attaches its final type to the first sample: the stride, and the colour description it found in the
        // bitstream (HDR10/HLG transfer, BT.2020)
        BITMAPINFOHEADER bih; REFERENCE_TIME a; DWORD c, il, ax, ay; RECT rs;
        if (ParseVideo(pmt, bih, a, c, il, ax, ay, &rs) && bih.biWidth > 0) {
            m_inStride = UINT(bih.biWidth) * (m_inP010 ? 2 : 1);
            const DWORD ctrl = (c & AMCONTROL_COLORINFO_PRESENT) ? c : 0;
            const bool wasHdr = InputHdr();
            m_inMt = *pmt;
            if (a > 0) m_atpf = a;
            if (ax && ay) { m_inArX = ax; m_inArY = ay; }
            DXVA2_ExtendedFormat ex; ex.value = ctrl;
            Log(std::format("input sample media type change: stride {}, colour {} (range {} matrix {} primaries {} transfer {})", m_inStride,
                ctrl ? "present" : "absent", (int)ex.NominalRange, (int)ex.VideoTransferMatrix, (int)ex.VideoPrimaries, (int)ex.VideoTransferFunction));
            if (ctrl != m_inCtrl) {
                m_inCtrl = ctrl;
                if (m_mode == Mode::PassSys) m_passMtPending = true;
                if (m_mode == Mode::Warmup && m_openStarted && wasHdr != InputHdr()) {
                    // an open started from the connection's type (no colour info) is for the wrong signal: abandoned,
                    // and opened again from this type (HDR waits for the side data below)
                    CloseCore();
                    m_openStarted = false;
                    Log("the early open was for an SDR stream: abandoned, opened again for the new colour description");
                }
                if (m_mode == Mode::Warmup || m_mode == Mode::Active) {
                    // the output format stays the connected one (no runtime format change into MPC-VR): an HDR stream
                    // in an SDR connection is tone-mapped by PushFPS, an SDR stream in an HDR10 one is put into PQ BT.2020
                    OutFmt cur;
                    { std::lock_guard<std::mutex> lk(m_fmtLock); cur = m_outFmt; }
                    if (InputHdr() != IsHdrFmt(cur.fmt))
                        Log(std::format("the stream is {} but the connection is {}: kept; {}", InputHdr() ? "HDR" : "SDR", cur.Str(),
                            InputHdr() ? "PushFPS tone-maps it to SDR" : "the SDR picture is carried as PQ BT.2020 (SDR white 203 cd/m2)"));
                }
                if (m_mode == Mode::Warmup && !InputHdr()) StartOpen(nullptr);
            }
        }
        DeleteMediaType(pmt);
    }
    // the input samples are recycled by LAV: their side data is cleared once this frame is done
    struct ClearSideOnExit {
        IMediaSample* s;
        ~ClearSideOnExit() { ComPtr<IPushMpcSideClear> c; if (SUCCEEDED(s->QueryInterface(__uuidof(IPushMpcSideClear), (void**)&c))) c->ClearSide(); }
    } clearSide{ pIn };
    m_inFrames++;
    if (m_mode == Mode::PassSys) return PassSysmem(pIn);

    REFERENCE_TIME rtStart = 0, rtStop = 0;
    const bool timed = SUCCEEDED(pIn->GetTime(&rtStart, &rtStop));
    if (!timed) rtStart = m_lastInPts + m_atpf;
    m_lastInPts = rtStart;
    if (timed) TrackPts(rtStart, pIn->IsDiscontinuity() == S_OK);
    if (m_openDeferred && !m_openStarted && m_mode == Mode::Warmup && (m_baseStepMs.load() > 0 || QpcMs(Qpc() - m_deferQpc) >= 700.0)) {
        Log(std::format("deferred open starts {:.0f} ms later: {}", QpcMs(Qpc() - m_deferQpc),
            m_baseStepMs.load() > 0 ? std::format("{:.3f} fps measured", SourceInfo().fps) : std::string("no timestamps yet (700 ms), the media type's rate is used")));
        StartOpen(nullptr);
    }
    if (!m_ilDecided) CheckInterlace(pIn);
    MeasureContent(pIn, rtStart, pIn->IsDiscontinuity() == S_OK);

    if (!m_sideChecked) {
        m_sideChecked = true;
        SideData all; all.CopyFrom(pIn, true);
        m_hdrSide.CopyFrom(pIn, false);
        Log(std::format("first sample: side data {}{}{}{}", all.m.empty() ? "none" : "", all.m.count(IID_MediaSideDataHDR) ? "HDR mastering " : "",
            all.m.count(IID_MediaSideDataHDR10Plus) ? "HDR10+ " : "", all.m.count(IID_MediaSideDataDOVIMetadataV2) ? "Dolby Vision RPU" : ""));
        if (all.m.count(IID_MediaSideDataDOVIMetadataV2) || all.m.count(IID_MediaSideDataDOVIRPU)) {
            if (m_dvP5 || !InputHdr()) {
                // Profile 5 (IPT-PQ-C2 base, no HDR10 picture): converted per frame by pushcore from the RPU, as
                // PushFPS's own player does, then processed as HDR10 into the connection made at connect time.
                if (!m_dvP5 && CoreSupportsDvP5()) {
                    m_dvP5 = true;
                    const bool restart = m_openStarted;
                    SetDvP5Colour();
                    if (restart) { CloseCore(); m_openStarted = false; }
                    Log(std::format("Dolby Vision profile 5 found at the first sample: converted by pushcore into the connected {}{}", m_outFmt.Str(),
                        restart ? "; the early open (SDR) was abandoned" : ""));
                } else if (!m_dvP5) {
                    Fallback(L"Dolby Vision profile 5 found at the first sample and this pushcore.dll has no profile 5 conversion: "
                             L"shown converted as plain YCbCr (wrong colours)");
                }
                if (m_dvP5) {
                    SideData p5 = all;
                    ToP5Output(p5);
                    if (!m_hdrSide.m.count(IID_MediaSideDataHDR) && p5.m.count(IID_MediaSideDataHDR)) {
                        m_hdrSide.m[IID_MediaSideDataHDR] = p5.m[IID_MediaSideDataHDR];
                        if (p5.m.count(IID_MediaSideDataHDRContentLightLevel)) m_hdrSide.m[IID_MediaSideDataHDRContentLightLevel] = p5.m[IID_MediaSideDataHDRContentLightLevel];
                        Log("HDR10 static metadata taken from the RPU's level 6");
                    }
                }
            } else {
                // Profile 8.1 / 7 (HDR10 base layer): processed as HDR10; the RPU goes on every output sample (a
                // generated frame carries its real frame's), so MPC-VR's own Dolby Vision handling (reshaping, L1/L2
                // trims, with "prefer Dolby Vision") applies to the processed frames as it would to the decoded ones;
                // without "prefer Dolby Vision" MPC-VR plays the HDR10 base with its static metadata, as stock does.
                // Profile 8.4 (HLG base): pushcore turns the HLG picture into HDR10 PQ, which the RPU does not describe:
                // it is removed from those output samples (pm::DvRpuRule in the copier).
                DXVA2_ExtendedFormat exb; exb.value = m_inCtrl;
                Log(exb.VideoTransferFunction == kTransHLG
                    ? "Dolby Vision RPU with an HLG base layer: processed as HDR10 (HLG converted to PQ), the RPU is removed from the HDR10 output samples"
                    : "Dolby Vision RPU with an HDR10 base layer: processed as HDR10, the RPU is passed on every sample");
            }
        }
        if (m_mode == Mode::Warmup && InputHdr()) StartOpen(pIn);
    } else {
        // HDR10 static metadata may arrive later or change: the latest goes on the processed samples
        SideData hs; hs.CopyFrom(pIn, false);
        if (!hs.m.empty() && hs.m != m_hdrSide.m) { m_hdrSide = hs; Log("HDR side data updated from the source"); }
    }
    if (m_dvP5) {
        // this frame's conversion (pushcore gets it with the submit; the warm-up shaders use it too)
        m_dvCur = DvOf(pIn);
        if ((!m_dvCur.active || !m_dvCur.usable) && m_dvLastGood.active && m_dvLastGood.usable) {
            // hold the last good conversion (a scene with an MMR chroma mapping, a broken RPU) instead of skipping frames
            if (m_dvUnusable++ < 3 || m_dvUnusable % 100 == 0)
                Log(std::format("Dolby Vision profile 5: frame without a usable RPU conversion ({}): the last good conversion is held ({} in a row)",
                    !m_dvCur.active ? "no colour block" : m_dvCur.unsupported ? "unsupported mapping (MMR)" : "unusable curve", m_dvUnusable));
            m_dvCur = m_dvLastGood;
        } else if (!m_dvCur.active || !m_dvCur.usable) {
            // none seen yet: PushFPS's player refuses such a frame rather than showing it unconverted: the frame is skipped
            if (m_dvUnusable++ < 3 || m_dvUnusable % 100 == 0)
                Log(std::format("Dolby Vision profile 5: frame without a usable RPU conversion ({}): skipped ({} in a row)",
                    !m_dvCur.active ? "no colour block" : m_dvCur.unsupported ? "unsupported mapping (MMR)" : "unusable curve", m_dvUnusable));
            if (m_dvUnusable >= 48 && m_mode != Mode::PassD3D) Fallback(L"Dolby Vision profile 5 RPU cannot be converted (48 frames in a row)");
            if (m_mode != Mode::PassD3D) return S_OK;
        } else {
            m_dvUnusable = 0;
            m_dvLastGood = m_dvCur;
        }
    }

    HRESULT hr = Upload(pIn);
    if (FAILED(hr)) return S_OK;

    if (m_cfg.simulateLostSec && m_mode == Mode::Active && !m_deviceLostSeen && QpcMs(Qpc() - m_activeQpc) >= m_cfg.simulateLostSec * 1000.0) {
        DeviceLost(m_cfg.simulateLostMode == 2 ? 2 : 1, "simulated");
    }
    if (m_mode == Mode::Warmup && m_openStarted && m_cfg.paceWarmup) {
        // fast start: while the graph opens, the source frames are taken just ahead of the clock (LAV would decode ~0.4 s
        // ahead into our queue): the first generated frames then show right after the open, not after the queued frames
        for (int i = 0; i < 100 && !m_flushing && !m_stopReq && !m_quit; ++i) {
            REFERENCE_TIME now = 0;
            if (!StreamNow(now) || rtStart - now <= 2 * m_atpf) break;
            if (!m_job) break;
            { std::lock_guard<std::mutex> lk(m_job->lock); if (m_job->done) break; }
            Sleep(4);
        }
    }
    if (m_mode == Mode::Warmup && m_reopenForRate && OpenFinished()) {
        // F8: the open was decided on the media type's frame rate and the timestamps disagree: closed and opened again
        // for the measured rate (waiting for the first open keeps the second one warm: ~1 s instead of a cold ~3 s)
        m_reopenForRate = false;
        const int64_t q0 = Qpc();
        CloseCore();
        m_openStarted = false;
        StartOpen(nullptr);
        Log(std::format("reopened for the measured frame rate ({:.0f} ms to close the first open)", QpcMs(Qpc() - q0)));
    } else if (m_mode == Mode::Warmup && OpenFinished()) {
        if (TryActivate(rtStart)) {
            m_mode = Mode::Active;
            m_admGrace = 8; // 2 s: the first GPU batches after activation run cold (one measured 47 ms against a 38 ms budget)
            OutFmt cur;
            { std::lock_guard<std::mutex> lk(m_fmtLock); cur = m_outFmt; }
            RequestOutFmt({ cur.fmt, m_oi.width, m_oi.height }, "pushcore output size"); // the size only, never the format
            if (bool(m_oi.hdrOutput) != IsHdrFmt(cur.fmt)) Log(std::format("pushcore output is {} into {}: converted", m_oi.hdrOutput ? "HDR10" : "SDR", cur.Str()));
            if (m_cfg.watch && LegacyMode()) StartWatcher();
            StartAuto();
        } else {
            std::string e;
            { std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__); e = m_openError; }
            Fallback(L"pushcore open failed: " + Widen(e));
        }
    }
    if (m_mode == Mode::Active && !m_reloading) {
        if (DeviceGone()) { DeviceLost(2, "D3D11 device removed"); return S_OK; }
        // back-pressure: the graph accepts a source frame once the outputs of the one two before are returned
        for (;;) {
            if (m_flushing || m_stopReq || m_quit || m_mode != Mode::Active) return S_OK;
            if (m_reloading) break;
            int can = 0;
            {
                // try-lock: a reload holds the core lock for seconds, and the source frames are shown meanwhile
                std::unique_lock<std::mutex> lk(m_coreLock, std::try_to_lock);
                if (!lk.owns_lock()) { WaitForSingleObject(m_hLease, 1); continue; }
                if (!m_core) return S_OK;
                can = m_api->canSubmit(m_core);
            }
            if (can) break;
            WaitForSingleObject(m_hLease, 5);
        }
        // a rebuild started while this frame waited (round 5: with the drain before a rebuild this frame always waits
        // through it): it is shown as a source frame below, not lost
        const bool toSource = m_reloading;
        int submitErr = PUSHCORE_OK;
        std::string submitErrText;
        if (!m_reloading) {
            // catch-up: a source frame more than one frame late is not processed (presentation back on the clock at once)
            REFERENCE_TIME now = 0;
            if (StreamNow(now) && rtStart + m_atpf < now) {
                if (m_skippedIngest++ < 3 || m_skippedIngest % 100 == 0)
                    Log(std::format("catch-up: source frame {:.3f} s skipped, {:.1f} ms late ({} so far)", rtStart / 1e7, (now - rtStart) / 1e4, m_skippedIngest));
                m_coreDisc = true;
                return S_OK;
            }
            std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
            if (!m_core) return S_OK;
            const bool disc = m_coreDisc || pIn->IsDiscontinuity() == S_OK || rtStart <= m_lastSubmitPts;
            PushCoreSubmitTiming t = { sizeof(t), INT64_MIN, 30000, m_cfg.admission ? pm::LadderSentWord(m_ladWord.load(), m_rung2Avail.load()) : 0 };   // P497: rung 2 = 3 where available; P498 (d), P659: one read of the word
            if (m_dvP5 && m_dvCur.active) {
                t.dvP5Active = 1;
                memcpy(t.dvP5YccToRgb, m_dvCur.ycc, sizeof(t.dvP5YccToRgb));
                memcpy(t.dvP5LmsToRgb, m_dvCur.lms, sizeof(t.dvP5LmsToRgb));
                memcpy(t.dvP5Curve, m_dvCur.curve, sizeof(t.dvP5Curve));
                if (m_dvCur.exact) { t.dvP5Exact = 1; memcpy(t.dvP5ExactCurve, m_dvCur.exactCurve, sizeof(t.dvP5ExactCurve)); }
            }
            if (m_cfg.admission && StreamNow(now)) t.streamNow100ns = now;
            const int64_t q0 = Qpc();
            const int r = m_api->submit2(m_core, m_upload.Get(), 0, rtStart, disc ? PUSHCORE_SUBMIT_DISCONTINUITY : 0, &t);
            m_submitMs += QpcMs(Qpc() - q0);
            if (r != PUSHCORE_OK) {
                submitErr = r;
                submitErrText = m_api->lastError(m_core);
            } else {
            if (disc && m_firstAfterFlush) {
                // P71: a seek while playing gets no Run (its two grace windows): the first groups after the flush run cold
                // (pushcore keeps their timings out of the costs, cold_groups.h); their late frames are no evidence for a
                // step down. Armed here, not at EndFlush: the 250 ms windows would run out before the first delivery.
                m_admGrace = std::max(m_admGrace.load(), pm::kSeekGraceWindows);
                Log(std::format("first submit after flush: pts {:.3f} s, {:.1f} ms after BeginFlush", rtStart / 1e7, QpcMs(Qpc() - m_flushStartQpc)));
            }
            m_coreDisc = false; m_firstAfterFlush = false;
            m_lastSubmitPts = rtStart;
            if (m_quickPhase) TryHandover(rtStart, t);
            {
                // this source frame's side data (HDR10 static, HDR10+ dynamic, Dolby Vision RPU) for its outputs
                SideData sd; sd.CopyFrom(pIn, true);
                if (FILE* tf = pm::SideTraceFile()) pm::TraceSide(tf, "in", rtStart, &rtStart, sd.m);   // as the decoder gave it
                if (m_dvP5) ToP5Output(sd);
                if (sd.m.empty()) sd = m_hdrSide;
                std::lock_guard<std::mutex> sl(m_sideLock);
                m_sideByPts[rtStart] = std::move(sd);
                while (m_sideByPts.size() > 32) m_sideByPts.erase(m_sideByPts.begin());
            }
            m_lastSubmitQpc = Qpc();
            { int64_t none = 0; m_waitOutQpc.compare_exchange_strong(none, m_lastSubmitQpc); }   // the no-output guard (copier)
            SetEvent(m_hSubmit);
            {   // the no-output guard: source frames go in, nothing comes out -> the source frames are shown instead
                const int64_t out = m_lastCoreOutQpc.load();
                if (out != m_seenOutQpc) { m_seenOutQpc = out; m_submitsSinceOut = 0; } else ++m_submitsSinceOut;
                const int64_t since = std::max({ out, m_activeQpc, m_flushStartQpc });
                if (pm::CoreOutputStalled(QpcMs(Qpc() - since), m_submitsSinceOut, m_State == State_Running && !m_reloading)) {
                    Log(std::format("no-output guard: {} source frames went into pushcore and none came out for {:.0f} ms", m_submitsSinceOut, QpcMs(Qpc() - since)));
                    m_faulted = true; m_submitsSinceOut = 0;
                    Fallback(L"pushcore gave no frames (the source frames are shown instead)");
                }
            }
            }
        }
        if (m_sizeAfterHandover) {
            m_sizeAfterHandover = false;
            OutFmt cur;
            { std::lock_guard<std::mutex> lk(m_fmtLock); cur = m_outFmt; }
            RequestOutFmt({ cur.fmt, m_oi.width, m_oi.height }, "the full graph's output size");
        }
        if (submitErr != PUSHCORE_OK) {
            Log(std::format("submit failed {}: {}", submitErr, submitErrText));
            if (submitErr == PUSHCORE_DEVICE_LOST) DeviceLost(1, submitErrText);
            else if (submitErr == PUSHCORE_ERROR) { m_faulted = true; Fallback(L"pushcore error: " + Widen(submitErrText)); }
        }
        if (!toSource) return S_OK;
    }
    // warm-up, reload, fallback: the source frame at the source rate (converted, or copied in the source format)
    OutFmt f;
    { std::lock_guard<std::mutex> lk(m_fmtLock); f = m_outFmt; }
    CD3D11Sample* s = GetFree(f, true);
    if (!s) return S_OK;
    DrawSource(s);
    s->side.CopyFrom(pIn, true); // the source frame's own side data, all of it
    if (m_dvP5) ToP5Output(s->side);
    if (FILE* tf = pm::SideTraceFile()) pm::TraceSide(tf, "src", rtStart, &rtStart, s->side.m);
    ReadyItem it{ s, rtStart, rtStart + m_atpf, 2, m_inFrames, m_flushGen.load(), Qpc() };
    PushReady(it);
    return S_OK;
}

// ------------------------------------------------------------------------------------------------ threads
void CPushMpcFilter::StartThreads()
{
    if (m_copier.joinable() || m_mode == Mode::PassSys || m_mode == Mode::None) return;
    if (!m_admCsv) {   // P455: the admission's per-window line, test builds and release alike (4 lines/s, no per-frame strings)
        m_admCsv = _wfsopen((LogDir() + std::format(L"\\filter-adm-{}.csv", GetCurrentProcessId())).c_str(), L"a", _SH_DENYWR);
        if (m_admCsv) fprintf(m_admCsv, "%s\n", pm::kAdmCsvHeader);
    }
    if (!m_csv && m_cfg.frameLog) {
        const std::wstring s = Stamp();
        m_csv = _wfsopen((LogDir() + L"\\filter-frames-" + s + L".csv").c_str(), L"w", _SH_DENYWR);
        if (m_csv) fprintf(m_csv, "deliverQpcMs,deliverMs,ptsMs,kind,source,lateMs,queue,copyToDeliverMs,dropped,fgLevel,lateAtStartMs\n");   // P370: column 11
        m_gpuCsv = _wfsopen((LogDir() + L"\\filter-gpu-" + s + L".csv").c_str(), L"w", _SH_DENYWR);
        if (m_gpuCsv) fprintf(m_gpuCsv, "sourceFrameId,colorMs,srMs,fgBatchMs,fg1Ms,graphMs\n");
    }
    m_threadsRunning = true;
    m_copier = std::thread([this] { CopierLoop(); });
    m_deliverer = std::thread([this] { DelivererLoop(); });
}
void CPushMpcFilter::StopThreads()
{
    m_quit = true;
    WakeAll();
    if (m_threadsRunning) Log(std::format("P419 StopThreads: {}; deliverer in Deliver {}", CopierWhere(), m_inDeliver.load()));
    const int64_t q0 = Qpc();
    if (m_copier.joinable()) m_copier.join();
    if (m_deliverer.joinable()) m_deliverer.join();
    if (m_threadsRunning) Log(std::format("threads joined in {:.1f} ms", QpcMs(Qpc() - q0)));
    m_threadsRunning = false;
    ClearReady();
    if (m_csv) fflush(m_csv);
    if (m_gpuCsv) fflush(m_gpuCsv);
}
void CPushMpcFilter::CopierLoop()
{
    timeBeginPeriod(1);
    ComPtr<ID3D11DeviceContext> def;
    m_device->CreateDeferredContext(0, &def);
    int64_t lastStats = Qpc();
    uint64_t copied = 0;
    while (!m_quit) {
        CpStage(1);
        if (m_flushing) {
            const uint32_t gen = m_flushGen;
            DrainCore(false);
            m_drainQpc = 0;   // a seek ends a drain (pushcore_flush ends pushcore's side): the reload drains afresh
            m_copierAck = gen;
            WaitForSingleObject(m_hWake, 1);
            continue;
        }
        if (m_late && m_mode == Mode::PassD3D && !m_stopReq) AdoptLate();
        if (m_mode != Mode::Active || m_faulted) { m_drainQpc = 0; WaitForSingleObject(m_hSubmit, 5); continue; }
        // a rebuild drains first (DrainBeforeReload): while pushcore's frames still come out the copier polls and
        // delivers them below, Receive waits (pushcore takes no new source frame), then the reload drops nothing
        const bool reloadAsked = !m_quickPhase && (m_settingsPending || m_reloadWanted || g_reloadSerial != m_reloadSeen);
        if (reloadAsked) CpStage(14);
        if (reloadAsked && !DrainBeforeReload()) { /* frames still inside pushcore: polled below */ }
        else if (!m_quickPhase && m_settingsPending.exchange(false)) {
            PushCoreSettings ps;
            { std::lock_guard<std::mutex> lk(m_autoLock); ps = m_pending; }
            { std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__); if (m_core) m_api->setSettings(m_core, &ps); }
            if (!m_liveApplied.exchange(false)) DoReload(true);   // the live path was tried by DrainBeforeReload
            { std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__); m_runSettings = ps; }   // what the graph now runs (a later swap puts it back)
            m_waitOutQpc = 0;
            { std::lock_guard<std::mutex> lk(m_autoLock); m_autoTimings.clear(); m_graphGen++; m_graphQpc = Qpc(); }
            continue;
        }
        else if (!m_quickPhase && (m_reloadWanted || g_reloadSerial != m_reloadSeen)) {
            m_reloadSeen = g_reloadSerial.load();
            m_reloadWanted = false;
            CpStage(14);
            if (!m_liveApplied.exchange(false)) DoReload(true);   // forced: no live path; else DrainBeforeReload tried it
            m_waitOutQpc = 0;
            continue;
        }
        PushCoreFrame fr[8]; uint32_t n = 0;
        int pr = PUSHCORE_OK;
        PushCore* src = nullptr;   // fast start: the quick graph first, until it delivered its last frame (handover)
        const bool simulatedStop = m_cfg.simulateNoOutputSec > 0 && QpcMs(Qpc() - m_activeQpc) >= m_cfg.simulateNoOutputSec * 1000.0;
        if (!simulatedStop) {
            CpStage(2);
            const int64_t qP0 = Qpc();
            std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
            CpStage(3);
            const int64_t qP1 = m_cpStageQpc.load(std::memory_order_relaxed);
            SwapDrainOld();   // P260: the swap's old graph sends out what its held-frame route still queues
            const int64_t qP2 = Qpc();
            src = m_oldCore ? m_oldCore : m_core;
            if (src) pr = m_api->poll(src, fr, 8, &n, 0);
            if (const int64_t qP3 = Qpc(); QpcMs(qP3 - qP0) > StallLogMs())
                Log(std::format("P419 copier: slow poll step {:.1f} ms (core lock wait {:.1f}, SwapDrainOld {:.1f}, pushcore_poll {:.1f}), {} frame(s)",
                    QpcMs(qP3 - qP0), QpcMs(qP1 - qP0), QpcMs(qP2 - qP1), QpcMs(qP3 - qP2), n));
        }
        if (pr == PUSHCORE_DEVICE_LOST) { DeviceLost(1, "pushcore_poll"); continue; }
        if (n) m_waitOutQpc = 0;
        else if (const int64_t w = m_waitOutQpc.load(); w && !m_reloading && !m_flushing && m_mode == Mode::Active && QpcMs(Qpc() - w) >= 2000.0) {
            m_waitOutQpc = 0;
            Log(std::format("no-output guard: pushcore took frames but gave none back for {:.0f} ms{}: the source frames are shown instead",
                QpcMs(Qpc() - w), simulatedStop ? " (SimulateNoOutput)" : ""));
            m_faulted = true;
            Fallback(L"PushFPS stopped giving frames back: the source frames are shown");
            {
                // the stuck instance closes on its own thread now: the player's stop never waits for it
                std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
                if (m_oldCore) { CloseAsync(m_api, m_oldCore, "the quick graph (no-output guard)"); m_oldCore = nullptr; }
                if (m_core) { CloseAsync(m_api, m_core, "pushcore (no-output guard)"); m_core = nullptr; }
                AbandonSwap("no-output guard", false); m_swap = false; SwapTraceEnd();
                m_quickPhase = false;
            }
            SetEvent(m_hLease);
            continue;
        }
        OutFmt f;
        { std::lock_guard<std::mutex> lk(m_fmtLock); f = m_outFmt; }
        for (uint32_t i = 0; i < n; i++) {
            m_cpPts.store(fr[i].pts100ns, std::memory_order_relaxed); CpStage(12);
            const int64_t qF0 = m_cpStageQpc.load(std::memory_order_relaxed);
            {
                // fast start: the full graph's own output for the handover frame (and anything before it) is dropped
                std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
                if (src != m_core && src != m_oldCore) break;
                if (src == m_core && m_discardUpTo != INT64_MIN) {
                    if (fr[i].pts100ns <= m_discardUpTo) { m_api->presented(src, fr[i].lease, nullptr); SetEvent(m_hLease); continue; }
                    m_discardUpTo = INT64_MIN;
                }
            }
            CpStage(4); const int64_t qF1 = m_cpStageQpc.load(std::memory_order_relaxed);
            CD3D11Sample* s = GetFree(f, false);
            CpStage(5); const int64_t qF2 = m_cpStageQpc.load(std::memory_order_relaxed);
            std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
            if (src != m_core && src != m_oldCore) { if (s) s->Release(); break; }
            if (!s) { m_api->presented(src, fr[i].lease, nullptr); if (src == m_oldCore && fr[i].kind == PUSHCORE_FRAME_REAL && fr[i].pts100ns >= m_handoverPts) RetireOld("its last frame dropped"); continue; }
            CpStage(6); const int64_t qF3 = m_cpStageQpc.load(std::memory_order_relaxed);
            m_ctx4->Wait(fr[i].readyFence, fr[i].readyValue);
            CpStage(7); const int64_t qF4 = m_cpStageQpc.load(std::memory_order_relaxed);
            const bool hdrIn = fr[i].texture && [&] { D3D11_TEXTURE2D_DESC d; fr[i].texture->GetDesc(&d); return d.Format == DXGI_FORMAT_R10G10B10A2_UNORM; }();
            if (s->fmt.fmt == Fmt::Y410 || s->fmt.fmt == Fmt::Y416) {
                if (!hdrIn && !m_warnedSdrIntoY410) { m_warnedSdrIntoY410 = true; Log("pushcore output is SDR in an HDR10 connection: converted to PQ BT.2020 (SDR white 203 cd/m2)"); }
                ItmLimit(SrvFor(fr[i].texture), s, fr[i].kind == PUSHCORE_FRAME_REAL, hdrIn);
                if (m_conv.sdr) { m_conv.ms.clear(); m_conv.sdr = false; }
                ConvBegin();
                Dispatch(def.Get(), s, s->fmt.fmt == Fmt::Y416 ? m_csRgb2Y416.Get() : m_csRgb2Y410.Get(), SrvFor(fr[i].texture), nullptr, !hdrIn, false);
                ConvEnd();
            } else if (s->fmt.fmt == Fmt::P010H) {
                ItmLimit(SrvFor(fr[i].texture), s, fr[i].kind == PUSHCORE_FRAME_REAL, hdrIn);
                if (m_conv.sdr) { m_conv.ms.clear(); m_conv.sdr = false; }
                ConvBegin();
                DispatchP010(def.Get(), s, m_scrCopier, true, SrvFor(fr[i].texture), nullptr, !hdrIn, false);
                ConvEnd();
            } else {
                // the cost study (PUSHMPC_STAGE_TIMING=1, as pushcore's stage cost line): the SDR draw timed too (D3D11
                // timestamps, 4 in flight; the "SDR output conversion" log line); untimed otherwise, as before
                static const bool timeSdr = [] { const char* e = std::getenv("PUSHMPC_STAGE_TIMING"); return e && e[0] == '1' && !e[1]; }();
                if (timeSdr) { if (!m_conv.sdr) { m_conv.ms.clear(); m_conv.sdr = true; } ConvBegin(); }
                Draw(def.Get(), s, m_psRgb.Get(), SrvFor(fr[i].texture), nullptr);
                if (timeSdr) ConvEnd();
            }
            CpStage(8); const int64_t qF5 = m_cpStageQpc.load(std::memory_order_relaxed);
            m_api->presented(src, fr[i].lease, m_ctx.Get());
            CpStage(9); const int64_t qF6 = m_cpStageQpc.load(std::memory_order_relaxed);
            SetEvent(m_hLease);
            {
                // Side data per output frame: a real frame takes its own source frame's; a generated frame takes that of
                // the real frame before it (the pair's earlier source frame: the latest source pts <= its pts). HDR10+
                // and Dolby Vision RPU are per source frame, so a generated frame between two scenes keeps the earlier
                // scene's metadata, as its pixels mostly do until the midpoint.
                std::lock_guard<std::mutex> sl(m_sideLock);
                auto st = m_sideByPts.upper_bound(fr[i].pts100ns);
                const bool hasSrc = st != m_sideByPts.begin();
                const REFERENCE_TIME srcPts = hasSrc ? std::prev(st)->first : 0;
                if (hasSrc) s->side = std::prev(st)->second; else s->side = m_hdrSide;
                FixHdrMin(s->side);
                if (m_hlgOut.load() && !s->side.m.count(IID_MediaSideDataHDR)) SetHdr10Side(s->side, 1, 1000.0, 0.005, 1000, 0);   // HLG: the BT.2100 reference display
                if (m_sceneCll.load()) SceneMaxCll(s->side);   // reads Dolby Vision L1 before a strip below
                if (pm::DvRpuRule(m_dvP5, m_hlgOut.load()) == pm::DvRpu::StripHlgBase) {
                    // Dolby Vision 8.4: the RPU describes the HLG base, the picture is PQ now (profile 5 lost it at submit)
                    s->side.m.erase(IID_MediaSideDataDOVIMetadataV2);
                    s->side.m.erase(IID_MediaSideDataDOVIRPU);
                }
                if (!hdrIn && m_itmOn.load() && IsHdrFmt(s->fmt.fmt)) {   // SDR shown as HDR10: the curve's static metadata
                    std::lock_guard<std::mutex> il(m_itmLock);
                    for (const auto& kv : m_itmSide.m) s->side.m[kv.first] = kv.second;
                }
                if (FILE* tf = pm::SideTraceFile()) pm::TraceSide(tf, fr[i].kind == PUSHCORE_FRAME_REAL ? "real" : "gen", fr[i].pts100ns, hasSrc ? &srcPts : nullptr, s->side.m);
            }
            const uint32_t mult = std::max<uint32_t>(1, m_mult);
            const REFERENCE_TIME srcStep = PairStep(fr[i].pts100ns, fr[i].kind == PUSHCORE_FRAME_REAL ? 0 : 1);
            ReadyItem it{ s, fr[i].pts100ns, fr[i].pts100ns + srcStep / mult, fr[i].kind == PUSHCORE_FRAME_REAL ? 0 : 1, fr[i].sourceIndex, m_flushGen.load(), Qpc() };
            PushReady(it);
            if (const int64_t qF7 = Qpc(); QpcMs(qF7 - qF0) > StallLogMs())
                Log(std::format("P419 copier: frame pts {:.3f} ms body {:.1f} ms (discard check {:.1f}, GetFree {:.1f}, core lock wait {:.1f}, ctx Wait {:.1f}, draw {:.1f}, presented {:.1f}, side+PushReady {:.1f})",
                    fr[i].pts100ns / 1e4, QpcMs(qF7 - qF0), QpcMs(qF1 - qF0), QpcMs(qF2 - qF1), QpcMs(qF3 - qF2), QpcMs(qF4 - qF3), QpcMs(qF5 - qF4), QpcMs(qF6 - qF5), QpcMs(qF7 - qF6)));
            copied++;
            m_lastCoreOutQpc = Qpc();
            if (src == m_oldCore && fr[i].kind == PUSHCORE_FRAME_REAL && fr[i].pts100ns >= m_handoverPts) RetireOld("after its last frame");
        }
        if (n == 0 && src) {
            std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
            if (src == m_oldCore) {
                PushCoreStats st = { sizeof(st) };
                if (m_api->stats(src, &st) == PUSHCORE_OK && st.pendingFrames == 0) RetireOld("drained");
            }
        }
        if (n == 0) {
            if (m_eos) {
                PushCoreStats st = { sizeof(st) };
                { std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__); if (m_core) m_api->stats(m_core, &st); }
                if (st.pendingFrames == 0) { m_eos = false; PushReady(ReadyItem{ nullptr, 0, 0, 3, 0, m_flushGen.load(), Qpc() }); Log("EOS: pushcore drained"); }
            }
            CpStage(11);
            WaitForSingleObject(m_hSubmit, 1);
        }
        if (QpcMs(Qpc() - lastStats) >= 1000.0) {
            CpStage(10);
            lastStats = Qpc();
            {
                bool retired = false; { std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__); retired = m_retired != nullptr || m_parkedQuick.Has(); }
                if (retired && VideoMemoryShort()) { std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__); CloseRetired("video memory is needed"); }
            }
            PushCoreGpuTiming g[256]; uint32_t gn = 0;
            {
                std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
                if (m_core) m_api->takeGpuTimings(m_core, g, 256, &gn);
            }
            for (uint32_t i = 0; i < gn; i++) {
                if (m_gpuCsv) fprintf(m_gpuCsv, "%llu,%.3f,%.3f,%.3f,%.3f,%.3f\n", g[i].sourceFrameId, g[i].colorMs, g[i].srMs, g[i].fgBatchMs, g[i].fg1Ms, g[i].graphMs);
                if (g[i].srMs >= 0) m_recentSr.push_back(float(g[i].srMs));
                if (g[i].fgBatchMs >= 0) m_recentFg.push_back(float(g[i].fgBatchMs));
            }
            {
                std::lock_guard<std::mutex> lk(m_autoLock);
                const int lvl = [&] { const pm::LadderWord lw = LadNow(); return pm::LadderWanted(lw.pos.level, lw.pos.rung2On); }();   // P497: fast-model (rung 2) timings tagged 3, never learned as the normal model's cost
                for (uint32_t i = 0; i < gn; i++) m_autoTimings.push_back({ g[i], lvl, Qpc() });
                while (m_autoTimings.size() > 2048) m_autoTimings.pop_front();
            }
            while (m_recentSr.size() > 240) m_recentSr.pop_front();
            while (m_recentFg.size() > 240) m_recentFg.pop_front();
            auto med = [](std::deque<float> d) { if (d.empty()) return 0.0; std::sort(d.begin(), d.end()); return double(d[d.size() / 2]); };
            m_srMedian = med(m_recentSr); m_fgMedian = med(m_recentFg);
            if (m_gpuCsv) fflush(m_gpuCsv);
        }
    }
    timeEndPeriod(1);
}

// waits until stream time reaches `due` (high-resolution timer, last 0.3 ms spun); false = state changed / flushed
bool CPushMpcFilter::WaitUntil(REFERENCE_TIME due, uint32_t gen)
{
    for (;;) {
        if (m_quit || m_flushing || m_stopReq || gen != m_flushGen) return false;
        REFERENCE_TIME now = 0;
        if (!StreamNow(now)) return false; // not running any more
        const REFERENCE_TIME wait = due - now;
        if (wait <= 0) return true;
        if (wait > 3000) {
            LARGE_INTEGER li;
            li.QuadPart = -std::min<REFERENCE_TIME>(wait - 2000, 40000);
            SetWaitableTimer(m_hTimer, &li, 0, nullptr, nullptr, FALSE);
            HANDLE hs[2] = { m_hTimer, m_hWake };
            WaitForMultipleObjects(2, hs, FALSE, 50);
        } else {
            YieldProcessor();
        }
    }
}

void CPushMpcFilter::DelivererLoop()
{
    timeBeginPeriod(1);
    DWORD task = 0;
    HANDLE hAvrt = AvSetMmThreadCharacteristicsW(L"Playback", &task);
    if (hAvrt) AvSetMmThreadPriority(hAvrt, AVRT_PRIORITY_HIGH); else SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    REFERENCE_TIME lead = REFERENCE_TIME(LeadUs()) * 10;
    Log(std::format("deliverer started (MMCSS {}), Deliver lead {} us ({:.3f} Hz)", hAvrt ? "Playback/high" : "unavailable", lead / 10, m_leadHz.load()));
    Log(std::format("FG admission: held-on-time exemption {} (P374; both late counts are logged)", HoldExempt() ? "ON (default)" : "OFF (PUSHMPC_TEST_HOLD_EXEMPT=0: the old rule decides)"));
    if (const pm::LateLoadCfg& ll = LateLoad(); ll.on)
        Log(std::format("TEST ONLY PUSHMPC_TEST_LATE_LOAD: {} % of generated frames counted late from +{:.0f} s for {:.0f} s after the first delivered frame{} [P504]",
            ll.pct, ll.startMs / 1000.0, ll.durMs / 1000.0, ll.persist ? " (persist: every rung)" : ll.persistHalf ? " (persist=half: on rung 2 and the half-step, absorbed by 2X) [P591]" : ll.persistRung2 ? " (persist=rung2: on rung 2, absorbed by the half-step) [P591]" : " (not on rung 2 / the half-step)"));
    // P370 (log-only): the renderer's own drawn / dropped counts (IQualProp of the downstream filter), once per second and at
    // each swap, FG level change or held-frame route arm / disarm; queried fresh each time and released at once, never cached
    struct QpSnap { int drawn = -1, dropped = -1; uint64_t delGen = 0, dropGen = 0, raw = 0, held = 0; };
    QpSnap qpLast;
    int64_t qpQpc = 0; uint32_t qpSwap = m_trSwapId.load(); int qpLevel = m_fgLevel.load(); bool qpFailLogged = false;
    auto qualPoll = [&](const char* why) {
        ComPtr<IBaseFilter> d = m_down;
        ComPtr<IQualProp> qp;
        int drawn = -1, dropped = -1;
        if (!d || FAILED(d->QueryInterface(IID_IQualProp, reinterpret_cast<void**>(qp.GetAddressOf()))) || !qp || FAILED(qp->get_FramesDrawn(&drawn)) || FAILED(qp->get_FramesDroppedInRenderer(&dropped))) {
            if (!qpFailLogged) { qpFailLogged = true; Log("renderer IQualProp: not available on the downstream filter (log-only poll off for now)"); }
            return;
        }
        m_rdrDrawn = drawn; m_rdrDropped = dropped;
        const bool reset = qpLast.drawn >= 0 && (drawn < qpLast.drawn || dropped < qpLast.dropped);
        Log(std::format("renderer IQualProp ({}) at qpc {:.3f} ms: drawn {} (+{}), dropped in renderer {} (+{}){}; this filter since the last read: generated delivered +{}, dropped late +{}, late by the old stamp +{}, held on time +{} (exemption {})",
            why, QpcMs(Qpc()), drawn, qpLast.drawn >= 0 && !reset ? drawn - qpLast.drawn : 0, dropped, qpLast.dropped >= 0 && !reset ? dropped - qpLast.dropped : 0,
            reset ? " [renderer counters reset]" : "", m_delGen - qpLast.delGen, m_dropGen - qpLast.dropGen, m_lateDeliveredRaw - qpLast.raw, m_heldOnTime - qpLast.held,
            HoldExempt() ? "on" : "off (old rule)"));
        qpLast = { drawn, dropped, m_delGen, m_dropGen, m_lateDeliveredRaw, m_heldOnTime };
    };
    int64_t statQpc = Qpc(), prerollQpc = 0;
    uint64_t statDelivered = m_delivered; // the counters live across Stop/Run (thread restarts)
    // The item being delivered is owned by this thread (taken off the queue at once), so a flush or stop that clears
    // the queue never touches it; it is dropped here when its flush generation is stale.
    ReadyItem it;
    bool have = false;
    size_t depth = 0;
    while (!m_quit) {
        AdmissionTick();
        if (const int64_t sq = m_cpStageQpc.load(std::memory_order_relaxed); sq && m_threadsRunning && !m_flushing) {   // P419 (log-only, atomics)
            const double age = QpcMs(Qpc() - sq);
            if (age > 50.0 && !m_cpStuckLogged) { m_cpStuckLogged = true; Log(std::format("P419 copier stuck: {}; ready queue {}", CopierWhere(), ReadySize())); }
            else if (age < 10.0 && m_cpStuckLogged) { m_cpStuckLogged = false; Log(std::format("P419 copier moving again (stage {})", m_cpStage.load())); }
        }
        {   // P370: log-only renderer counters (outside every lock of this filter)
            const uint32_t sw = m_trSwapId.load(); const int lv = m_fgLevel.load(); const bool req = m_qpPollReq.exchange(false);
            const char* why = sw != qpSwap ? "swap" : lv != qpLevel ? "FG level change" : req ? "route arm/disarm" : QpcMs(Qpc() - qpQpc) >= 1000.0 ? "1 s" : nullptr;
            if (why) { qpSwap = sw; qpLevel = lv; qpQpc = Qpc(); qualPoll(why); }
        }
        if (QpcMs(Qpc() - statQpc) >= 10000.0) {
            const double el = QpcMs(Qpc() - statQpc);
            const uint64_t d = m_delivered - statDelivered;
            PushCoreStats st = { sizeof(st) };
            {   // try-lock: the delivery thread never waits for pushcore (F-T1: a stuck reload held this lock and froze the picture)
                std::unique_lock<std::mutex> lk(m_coreLock, std::try_to_lock);
                if (lk.owns_lock() && m_core && !m_faulted) m_api->stats(m_core, &st);
            }
            const int64_t qn = m_qN.exchange(0), ql = m_qLateSum.exchange(0);
            Log(std::format("stats: {:.2f} fps delivered over {:.1f} s; delivered real {} gen {} source {}; dropped late gen {} real {}; delivered late {}; "
                "skipped late source {}; FG level {} (pairs full {} reduced {} none {}); MPC-VR quality: mean lateness vs its -8 ms target {:.2f} ms over {} samples; "
                "upload {:.2f} ms/frame, submit {:.2f} ms/frame; GPU VSR {:.2f} ms VFG {:.2f} ms (medians); deband {}; pushcore leasesOut {} pending {}; ready {}",
                d * 1000.0 / el, el / 1000.0, m_delReal, m_delGen, m_delSrc, m_dropGen, m_dropReal, m_lateDelivered, m_skippedIngest, m_fgLevel.load(), st.fgFull, st.fgReduced, st.fgSkipped,
                qn ? double(ql) / qn / 1e4 : 0.0, qn, m_uploads ? m_uploadMs / m_uploads : 0.0, st.submitted ? m_submitMs / st.submitted : 0.0, m_srMedian, m_fgMedian,
                st.debandActive ? std::format("{:.3f} ms (D3D11 timestamps, median)", st.debandMs) : std::string("off"), st.leasesOut, st.pendingFrames, ReadySize()));

            statQpc = Qpc(); statDelivered = m_delivered;
            if (m_csv) fflush(m_csv);
        }
        if (!have) {
            std::unique_lock<std::mutex> lk(m_readyLock);
            m_readyCv.wait_for(lk, std::chrono::milliseconds(5), [&] { return m_quit.load() || !m_ready.empty(); });
            if (m_quit || m_ready.empty()) continue;
            it = m_ready.front();
            m_ready.pop_front();
            depth = m_ready.size() + 1;
            have = true;
        }
        auto drop = [&] { if (it.sample) it.sample->Release(); it = {}; have = false; };
        if (it.gen != m_flushGen || m_flushing || m_stopReq) { drop(); if (m_flushing || m_stopReq) WaitForSingleObject(m_hWake, 2); continue; }
        // Frame step. MPC-HC steps with IVideoFrameStep on the graph; the graph manager hands the step to the video
        // renderer (stock MPC-VR implements AM_KSPROPSETID_FrameStep: it runs the graph, shows ONE sample, sends
        // EC_STEP_COMPLETE). The filter is not told; it would step one output frame (a generated one 3 times in 4).
        // So after a pause from playing (step mode), generated frames are not delivered: what MPC-VR gets next, and
        // shows on a step, is the next real frame. Step mode ends once playback has run for 300 ms (a step runs the
        // graph for one frame only); the cost is ~300 ms of real frames only after a resume.
        if (m_stepMode) {
            if (m_State == State_Running && QpcMs(Qpc() - m_resumedQpc) > 300.0) {
                m_stepMode = false;
                Log(std::format("frame step mode off (playing again); {} generated frames skipped while paused/stepping", m_stepSkips));
            } else if (it.kind == 1) {
                m_stepSkips++;
                drop();
                continue;
            }
        }
        if (it.kind == 3) {
            have = false;
            Log("delivering EndOfStream");
            m_pOutput->DeliverEndOfStream();
            continue;
        }
        REFERENCE_TIME now = 0;
        REFERENCE_TIME itStep = 0;   // P71: the item's pair step, read before the precise wait (PairStep takes m_sideLock)
        if (!StreamNow(now)) {
            // paused/prerolling: the first frame after the start or a flush completes the pause (MPC-VR's Ready);
            // after a seek it waits until the first pair is ready (PushMPC M2c preroll lead, at most 400 ms)
            if (!m_needPreroll) { WaitForSingleObject(m_hWake, 5); continue; }
            if (it.kind == 1) { drop(); continue; } // a generated frame is never the preroll frame
            if (m_cfg.preroll && m_mode == Mode::Active && it.kind == 0 && m_State == State_Paused) {
                if (!prerollQpc) prerollQpc = Qpc();
                size_t reals = 1;
                { std::lock_guard<std::mutex> lk(m_readyLock); for (auto& r : m_ready) if (r.kind == 0) reals++; }
                if (reals < 2 && QpcMs(Qpc() - prerollQpc) < 400.0) { WaitForSingleObject(m_hWake, 2); continue; }
                Log(std::format("preroll: first frame delivered {:.0f} ms after it was ready ({})", QpcMs(Qpc() - prerollQpc), reals >= 2 ? "first pair ready" : "timeout"));
            }
            prerollQpc = 0;
        } else {
            prerollQpc = 0;
            // Stock MPC-VR renders a sample at once when it is due within 8 ms, then sleeps (whole ms, under its locks)
            // until half a refresh period before the frame's time and presents. Delivering at that point makes it
            // present at once: this thread's high-resolution wait sets the present time, MPC-VR's locks are held only
            // for the draw and Present, and the wait between frames is here, where Stop/flush/pause wake it.
            if (const REFERENCE_TIME now10 = REFERENCE_TIME(LeadUs()) * 10; now10 != lead) {   // P71: the display or its refresh changed
                Log(std::format("Deliver lead {} us -> {} us (the window's display: {:.3f} Hz)", lead / 10, now10 / 10, m_leadHz.load()));
                lead = now10;
            }
            itStep = PairStep(it.start, it.kind);
            if (!WaitUntil(it.start - lead, it.gen)) continue; // state change: re-evaluate the same item
            StreamNow(now);
            const uint32_t mult = std::max<uint32_t>(1, m_mult);
            const REFERENCE_TIME srcStep = itStep;
            const REFERENCE_TIME late = now - it.start;
            const bool lateGen = it.kind == 1 && pm::LateGenerated(late, srcStep, mult);
            const bool lateReal = it.kind != 1 && pm::LateReal(late, srcStep) && ReadySize() > 0 && !m_stepMode;
            if (lateGen || lateReal) {
                (lateGen ? m_dropGen : m_dropReal)++;
                if (m_csv) fprintf(m_csv, "%.3f,0,%.3f,%d,%llu,%.3f,%zu,%.3f,1,%d,%.3f\n", QpcMs(Qpc()), it.start / 1e4, it.kind, it.src, late / 1e4, depth, QpcMs(Qpc() - it.copiedQpc), m_fgLevel.load(), late / 1e4);
                drop();
                continue;
            }
            // The graph manager pauses the renderer before this filter. A sample delivered into the paused renderer is
            // shown at once and then held, and a frame step shows that held sample again: so nothing is delivered while
            // MPC-VR is not running (step mode starts here), and the next sample it gets is the next real frame.
            if (m_down) {
                FILTER_STATE ds = State_Running;
                m_down->GetState(0, &ds);
                if (ds != State_Running) {
                    if (!m_stepMode) { m_stepMode = true; m_stepSkips = 0; Log("renderer paused before this filter: step mode"); }
                    WaitForSingleObject(m_hWake, 2);
                    continue;
                }
            }
        }
        have = false;
        m_needPreroll = false;
        // the output type follows the sample: a format/size change goes on this sample (MPC-VR re-inits for it)
        CMediaType changed;
        const bool change = it.sample->fmt != m_deliveredFmt;
        if (change) {
            BuildMediaType(it.sample->fmt, &changed);
            it.sample->SetMediaType(&changed);
            Log(std::format("delivering a media type change: {} -> {}", m_deliveredFmt.Str(), it.sample->fmt.Str()));
        }
        REFERENCE_TIME st = it.start, sp = it.stop;
        {
            // the sample lasts until the next one (held-frame re-timing spaces outputs 2-4 grid steps apart in a held span)
            std::lock_guard<std::mutex> lk(m_readyLock);
            if (!m_ready.empty() && m_ready.front().gen == it.gen && m_ready.front().kind != 3 && m_ready.front().start > st && m_ready.front().start - st < 10000000)
                sp = m_ready.front().start;
        }
        it.sample->SetTime(&st, &sp);
        it.sample->SetSyncPoint(TRUE);
        it.sample->SetDiscontinuity(m_discNext.exchange(false) ? TRUE : FALSE);
        it.sample->SetPreroll(FALSE);
        it.sample->SetActualDataLength(0);
        REFERENCE_TIME before = 0;
        const bool haveBefore = StreamNow(before);   // P370: fresh stamp at the hand-over (the preroll branch has no `now`)
        const int64_t q0 = Qpc();
        m_inDeliver = true;
        const HRESULT hr = m_pOutput->Deliver(it.sample);
        m_inDeliver = false;
        const int64_t q1 = Qpc();
        // P282 (A5, diagnostics only): an MPC-VR Deliver call over 8 ms, one line each (at most 20 per swap trace span,
        // at most one per second outside it); qpc in ms as the frame CSV's first column
        if (QpcMs(q1 - q0) > 8.0) {
            const uint32_t sid = m_trSwapId.load(); const bool sOpen = m_trSwapOpen.load(); const int64_t sEnd = m_trEndQpc.load();
            const bool span = sid != 0 && pm::SwapTraceSpan(sOpen, (sOpen || !sEnd) ? -1.0 : QpcMs(q1 - sEnd));
            if (span && m_dlvSlowSpanId != sid) { m_dlvSlowSpanId = sid; m_dlvSlowSpanLines = 0; }
            if (span ? m_dlvSlowSpanLines < 20 : QpcMs(q1 - m_dlvSlowLastQpc) >= 1000.0) {
                if (span) ++m_dlvSlowSpanLines; else m_dlvSlowLastQpc = q1;
                Log(std::format("Deliver blocked {:.1f} ms at qpc {:.3f} ms, frame {} (source {}), queue {}{}", QpcMs(q1 - q0), QpcMs(q0),
                    it.kind == 0 ? "real" : it.kind == 1 ? "generated" : "source", it.src, depth,
                    span ? pm::SwapSpanTag(m_trQuick.load(), QpcMs(q0 - m_trSwapQpc.load())) : std::string()));
            }
        }
        if (change && SUCCEEDED(hr)) {
            Out()->SetMt(changed);
            m_deliveredFmt = it.sample->fmt;
            Log(std::format("media type change accepted (Deliver {:.1f} ms)", QpcMs(q1 - q0)));
        }
        if (change) it.sample->SetMediaType(nullptr);
        it.sample->Release();
        m_delivered++;
        (it.kind == 0 ? m_delReal : it.kind == 1 ? m_delGen : m_delSrc)++;
        double lateMs = NAN;
        REFERENCE_TIME after = 0;
        if (StreamNow(after)) {
            lateMs = double(after - it.start) / 1e4;
            const uint32_t mult = std::max<uint32_t>(1, m_mult);
            if (it.kind == 1) {
                // P374: the new count decides unless PUSHMPC_TEST_HOLD_EXEMPT=0; both counts are kept and logged
                const REFERENCE_TIME step = itStep > 0 ? itStep : PairStep(it.start, it.kind);
                const double hz = m_leadHz.load();
                const int64_t refresh = hz > 1.0 ? int64_t(1e7 / hz) : 0;
                const bool oldLate = pm::LateGenerated(after - it.start, step, mult);
                const bool newLate = haveBefore ? pm::AdmissionLateGenerated(before - it.start, after - it.start, step, mult, refresh) : oldLate;
                if (oldLate) m_lateDeliveredRaw++;
                if (oldLate && !newLate) m_heldOnTime++;
                if ((HoldExempt() && !m_heldNetOn.load(std::memory_order_relaxed)) ? newLate : oldLate) m_lateDelivered++;   // P376: the net counts held rows again
            }
        }
        { const uint32_t fi = m_ftN.load(std::memory_order_relaxed); m_ftQpc[fi % kFtRing].store(q0, std::memory_order_relaxed); m_ftN.store(fi + 1, std::memory_order_release); }
        // P902 (R4b): graph A's ring, only while the box can show the graph (OSD on, Stats detail; else Feed returns at once). Target =
        // the source pair step / multiplier (the last non-zero one; none yet = no feed); the latch restarts on a new file or a seek
        if (const bool want = m_cfg.user.osd != pm::OsdMode::Off && m_cfg.user.osdDetail == pm::OsdDetail::Stats; !want) m_osdGraph->Feed({}, 0.0, 0.0, false);
        else {
            if (itStep > 0) m_osdGraphTgtUs = double(itStep) / 10.0 / double(std::max<uint32_t>(1, m_mult));
            const uint32_t fs = m_osdFileSerial.load(std::memory_order_relaxed);
            if (m_osdGraphKeys.Changed(fs, it.gen, m_osdRunSerial.load())) m_osdGraph->Reset();   // P903: + resume
            if (m_osdGraphTgtUs > 0.0 && !OsdGraphResetKeys::BeforeResume(q0, m_osdResumeQpc.load())) {   // P903: read after the serial
                OsdFrameSample gs; gs.qpc = q0; gs.presentQpc = q1; gs.due = it.start; gs.targetUs = uint32_t(std::lround(m_osdGraphTgtUs));
                gs.kind = uint8_t(it.kind); gs.fgLevel = uint8_t(m_fgLevel.load()); gs.timeSrc = kOsdTsHanded | kOsdTsPresented;
                m_osdGraph->Feed(gs, QpcFreq(), m_leadHz.load(), true);
            }
        }
        m_osdQueue.store(int(depth), std::memory_order_relaxed);
        // P370: column 11 = late at the Deliver start (ms; nan when the clock was not readable)
        if (m_csv) fprintf(m_csv, "%.3f,%.3f,%.3f,%d,%llu,%.3f,%zu,%.3f,0,%d,%.3f\n", QpcMs(q0), QpcMs(q1 - q0), it.start / 1e4, it.kind, it.src, lateMs, depth, QpcMs(q0 - it.copiedQpc), m_fgLevel.load(),
            haveBefore ? double(before - it.start) / 1e4 : NAN);
        if (m_csv && QpcMs(q1 - m_csvFlushQpc) > 300.0) { fflush(m_csv); m_csvFlushQpc = q1; } // readable while paused/stepping
        if (FAILED(hr) && m_lastDeliverHr != hr) Log(std::format("Deliver -> 0x{:08X}", uint32_t(hr)));
        m_lastDeliverHr = hr;
        it = {};
    }
    if (have && it.sample) it.sample->Release();
    if (m_csv) fflush(m_csv);
    if (hAvrt) AvRevertMmThreadCharacteristics(hAvrt);
    timeEndPeriod(1);
}

// Round 6: the armed held-frame route's measured work from pushcore's route block: the hosts' one reader
// (PushMpcRouteCost.h, the mpv engine uses the same one; round 12b adds whether the compose carried line art)
static pm::RouteCost RouteCostOf(const PushCoreStats& st, bool ok) { return pm::RouteCostFromStats(st, ok); }
// FG admission, ported from the fork (PushFps.cpp AdmissionTick, M2c): 250-ms windows of generated frames delivered /
// late (dropped late here, or Deliver returned after half an output interval); step down after two bad windows (or
// four mild ones from full groups); step up when pushcore's measured cost predicts that full groups fit 92 % of the
// source interval in stream time; a flush keeps the level and re-decides it at once from the measured cost.
void CPushMpcFilter::AdmissionTick()
{
    const int64_t q = Qpc();
    const bool rateChanged = m_admRateChanged.exchange(false);
    const bool flushed = m_admFlushed.exchange(false) || rateChanged;
    if (!flushed && QpcMs(q - m_admQpc) < 250.0) return;
    const double ladDtMs = m_admQpc ? QpcMs(q - m_admQpc) : 0.0;
    m_admQpc = q;
    // P645: a new graph's ladder reset (raised off this thread by Rung2NewGraph), then the pending half's tick and the cap sweep;
    // stored only on a change (half off: pending never set, cap 0 -> no store, as before)
    // P648: republish zeros on the consume; the tick's view of level + rung 2 is re-read EVERY tick (the copier's writes win)
    // P659: the word is read FIRST, then the reset consumed (the copier raises the reset before its word): a new graph after this
    // read fails every store of this tick (epoch changed) and re-raises the reset; one read before it sees the reset here
    // P659 (critic): an epoch moved since the last tick's view also resets m_ladder (a reset consumed against the old word)
    pm::LadderTickTopOut ladTop;
    {
        const uint64_t wNow = m_ladWord.load();
        const uint32_t epochOnlyTo = m_ladEpochOnlyTo.load();   // P699: after the word (the bump stores the marker first)
        const bool resetRaised = m_ladderReset.exchange(false);
        // P683 (B2b-1): a source change clears the cost memory (consumed every tick); then the memory re-seeds the cost fields
        // (identity on a ctl that kept them; after a reset the ask, pending + its timer, taken and dead come back)
        const bool srcChanged = m_ladCostClear.exchange(false);
        // P721: reset (P699: an epoch-only bump is no reset), clear, re-seed, pos + cap from the word, the cost signal (P690: inert
        // unless a cost ask is pending), the tick, the sweep and the publish signal: one pure step (LadderTickTop)
        ladTop = pm::LadderTickTop(m_ladder, m_ladCostMem, resetRaised, m_ladSeen, wNow, epochOnlyTo, srcChanged,
                                   pm::LadderCostSeenUnpack(m_ladCostSeen.load()), m_trSwapOpen.load(), int(m_mult.load()), ladDtMs);
        m_ladSeen = wNow;
        if (ladTop.reset) m_ladHalfPub = 0;   // P663: no frozen half survives a new graph
        m_ladCostMem = ladTop.mem;
        m_ladder = ladTop.was;
    }
    {
        pm::LadderCtl nc = ladTop.nc;
        // P683: the cost terms compare against the word just read (P721: a new graph keeps its ask, a source change clears it; a re-seeded ask
        // that differs from the word is published again)
        const bool posOrCap = ladTop.publish;   // P681: the cost ask is in the word too
        const bool landed = m_ladder.pending && !nc.pending && !nc.halfDead, gaveUp = m_ladder.pending && !nc.pending && nc.halfDead;
        const pm::LadderCostEnd costEnd = pm::LadderCostEnded(m_ladder, nc);   // P764: from the transition (a failed lowering sets lowerDead, not costDead)
        const bool costLanded = costEnd.landed, costGaveUp = costEnd.gaveUp;
        const int costAskWas = m_ladder.costAsk, costTakenWas = m_ladder.costTaken;   // P756: before the store (it overwrites m_ladder)
        const bool r2Was = m_ladder.pos.rung2On; const int capWas = m_ladder.cap;
        bool stored = true;
        if (posOrCap) stored = LadderStore(nc); else { m_ladder = nc; LadCostRemember(); }   // P683: the pending timer too
        if (stored) {   // P659: a lost store = a new graph came in: no bookkeeping, no line
        // P648: the pending half's bookkeeping (one line each; the on-screen kit greps "the half-step landed" / "the half-step gave up")
        if ((landed || gaveUp) && r2Was != nc.pos.rung2On) m_rung2Change = q;
        if (landed) Log(std::format("FG ladder: the half-step landed at {}x (the cap held) [P648]", capWas));
        if (gaveUp) {   // GiveUp -> 2X: as a step down (history, grace, hold, change count)
            m_admHistN = 0; m_admGood = 0; m_admGrace = 2;
            m_admLastDown = q; m_admHoldUntil = q + int64_t(m_admBackoffS * QpcFreq()); m_admLastProbe = q; ++m_admChanges;
            Log(std::format("FG ladder: the half-step gave up ({}x not applied within {:.0f} s) -> 2X midpoints; no half-step on this graph [P648]", capWas, pm::kHalfPendingMaxMs / 1000.0));
        }
        // P681 (B2a): the per-frame-cost rung's end (the next confirmed bad window takes the frame-rate step after a give-up)
        if (costLanded && ladTop.costSame) {   // P787: a lowering with nothing dearer to build: no rebuild, so no window reset, no hold
            Log(std::format("FG ladder: {} ask lowered without a rebuild (cap code {} -> {}: the dearer code plans the running graph, nothing dearer to build; no retry timer, no hold) [P787]", pm::LadderStepName(costTakenWas), costTakenWas, nc.costTaken));
        }
        else if (costLanded) {
            // P707 (orchestrator 12-06): the cheaper plan is judged on fresh windows (no frame-rate step from windows before the landing)
            const pm::LadderAdmReset ar = pm::LadderCostLandAdm(true, m_admHistN, m_admGood, m_admGrace.load());
            m_admHistN = ar.histN; m_admGood = ar.good; m_admGrace = ar.grace;
            if (ar.scrReset) m_scrGate.Reset();   // P713 (c): no catastrophic step from pre-landing windows
            // P809: the deband step (code 5) is named as such; codes 1-4 keep the upscaler wording
            if (nc.costTaken < costTakenWas) Log(std::format("FG ladder: {} step landed (recovery: cap code {} -> {}, the dearer per-frame graph runs at the same frame rate; window history cleared [P707]) [P756]", pm::LadderStepName(costTakenWas), costTakenWas, nc.costTaken));
            else Log(std::format("FG ladder: {} step landed (cap code {}: the cheaper per-frame graph runs at the same frame rate; window history cleared [P707]) [P681]", pm::LadderStepName(nc.costTaken), nc.costTaken));
        }
        if (costGaveUp && costAskWas < nc.costAsk) Log(std::format("FG ladder: {} step gave up (recovery: cap code {} did not land; the cheaper graph at code {} keeps running, no new swap; the next lowering waits {:.0f} s (failure {} on this source) [P773], the upscaler step down stays the first rung [P764]) [P756]", pm::LadderStepName(nc.costAsk), costAskWas, nc.costAsk, nc.lowerRetryMs / 1000.0, nc.lowerFails));
        else if (costGaveUp) Log(std::format("FG ladder: {} step gave up (cap code {}: no cheaper graph landed; the ask falls back to code {}) -> the next step down is the frame rate [P681]; the {} step and its lowering come back in {:.0f} s (failure {} on this source) [P787]", pm::LadderStepName(costAskWas), costAskWas, nc.costAsk, pm::LadderStepName(costAskWas), nc.deadRetryMs / 1000.0, nc.deadFails));
        if (nc.costHeld && !ladTop.was.costHeld)   // P795: once per held stretch
            Log(std::format("FG ladder: {} ask lowering waits (cap code {} -> {}: Auto holds the dearer plan back for now; no timer, no failure, re-checked when the hold ends) [P795]", pm::LadderStepName(nc.costTaken), nc.costTaken, nc.costAsk));
        if (costEnd.withdrawn)
            Log(std::format("FG ladder: the held {} ask lowering was withdrawn (off full; cap code {} keeps running, no failure) [P795]", pm::LadderStepName(nc.costTaken), nc.costTaken));
        if (pm::LadderCostEndHolds(costEnd)) {   // P773: as a landing: Auto republishes at once (P745) and no rung until it did or 1 s (P749)
            m_ladLandQpc = Qpc();   // the clock first, then the serial (as Rung2NewGraph)
            m_ladWakeSerial++;
        }
        }
    }
    const uint64_t presAll = m_delGen, lateAll = m_dropGen + m_lateDelivered, dropAll = m_dropGen;
    uint64_t pres = presAll - m_admGenPresented, late = lateAll - m_admGenLate;
    const uint64_t dropped = dropAll - m_admGenDropped;
    m_admGenPresented = presAll; m_admGenLate = lateAll; m_admGenDropped = dropAll;
    bool lateLoadHit = false;   // P504 TEST ONLY: the knob raised this window's late count (pres + late kept); the frames CSV stays real
    if (LateLoad().on) {
        if (!m_lateLoadT0 && presAll > 0) m_lateLoadT0 = q;
        const uint64_t gen = pres + late, l2 = pm::TestLateInject(late, gen, m_lateLoadT0 ? QpcMs(q - m_lateLoadT0) : -1.0, LateLoad(), m_rung2On.load());
        if (l2 != late) { lateLoadHit = true; late = l2; pres = gen - l2; }
    }
    const uint64_t rawW = m_lateDeliveredRaw - m_admRawAtLast, heldW = m_heldOnTime - m_admHeldAtLast;   // P370: this window, both counts
    m_admRawAtLast = m_lateDeliveredRaw; m_admHeldAtLast = m_heldOnTime;
    // P455: the renderer's own counts for this window (IQualProp of the downstream filter, queried fresh and released at
    // once like P370's poll, which has called the same getters on this thread once per second since P370): read once per
    // window, before any exit, so every delta covers exactly one window. A reset (smaller value) gives no evidence.
    pm::AdmCsvRow row;
    bool straddle = false;
    row.qpcMs = QpcMs(q); row.winMs = m_admQpQpc ? QpcMs(q - m_admQpQpc) : -1.0;
    row.pres = pres; row.late = late; row.dropped = dropped; row.lateRaw = rawW; row.held = heldW;
    row.level = m_fgLevel.load(); row.mult = m_mult.load(); row.refreshHz = m_leadHz.load();
    row.srcStepMs = m_ptsStepMs > 0 ? m_ptsStepMs.load() : double(m_atpf) / 1e4;
    {
        ComPtr<IBaseFilter> d = m_down;
        ComPtr<IQualProp> qp;
        int dr = -1, dp = -1;
        const bool ok = d && SUCCEEDED(d->QueryInterface(IID_IQualProp, reinterpret_cast<void**>(qp.GetAddressOf()))) && qp && SUCCEEDED(qp->get_FramesDrawn(&dr)) && SUCCEEDED(qp->get_FramesDroppedInRenderer(&dp));
        const uint64_t delAll = m_delivered.load(), delW = delAll - m_admDelAtLast;
        m_admDelAtLast = delAll;
        if (ok) {
            if (m_admQpState != 1) Log("FG admission: the renderer has IQualProp counters: a step-down needs the screen to confirm it (frames expected by the clock against drawn + dropped in the renderer) [P455]");
            m_admQpState = 1;
            // P456: stuck (this filter delivered frames, drawn and dropped both still) or reset counters: this window's screen
            // term is unknown (today's rule decides it); kScrUnknownFallback in a row: the stream falls back for good
            if (m_scrCnt.Read(dr, dp, m_State == State_Running ? delW : 0, row.scr))   // paused / stopped: a still count is no evidence
                Log(std::format("FG admission: the renderer's counters stood still or went back for {} windows in a row while this filter delivered frames (drawn {}, dropped {}): step-downs follow the delivery counts alone for this stream (the rule before P455) [P456]",
                    pm::kScrUnknownFallback, dr, dp));
            m_admQpDrawn = dr; m_admQpDropped = dp;
        } else if (d) {
            if (m_admQpState != 0) Log("FG admission: the renderer has no IQualProp counters: step-downs follow the delivery counts alone (the rule before P455) [P455]");
            m_admQpState = 0; m_admQpDrawn = m_admQpDropped = -1; m_scrCnt.Lost();
        }
        m_admQpQpc = q;
        row.qpState = m_admQpState == 1 && m_scrCnt.fallback ? 2 : m_admQpState;   // 2 = counters stuck: fell back (P456)
        // P456: a level / multiplier change since the last window (this tick's own step at its end, a swap or quick handover
        // setting m_mult) means the window straddles it
        straddle = m_scrLastLevel >= 0 && (row.level != m_scrLastLevel || row.mult != m_scrLastMult);
        m_scrLastLevel = row.level; m_scrLastMult = row.mult;
    }
    const char* admAction = nullptr;   // P455: the CSV line's action (set where the tick steps; else derived from the exit)
    auto admCsv = [&](const char* exitWhy, int feed) {
        if (!m_admCsv) return;
        row.grace = m_admGrace.load(); row.histN = m_admHistN; row.goodRun = m_admGood; row.backoffS = m_admBackoffS;
        row.holdUntilLeftMs = m_admHoldUntil > q ? QpcMs(m_admHoldUntil - q) : 0.0; row.heldNetOn = m_heldNetOn.load();
        const char* action = admAction ? admAction : feed < 0 ? "reset" : (feed == 2 && std::strncmp(exitWhy, "history pushed", 14) == 0) ? "keep" : "left out";
        char buf[1024];
        const int len = pm::AdmCsvLine(buf, sizeof buf, row, action, exitWhy);
        if (len > 0) fwrite(buf, 1, std::min<size_t>(size_t(len), sizeof buf - 1), m_admCsv);
        if (QpcMs(q - m_admCsvFlushQpc) > 300.0) { fflush(m_admCsv); m_admCsvFlushQpc = q; }
    };
    // P376 (P375 critic b): the safety net, every window (also when the admission does not judge it), exemption on only
    if (HoldExempt() && m_heldNet.Window(pres, heldW)) {
        m_heldNetOn = m_heldNet.active;
        if (m_heldNet.active) {
            m_heldNetQpc = q; m_heldNetRawAt = m_lateDeliveredRaw; m_heldNetHeldAt = m_heldOnTime;
            Log(std::format("FG admission: held-on-time safety net ON: renderer-held frames over 30 % of the generated frames delivered in {} windows in a row ({:.1f} s; this window {} of {}): held frames count as late again (old rule) for the admission and the Auto cap [P376]",
                pm::kHeldNetEnterWins, 0.25 * pm::kHeldNetEnterWins, heldW, pres));
        } else {
            Log(std::format("FG admission: held-on-time safety net off after {:.1f} s: held frames back at or under 30 % for {} windows in a row; while on: late by the old stamp {}, held on time {} [P376]",
                QpcMs(q - m_heldNetQpc), pm::kHeldNetExitWins, m_lateDeliveredRaw - m_heldNetRawAt, m_heldOnTime - m_heldNetHeldAt));
        }
    }
    // P282: the swap admission trace (shadow only, nothing below reads it): one "FG admission trace:" line per window while
    // a seamless swap is open and 2 s past its end, at every exit of this tick (the gate reads atomics, not m_coreLock)
    const bool trOpen = m_trSwapOpen.load();
    const int64_t trStart = m_trSwapQpc.load(), trHo = m_trHandoverQpc.load(), trEnd = m_trEndQpc.load();
    const uint32_t trId = m_trSwapId.load();
    const bool trOn = trId != 0 && pm::SwapTraceSpan(trOpen, (trOpen || !trEnd) ? -1.0 : QpcMs(q - trEnd));
    if (trOn && m_trSeenId != trId) {
        m_trSeenId = trId; m_trLines = 0; m_trRetired = false;
        m_trBuilt.Seed(m_admHist, m_admHistN, m_admGrace.load(), m_fgLevel.load()); m_trDesigned = m_trBuilt;
    }
    const bool trQuick = m_trQuick.load();
    if (trOn && !trOpen && trHo && !m_trRetired) {
        m_trRetired = true; m_trBuilt.NewGraph(); m_trDesigned.NewGraph();
        if (trQuick) m_trBuilt.grace = m_trDesigned.grace = 8;   // P289: the quick retire keeps the quick start's 8 grace windows
    }
    bool trExcused = false, trSevere = false;
    std::string trBusyNote;   // P343: the busy-lock fallback's figures, appended to the trace's reason (trace only)
    // feed: 2 = a judged window (both shadows), 1 = a window the real tick lost (as designed only), 0 = left out by the
    // normal rules too (hold excuse), -1 = the history reset (both)
    auto trace = [&](const char* exitWhy, int feed) {
        admCsv(exitWhy, feed);   // P455: every exit of the tick, traced or not
        if (!trOn) return;
        std::string built, designed;
        if (feed == 2) {
            const pm::AdmCf b = m_trBuilt.Window(uint32_t(pres), uint32_t(late));
            built = pm::AdmCfText(b, m_trBuilt.level);
        } else if (feed == 1) built = "window lost (not judged)";
        if (feed >= 1) {
            const pm::AdmCf d = m_trDesigned.Window(uint32_t(pres), uint32_t(late));
            designed = pm::AdmCfText(d, m_trDesigned.level);
        }
        if (feed == 0) built = designed = "left out (hold excuse)";
        if (feed < 0) { m_trBuilt.ResetHistory(); m_trDesigned.ResetHistory(); built = designed = "history reset"; }
        if (m_trLines >= uint32_t(pm::kSwapTraceLines)) return;
        ++m_trLines;
        const std::string why = (trSevere ? std::string("grace window, severe: judged; ") + exitWhy : std::string(exitWhy)) + trBusyNote;
        const char* phase = trQuick ? (trOpen ? "after quick handover" : "after quick retire")
                                    : trOpen ? (trHo ? "after handover" : "before handover") : (trHo ? "after retire" : "after the swap was abandoned");
        Log(pm::SwapTraceLine({ QpcMs(q - trStart), phase, why.c_str(),
            pres, late, dropped, m_fgLevel.load(), m_admGrace.load(), trExcused, built.c_str(), designed.c_str() }));
    };
    if (!m_cfg.admission || m_mult < 2 || m_reloading || m_mode != Mode::Active) {
        m_admHistN = 0; m_admGood = 0; m_scrGate.Reset();
        trace("not judged: admission off, single multiplier, reloading or not active (history reset)", -1);
        return;
    }
    int level = m_fgLevel;
    PushCoreStats st = { sizeof(st) };
    bool statsOk = true;
    bool swapOpen = false; double swapMs = -1;   // P278: the swap's overlap (m_swap, m_swapQpc: under m_coreLock)
    bool oldAttached = false;                    // P289: an old graph still attached after a handover (m_oldCore, under m_coreLock)
    bool busyJudged = false; pm::BusySwapPath busyPath = pm::BusySwapPath::NoLiveSwap;   // P351: the busy-lock fallback's swap-excuse path
    {
        // try-lock: runs on the delivery thread, which never waits for pushcore; busy -> this tick is skipped
        std::unique_lock<std::mutex> lk(m_coreLock, std::try_to_lock);
        if (lk.owns_lock()) {
            m_admBusyRun = 0; m_admBusyPathLogged = -1;
            swapOpen = m_swap; swapMs = m_swap ? QpcMs(q - m_swapQpc) : -1;
            oldAttached = m_oldCore != nullptr;
            m_admLastSwapOpen = swapOpen; m_admLastOldAttached = oldAttached; m_admLastSwapQpc = m_swap ? m_swapQpc : 0;
            m_admLastLockedQpc = q;   // P343: trace only
            if (!m_core || m_api->stats(m_core, &st) != PUSHCORE_OK) { st.fullCostRecentMs = st.reducedCostRecentMs = st.fullCostWindowMs = st.reducedCostWindowMs = -1; statsOk = false; }
            // P663: the half-step's cached sources, taken with the lock (RetireOld clears m_oldCore and sets m_mult under it, so an old graph
            // still attached covers the whole window where these stats describe the new graph while m_mult is the old one's), tagged
            // with the ladder epoch this tick read (a new graph since then = another epoch = not used)
            m_halfStatsOk = statsOk; m_halfHandover = oldAttached; m_halfStatsEpoch = pm::LadderUnpack(m_ladSeen).epoch;
            m_halfLiveMax = pm::LadderLiveMultMax(statsOk, st.structSize, PUSHCORE_STATS_SIZE_LIVE_MULT, st.liveMultiplierMax);
        } else if (++m_admBusyRun < kAdmBusyJudgeAfter) {
            trace("skipped: the core lock was busy (this window is lost)", 1); return;
        } else {
            // P324: the lock stayed busy for kAdmBusyJudgeAfter windows in a row (a graph thread blocked in a stage):
            // judged from this thread's own counts (late, dropped) without pushcore's costs, with the swap state from
            // the last window that had the lock, so a step-down is never lost for whole seconds while frames are late
            swapOpen = m_admLastSwapOpen; swapMs = swapOpen && m_admLastSwapQpc ? QpcMs(q - m_admLastSwapQpc) : -1;
            oldAttached = m_admLastOldAttached;
            st.fullCostRecentMs = st.reducedCostRecentMs = st.fullCostWindowMs = st.reducedCostWindowMs = -1; statsOk = false;
            if (m_admBusyRun == kAdmBusyJudgeAfter) Log(std::format("FG admission: the core lock was busy for {} windows in a row; judging from the delivery counts (no cost figures) until it frees", m_admBusyRun));
            // P351 (orchestrator decision; PushMpcAdmission.h BusyLockSwapExcuse): the swap excuse may apply only when the
            // swap's live flags (trace atomics, set without the lock) say a swap is open now, before its handover, with the
            // last locked cost figures at most 1 s old; otherwise unchanged (no excuse: real lateness keeps counting). Only
            // the swap excuse uses this; the overlap rule, the hold excuse and the step-up keep the inputs above
            busyJudged = true;
            const double costAge = m_admLastCostQpc ? QpcMs(q - m_admLastCostQpc) : -1.0;
            busyPath = pm::BusyLockSwapExcuse(trOpen, trHo != 0, trOpen && trStart ? QpcMs(q - trStart) : -1.0, costAge,
                                              m_admLastPredictedFull, m_admLastBudget, uint64_t(pres), uint64_t(late));
            if (m_admBusyPathLogged != int(busyPath)) {   // the first judged busy window and every change of path
                m_admBusyPathLogged = int(busyPath);
                Log(std::format("FG admission: lock busy {} windows: {} (live swap open {}{}{}; last locked full groups {} against budget {}, {} old; {} of {} late)",
                    m_admBusyRun, pm::BusySwapPathText(busyPath), trOpen ? "yes" : "no", trOpen && trStart ? std::format(", +{:.0f} ms since start", QpcMs(q - trStart)) : std::string(),
                    trOpen && trHo ? ", handed over" : "",
                    m_admLastPredictedFull > 0 ? std::format("{:.1f} ms", m_admLastPredictedFull) : std::string("none"),
                    m_admLastBudget > 0 ? std::format("{:.1f} ms", m_admLastBudget) : std::string("none"),
                    costAge >= 0 ? std::format("{:.0f} ms", costAge) : std::string("never"), late, pres + late));
            }
            // P343 (P342 item 7, trace only: the judgment above is unchanged, real lateness counts as before): the trace says
            // what this window was judged with and what it did not have: the swap state used (the last locked window's)
            // against the swap's own flags now (the trace atomics, set without the lock), and the last locked cost figures
            if (trOn) {
                const bool liveOpen = m_trSwapOpen.load(); const int64_t liveStart = m_trSwapQpc.load(), liveHo = m_trHandoverQpc.load();
                trBusyNote = std::format(" [lock busy {} windows: judged with the swap state of the last locked window {:.0f} ms ago (swap open {}{}), no live cost figures; swap excuse path: {}; "
                                         "the swap's own flags now: open {}{}{}; last locked full groups predicted {} against budget {}]",
                    m_admBusyRun, m_admLastLockedQpc ? QpcMs(q - m_admLastLockedQpc) : -1.0, swapOpen ? "yes" : "no", swapOpen && swapMs >= 0 ? std::format(", +{:.0f} ms", swapMs) : std::string(),
                    pm::BusySwapPathText(busyPath),
                    liveOpen ? "yes" : "no", liveOpen && liveStart ? std::format(", +{:.0f} ms since start", QpcMs(q - liveStart)) : std::string(),
                    liveOpen && liveHo ? std::format(", handover +{:.0f} ms ago", QpcMs(q - liveHo)) : std::string(),
                    m_admLastPredictedFull > 0 ? std::format("{:.1f} ms", m_admLastPredictedFull) : std::string("none"),
                    m_admLastBudget > 0 ? std::format("{:.1f} ms", m_admLastBudget) : std::string("none"));
            }
        }
    }
    if (statsOk) {   // P497: rung 2 polled from every locked window's stats; a busy-lock window keeps the last value
        const bool avail = pm::Rung2Available(st, true);
        if (avail != m_rung2Avail.load()) Log(std::format("FG ladder: rung 2 (VFG fast model, rate held) {} [P497]", avail ? "available" : "not available on this graph"));
        m_rung2Avail = avail;
        if (!avail && m_ladder.pos.rung2On) if (pm::LadderCtl nc = m_ladder; nc.pos.rung2On = false, LadderStore(nc)) { m_rung2Change = q; Log("FG ladder: rung 2 -> normal model (the fast model is not loaded on this graph; level 0 was already sent) [P497]"); }
    }
    {
        // P663: the half-step from its sources (k = the applied multiplier, one load; a busy-lock window uses the last locked
        // stats while the ladder epoch is the same). P667: the half is on (LadderAvailRoundA reads m_ladHalfPub with m_ladHalfFor)
        const pm::LadderHalfSrc hs{ int(m_mult.load()), m_halfStatsOk && m_halfStatsEpoch == pm::LadderUnpack(m_ladSeen).epoch, m_halfLiveMax,
                                    m_halfHandover, m_autoOwnsMult.load(), m_halfEvenFor.load() };
        const int half = pm::LadderHalfFromSrc(m_ladHalfPub, m_ladder.cap, hs);
        if (half != m_ladHalfPub) Log(std::format("FG ladder: half-step available: {} (applied {}x, live up to {}x{}, Auto owns the multiplier {}, even half for {}x) [P667]",
                                                  half > 0 ? std::format("{}x", half) : std::string("none"), hs.appliedMult, hs.liveMultMax, hs.statsOk ? "" : " (stale stats)",
                                                  hs.autoOwnsMult ? "yes" : "no", hs.evenFor));
        m_ladHalfPub = half; m_ladHalfFor = hs.appliedMult;
    }
    const double budget = (m_ptsStepMs > 0 ? m_ptsStepMs.load() : double(m_atpf) / 1e4) * 0.92;
    double ratio = 2.2;
    if (st.fullCostWindowMs > 0 && st.reducedCostWindowMs > 0) ratio = std::clamp(st.fullCostWindowMs / st.reducedCostWindowMs, 1.6, 3.0);
    // round 6: the armed held-frame route's measured work (source repair, hold compose, the test) is GPU time the graph's
    // stage costs do not contain; it is added to every prediction as its own term (it does not scale with the group)
    const double routeMs = pm::RouteMeanMs(RouteCostOf(st, statsOk));
    m_admRouteMs = routeMs;
    double groupFull = -1;
    if (st.fullCostRecentN >= 8 && st.fullCostRecentMs > 0) groupFull = st.fullCostRecentMs;
    else if (st.reducedCostRecentN >= 8 && st.reducedCostRecentMs > 0) groupFull = st.reducedCostRecentMs * ratio;
    const double predictedFull = groupFull > 0 ? groupFull + routeMs : -1;
    const bool fullFits = predictedFull > 0 && predictedFull <= budget;
    if (statsOk) { m_admLastPredictedFull = predictedFull; m_admLastBudget = budget; m_admLastCostQpc = q; }   // P343: trace; P351: the busy-lock swap excuse
    {   // P455: the cost inputs of the screen gate and the CSV line; a busy-lock window uses the last locked figures when <= 1 s old
        row.statsOk = statsOk; row.busyRun = m_admBusyRun; row.fullRecentMs = st.fullCostRecentMs; row.fullRecentN = int(st.fullCostRecentN);
        row.reducedRecentMs = st.reducedCostRecentMs; row.reducedRecentN = int(st.reducedCostRecentN); row.ratio = ratio; row.routeMs = routeMs;
        row.predictedFull = predictedFull; row.budget = budget;
        row.costAgeMs = m_admLastCostQpc ? QpcMs(q - m_admLastCostQpc) : -1.0;
        const double pf = statsOk ? predictedFull : (row.costAgeMs >= 0 && row.costAgeMs <= 1000.0 ? m_admLastPredictedFull : -1.0);
        row.scr.costKnown = pf > 0; row.scr.costOver = pf > 0 && pf > budget;
        row.swapOpen = swapOpen; row.oldAttached = oldAttached; row.trOpen = trOpen; row.quickPhase = m_quickPhase.load();
        row.msSinceSwapStart = trStart ? QpcMs(q - trStart) : -1.0; row.msSinceHandover = trHo ? QpcMs(q - trHo) : -1.0;
        const int64_t td = m_lastTeardownQpc.load();
        row.msSinceTeardown = td ? QpcMs(q - td) : -1.0;
        row.scr.transition = swapOpen || oldAttached || row.quickPhase || trOpen || (td && row.msSinceTeardown < pm::kScrTeardownMs) || straddle;
        // P456: a straddling window: the expected figure would need the multiplier of the graph that delivered each frame,
        // which the filter does not record: unknown (expected 0), a transition window (never missing, no backstop count)
        if (straddle && row.scr.unknown == pm::ScrUnknown::No) row.scr.unknown = pm::ScrUnknown::Straddle;
        row.scr.expected = row.scr.qpOk && row.scr.unknown == pm::ScrUnknown::No ? pm::ScrExpected(row.srcStepMs, row.mult, level, row.refreshHz, row.winMs) : 0;
    }
    // round 6 (F5): after a pair held whole, while the measured cost fits (PushMpcAdmission.h HoldExcuse)
    const int64_t wholeHolds = statsOk && (g_coreFeatures & PUSHCORE_FEATURE_ANIME_HOLD) && st.structSize >= offsetof(PushCoreStats, hudLockState) ? int64_t(st.holdFlashes) : -1;
    const bool holdExcused = m_holdExcuse.Window(wholeHolds, fullFits);
    row.holdExcused = holdExcused;   // P455: the CSV line
    if (flushed) {
        m_admHistN = 0; m_admGood = 0; m_scrGate.Reset();
        // Round 2 (F9): a faster playback rate shortens the interval at once; full groups measured clearly over the new
        // budget step down before their frames go late (fix round 1: 56 of 56 late in the first 0.5 s at 0.5x -> 1.0x)
        // until the Auto thread's new graph is ready. The 15 % margin keeps graphs that still fit (2.0x at 5x: 0.6 %
        // late in fix round 1) on full groups.
        if (rateChanged && level == 0 && predictedFull > budget * 1.15 && !m_ladder.pos.halfOn && !m_ladder.pending && pm::RateChangeTakesRung2(level, m_rung2On.load(), m_rung2Avail.load())) {
            // P498 (b): the lower per-frame cost first: rung 2 (the VFG fast model, rate held); a further confirmed bad
            // window takes the FG step-down as usual
            { pm::LadderCtl nc = m_ladder; nc.pos = { 0, true, false }; if (!LadderStore(nc)) { trace("rate change rung 2 dropped: a new graph came in", -1); return; } }   // P645: through the one store
            m_rung2Retrips = pm::Rung2RetripsAtOtherEntry(m_rung2Retrips, m_rung2ReturnAt ? QpcMs(q - m_rung2ReturnAt) : -1.0);   // P511
            m_rung2Change = q; m_admGrace = 2;
            m_admLastDown = q; m_admHoldUntil = q + int64_t(1.0 * QpcFreq()); m_admLastProbe = q;
            ++m_admChanges; admAction = "down (rate change, rung 2)";
            Log(std::format("FG ladder: playback rate change; full groups measured {:.1f} ms against the new budget {:.1f} ms -> rung 2: the VFG fast model, every generated frame kept (level 3 sent) [P498]",
                predictedFull, budget));
            trace("playback rate change: rung 2 (history reset)", -1);
            return;
        }
        if (rateChanged && level == 0 && predictedFull > budget * 1.15) {
            const double reduced = ((st.reducedCostRecentN >= 8 && st.reducedCostRecentMs > 0) ? st.reducedCostRecentMs : groupFull / ratio) + routeMs;
            // P645 (P630 decision 1): backstop-class, one backstop step per level up to the cost-sized target
            m_ladder.pos.level = level; m_ladder.pos.rung2On = m_rung2On.load();
            const pm::LadderCtl nc = pm::LadderCtlBackstopTo(m_ladder, reduced <= budget ? 1 : 2);
            const bool r2Was = m_ladder.pos.rung2On;
            if (!LadderStore(nc)) { trace("rate change step dropped: a new graph came in", -1); return; }   // P659
            level = nc.pos.level; m_admGrace = 2;
            if (r2Was && !nc.pos.rung2On) m_rung2Change = q;   // P497: an FG level above 0 is never on rung 2
            m_admLastDown = q; m_admHoldUntil = q + int64_t(1.0 * QpcFreq()); m_admLastProbe = q;
            ++m_admChanges; admAction = "down (rate change)";
            Log(std::format("FG admission: playback rate change; full groups measured {:.1f} ms against the new budget {:.1f} ms -> {} (reduced predicted {:.1f} ms)",
                predictedFull, budget, level == 1 ? "2X midpoints only (PushFPS reduced groups)" : "no generated frames", reduced));
            trace("playback rate change: stepped down (history reset)", -1);
            return;
        }
        if (level > 0 && fullFits) {
            // P645 (P630 decision 2): a held cap lands on the half (cap kept); none: full groups as before
            m_ladder.pos.level = level; m_ladder.pos.rung2On = m_rung2On.load();
            const pm::LadderCtl nc = pm::LadderCtlFlushUp(m_ladder);
            if (LadderStore(nc)) {   // P659: a lost store (new graph) = no count, no line
                m_admLastUp = q; ++m_admChanges;
                Log(std::format("FG admission: flush; full groups predicted to fit ({:.1f} of {:.1f} ms) -> {}", predictedFull, budget, nc.pos.halfOn ? "the half-step (cap kept)" : "full groups"));
            }
        } else if (level > 0) {
            Log(std::format("FG admission: flush; keeping {} (full groups predicted {:.1f} ms, budget {:.1f} ms)", level == 1 ? "2X midpoints" : "no generated frames", predictedFull, budget));
        }
        trace("flush or rate change (history reset)", -1);
        return;
    }
    if (m_State != State_Running) { m_admHistN = 0; m_admGood = 0; m_scrGate.Reset(); trace("not judged: not running (history reset)", -1); return; }
    // P455: this window's screen evidence into the gate before every excuse below, so the catastrophic backstop (more than
    // half the frames missing on screen for 2 s) steps down even inside a swap or the quick start (orchestrator decision 2)
    m_scrGate.Push(row.scr);
    // P460: the same window into the delivery check's own screen history (Auto loop reads the atomics)
    if (m_admQpState == 1 && !m_scrCnt.fallback) {
        m_capScr.Push(row.scr);
        m_capScrValidA = m_capScr.valid; m_capScrConfA = m_capScr.confirmed; m_capScrExpA = m_capScr.expected; m_capScrMissA = m_capScr.missing;
    }
    // the step down (P455: one place for every rule; the history, the backoff and the log line as before)
    auto stepDown = [&](const char* rule, bool backstop = false, bool costRelease = false) {
        {   // P749: no rung after a landing until Auto republished the cost code for it (or 1 s); serial first, then the clock
            const uint32_t landSer = m_ladWakeSerial.load(); const int64_t landQ = m_ladLandQpc.load();
            if (pm::LadderPostLandHeld(backstop, landSer, m_ladCostPubFor.load(), landQ ? QpcMs(q - landQ) : pm::kPostLandHoldMs)) {
                if (m_ladHoldLogged != landSer) { m_ladHoldLogged = landSer; Log("FG ladder: a landing or an upscaler give-up came in and Auto has not republished the upscaler step yet -> no rung for up to 1 s [P749/P773]"); }
                return;   // as LadderStepHeld: no step, reset, count or trace row
            }
        }
        if (pm::LadderStepHeld(m_ladder, backstop, costRelease)) return;   // P648: LadderCtlDown takes no step while the half is pending: no reset, count or log either; P681: nor while the cost rung is
        uint32_t p = 0, l = 0;
        const int nWin = m_admHistN;
        for (int i = 0; i < nWin; ++i) { p += m_admHist[i].pres; l += m_admHist[i].late; }
        // P497: the ladder (PushMpcAdmission.h LadderDown): rung 2 first where available, the FG step-down last
        // P498 (f): the catastrophic backstop takes the FG step at once (never delayed by a rung-2 try)
        // P640: through the ladder controller (half gated off in round a; the position is synced from the not-yet-wired direct sites)
        m_ladder.pos.level = level; m_ladder.pos.rung2On = m_rung2On.load();
        const pm::LadderCtl before = m_ladder;
        const pm::LadderCtl nc = pm::LadderCtlDown(m_ladder, LadderAvailRoundA(trOpen || swapOpen), backstop, costRelease);
        const pm::LadderState ls{ nc.pos.level, nc.pos.rung2On };
        const bool r2Was = m_ladder.pos.rung2On;
        // P498 (d) / P659: the whole step in one store (the submit reads one word: never level 0 with rung 2 off in between);
        // a lost store (a new graph came in) = no backoff, history reset, hold, count or line
        if (!LadderStore(nc)) { trace("step down dropped: a new graph came in", -1); return; }
        if (!backstop && pm::LadderCostEnded(before, nc).withdrawn) {   // P795: a bad window withdrew a held lowering: no step; the P773 end path
            m_ladLandQpc = Qpc();   // the clock first, then the serial (as Rung2NewGraph): Auto republishes for the taken ask, no rung until then or 1 s
            m_ladWakeSerial++;
            Log(std::format("FG ladder: {} of {} generated frames late in {:.2f} s -> the held {} ask lowering is withdrawn (cap code {} keeps running, no failure); the next bad window asks the upscaler step first [P795]",
                l, p + l, 0.25 * nWin, pm::LadderStepName(nc.costTaken), nc.costTaken));
            admAction = "down (held lowering withdrawn)";
            trace("held upscaler lowering withdrawn (rate held)", 2);
            return;
        }
        if (!backstop && costRelease && nc.costPending)
            Log(std::format("FG ladder: a severe window with the upscaler step pending and its swap open past the {:.0f} ms swap hold -> the next rung is taken; the upscaler step stays pending (give-up after {:.0f} s) [P738]",
                pm::kSwapHoldMaxMs, pm::kCostSwapMaxMs / 1000.0));
        if (!backstop && pm::LadderCostAskedNow(before, nc)) {   // P681 (B2a): a fresh cost ask (LadderStepHeld returned on a pending one): pos and rate unchanged.
            // Bookkeeping as a step (history reset, grace, hold, count) so the windows judged before the ask cannot step again at once;
            // NO backoff doubling (not a frame-rate flip), no rung-2 stamp or re-trip
            m_admHistN = 0; m_admGood = 0; m_admGrace = 2;
            m_admLastDown = q; m_admHoldUntil = q + int64_t(m_admBackoffS * QpcFreq()); m_admLastProbe = q;
            ++m_admChanges;
            m_costLowerRetrips = pm::Rung2RetripsAfterEntry(m_costLowerRetrips, m_costLowerAt ? QpcMs(q - m_costLowerAt) : -1.0);   // P756: a re-ask soon after a lowering damps the next one
            Log(std::format("FG ladder: {} of {} generated frames late in {:.2f} s -> {} step asked (cap code {}: a cheaper per-frame graph at the same frame rate; no frame-rate step while it is pending except a severe window past the swap hold [P738], give-up after {:.0f} s) [P681: {}]",
                l, p + l, 0.25 * nWin, pm::LadderStepName(nc.costAsk), nc.costAsk, pm::kCostPendingMaxMs / 1000.0, rule));
            m_scrGate.Reset();
            admAction = "down (upscaler step)";
            trace("upscaler step asked (rate held)", 2);
            return;
        }
        if (m_admChanges && QpcMs(q - m_admLastUp) < 3000.0) m_admBackoffS = std::min(30.0, std::max(2.0, m_admBackoffS * 2.0));
        if (ls.rung2On != r2Was) m_rung2Change = q;
        // P508: an entry into rung 2 from the normal model soon after a return from it = a re-trip (the next return waits longer)
        if (ls.rung2On && !r2Was && ls.level == level && level == 0)
            m_rung2Retrips = pm::Rung2RetripsAfterEntry(m_rung2Retrips, m_rung2ReturnAt ? QpcMs(q - m_rung2ReturnAt) : -1.0);
        m_admHistN = 0; m_admGood = 0; m_admGrace = 2;
        m_admLastDown = q; m_admHoldUntil = q + int64_t(m_admBackoffS * QpcFreq()); m_admLastProbe = q;
        ++m_admChanges;
        if (ls.level == level) {
            Log(std::format("FG ladder: {} of {} generated frames late in {:.2f} s -> rung 2: the VFG fast model, every generated frame kept (level 3 sent; back to the normal model after {:.0f} s clean, re-trips {} [P508]; full groups measured {:.1f} ms, budget {:.1f} ms) [P497: {}]",
                l, p + l, 0.25 * nWin, pm::Rung2UpCleanWinsFor(m_rung2Retrips) * 0.25, m_rung2Retrips, predictedFull, budget, rule));
            m_scrGate.Reset();
            admAction = "down (rung 2)";
            trace("stepped down to rung 2 (fast model, rate held)", 2);
            return;
        }
        level = ls.level;   // P498 (d): m_fgLevel already stored above
        Log(std::format("FG admission: {} of {} generated frames late in {:.2f} s -> {} (next predicted step up after {:.0f} s; full groups measured {:.1f} ms{}, budget {:.1f} ms) [P370: last window late by the old stamp {}, held on time {}; totals {} / {}; exemption {}] [P455: {}; screen this window {} of {} expected frames missing (drawn +{}, dropped in renderer +{}); suspicions held back so far {}]",
            l, p + l, 0.25 * nWin, level == 1 ? "2X midpoints only (PushFPS reduced groups)" : "no generated frames", m_admBackoffS, predictedFull, routeMs > 0 ? std::format(" with the held-frame route's {:.1f} ms", routeMs) : std::string(), budget,
            rawW, heldW, m_lateDeliveredRaw, m_heldOnTime, HoldExempt() ? (m_heldNetOn.load() ? "on, safety net ON (held frames count)" : "on") : "off (old rule)",
            rule, row.scr.qpOk ? int64_t(row.scr.expected) - int64_t(row.scr.drawn) + int64_t(row.scr.rdrop) : -1, row.scr.expected, row.scr.drawn, row.scr.rdrop, m_scrSuspicionsHeld));
        m_scrGate.Reset();
        admAction = "down";
        trace("stepped down", 2);
    };
    const bool screenOn = m_admQpState == 1 && !m_scrCnt.fallback;   // P456: the screen gate decides (not fallen back)
    // P726: the backstop first (it steps even inside a swap); a swap hold is taken just before the window would be counted (below).
    // P729: the hold lasts at most kSwapHoldMaxMs per open swap (quick start included); past it the pre-P726 rules apply again
    const double swapOpenMs = pm::LadderSwapOpenAgeMs(trOpen, trOpen && trStart ? QpcMs(q - trStart) : -1.0, swapOpen, swapMs);
    const pm::LadderWinPath winPath = pm::LadderWindowPath(screenOn, level, m_scrGate.Catastrophic(), trOpen || swapOpen, swapOpenMs);
    if ((trOpen || swapOpen) && winPath == pm::LadderWinPath::Judge && m_admHoldCapLoggedId != trId) {
        m_admHoldCapLoggedId = trId;
        Log(swapOpenMs >= 0.0
            ? std::format("FG admission: {} open for {:.0f} ms, past the {:.0f} ms swap hold: windows judged by the P289 / P302 rules again (severe and late windows count) [P729]",
                  trQuick ? "quick start" : "swap", swapOpenMs, pm::kSwapHoldMaxMs)
            : std::string("FG admission: a swap is open but its age is unknown: no swap hold, windows judged by the P289 / P302 rules [P729]"));
    }
    if (winPath == pm::LadderWinPath::Backstop) {
        row.gate = pm::ScrWhy::Catastrophic; ++m_scrCatastrophic;
        stepDown("catastrophic backstop: more than half the frames missing on screen for 2 s (steps even inside a swap)", true);
        return;
    }
    const double msSinceHandover = trHo ? QpcMs(q - trHo) : -1.0;
    if (pm::AdmissionOverlapPastCap(oldAttached, msSinceHandover) && m_admOverlapCapLoggedId != trId) {
        // P302 (P299 review 5): an old graph still attached past the cap: its windows are judged normally from here
        m_admOverlapCapLoggedId = trId;
        Log(std::format("FG admission: {} overlap past the {:.0f} ms cap ({:.0f} ms since the handover, old graph still attached): windows judged by the normal rules (the swap hold ended {:.0f} ms after the swap start) [P729]",
            trQuick ? "quick start" : "swap", pm::kOverlapLeftOutCapMs, msSinceHandover, pm::kSwapHoldMaxMs));
        if (trOn) Log(std::format("FG admission trace: overlap cap {:.0f} ms reached, judged normally from here", pm::kOverlapLeftOutCapMs));
    }
    if (const char* overlapWhy = pm::AdmissionOverlapLeftOut(oldAttached, swapOpen, msSinceHandover)) {
        // P289 (PushMpcAdmission.h AdmissionOverlapLeftOut): handover..retire (swap or quick start): the old graph's last
        // frames against the new graph's level and (empty) cost; left out, severe or not: no step, no history, no clean
        // window, grace untouched; the retire starts the new graph at full groups (its own windows decide)
        m_admGood = 0;
        trace(overlapWhy, 2);
        return;
    }
    if (holdExcused && late > 0) {
        // a pair held whole, not a group over the GPU budget: this window is left out (the ones before it are kept); its
        // late frames are counted apart, and it is no clean window for a step up either
        m_lateExcused += late;
        m_admGood = 0;
        if (m_admExcuseLogs++ < 8)
            Log(std::format("FG admission: {} of {} generated frames late ({} dropped) after a pair held whole (a flash / impact hold) while full groups measured {:.1f} ms fit the budget {:.1f} ms: not counted",
                late, pres + late, dropped, predictedFull, budget));
        trace("left out: hold excuse", 0);
        return;
    }
    if (m_admGrace > 0) {
        --m_admGrace;
        if (!pm::GraceSevere(pres, late)) { m_admHistN = 0; m_admGood = 0; trace("grace window, left out (not severe)", 2); return; }
        trSevere = true;   // P282: trace only
    }
    // P351: a busy-lock window takes the fallback's path (BusyLockSwapExcuse; its "otherwise" equals the old call here,
    // which never excused without cost figures)
    if (busyJudged ? busyPath == pm::BusySwapPath::Excused : pm::SwapExcusedBeforeHandover(swapOpen, oldAttached, swapMs, fullFits, pres, late)) {   // P289: start..handover, <= 3.5 s
        trExcused = true;
        // P278 (PushMpcAdmission.h SwapExcused): a new graph opens beside this one (the idle quick graph closes first): its
        // creation work makes a few generated frames late while the measured cost fits; the window is left out (the ones
        // before it are kept), counted apart, and is no clean window for a step up either. A severe window, or one past
        // the handover or 3.5 s into the swap (P289), counts as before
        m_lateExcused += late; m_admSwapLate += late; ++m_admSwapWins;
        m_admGood = 0;
        if (m_admSwapLogs++ < 8)
            Log(std::format("FG admission: {} of {} generated frames late ({} dropped) while the swap's new graph opens, full groups measured {:.1f} ms fit the budget {:.1f} ms: not counted ({} late in {} window(s) of this swap so far){}",
                late, pres + late, dropped, busyJudged ? m_admLastPredictedFull : predictedFull, busyJudged ? m_admLastBudget : budget, m_admSwapLate, m_admSwapWins,
                busyJudged ? " [core lock busy: live swap flags, last locked cost figures]" : ""));
        trace(busyJudged ? "left out: swap excuse (lock busy: live swap flags, last locked costs)" : "left out: swap excuse", 2);
        return;
    }
    if (winPath == pm::LadderWinPath::SwapHold) {
        // P726 (orchestrator 12-06): a swap is open (any: start..retire or abandon, the quick start included): the ladder takes no step at all
        // (no cost rung, half, 2X, rung 2, frame-rate rung or up-step) and this window is not counted (it measures the swap transient);
        // supersedes the P289 3.5 s / severe and P302 past-cap rules while the swap stays open, for at most kSwapHoldMaxMs (P729). The backstop above stays armed
        m_admGood = 0;
        trace("left out: a swap is open, the ladder takes no step [P726]", 2);
        return;
    }
    for (int i = 3; i > 0; --i) m_admHist[i] = m_admHist[i - 1];
    m_admHist[0] = { uint32_t(pres), uint32_t(late) };
    // P376: the old rule's shadow history: the same windows with the old count (dropped + late by the old stamp); it
    // starts over whenever the real history does; a window the old count would have had excused (hold or swap excuse)
    // is left out of it, as the old rule would have
    const uint64_t lateOldW = dropped + rawW;
    const bool oldExcused = (holdExcused && lateOldW > 0) || (!busyJudged && pm::SwapExcusedBeforeHandover(swapOpen, oldAttached, swapMs, fullFits, pres, lateOldW));
    if (m_admHistN == 0) m_admHistOldN = 0;
    if (!oldExcused) {
        for (int i = 3; i > 0; --i) m_admHistOld[i] = m_admHistOld[i - 1];
        m_admHistOld[0] = { uint32_t(pres), uint32_t(lateOldW) };
        m_admHistOldN = std::min(4, m_admHistOldN + 1);
    }
    m_admHistN = std::min(4, m_admHistN + 1);
    // a step up that does not hold is taken back after one bad window (not two): pushcore's GPU timestamps do not see
    // other processes' load, so a predicted step up can fail under contention, and its drop burst is kept short
    const bool probing = m_admChanges && level < 2 && QpcMs(q - m_admLastUp) < 1500.0 && m_admLastUp > m_admLastDown;
    // P455: the old rules (PushMpcAdmission.h AdmissionBad, unchanged) raise a suspicion; with the renderer's counters the
    // screen must confirm it (ScreenGate); a renderer without them keeps today's rule
    const bool suspicion = pm::AdmissionBad(m_admHist, m_admHistN, level, probing);
    const pm::ScrWhy gate = screenOn ? m_scrGate.Decide(suspicion, probing) : pm::ScrWhy::No;
    const bool bad = pm::ScrBad(screenOn && !lateLoadHit, gate, suspicion);   // P456 + P504 (a knob window: the delivery counts decide): an unknown window (stuck / reset counters): today's rule
    row.suspicion = suspicion; row.gate = gate; row.probing = probing;
    if (suspicion && !bad) ++m_scrSuspicionsHeld;
    if (HoldExempt() && !m_heldNet.active && !suspicion && level < 2 && pm::AdmissionBad(m_admHistOld, m_admHistOldN, level, probing)) {
        // P376 (P375 critic a): log only, nothing changes: the old rule would have stepped down here
        ++m_oldWouldStep;
        uint32_t p = 0, l = 0, h = 0;
        for (int i = 0; i < m_admHistOldN; ++i) { p += m_admHistOld[i].pres; l += m_admHistOld[i].late; h += m_admHist[i].late; }
        if (m_oldStepGate.Allow(QpcMs(q), 5000.0))
            Log(std::format("FG admission: the old rule would have stepped down here: {} of {} generated frames late by the old stamp in {:.2f} s ({} by the rule in use); no step down (held-on-time rule) [P376: would-be step-downs {}, lines held back since the last {}]",
                l, p + l, 0.25 * m_admHistOldN, h, m_oldWouldStep, m_oldStepGate.TakeHeld()));
        m_admHistOldN = 0;   // as the old rule would have started over
    }
    m_admGood = (late == 0) ? m_admGood + 1 : 0;
    if (QpcMs(q - m_admLastUp) > 15000.0) m_admBackoffS = 1.0;
    if (bad && level < 2) {
        // P455 decision (4): a cheaper per-frame cost first (the cost rung, P456/P457); today it relieves nothing
        if (gate != pm::ScrWhy::Catastrophic && CostRungDown()) { admAction = "cost rung"; trace("cost rung down (FG kept)", 2); return; }
        stepDown(lateLoadHit ? "TEST ONLY PUSHMPC_TEST_LATE_LOAD window: the delivery counts decide (screen gate bypassed) [P504]" : screenOn ? pm::ScrWhyText(gate) : m_admQpState == 1 ? "delivery counts (the renderer's counters stood still: fell back for this stream)" : "delivery counts (the renderer has no IQualProp counters)",
                 false, pm::LadderCostHoldReleased(m_ladder.costPending, trOpen || swapOpen, swapOpenMs, pm::GraceSevere(pres, late)));   // P738
        return;
    }
    // P645: half -> up (P629: damped by LadderHalfUpWins; lifts the cap; the fast entry counted as a rung-2 entry). Only at the half:
    // unreachable while the half is gated off (round b2 turns it on together with the Auto side)
    if (level == 0 && m_ladder.pos.halfOn && pm::LadderUpOk(m_ladder) && q >= m_admHoldUntil && m_admGood >= pm::LadderHalfUpWins(m_ladder)) {
        const int goodWas = m_admGood;
        const pm::LadderCtl nc = pm::LadderCtlUp(m_ladder, LadderAvailRoundA(trOpen || swapOpen));
        const bool r2Was = m_ladder.pos.rung2On;
        if (!LadderStore(nc)) { trace("half up dropped: a new graph came in", -1); return; }   // P659
        if (nc.pos.rung2On && !r2Was) m_rung2Retrips = pm::Rung2RetripsAtOtherEntry(m_rung2Retrips, m_rung2ReturnAt ? QpcMs(q - m_rung2ReturnAt) : -1.0);
        if (nc.pos.rung2On != r2Was) m_rung2Change = q;
        m_admGood = 0; m_admHistN = 0; m_admGrace = 0; m_scrGate.Reset(); admAction = "up (half off)";
        m_admLastUp = q; m_admLastProbe = q;
        ++m_admChanges;
        Log(std::format("FG ladder: {:.2f} s clean on the half-step -> {} (the cap lifted) [P645]", goodWas * 0.25, nc.pos.rung2On ? "full groups on rung 2 (VFG fast model)" : "full groups"));
        trace("stepped up from the half", 2);
        return;
    }
    const int rung2Need = pm::Rung2UpCleanWinsFor(m_rung2Retrips);   // P508 flip damping (16 = the old rule)
    if (level == 0 && q >= m_admHoldUntil && !m_ladder.pos.halfOn && pm::LadderUpOk(m_ladder) && pm::LadderRung2Up(m_rung2On.load(), m_admGood, m_rung2Change ? QpcMs(q - m_rung2Change) : 1e9, QpcMs(q - m_admLastProbe), rung2Need)) {
        // P497: rung 2 back to the normal model after 4 s clean (its cost is not measurable while the fast model runs)
        const int goodWas = m_admGood;
        {   // P645: through the one store; the P508 return stamp only on a real return (LadderRung2Returned)
            pm::LadderCtl nc = m_ladder; nc.pos = { 0, false, false };
            const pm::LadderPos was{ 0, m_ladder.pos.rung2On, false };
            if (!LadderStore(nc)) { trace("rung 2 return dropped: a new graph came in", -1); return; }   // P659
            m_rung2Change = q;
            if (pm::LadderRung2Returned(was, nc.pos)) m_rung2ReturnAt = q;
        }
        m_admGood = 0; m_admHistN = 0; m_admGrace = 0; m_scrGate.Reset(); admAction = "up (rung 2 off)";
        m_admLastUp = q; m_admLastProbe = q;
        ++m_admChanges;
        Log(std::format("FG ladder: {:.2f} s clean on rung 2{} -> the normal model, full groups (predicted {:.1f} ms on the fast model, budget {:.1f} ms) [P497]",
            goodWas * 0.25, goodWas >= rung2Need ? "" : " (30 s probe) [P498]", predictedFull, budget));
        trace("stepped up from rung 2", 2);
        return;
    }
    // P756 (C1, recovery order): last in the recovery, at full with nothing pending and no swap open, after the half's clean-time rule:
    // the upscaler ask comes down one code (a dearer graph through the pending / landed path); code 1 -> the memory clears
    if (pm::kLadderCostLive && level == 0 && q >= m_admHoldUntil && !m_rung2On.load() && !(trOpen || swapOpen) && pm::LadderCostLowerOk(m_ladder)
        && m_admGood >= pm::LadderCostLowerWins(m_ladder, m_costLowerRetrips)) {
        const int goodWas = m_admGood, takenWas = m_ladder.costTaken;
        m_costLowerAt = q;
        const pm::LadderCtl nc = pm::LadderCostLower(m_ladder);
        if (!LadderStore(nc)) { trace("upscaler ask lower dropped: a new graph came in", -1); return; }   // P659
        m_admGood = 0; m_admHistN = 0; m_admGrace = 0; m_scrGate.Reset(); admAction = "up (upscaler ask lowered)";
        m_admLastUp = q; m_admLastProbe = q;
        ++m_admChanges;
        if (nc.costPending) Log(std::format("FG ladder: {:.2f} s clean at full groups -> {} ask lowered one code ({} -> {}: the dearer per-frame graph is asked; a give-up keeps the cheaper graph) [P756]", goodWas * 0.25, pm::LadderStepName(takenWas), takenWas, nc.costAsk));
        else Log(std::format("FG ladder: {:.2f} s clean at full groups -> {} ask cleared (code {} -> none: Auto plans without the cap) [P756]", goodWas * 0.25, pm::LadderStepName(takenWas), takenWas));
        trace("upscaler ask lowered", 2);
        return;
    }
    if (level > 0 && m_admGood >= 4 && q >= m_admHoldUntil && !m_ladder.costPending) {   // P721: no up while the cost step is pending (LadderUpOk's cost half; the half's pending is not checked here, as before)
        bool up = false;
        const char* why = "";
        if (level == 1 && fullFits) { up = true; why = "predicted to fit"; }
        else if (level == 2) { up = st.reducedCostWindowMs <= 0 || st.reducedCostWindowMs + routeMs <= budget || QpcMs(q - m_admLastProbe) >= 30000.0; why = "probe"; }
        else if (QpcMs(q - m_admLastProbe) >= 30000.0) { up = true; why = "probe (30 s)"; }
        if (up) {
            // P640: through the ladder controller (half gated off in round a: level 1 -> rung 2 where available, as P497)
            m_ladder.pos.level = level; m_ladder.pos.rung2On = m_rung2On.load();
            const pm::LadderCtl nc = pm::LadderCtlUp(m_ladder, LadderAvailRoundA(trOpen || swapOpen));
            const pm::LadderState ls{ nc.pos.level, nc.pos.rung2On };
            const bool r2Was = m_ladder.pos.rung2On;
            if (!LadderStore(nc)) { trace("step up dropped: a new graph came in", -1); return; }   // P659: one store (P498 d)
            if (ls.rung2On && !r2Was) m_rung2Retrips = pm::Rung2RetripsAtOtherEntry(m_rung2Retrips, m_rung2ReturnAt ? QpcMs(q - m_rung2ReturnAt) : -1.0);   // P511
            if (ls.rung2On != r2Was) m_rung2Change = q;
            --level;
            m_admGood = 0; m_admHistN = 0; m_admGrace = 0; m_scrGate.Reset(); admAction = "up";
            m_admLastUp = q; m_admLastProbe = q;
            ++m_admChanges;
            Log(std::format("FG admission: {} -> {} (full groups predicted {:.1f} ms{}, budget {:.1f} ms, ratio {:.2f})", why, level == 0 ? (ls.rung2On ? "full groups on rung 2 (VFG fast model) [P497]" : "full groups") : "2X midpoints", predictedFull,
                routeMs > 0 ? std::format(" with the held-frame route's {:.1f} ms", routeMs) : std::string(), budget, ratio));
            trace("stepped up", 2);
            return;
        }
    }
    trace("history pushed, keep", 2);
}

// ------------------------------------------------------------------------------------------------ Auto
pm::Source CPushMpcFilter::SourceInfo()
{
    pm::Source s;
    s.w = m_visW ? m_visW : 1920; s.h = m_visH ? m_visH : 1080;
    const double step = m_ptsStepMs.load();
    s.fps = step > 1.0 ? 1000.0 / step : 1e7 / double(m_atpf > 0 ? m_atpf : 417083) * (m_rate.load() > 0 ? m_rate.load() : 1.0);
    s.hdr = InputHdr();
    s.tenBit = m_inP010;
    // bits per pixel per frame at the measured frame rate (a "29.97" tag on a 24p body would make it 25 % low)
    s.bppEq = pm::BitsPerPixel(m_bitrate, s.w, s.h, step > 1.0 ? 1000.0 / m_baseStepMs.load() : 1e7 / double(m_atpf > 0 ? m_atpf : 417083), m_fourcc);
    m_bppNow = s.bppEq;
    s.heldShare = m_heldShare.load();
    s.contentClass = m_contentClass.load(); s.contentConf = m_contentConf.load(); s.contentCg = m_contentCg.load();
    // the page may set this show's choice while it plays (Shows\<key>\Choice)
    if (!m_showKey.empty()) m_showChoice = pm::ReadShow(m_showKey).choice;
    s.showChoice = m_showChoice.load();
    { std::lock_guard<std::mutex> lk(m_routeLock); s.route = m_route.Term(); }
    s.nrCut = m_nrCut.load();   // W3c-2: the Auto tick's NR cut hold (the page's Decide agrees with the running plan)
    return s;
}
// The stream's bitrate, for Auto's low-bitrate rules: the splitter's video type (dwBitRate), else the file's size over its
// duration with 90 % of it taken as video (audio and the container are the rest). The codec FourCC comes with it.
void CPushMpcFilter::ProbeBitrate()
{
    if (m_bitrateProbed) return;
    m_bitrateProbed = true;
    m_bitrate = -1; m_fourcc = 0; m_bitrateHow = L"unknown";
    IPin* lavOut = m_pInput->GetConnected();
    if (!lavOut) return;
    PIN_INFO pi = {};
    if (FAILED(lavOut->QueryPinInfo(&pi)) || !pi.pFilter) return;
    ComPtr<IBaseFilter> lav; lav.Attach(pi.pFilter);
    ComPtr<IEnumPins> e;
    if (FAILED(lav->EnumPins(&e))) return;
    ComPtr<IPin> p;
    while (e->Next(1, &p, nullptr) == S_OK) {
        PIN_DIRECTION d = PINDIR_OUTPUT; p->QueryDirection(&d);
        ComPtr<IPin> split;
        if (d != PINDIR_INPUT || FAILED(p->ConnectedTo(&split)) || !split) { p.Reset(); continue; }
        AM_MEDIA_TYPE mt = {};
        if (SUCCEEDED(p->ConnectionMediaType(&mt))) {
            m_fourcc = mt.subtype.Data1;
            DWORD br = 0;
            if (mt.formattype == FORMAT_VideoInfo2 && mt.cbFormat >= sizeof(VIDEOINFOHEADER2)) br = ((const VIDEOINFOHEADER2*)mt.pbFormat)->dwBitRate;
            else if (mt.formattype == FORMAT_VideoInfo && mt.cbFormat >= sizeof(VIDEOINFOHEADER)) br = ((const VIDEOINFOHEADER*)mt.pbFormat)->dwBitRate;
            else if (mt.formattype == FORMAT_MPEG2Video && mt.cbFormat >= sizeof(MPEG2VIDEOINFO)) br = ((const MPEG2VIDEOINFO*)mt.pbFormat)->hdr.dwBitRate;
            else if (mt.formattype == FORMAT_MPEGVideo && mt.cbFormat >= sizeof(MPEG1VIDEOINFO)) br = ((const MPEG1VIDEOINFO*)mt.pbFormat)->hdr.dwBitRate;
            FreeMediaType(mt);
            if (br > 10000) { m_bitrate = br; m_bitrateHow = L"the splitter's stream type"; }
        }
        if (m_bitrate <= 0) {
            ComPtr<IMediaSeeking> ms;
            LONGLONG dur = 0;
            PIN_INFO spi = {};
            if (SUCCEEDED(split.As(&ms)) && SUCCEEDED(ms->GetDuration(&dur)) && dur > 10000000 && SUCCEEDED(split->QueryPinInfo(&spi)) && spi.pFilter) {
                ComPtr<IBaseFilter> sf; sf.Attach(spi.pFilter);
                ComPtr<IFileSourceFilter> fs;
                LPOLESTR name = nullptr;
                if (SUCCEEDED(sf.As(&fs)) && SUCCEEDED(fs->GetCurFile(&name, nullptr)) && name) {
                    WIN32_FILE_ATTRIBUTE_DATA a = {};
                    if (GetFileAttributesExW(name, GetFileExInfoStandard, &a)) {
                        const double bytes = double((uint64_t(a.nFileSizeHigh) << 32) | a.nFileSizeLow);
                        m_bitrate = bytes * 8.0 / (double(dur) / 1e7) * 0.9;
                        m_bitrateHow = L"file size over duration (90 % video)";
                    }
                    CoTaskMemFree(name);
                }
            }
        }
        break;
    }
    const pm::Source s = SourceInfo();
    Log(std::format("bitrate: {:.2f} Mbit/s from {}, codec {:08X}, {:.3f} H.264-equivalent bits per pixel ({} for Auto's low-bitrate rules, threshold {:.2f})",
        m_bitrate / 1e6, Narrow(m_bitrateHow), m_fourcc, s.bppEq, s.bppEq < 0 ? "unknown" : s.bppEq <= pm::kLowBitrateBpp ? "low" : "high", pm::kLowBitrateBpp));
}
pm::Choice CPushMpcFilter::DecideNow(const pm::Settings& s, const pm::Display& d)
{
    if (!m_learnedLoaded) LoadLearned();
    pm::Costs c; pm::Gpu g;
    { std::lock_guard<std::mutex> lk(m_autoLock); c = m_costs; g = m_gpu; c.guardFlowRunning = m_applied.multiplier >= 2 ? (m_applied.cutGuard == 3 ? 1 : 0) : -1; }
    return pm::Decide(s, SourceInfo(), d, c, g);
}
// a frame generation method this filter knows (PUSHCORE_FG_NONE and unknown ids: none)
static bool KnownFg(uint32_t coreFg) { return coreFg <= PUSHCORE_FG_VPL || coreFg == PUSHCORE_FG_HELIXFG; }
static pm::FgMethod MethodOf(uint32_t coreFg) { return KnownFg(coreFg) ? pm::FgMethod(int(coreFg) + 1) : pm::FgMethod::Auto; }
// P583 (E): the running graph's FG tier for Decide's tier hysteresis (pm::TierHoldMs): method, quality as Decide's terms, multiplier
static void SetRunningTier(pm::Costs& c, const PushCoreSettings& a)
{
    const pm::FgMethod m = a.multiplier >= 2 ? MethodOf(a.fgBackend) : pm::FgMethod::Auto;
    c.fgRunningMethod = m == pm::FgMethod::Auto ? 0 : int(m);
    c.fgRunningQ = m == pm::FgMethod::PushFlow ? int(a.fgTier) : m == pm::FgMethod::Dlssg ? (a.fgLite ? pm::kDlssgLiteQ : 0) : int(a.vfgQuality);
    c.fgRunningMult = int(a.multiplier);
    c.nrRunningSize = a.nr ? int(a.nrSize) : -1;   // NRS7: the NR-size step's raise spare
}
// P583 (E): FG quality as an "up is better" rank for the lateral rule (VFG and PushFlow only; other methods: -1 = no lateral)
static int LateralRank(const PushCoreSettings& a)
{
    const pm::FgMethod m = MethodOf(a.fgBackend);
    return m == pm::FgMethod::Vfg ? int(a.vfgQuality) : m == pm::FgMethod::PushFlow ? int(a.fgTier) : -1;
}
PushCoreSettings CPushMpcFilter::ToCore(const pm::Settings& s, const pm::Choice& c)
{
    PushCoreSettings p = {};
    p.structSize = sizeof(p);
    p.source = PUSHCORE_SETTINGS_PUSHMPC;
    p.multiplier = 1; p.srQuality = 2; p.srTarget = PUSHCORE_SR_TARGET_4K; p.vfgQuality = 1;
    p.srFamily = PUSHCORE_SR_FAMILY_STANDARD; p.deband = 0; p.debandStrength = uint32_t(s.debandStrength);
    p.fgBackend = PUSHCORE_FG_VFG; p.fgTier = 1; p.srMethod = PUSHCORE_SR_METHOD_RTX; p.cutGuard = 1; p.fgLite = 0;
    pm::NrLook(s, p.nrTone, p.nrStructure);
    if (!s.enable) return p; // everything off: frames pass through pushcore unchanged (switch it on again any time)
    p.sr = c.sr ? 1 : 0;
    p.srQuality = c.srLevel >= 1 ? uint32_t(c.srLevel) : 2u;
    p.srFamily = c.sr && c.srMethod == pm::Upscaler::Rtx ? uint32_t(std::clamp(c.srFamily, 0, 2)) : PUSHCORE_SR_FAMILY_STANDARD;
    p.srMethod = c.srMethod == pm::Upscaler::Fsr ? PUSHCORE_SR_METHOD_FSR : c.srMethod == pm::Upscaler::Nis ? PUSHCORE_SR_METHOD_NIS
               : c.srMethod == pm::Upscaler::IntelVsr ? PUSHCORE_SR_METHOD_IVSR : c.srMethod == pm::Upscaler::Xess ? PUSHCORE_SR_METHOD_XESS : PUSHCORE_SR_METHOD_RTX;
    if (c.srMethod == pm::Upscaler::Anime && c.animeModel >= 0 && (g_coreFeatures & PUSHCORE_FEATURE_ANIME_SR)) { p.srMethod = PUSHCORE_SR_METHOD_PMML; p.animeSrModel = uint32_t(c.animeModel); }
    p.deband = c.deband ? 1 : 0;
    // the anime preset (3) only on cores with PUSHCORE_FEATURE_ANIME_HOLD; an older core gets Medium
    p.debandStrength = c.debandStrength == 3 ? ((g_coreFeatures & PUSHCORE_FEATURE_ANIME_HOLD) ? PUSHCORE_DEBAND_ANIME : PUSHCORE_DEBAND_MEDIUM) : uint32_t(std::clamp(c.debandStrength, 0, 2));
    pm::UpscaleTarget t = pm::ResolvedTarget(s.target, m_display);
    if (c.artifactReduction) t = m_visH > 2160 || m_visW > 3840 ? pm::UpscaleTarget::K5 : pm::UpscaleTarget::K4; // never a downscale
    p.srTarget = t == pm::UpscaleTarget::P1440 ? PUSHCORE_SR_TARGET_1440P : t == pm::UpscaleTarget::K5 ? PUSHCORE_SR_TARGET_5K : PUSHCORE_SR_TARGET_4K;
    p.multiplier = uint32_t(std::clamp(c.multiplier, 1, pm::CoreCeiling()));
    p.fgBackend = pm::CoreFg(c.fgMethod, int(p.multiplier));
    p.vfgQuality = c.fgMethod == pm::FgMethod::Vfg ? uint32_t(std::clamp(c.fgQuality, 0, 2)) : 1u;
    p.fgTier = c.fgMethod == pm::FgMethod::PushFlow ? uint32_t(std::clamp(c.fgQuality, 0, 2)) : 1u;
    p.fgLite = c.fgMethod == pm::FgMethod::Dlssg && c.fgQuality == pm::kDlssgLiteQ ? 1 : 0;   // RTX 50 performance mode / RTX 30 port preset C
    p.nr = c.nr ? 1 : 0;
    // an Auto preset's dials (Custom: NrLook above); an older core: the engine's default look (W3d, Decide's note says so)
    pm::NrFillCore(p, c.nrAuto, c.nrDials, c.nrCoreDials && (g_coreFeatures2 & PUSHCORE_FEATURE2_NR_DIALS) != 0);
    bool hdrFmt = false;
    { std::lock_guard<std::mutex> lk(m_fmtLock); hdrFmt = IsHdrFmt(m_outFmt.fmt); }
    p.videoHdr = c.hdr && !c.hdrItm && hdrFmt && !InputHdr() ? 1 : 0;   // PushMPC's curve runs in the filter instead
    p.cutGuard = c.guardFlow ? 3 : 1;   // 3: with NVIDIA's optical flow (Auto: when it fits the budget)
    p.videoHdrPeak = uint32_t(c.rtxHdrPeak);                             // HDR boost: RTX Video HDR's peak (Low 500 / Medium 700 / High 1000)
    // PushFPS 4.5's Subtitle Hold: only with frame generation (pushcore leaves it out of a graph without it anyway)
    p.subtitleHold = (g_coreFeatures & PUSHCORE_FEATURE_SUBTITLE_HOLD) && p.multiplier > 1
        ? pm::SubtitleHoldValue(s, (g_coreFeatures & PUSHCORE_FEATURE_SUBTITLE_HOLD_AUTO) != 0, pmu::ReadUnlockMode(pmu::Unlock::SubtitleHoldAuto) != pmu::UnlockMode::Off) : 0;
    p.hudLock = (g_coreFeatures & PUSHCORE_FEATURE_HUD_LOCK) && p.multiplier > 1 ? pm::HudLockValue(s, true) : 0;   // "Steady logos"
    // film-grain removal (settings plumbing: pushcore reads and logs it, no pass acts on it yet); 0 for a core without it
    p.grainRemoval = (g_coreFeatures2 & PUSHCORE_FEATURE2_GRAIN) ? c.grainRemoval : 0;
    p.grainStrength = float(c.grainStrength);
    // held-frame re-timing (animation drawn on twos / threes): with frame generation, unless Animation is Off. Auto (1):
    // pushcore runs only its held-frame test until it finds held drawings (HeldFrames.h RouteGate); until then, and
    // again once they stop, frames go to frame generation as with Animation Off, but for the live flash / impact hold
    // (two frames of look-ahead, a whole-frame test: HoldPlan.h DetectTransientLite): live action is not planned,
    // re-timed or repaired (it was, and a planner wait there cut 216 fps to 13-16 on an RTX 5090). On (2): once the full setup
    // takes over (the full graph's first frame; never on the quick-start graph, round 8).
    p.heldFrames = (g_coreFeatures & PUSHCORE_FEATURE_HELD_FRAMES) && p.multiplier > 1 && s.enable && s.animation != pm::kOff ? (s.animation == pm::kAuto ? 1 : 2) : 0;
    // round 5: the animation mode and the holds (pushcore makes hold plans only with heldFrames)
    if ((g_coreFeatures & PUSHCORE_FEATURE_ANIME_HOLD) && p.heldFrames) { p.animationMode = c.animMode; p.holdFlags = c.holdFlags; }
    // P40 (the user's decision 2026-12-03): Animation Off keeps the live flash / impact hold, which fires only on a
    // near-still shot (HoldPlan.h StillBefore): heldFrames 3 runs that test alone (no held-frame route, no other hold).
    // P51 (the user's decision 2026-12-03): only with Flash protection (HoldTransients) On; Auto has it off (PushMpcAuto.h)
    constexpr uint32_t kLiveHold = PUSHCORE_HOLD_TRANSIENTS | PUSHCORE_HOLD_LIVE_TRANSIENTS;
    if (!p.heldFrames && (g_coreFeatures & PUSHCORE_FEATURE_FLASH_ONLY) && (g_coreFeatures & PUSHCORE_FEATURE_ANIME_HOLD) && (g_coreFeatures & PUSHCORE_FEATURE_HELD_FRAMES) &&
        p.multiplier > 1 && s.enable && s.animation == pm::kOff && (c.holdFlags & kLiveHold) == kLiveHold) {
        p.heldFrames = PUSHCORE_HELD_FLASH_ONLY; p.animationMode = PUSHCORE_ANIM_FULL; p.holdFlags = kLiveHold;
    }
    return p;
}
static bool SameGraph(const PushCoreSettings& a, const PushCoreSettings& b)
{
    if (a.sr != b.sr || a.multiplier != b.multiplier || a.nr != b.nr || a.videoHdr != b.videoHdr) return false;
    if (a.videoHdr && a.videoHdrPeak != b.videoHdrPeak) return false;
    if (a.multiplier > 1 && (a.cutGuard != b.cutGuard || a.subtitleHold != b.subtitleHold || a.hudLock != b.hudLock || a.heldFrames != b.heldFrames || a.animationMode != b.animationMode || a.holdFlags != b.holdFlags)) return false;
    if (a.sr && (a.srQuality != b.srQuality || a.srTarget != b.srTarget || a.srFamily != b.srFamily || a.srMethod != b.srMethod)) return false;
    if (a.multiplier > 1 && (a.vfgQuality != b.vfgQuality || a.fgBackend != b.fgBackend || a.fgTier != b.fgTier || a.fgLite != b.fgLite)) return false;
    if (!pm::NrSameDials(a, b)) return false;   // with NR on: every dial (an Auto preset change reaches pushcore)
    // the deband pass is not part of the graph, but a change must still reach pushcore (setSettings: next frame)
    if (a.deband != b.deband || (a.deband && a.debandStrength != b.debandStrength)) return false;
    if (a.grainRemoval != b.grainRemoval || a.grainStrength != b.grainStrength) return false;   // grain removal: same path
    return true;
}
static bool IsUpgrade(const PushCoreSettings& from, const PushCoreSettings& to)
{
    return to.multiplier > from.multiplier || (to.sr && (!from.sr || to.srQuality > from.srQuality)) || (to.nr && !from.nr) ||
           (to.nr && from.nr && pm::NrSizeRank(int(to.nrSize)) > pm::NrSizeRank(int(from.nrSize))) ||   // NRS7: a larger NR work size
           (to.multiplier == from.multiplier && to.fgBackend == from.fgBackend && (to.vfgQuality > from.vfgQuality || to.fgTier > from.fgTier || (from.fgLite && !to.fgLite)));
}
// P258: the two differ in the hold flags and in nothing else pushcore's live path rebuilds for (PushCoreGpu.cpp
// applySettingsLive's list; plus a higher multiplier or another sr / nr / HDR stage, which rebuild too)
static bool HoldsOnlyRebuild(const PushCoreSettings& cur, const PushCoreSettings& next)
{
    return next.holdFlags != cur.holdFlags && next.fgBackend == cur.fgBackend && next.srMethod == cur.srMethod && next.fgTier == cur.fgTier &&
           next.animationMode == cur.animationMode && next.animeSrModel == cur.animeSrModel && (next.cutGuard != 0) == (cur.cutGuard != 0) &&
           (next.subtitleHold != 0) == (cur.subtitleHold != 0) && (next.heldFrames != 0) == (cur.heldFrames != 0) && (next.hudLock != 0) == (cur.hudLock != 0) &&
           next.multiplier <= cur.multiplier && next.sr == cur.sr && next.nr == cur.nr && pm::NrSameDials(next, cur) && next.videoHdr == cur.videoHdr && next.srTarget == cur.srTarget;
}
static std::wstring GraphKey(const PushCoreSettings& p)
{
    // round 15a: the fields SameGraph compares that the key left out are appended (the user's log showed "deband -1 -> 3"
    // for a rebuild whose cause was the holds: line art and sign hold on)
    return std::format(L"{} {}x q{} t{} sr{} m{} L{} style{} nr{} hdr{} deband{} sub{} hud{} held{} holds{} anim{} guard{} target{} lite{} asr{}", pm::FgMethodLabel(MethodOf(p.fgBackend)), p.multiplier, p.vfgQuality, p.fgTier,
                       p.sr, p.srMethod, p.srQuality, p.srFamily, p.nr, p.videoHdr, p.deband ? int(p.debandStrength) : -1, p.subtitleHold, p.hudLock, p.heldFrames,
                       p.holdFlags, p.animationMode, p.cutGuard, p.srTarget, p.fgLite, p.animeSrModel) + pm::NrKeyPart(p);
}
void CPushMpcFilter::PublishNotes(const pm::Settings& s, const pm::Choice& c)
{
    if (!s.enable) { SetNotes(L"off (PushMPC is off)", L"off (PushMPC is off)", L"off (PushMPC is off)", L"off (PushMPC is off)"); return; }
    std::wstring hdr = c.hdrNote;
    bool hdrFmt = false;
    { std::lock_guard<std::mutex> lk(m_fmtLock); hdrFmt = IsHdrFmt(m_outFmt.fmt); }
    if (c.hdr && !hdrFmt && m_mode != Mode::None && !InputHdr()) hdr = L"off for this file (Windows HDR came on after it was opened; reopen the file)";
    // an HDR source: who tone-maps it for this file (decided when the player connected)
    if (InputHdr() && !m_display.hdr) hdr += m_coreToneMap ? L"; tone-mapped to SDR by PushMPC" : L"; tone-mapped to SDR by the renderer";
    std::wstring deband = c.debandNote;
    if (c.deband) {
        const double ms = m_debandMsNow.load();
        deband += std::format(L" ({} strength{})", pm::DebandStrengthStr(pm::DebandStrength(c.debandStrength)),
                              ms > 0 ? std::format(L", {:.2f} ms per frame", ms) : std::wstring());
    }
    SetNotes(c.smootherNote, c.animeSrNote.empty() ? c.sharperNote : c.sharperNote + L"; anime upscaler: " + c.animeSrNote, c.cleanNote, hdr, deband);
}
void CPushMpcFilter::LogChoice(const char* why, const pm::Choice& c)
{
    Log(std::format("Auto ({}): frame generation {} [stopped at: {}]; sharpen {}{}; Neural Rendering {}; SDR to HDR {}; deband {}; animation {}; output {}x{}; predicted {:.1f} ms{} of {:.1f} ms budget; "
        "HDR to SDR {} (connected: {}); display {} {:.3f} Hz HDR {} VRR {} ({}) {}; GPU {} ({}, prior factor {:.1f})",
        why, Narrow(c.smootherNote), Narrow(c.stoppedAt), Narrow(c.sharperNote), c.animeSrNote.empty() ? std::string() : "; anime upscaler: " + Narrow(c.animeSrNote), Narrow(c.cleanNote), Narrow(c.hdrNote), Narrow(c.debandNote + L"; grain removal: " + c.grainNote), Narrow(c.animNote), c.outW, c.outH, c.predictedMs,
        c.routeMs > 0 ? std::format(" (with the armed held-frame route's measured {:.1f} ms)", c.routeMs) : std::string(), c.budgetMs,
        c.toneMapNote.empty() ? "-" : Narrow(c.toneMapNote), !InputHdr() ? "-" : m_coreToneMap ? "PushMPC" : "the renderer",
        Narrow(m_display.name), m_display.refreshHz, m_display.hdr ? "on" : "off", m_display.vrr ? "on" : "off", Narrow(m_display.vrrHow), m_display.fullscreen ? "fullscreen" : "windowed",
        Narrow(m_gpu.name), Narrow(pm::FamilyName(m_gpu.family)), m_costs.card));
}
// Learned costs per GPU (HKCU\Software\PushMPC\Learned), so the next file starts from what this GPU measured: a
// measured / prior ratio per frame generation method and quality, VSR's ratio, NR, RTX Video HDR, deband, and PushFlow's
// own speed test (PushFlowBench, once per card).
static std::mutex g_learnedLock;   // one read-modify-write of the Learned key at a time in this process (SaveLearned, the speed test)
// HKCU\Software\PushMPC\Learned as name -> text (PushMpcLearned.h works on that; every value is REG_SZ)
static pm::learned::Values ReadLearnedValues()
{
    pm::learned::Values v;
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, pm::RegKey(pm::names::kRegSubLearned).c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return v;
    for (DWORD i = 0;; ++i) {
        wchar_t name[256]; DWORD nn = 256, type = 0, bytes = 0;
        if (RegEnumValueW(k, i, name, &nn, nullptr, &type, nullptr, &bytes) != ERROR_SUCCESS) break;
        if (type != REG_SZ) continue;
        v[name] = pm::RegReadStr(k, name);
    }
    RegCloseKey(k);
    return v;
}
// An older model's values (model 3: 1.0) are copied into Learned\<OldModelKey> (replacing what an earlier move put
// there: a restored older backup is the newer state) before Reset replaces them; nothing learned is deleted.
static void KeepOldModel(const pm::learned::Values& v)
{
    const std::wstring sub = pm::learned::OldModelKey(v);
    if (sub.empty()) return;
    const std::wstring path = pm::RegKey(pm::names::kRegSubLearned) + L"\\" + sub;
    RegDeleteTreeW(HKEY_CURRENT_USER, path.c_str());
    HKEY k = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS) return;
    for (const auto& [n, x] : v) RegSetValueExW(k, n.c_str(), 0, REG_SZ, (const BYTE*)x.c_str(), DWORD((x.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(k);
    Log(std::format("learned GPU costs: the model {} values ({} values) are kept in HKCU\\{}\\Learned\\{} (not used by model {})",
        Narrow(pm::learned::Get(v, L"Model")), v.size(), pm::names::kRegRootA, Narrow(sub), Narrow(pm::learned::kModel)));
}
// writes the map back: every value of it, and the names it no longer has are deleted
static void WriteLearnedValues(const pm::learned::Values& v)
{
    HKEY k = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, pm::RegKey(pm::names::kRegSubLearned).c_str(), 0, nullptr, 0, KEY_WRITE | KEY_READ, nullptr, &k, nullptr) != ERROR_SUCCESS) return;
    std::vector<std::wstring> gone;
    for (DWORD i = 0;; ++i) {
        wchar_t name[256]; DWORD nn = 256;
        if (RegEnumValueW(k, i, name, &nn, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        if (!v.count(name)) gone.push_back(name);
    }
    for (const auto& n : gone) RegDeleteValueW(k, n.c_str());
    for (const auto& [n, x] : v) RegSetValueExW(k, n.c_str(), 0, REG_SZ, (const BYTE*)x.c_str(), DWORD((x.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(k);
}
// What this GPU can do, from the sessions before (PushMpcLearned.h: the lowest of the last 3 sessions per value, a
// slower value only once 3 sessions agree, unused values back to the prior after 20 sessions; model 4 drops the
// values learned under the old rules). The first call of a filter starts its session; a later one (after the PushFlow
// speed test) takes only the speed test's values, the costs learned in this session stay.
void CPushMpcFilter::LoadLearned()
{
    if (m_gpuName.empty()) return;   // the adapter is not known yet (a connect-time decision): again at the next one
    m_learnedLoaded = true;
    std::unique_lock<std::mutex> gl(g_learnedLock);
    pm::learned::Values v = ReadLearnedValues();
    const bool first = m_learnSession == 0;
    if (first) {
        const bool dropped = pm::learned::Get(v, L"Gpu") != m_gpuName || pm::learned::Get(v, L"Model") != pm::learned::kModel;
        if (dropped && !v.empty()) Log(std::format("learned GPU costs: model {} for {} (were: model {}, {}): starting over", Narrow(pm::learned::kModel), Narrow(m_gpuName),
            Narrow(pm::learned::Get(v, L"Model")), Narrow(pm::learned::Get(v, L"Gpu"))));
        KeepOldModel(v);
        pm::learned::Reset(v, m_gpuName);
        m_learnSession = pm::learned::BeginSession(v);
    }
    std::lock_guard<std::mutex> lk(m_autoLock);
    const bool bench = pm::learned::LoadBench(v, m_learnSession, m_costs);
    if (pm::ApplyMeasuredCard(m_costs)) Log(std::format("card factor {:.2f} measured by PushFlow's speed test (replaces the name table)", m_costs.card));
    if (!first) return;
    const int n = pm::learned::LoadCosts(v, m_learnSession, m_costs);
    // the plain values as of this session (expired / untrusted ones removed): what vsplugin's reader sees too
    pm::learned::SaveSession(v, m_learnSession, {}, m_costs);
    WriteLearnedValues(v);
    gl.unlock();
    Log(std::format("learned GPU costs for {} (session {}, {} values trusted): VFG Medium x{:.2f}, High x{:.2f}, DLSS-G x{:.2f}, PushFlow {} (Balanced {:.1f} + {:.1f} ms per frame at 4K), VSR x{:.2f}, Neural Rendering {:.2f} ms, deband {:.3f} ms at 1080p, rest of the graph {:.2f} ms at 4K{}, sign hold {:.2f} ms at 4K{}, anime upscaler {}",
        Narrow(m_gpuName), m_learnSession, n, m_costs.fgScale[pm::kKeyVfgMed], m_costs.fgScale[pm::kKeyVfgHigh], m_costs.fgScale[pm::kKeyDlssg], bench ? "benched" : "priors",
        m_costs.pfFirst[1], m_costs.pfNext[1], m_costs.vsrScale, m_costs.nrMs, m_costs.deband1080, m_costs.base4k, m_costs.learnedBase ? "" : " (prior)", m_costs.signs4k, m_costs.learnedSigns ? "" : " (prior)",
        [&] {   // P333: the learned anime upscaler values (ms per input Mpx, the whole stage), or "priors"
            std::string a;
            for (int i = 0; i < pm::kAnimeSrModels; ++i)
                if (m_costs.animeSrLearned[i] > 0) a += std::format("{}{} {:.2f} ms per input Mpx", a.empty() ? "" : ", ", Narrow(pm::AnimeSrModel(i).label), m_costs.animeSrLearned[i]);
            return a.empty() ? std::string("priors") : a;
        }()));
    // W4d: NR's learned cost by work-size class and temporal flag (pm::NrPlanMs; the line above keeps the old NrMs only)
    Log(std::format("learned Neural Rendering cost per work Mpx: {}", [&] {   // W4e: wording; + the size each was measured at
        std::string a;
        for (int i = 0; i < pm::kNrCostClasses; ++i)
            for (int t = 0; t < 2; ++t)
                if (m_costs.nrLearnedAt[i][t])
                    a += std::format("{}{} {:.3f} ms ({})", a.empty() ? "" : ", ", Narrow(pm::NrCostSlotName(i, t != 0)), m_costs.nrPerMpx[i][t],
                                     m_costs.nrAtMpx[i][t] > 0 ? std::format("measured at {:.3f} Mpx", m_costs.nrAtMpx[i][t]) : std::string("size not stored"));
        return a.empty() ? std::string("none") : a;
    }()));
}
void CPushMpcFilter::SaveLearned()
{
    pm::Costs c;
    std::map<std::wstring, double> measured;
    std::vector<std::wstring> skipped;   // P333b: the anime value that makes Auto skip its model now (expires sooner)
    { std::lock_guard<std::mutex> lk(m_autoLock); c = m_costs; measured = m_sessionLearned;
      if (m_choice.animeSrSkipLearned >= 0 && m_choice.animeSrSkipLearned < pm::kAnimeSrModels) skipped.push_back(std::wstring(L"AnimeSr-") + pm::AnimeSrModel(m_choice.animeSrSkipLearned).id); }
    if (m_gpuName.empty() || !m_learnSession || (measured.empty() && skipped.empty())) return;
    std::lock_guard<std::mutex> gl(g_learnedLock);
    pm::learned::Values v = ReadLearnedValues();
    KeepOldModel(v);
    pm::learned::Reset(v, m_gpuName);   // another GPU's or model's values: start over
    pm::learned::SaveSession(v, m_learnSession, measured, c, skipped);
    WriteLearnedValues(v);
}
// PushFlow's once-per-card speed test (pushcore_pushFlowBench, a port of PushFPS's PushFlowBench): run lazily, the first
// time Auto picks PushFlow on a card that has no result yet, on its own thread (a few seconds of GPU load while the
// first file plays on the priors). The result goes to HKCU\Software\PushMPC\Learned (PfFirst/PfNext per tier, ms per
// generated frame at 4K) and replaces PushFlow's priors from then on (the next Auto decision).
static std::atomic<bool> g_benchStarted = false;
static std::atomic<bool> g_benchRunning = false;   // P836: the status box's "testing PushFlow's speed"
static std::atomic<uint32_t> g_benchSerial = 0;
void CPushMpcFilter::MaybeBenchPushFlow(UINT w, UINT h)
{
    if (!g_benchFn || m_rt.root.empty() || g_benchStarted.exchange(true)) return;
    // once per card; once more for a card measured before the flow-once rebuild was (PushFlow above 4x needs its cost)
    // (no periodic rerun: it would load the GPU while a file plays; a later run, when one happens, replaces a slower result)
    { std::lock_guard<std::mutex> lk(m_autoLock); if (m_costs.pfBenched && (m_costs.pfRebuildBenched || pm::PushFlowCeiling() <= pm::kPushFlowOnceAbove)) return; }
    struct Ctx { std::wstring root, gpu; uint64_t luid; UINT w, h; HMODULE self; uint32_t session; };
    auto* ctx = new Ctx{ m_rt.root, m_gpuName, m_gpuLuid, std::max<UINT>(w, 640), std::max<UINT>(h, 360), nullptr, m_learnSession };
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&Log), &ctx->self);
    auto proc = [](void* p) -> DWORD {
        HMODULE self = nullptr;
        {
            std::unique_ptr<Ctx> c(static_cast<Ctx*>(p));
            self = c->self;
            PushCoreFlowBench b = {};
            b.structSize = sizeof(b); b.width = c->w; b.height = c->h; b.pairs = 12; b.tierMask = 7;
            const int64_t q0 = Qpc();
            g_benchRunning = true;
            struct BenchDone { ~BenchDone() { g_benchRunning = false; } } benchDone;
            Log(std::format("PushFlow speed test on {} at {}x{} (session {})", Narrow(c->gpu), b.width, b.height, c->session));
            const int r = SehBench(c->luid, c->root.c_str(), &b);
            // p95, the statistic the priors were derived with (the median is logged; switching needs priors re-derived on a free PC)
            Log(std::format("PushFlow speed test {} in {:.0f} ms: first/next/rebuild p95 Fast {:.2f}/{:.2f}/{:.2f}, Balanced {:.2f}/{:.2f}/{:.2f}, Quality {:.2f}/{:.2f}/{:.2f} ms "
                "(median Balanced {:.2f}/{:.2f}/{:.2f}); {}",
                r == PUSHCORE_OK ? "done" : "FAILED", QpcMs(Qpc() - q0), b.firstMsP95[0], b.nextMsP95[0], b.rebuildMsP95[0], b.firstMsP95[1], b.nextMsP95[1], b.rebuildMsP95[1],
                b.firstMsP95[2], b.nextMsP95[2], b.rebuildMsP95[2], b.firstMsP50[1], b.nextMsP50[1], b.rebuildMsP50[1], b.note));
            if (r == PUSHCORE_OK && b.firstMsP95[1] > 0 && c->session) {
                const double pix = double(b.width) * b.height / (3840.0 * 2160.0), size = 0.6 + 0.4 * pix;   // to 4K as FgPrior scales it
                double first[3], next[3], rebuild[3];
                for (int t = 0; t < 3; ++t) {
                    // a tier that did not run: from Balanced, by the 5090's tier ratios
                    const double ratio[3] = { 4.49 / 5.68, 1.0, 11.96 / 5.68 };
                    first[t] = (b.firstMsP95[t] > 0 ? b.firstMsP95[t] : b.firstMsP95[1] * ratio[t]) / size;
                    next[t] = (b.nextMsP95[t] > 0 ? b.nextMsP95[t] : b.nextMsP95[1] * ratio[t]) / size;
                    // flow once: a measured tier's rebuild, else Balanced's (the same pass at every tier), else not measured
                    const double rb = b.rebuildMsP95[t] > 0 ? b.rebuildMsP95[t] : b.rebuildMsP95[1] > 0 ? b.rebuildMsP95[1] : -1;
                    rebuild[t] = rb > 0 ? rb / size : -1;
                }
                std::lock_guard<std::mutex> gl(g_learnedLock);
                pm::learned::Values v = ReadLearnedValues();
                KeepOldModel(v);
                pm::learned::Reset(v, c->gpu);
                pm::learned::RecordBench(v, c->session, first, next, rebuild);
                v[L"PfBenchNote"] = Widen(b.note);
                WriteLearnedValues(v);
                ++g_benchSerial;
            }
        }
        if (self) FreeLibraryAndExitThread(self, 0);
        return 0;
    };
    HANDLE th = CreateThread(nullptr, 0, proc, ctx, 0, nullptr);
    if (th) CloseHandle(th); else { if (ctx->self) FreeLibrary(ctx->self); delete ctx; }
}
// Refines the cost model from pushcore's GPU timestamps of the running graph (p95 over the samples since the graph was
// built, after 3 s; only full frame generation groups count), smoothed: "how the card does now", for this session's
// decisions. What is kept for later sessions is decided in PushMpcLearned.h (SaveLearned): a value measured slower
// under load from other programs is not saved unless 3 sessions in a row agree.
void CPushMpcFilter::LearnCosts()
{
    std::lock_guard<std::mutex> lk(m_autoLock);
    const PushCoreSettings a = m_applied;
    const UINT w = m_oi.width, h = m_oi.height;
    if (!w || !h) return;
    const double pix = pm::Pix(w, h);
    // 3 s after the graph started, and 3 s after a playback-rate change (R-RATE1: the admission's reduced groups and the
    // old rate's frames are still in the timings then and taught Auto that High at 5x costs 8 ms)
    const int64_t from = std::max<int64_t>(m_graphQpc, m_rateQpc.load()) + int64_t(3.0 * QpcFreq());
    std::vector<double> fg, sr, nr, hdr, rest;
    for (const auto& s : m_autoTimings) {
        if (s.qpc < from) continue;
        if (a.multiplier >= 2 && s.fgLevel == 0 && s.t.fgBatchMs > 0) fg.push_back(s.t.fgBatchMs);
        if (a.sr && s.t.srMs > 0) sr.push_back(s.t.srMs);
        if (a.nr && s.t.nrMs > 0) nr.push_back(s.t.nrMs);
        if (a.videoHdr && s.t.videoHdrMs > 0) hdr.push_back(s.t.videoHdrMs);
        // the rest of the graph (colour, conversions, the cut guard, deband): the graph span minus the timed stages, full groups only
        if (s.t.graphMs > 0 && (a.multiplier < 2 || (s.fgLevel == 0 && s.t.fgBatchMs > 0))) {
            double st = 0; for (double x : { s.t.fgBatchMs, s.t.srMs, s.t.nrMs, s.t.videoHdrMs }) if (x > 0) st += x;
            rest.push_back(std::max(0.0, s.t.graphMs - st));
        }
    }
    auto p95 = [](std::vector<double>& v) { std::sort(v.begin(), v.end()); return v[std::min(v.size() - 1, size_t(v.size() * 0.95))]; };
    auto ema = [](double& v, double x) { v = v * 0.5 + x * 0.5; };
    pm::Costs& c = m_costs;
    if (fg.size() >= 48 && KnownFg(m_fgRun)) {
        // what pushcore really runs (after its own fallback), at the applied multiplier (capped for 2x-only methods)
        const pm::FgMethod m = MethodOf(m_fgRun);
        const int q = m == pm::FgMethod::PushFlow ? int(a.fgTier) : m == pm::FgMethod::Dlssg ? (a.fgLite ? pm::kDlssgLiteQ : 0) : int(a.vfgQuality);
        const int mult = std::min<int>(int(a.multiplier), pm::MaxMultiplier(m));
        const double prior = pm::FgPrior(c, m, q, mult, pix);
        const int key = pm::FgKeyOf(m, q);
        // the renderer's work for the shown frames runs on the same GPU meanwhile and stretches the batch: Decide adds it
        // separately (ShowCost), so it is taken out here (learned model 3)
        const double show = pm::ShowCost(c, m_display, InputHdr() && !m_display.hdr, m_coreToneMap, mult, pix, pm::Pix(m_visW ? m_visW : w, m_visH ? m_visH : h));
        const double x = prior > 0 ? std::max(p95(fg) - show, p95(fg) * 0.5) / prior : 0;
        if (std::isfinite(x) && x > 0.05 && x < 20) { if (!c.fgLearned[key]) c.fgScale[key] = x; else ema(c.fgScale[key], x); c.fgLearned[key] = true; m_sessionLearned[std::format(L"FgScale{}", key)] = c.fgScale[key]; }
    }
    if (sr.size() >= 48 && a.srMethod != PUSHCORE_SR_METHOD_PMML) {   // the anime upscaler's samples are its own (below)
        pm::Costs prior = c; prior.vsrScale = 1.0; prior.ivsrScale = 1.0; prior.xessScale = 1.0;
        const pm::Upscaler um = a.srMethod == PUSHCORE_SR_METHOD_FSR ? pm::Upscaler::Fsr : a.srMethod == PUSHCORE_SR_METHOD_NIS ? pm::Upscaler::Nis
                              : a.srMethod == PUSHCORE_SR_METHOD_IVSR ? pm::Upscaler::IntelVsr : a.srMethod == PUSHCORE_SR_METHOD_XESS ? pm::Upscaler::Xess : pm::Upscaler::Rtx;
        const double base = pm::VsrCost(prior, int(a.srQuality), m_choice.artifactReduction, pix, int(a.srFamily), um);
        const double x = base > 0 ? p95(sr) / base : 0;
        if (x > 0.1 && x < 10 && um == pm::Upscaler::Rtx) { if (!c.learnedVsr) c.vsrScale = x; else ema(c.vsrScale, x); c.learnedVsr = true; m_sessionLearned[L"VsrScale"] = c.vsrScale; }
        if (x > 0.1 && x < 10 && um == pm::Upscaler::IntelVsr) { if (!c.learnedIvsr) c.ivsrScale = x; else ema(c.ivsrScale, x); c.learnedIvsr = true; m_sessionLearned[L"IvsrScale"] = c.ivsrScale; }
        if (x > 0.1 && x < 10 && um == pm::Upscaler::Xess) { if (!c.learnedXess) c.xessScale = x; else ema(c.xessScale, x); c.learnedXess = true; m_sessionLearned[L"XessScale"] = c.xessScale; }
    }
    // W4c: NR per processed megapixel at the running graph's work size and temporal flag (the preset dials, else the engine
    // defaults Realtime / off); "NrMs" only from a 1080p-class temporal-off graph. W4f: the size policy applies to NR's input,
    // the SR output (SR -> NR) = the graph's output size here (w x h, pushcore's output info; SR off: the source), as Decide plans it
    if (nr.size() >= 48) {
        const bool dials = (a.extMask & PUSHCORE_EXT_NR_DIALS) != 0;
        const double mpx = pm::NrWorkMpx(w, h, dials ? int(a.nrSize) : pm::kNrSizeRealtime);
        const int cls = pm::NrCostClass(mpx), t = dials && a.nrTemporal ? 1 : 0;
        const double ms = p95(nr);
        if (mpx > 0) {
            const double x = ms / mpx;
            if (!c.nrLearnedAt[cls][t]) c.nrPerMpx[cls][t] = x; else ema(c.nrPerMpx[cls][t], x);
            c.nrLearnedAt[cls][t] = true; m_sessionLearned[pm::NrCostSlotName(cls, t != 0)] = c.nrPerMpx[cls][t];
            // W4e: the size it was measured at: the current graph's, at every record (the value is smoothed across sizes within a
            // class; the store keeps each session's last value, so its last size goes with it)
            c.nrAtMpx[cls][t] = mpx; m_sessionLearned[pm::NrAtSlotName(cls, t != 0)] = mpx;
        }
        if (cls == 0 && !t) { if (!c.learnedNr) c.nrMs = ms; else ema(c.nrMs, ms); c.learnedNr = true; m_sessionLearned[L"NrMs"] = c.nrMs; }
    }
    // the anime upscaler: its GPU stage time per input megapixel on this card (p95 of the graph's `sr` timestamps, the
    // same samples RTX VSR learns from), per model. P324: no longer PushCoreStats.animeSrMs, the last frame's CPU wall
    // time, which counted the time the graph thread sat blocked (P322: about 30 ms of wall time against 6.5 ms of GPU)
    if (const int am = m_animeSrModelNow.load(); am >= 0 && a.srMethod == PUSHCORE_SR_METHOD_PMML && sr.size() >= pm::kAnimeSrLearnMinSamples) {
        const pm::Source src = SourceInfo();
        const double x = pm::AnimeSrLearnFromGpu(p95(sr), sr.size(), src.w, src.h);
        if (x > 0) { double& v = c.animeSrLearned[am]; if (v <= 0) v = x; else ema(v, x); m_sessionLearned[std::wstring(L"AnimeSr-") + pm::AnimeSrModel(am).id] = v; }
    }
    if (hdr.size() >= 48) { const double x = p95(hdr) / pix; if (!c.learnedHdr) c.hdr4k = x; else ema(c.hdr4k, x); c.learnedHdr = true; m_sessionLearned[L"Hdr4kMs"] = c.hdr4k; }
    // (not while new settings wait for their graph: the samples are still the running graph's, the applied hold flags
    // not yet: round 12b, the sign hold's samples must never reach base4k)
    if (rest.size() >= 48 && !m_settingsPending && !m_reloading) {
        // base4k: what the model adds besides the stages it times (Decide: base4k x size x card, the guard's test and flow, deband)
        const double guard = a.multiplier >= 2 ? c.guardScore * c.card + (m_choice.guardFlow ? c.guardFlow * c.card : 0.0) : 0.0;
        const double deb = a.deband && m_visW && m_visH ? pm::DebandCost(c, int(a.debandStrength), m_visW, m_visH) : 0.0;
        const double x = (p95(rest) - guard - deb) / std::max(1e-3, pix * c.card);
        // round 12b: while the sign hold runs (the subtitle pass inside the graph's rest) the rest minus base4k is its own
        // learned cost (Signs4kMs), never base4k (pm::LearnRest)
        const bool signs = a.multiplier >= 2 && a.heldFrames != 0 && (a.holdFlags & PUSHCORE_HOLD_SIGNS) != 0;
        const pm::RestLearned l = pm::LearnRest(c, x, signs, m_baseLearnedHere);
        if (l == pm::RestLearned::Base) { m_baseLearnedHere = true; m_sessionLearned[L"Base4kMs"] = c.base4k; }
        else if (l == pm::RestLearned::Signs) m_sessionLearned[L"Signs4kMs"] = c.signs4k;
    }
    // deband: pushcore's median of the last 64 passes, back to the medium-strength 1080p equivalent (x1.3 for the p95)
    if (a.deband && m_debandMsNow.load() > 0 && m_visW && m_visH) {
        const double unit = pm::DebandCost(pm::Costs{}, int(a.debandStrength), m_visW, m_visH) / pm::Costs{}.deband1080;
        const double x = m_debandMsNow.load() * 1.3 / std::max(1e-3, unit);
        if (std::isfinite(x) && x > 0.001 && x < 20) { if (!c.learnedDeband) c.deband1080 = x; else ema(c.deband1080, x); c.learnedDeband = true; m_sessionLearned[L"Deband1080Ms"] = c.deband1080; }
    }
    // the GPU time per source frame now (median of the last second), for the status
    std::vector<double> now;
    const int64_t sec = Qpc() - int64_t(QpcFreq());
    for (const auto& s : m_autoTimings) {
        if (s.qpc < sec) continue;
        double v = 0;
        for (double x : { s.t.colorMs, s.t.srMs, s.t.fgBatchMs, s.t.nrMs, s.t.videoHdrMs }) if (x > 0) v += x;
        if (v > 0) now.push_back(v);
    }
    if (!now.empty()) { std::nth_element(now.begin(), now.begin() + now.size() / 2, now.end()); m_gpuMsNow = now[now.size() / 2]; }
    else m_gpuMsNow = -1;
}
// The source frame interval from the timestamps (F8, F9): pm::StepTracker (PushMpcAuto.h; the headless check runs it).
// The first value goes to OnSourceRateMeasured: while the open is still running and that interval changes Auto's
// choice, the open is redone for it (a reopen is ~0.7 s of source frames; the old way was the wrong graph, then a
// 2.8-s rebuild). Afterwards a rate change only divides by the new rate (NewSegment).
void CPushMpcFilter::TrackPts(REFERENCE_TIME pts, bool disc)
{
    if (m_trackReset.exchange(false)) m_tracker.Reset();
    const double rate = m_rate.load() > 0 ? m_rate.load() : 1.0;
    const double was = m_tracker.base;
    auto ev = m_tracker.Add(pts, disc, rate);
    if (ev == pm::StepTracker::None) return;
    if (ev == pm::StepTracker::First && m_atpf > 0 && std::fabs(m_tracker.base - m_atpf / 1e4) / (m_atpf / 1e4) < 0.01)
        m_tracker.base = m_atpf / 1e4;   // the timestamps agree with the media type: its exact frame time (Matroska rounds to 1 ms)
    m_baseStepMs = m_tracker.base;
    m_ptsStepMs = m_tracker.Step(rate);
    if (ev == pm::StepTracker::First) {
        Log(std::format("source frame interval {:.3f} ms ({:.3f} fps at {}x), the median of the first {} timestamp steps; the media type says {:.3f} fps",
            m_tracker.Step(rate), 1000.0 / m_tracker.Step(rate), rate, pm::StepTracker::kFirst, 1e7 / double(m_atpf)));
        OnSourceRateMeasured();
    } else {
        Log(std::format("source frame interval re-measured: {:.3f} ms at {}x ({} windows of {} steps off by more than 10 %; was {:.3f} ms)",
            m_tracker.Step(rate), rate, 3, pm::StepTracker::kWindow, was / rate));
    }
}
// the first measured interval: while pushcore is still opening, an Auto choice that differs from the open's is opened
// again for it (no rebuild right after activation); once active, the Auto thread re-decides once (its 3 % rule)
void CPushMpcFilter::OnSourceRateMeasured()
{
    if (m_mode != Mode::Warmup || !m_openStarted || LegacyMode() || m_openFps <= 0) return;
    const double fps = SourceInfo().fps;
    if (std::fabs(fps - m_openFps) / m_openFps <= 0.03) return;
    const pm::Choice c = DecideNow(m_cfg.user, m_display);
    const PushCoreSettings next = ToCore(m_cfg.user, c);
    PushCoreSettings opened;
    { std::lock_guard<std::mutex> lk(m_autoLock); opened = m_applied; }
    if (SameGraph(next, opened)) {
        { std::lock_guard<std::mutex> lk(m_autoLock); m_appliedFps = fps; m_choice = c; }
        Log(std::format("the timestamps say {:.3f} fps (the open used {:.3f}): the same choice, the open goes on", fps, m_openFps));
        m_openFps = fps;
        return;
    }
    Log(std::format("the timestamps say {:.3f} fps, the open was for {:.3f} fps and Auto chooses differently ({} instead of {}): opened again now",
        fps, m_openFps, Narrow(GraphKey(next)), Narrow(GraphKey(opened))));
    // at once, alongside the running open (abandoned): measured 2.9 s to active; waiting for the first open to finish
    // and then reopening took 5.3 s (m_reopenForRate, kept for a core whose open cannot be abandoned)
    CloseCore();
    m_openStarted = false;
    StartOpen(nullptr);
}
// The file the graph plays (its source filter), lower case; empty when none says
std::wstring CPushMpcFilter::SourceFile()
{
    std::wstring f;
    if (!m_pGraph) return f;
    ComPtr<IEnumFilters> e;
    if (FAILED(m_pGraph->EnumFilters(&e)) || !e) return f;
    ComPtr<IBaseFilter> b;
    while (f.empty() && e->Next(1, &b, nullptr) == S_OK) {
        ComPtr<IFileSourceFilter> fs;
        LPOLESTR name = nullptr;
        if (SUCCEEDED(b.As(&fs)) && SUCCEEDED(fs->GetCurFile(&name, nullptr)) && name) { f = name; CoTaskMemFree(name); }
        b.Reset();
    }
    for (auto& c : f) c = wchar_t(towlower(c));
    return f;
}
// Interlacing from the samples (F6): with AMINTERLACE_IsInterlaced on the type, LAV marks each sample: a progressive
// frame carries AM_VIDEO_FLAG_WEAVE, an interlaced one does not (it carries the field order, AM_VIDEO_FLAG_FIELD1FIRST),
// a single field has AM_VIDEO_FLAG_FIELD1/FIELD2. Decided on the first 8 samples (half or more interlaced: interlaced).
// Interlaced: no PushFPS (the frames are converted at the source rate meanwhile), the file is remembered for this
// MPC-HC process and MPC-HC reopens it, so the next connection takes the source format and MPC Video Renderer
// deinterlaces it (the connected output type never changes at run time).
void CPushMpcFilter::CheckInterlace(IMediaSample* pIn)
{
    // The flags are a prior only (logged): LAV's type flag and its per-sample weave / field flags come from the bitstream,
    // and encoders set them on progressive pictures too (RC1 F6: progressive SD XviD). The verdict is the picture's own
    // field combing on moving areas (CombMeter: 24 moving frames, half or more combed = interlaced).
    DWORD flags = 0; bool have = false;
    ComPtr<IMediaSample2> s2;
    if (SUCCEEDED(pIn->QueryInterface(__uuidof(IMediaSample2), (void**)&s2)) && s2) {
        AM_SAMPLE2_PROPERTIES pr = {};
        if (SUCCEEDED(s2->GetProperties(sizeof(pr), (BYTE*)&pr))) { flags = pr.dwTypeSpecificFlags; have = true; }
    }
    const bool field = (flags & AM_VIDEO_FLAG_FIELD_MASK) != 0;
    const bool il = have ? (field || !(flags & AM_VIDEO_FLAG_WEAVE)) : (m_typeIlFlags & AMINTERLACE_DisplayModeMask) != AMINTERLACE_DisplayModeWeaveOnly;
    if (m_ilSeen < 3) Log(std::format("sample {}: type interlace 0x{:X}, sample flags {} -> {} (a prior; the picture decides)", m_ilSeen, m_typeIlFlags,
                                      have ? std::format("0x{:X}", flags) : std::string("none"), il ? (field ? "a field" : "an interlaced frame") : "a progressive frame (weave)"));
    m_ilSeen++;
    if (il && m_typeInterlaced) m_ilCount++;
    BYTE* src = nullptr;
    if (FAILED(pIn->GetPointer(&src)) || !src || pIn->GetActualDataLength() < LONG(m_inStride * m_inH)) return;
    // and the 2:3 pulldown cadence on the same frames (interlace_verdict.h: telecined film combs 2 of 5 frames, which the
    // combing alone calls progressive; the verdict waits for both)
    using pushmpc::content::InterlaceMeter;
    // the meters' flag (it only breaks the tie on line-doubled frames that a 1-line-per-field roll shares with a doubled
    // progressive scroll): +1 only when the type says interlaced and the sample is an interlaced frame or a field; else -1
    // (unknown). Never 0: LAV marks every sample once the type flag is on, and the weave flag it puts on a progressive
    // sample cannot be told from a default. A wrong call sticks either way (an interlaced verdict is remembered for the
    // process), but a wrong progressive one also runs frame generation on combed frames for the whole file; the +1 can be
    // wrong too (encoders flag progressive pictures interlaced, RC1 F6), costing frame generation, not the picture
    const int flag = have && m_typeInterlaced && il ? 1 : -1;
    InterlaceMeter::Verdict v = m_inP010 ? m_comb.Push(reinterpret_cast<const uint16_t*>(src), ptrdiff_t(m_inStride / 2), int(m_inW), int(m_inH), 8, flag)
                                         : m_comb.Push(src, ptrdiff_t(m_inStride), int(m_inW), int(m_inH), 0, flag);
    // the give-up after kGiveUp samples (~10 s), counted here with the samples the meter never got (unreadable or short
    // ones), so it can come before the meter's own: the verdict is then what the meters decided so far (Finish: telecine
    // when the cadence says so, interlaced when the combing does), and progressive only without either (a still
    // picture shows no combing whatever its fields; line-doubled frames left unjudged: doubled-ambiguous)
    if (v == InterlaceMeter::kMeasuring) {
        if (m_ilSeen < InterlaceMeter::kGiveUp) return;
        v = m_comb.Finish();
    }
    m_ilDecided = true;
    if (v != InterlaceMeter::kInterlaced && v != InterlaceMeter::kTelecine) {
        Log(std::format("progressive (measured): {} of {} moving frames combed (field order: top first on {}, bottom first on {} of {} judged frames){}; flags said {} of {} samples interlaced",
                        m_comb.combed(), m_comb.measured(), m_comb.comb().topFirst(), m_comb.comb().bottomFirst(), m_comb.comb().parityMeasured(),
                        !m_comb.still() ? ""
                        : m_comb.doubledAmbiguous()
                            ? " (doubled-ambiguous: line-doubled frames with no field order and no interlaced flag, treated as progressive)"
                            : " (too little motion to tell: treated as progressive)", m_ilCount, m_ilSeen));
        return;
    }
    const std::wstring file = SourceFile();
    if (v == InterlaceMeter::kTelecine) {
        // film carried in a TV signal: no frame generation from its combed pictures. The player shows the file as it
        // does without PushMPC (its renderer's own deinterlacing, if any): the file is reopened as the source format
        // (Eligibility: never through LAV's double-rate deinterlacer, which would make the film judder); without a
        // reopen (PotPlayer) the source frames go on at the source rate. Remembered for this process, as interlaced
        const auto& cd = m_comb.cadence();
        if (!file.empty()) { std::lock_guard<std::mutex> lk(g_ilLock); g_telecineFiles.insert(file); }
        const std::wstring why = std::format(L"film in a TV signal (2:3 pulldown measured: {} of {} moving frames combed, on phases {}-{} of the cycle of five, {})",
                                             cd.combed(), cd.measured(), cd.phase(), (cd.phase() + 1) % 5, cd.topFieldFirst() ? L"top field first" : L"bottom field first");
        LogW(L"telecine: " + why + L": no frame generation from its combed pictures");
        m_veto.Bump();
        const bool reopen = !file.empty() && pm::HostCanReopen(pm::HostPlayer());
        const bool converting = m_mode == Mode::Warmup || m_mode == Mode::Active || m_mode == Mode::PassD3D;   // not the plain pass-through
        if (m_mode == Mode::Warmup || m_mode == Mode::Active) {
            CloseCore();
            Fallback(why + (reopen ? std::wstring(L"; ") + pm::HostName() + L" reopens the file and shows it as it does without PushMPC" : std::wstring()));
        }
        if (converting && !(reopen && RequestReopen())) SetStatus(L"no PushFPS (the source frames at the source rate): " + why);
        return;
    }
    if (!file.empty()) { std::lock_guard<std::mutex> lk(g_ilLock); g_interlacedFiles.insert(file); }
    const std::wstring why = std::format(L"interlaced input (field combing measured on {} of {} moving frames; field order: top first on {}, bottom first on {} of {} judged frames)",
                                         m_comb.combed(), m_comb.measured(), m_comb.comb().topFirst(), m_comb.comb().bottomFirst(), m_comb.comb().parityMeasured());
    LogW(L"interlaced: " + why);
#if PM_HAVE_LAV
    if (m_lav) {   // combed even with LAV's deinterlacer on: no second reopen, the source frames go on
        m_veto.Bump();
        if (m_mode == Mode::Warmup || m_mode == Mode::Active) { CloseCore(); Fallback(why + L" (LAV Video's deinterlacer was on)"); }
        return;
    }
#endif
    m_veto.Bump();   // never taken over again by a late reload, whatever the mode now
    if (m_mode == Mode::Warmup || m_mode == Mode::Active) {
        CloseCore();
        Fallback(why + (file.empty() || !pm::HostCanReopen(pm::HostPlayer()) ? std::wstring() : std::wstring(L"; ") + pm::HostName() + L" reopens the file so that MPC Video Renderer deinterlaces it"));
        if (!file.empty() && !RequestReopen()) SetStatus(L"no PushFPS (source frames converted by the filter, not deinterlaced): " + why);
    } else if (m_mode == Mode::PassD3D) {
        // already on the source frames (a fallback, a reload past its bound): the reopen still lets the renderer deinterlace
        if (!file.empty() && !RequestReopen()) SetStatus(L"no PushFPS (source frames converted by the filter, not deinterlaced): " + why);
    }
}
// ContentDetect on every input sample (streaming thread): the luma / chroma cell grid of the system-memory sample
// (NV12 or P010, ~0.5 ms at 1080p), its timestamp; the class goes to Auto through m_contentClass (no names, no flags)
void CPushMpcFilter::MeasureContent(IMediaSample* pIn, REFERENCE_TIME pts, bool disc)
{
    const bool d = m_contentDisc.exchange(false) || disc;
    BYTE* src = nullptr;
    if (FAILED(pIn->GetPointer(&src)) || !src || pIn->GetActualDataLength() < LONG(m_inStride * m_inH * 3 / 2) || m_inW < 16 || m_inH < 16) return;
    using namespace pushmpc::content;
    const bool limited = true;   // LAV's NV12 / P010 output is video range
    ContentJob job;
    job.t = double(pts) / 1e7; job.disc = d;
    job.cells = m_inP010
        ? CellsFromYuv(reinterpret_cast<const uint16_t*>(src), ptrdiff_t(m_inStride / 2), reinterpret_cast<const uint16_t*>(src + size_t(m_inStride) * m_inH), static_cast<const uint16_t*>(nullptr),
                       ptrdiff_t(m_inStride / 2), int(m_inW), int(m_inH), 16, limited)
        : CellsFromYuv(static_cast<const uint8_t*>(src), ptrdiff_t(m_inStride), static_cast<const uint8_t*>(src + size_t(m_inStride) * m_inH), static_cast<const uint8_t*>(nullptr),
                       ptrdiff_t(m_inStride), int(m_inW), int(m_inH), 8, limited);
    // the artifact meter's lines (shadow mode), ~6 a second, only while a bitrate-keyed rule is on Auto: nothing otherwise
    if (m_artInPlay.load(std::memory_order_relaxed) && (m_artNext < 0 || job.t >= m_artNext || job.t < m_artNext - 5.0)) {
        using pushmpc::artifacts::ArtifactMeter;
        m_artNext = job.t + 1.0 / ArtifactMeter::kSampleHz;
        job.tiles = m_inP010 ? ArtifactMeter::Sample(reinterpret_cast<const uint16_t*>(src), ptrdiff_t(m_inStride / 2), int(m_inW), int(m_inH), 6, 10, job.t, m_artSeq++)
                             : ArtifactMeter::Sample(static_cast<const uint8_t*>(src), ptrdiff_t(m_inStride), int(m_inW), int(m_inH), 0, 8, job.t, m_artSeq++);
    }
#if defined(PUSHMPC_CONTENT_MODEL) && PUSHMPC_CONTENT_MODEL
    {   // the image model's evidence: a 224x224 thumbnail about once a second, run on the model's own thread
        if (!m_contentModel) m_contentModel = std::make_unique<pushmpc::content::ContentModel>([this](const std::string& m) { Log(m); });
        if (!m_contentModel->Failed() && (m_contentModelNext < 0 || job.t >= m_contentModelNext || job.t < m_contentModelNext - 5.0)) {
            m_contentModelNext = job.t + 1.0;
            auto in = m_inP010
                ? ClipInput(reinterpret_cast<const uint16_t*>(src), ptrdiff_t(m_inStride / 2), reinterpret_cast<const uint16_t*>(src + size_t(m_inStride) * m_inH), static_cast<const uint16_t*>(nullptr),
                            ptrdiff_t(m_inStride / 2), int(m_inW), int(m_inH), 16, limited)
                : ClipInput(static_cast<const uint8_t*>(src), ptrdiff_t(m_inStride), static_cast<const uint8_t*>(src + size_t(m_inStride) * m_inH), static_cast<const uint8_t*>(nullptr),
                            ptrdiff_t(m_inStride), int(m_inW), int(m_inH), 8, limited);
            if (!in.empty()) m_contentModel->Offer(std::move(in), job.t);
        }
    }
#endif
    std::lock_guard<std::mutex> lk(m_cdMx);
    if (!m_cdThread.joinable()) m_cdThread = std::thread([this] { ContentLoop(); });
    if (m_cdQueue.size() >= 8) { m_cdQueue.clear(); job.disc = true; }   // the detector fell behind: a gap
    m_cdQueue.push_back(std::move(job));
    m_cdCv.notify_all();
}
void CPushMpcFilter::ContentLoop()
{
    using namespace pushmpc::content;
    while (true) {
        ContentJob job;
        {
            std::unique_lock<std::mutex> lk(m_cdMx);
            m_cdCv.wait(lk, [&] { return m_cdStop || !m_cdQueue.empty(); });
            if (m_cdStop) return;
            job = std::move(m_cdQueue.front()); m_cdQueue.pop_front();
        }
        if (job.disc) {   // a seek or a detector gap: ContentDetect, the artifact meter and the settle gate's span start again
            m_content.Discontinuity(); m_art.Discontinuity();
            std::lock_guard<std::mutex> g(m_settleMx); m_settle.Reset();
        }
        // the artifact meter (shadow mode): its own cut test on the sampled lines (ContentDetector's cut is private)
        if (job.tiles.ok() && m_art.Push(job.tiles)) {
            LogArtifacts(m_art.LastShot());
            // W3c-2: a shot closed by a scene cut (one shorter than the meter's kMinFrames closes none: not counted)
            if (m_art.LastShot().endedByCut) m_nrMeterCuts.fetch_add(1);
        }
#if defined(PUSHMPC_CONTENT_MODEL) && PUSHMPC_CONTENT_MODEL
        double p, pt;
        double pc; if (m_contentModel && m_contentModel->Take(p, pt, pc)) m_content.SetImageEvidence(p, pt, pc);
#endif
        if (!m_content.Push(job.cells, job.t)) continue;
        const State& st = m_content.Current();
        m_contentConf = st.confidence;
        {   // pm::ContentSettleGate: one vote per evaluated window with motion (a still window carries no evidence)
            std::lock_guard<std::mutex> g(m_settleMx);
            m_settle.Push(st.cls * 2 + (st.cg ? 1 : 0), st.drawnShare, st.imageDrawn, !st.still);
        }
        // still stretches (black, a logo, a title card, a slow fade): one line once a stretch lasts 4 windows (2 s) and
        // one when it ends; at most one stretch logged per 10 s (held-frame anime makes many short still stretches)
        if (st.still) {
            if (!m_contentStill) { m_contentStill = true; m_contentStillLogged = false; m_contentStillFrom = st.stillWindows; m_contentStillT = job.t; }
            if (!m_contentStillLogged && st.stillWindows - m_contentStillFrom + 1 >= 4 && job.t - m_contentStillLogT >= 10.0) {
                m_contentStillLogged = true; m_contentStillLogT = job.t;
                Log(std::format("content: still picture since {:.1f} s (almost no motion): windows skipped, no evidence until it moves{}", m_contentStillT,
                                st.imageEvidence ? " (with the image model)" : " (hand-built cues only)"));
            }
        } else if (m_contentStill) {
            m_contentStill = false;
            if (m_contentStillLogged)
                Log(std::format("content: moving again at {:.1f} s after {} still windows; judged fresh (as after a scene cut)", job.t, st.stillWindows - m_contentStillFrom + 1));
        }
        if (st.cls != m_contentClass.load()) m_contentClass = st.cls;   // the Auto thread re-decides on its next tick (<= 1 s)
        m_contentCg = st.cg;
        if (st.cls * 2 + (st.cg ? 1 : 0) != m_contentLogged) {
            m_contentLogged = st.cls * 2 + (st.cg ? 1 : 0);
            Log(std::format("content: {}{} ({:.0f} %), measured in the picture at {:.1f} s; drawn probability {:.2f}, evidence {:.1f}{}; class changes so far {}; {}",
                            ClassName(st.cls), st.cg ? " (rendered 3D CG)" : "", 100.0 * st.confidence, job.t, st.drawnShare, st.logOdds, st.imageEvidence ? " (with the image model)" : " (hand-built cues only)", st.changes, CgReadingText(st)));
            m_contentLoggedT = job.t; m_cgFollowLogged = st.cls == kUnknown;
        } else if (!m_cgFollowLogged && std::fabs(job.t - m_contentLoggedT) >= 8.0) {   // once a class stretch: the CG evidence builds after the change
            m_cgFollowLogged = true;
            Log(std::format("content: still {}{} at {:.1f} s; {}", ClassName(st.cls), st.cg ? " (rendered 3D CG)" : "", job.t, CgReadingText(st)));
        }
    }
}
// One line per shot (at most one every 5 s of stream time; the shots in between are counted), beside what the bitrate
// rule decides today. Shadow mode: nothing reads these scores.
void CPushMpcFilter::LogArtifacts(const pushmpc::artifacts::Shot& sh)
{
    if (!sh.valid) return;
    if (sh.t1 >= m_artLogT && sh.t1 - m_artLogT < 5.0) { ++m_artSkipped; return; }
    const double bpp = m_bppNow.load();
    const std::string rule = bpp < 0 ? std::string("unknown (bitrate unknown)")
        : std::format("{} ({:.3f} bits per pixel, threshold {:.2f})", bpp <= pm::kLowBitrateBpp ? "on" : "off", bpp, pm::kLowBitrateBpp);
    const pushmpc::artifacts::Shot st = m_art.Stream();
    Log(std::format("artifacts (measured, shadow): shot {:.1f}-{:.1f} s ({} frames{}): block {:.2f} ring {:.2f} band {:.3f} detail {:.3f} (grain {:.2f}), "
                    "confidence {:.2f}/{:.2f}/{:.2f}/{:.2f}; stream so far block {:.2f} ring {:.2f} band {:.3f} detail {:.3f} ({} shots{}); bpp rule says {}",
                    sh.t0, sh.t1, sh.frames, sh.endedByCut ? ", cut" : "", sh.block, sh.ring, sh.band, sh.detail, sh.noise,
                    sh.confBlock, sh.confRing, sh.confBand, sh.confDetail, st.block, st.ring, st.band, st.detail, m_art.shots(),
                    m_artSkipped ? std::format(", {} not logged", m_artSkipped) : std::string(), rule));
    m_artLogT = sh.t1; m_artSkipped = 0;
}
// The user's own animation-mode choice for this show (a preference store addressed by the series folder; nothing is
// detected from the path: the picture's class comes from ContentDetect)
void CPushMpcFilter::ShowChoiceOnce()
{
    if (m_showLooked) return;
    m_showLooked = true;
    m_showKey = pm::ShowKeyFor(SourceFile());
    if (!m_showKey.empty()) {
        m_showChoice = pm::ReadShow(m_showKey).choice;
        pm::SetCurrentShow(m_showKey);
        if (m_showChoice.load() >= 0) Log(std::format("animation mode: the user's choice for this show is {}", m_showChoice.load()));
    }
}
void CPushMpcFilter::StartAuto()
{
    ShowChoiceOnce();
    if (m_autoThread.joinable()) return;
    m_hAutoStop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    m_autoThread = std::thread([this] { AutoLoop(); });
}
void CPushMpcFilter::StopAuto()
{
    if (m_hAutoStop) SetEvent(m_hAutoStop);
    if (m_autoThread.joinable()) m_autoThread.join();
    if (m_hAutoStop) { CloseHandle(m_hAutoStop); m_hAutoStop = nullptr; }
    SaveLearned();
}
// Once a second: the settings (the page or the registry), the window's display (monitor, refresh rate, Windows HDR, VRR),
// the playback rate, what pushcore really runs and the learned costs. A change of the settings, the display or the rate
// applies at once; a choice that only the measured costs change applies after 10 s on the current graph, at most every
// 20 s, an upgrade only with 5 % to spare, and an upgrade after which the admission (the step-down safety net) had to step
// down within 10 s is taken back and not tried again for 5 minutes. Applying = pushcore_setSettings + the reload path.
void CPushMpcFilter::AutoLoop()
{
    HWND wnd = nullptr;
    uint32_t tick = 0, benchSeen = g_benchSerial.load();
    uint64_t lastDelivered = m_delivered.load();
    int64_t lastQpc = Qpc();
    int64_t ladLatchTd = 0; bool ladSwapLatch = false;   // P603: the swap behind the live rung (Auto loop only)
    pm::LiveAccum ladAcc; int64_t ladPrevQ = 0, ladTdSeen = 0, ladAskQpc = 0;   // P607: accumulated live-rung time; apply asked while latched
    PushCoreSettings beforeUpgrade = {};
    pm::LadderWord ladTickWord; pm::LadderCapRead ladCapRead; int builtMultNow = 0;   // P667: the tick's one ladder-word read, the cap Decide got, the built multiplier
    uint32_t rateSeen = m_rateSerial.load(), rateWoke = rateSeen, ladWoke = m_ladWakeSerial.load(), ladSerTick = 0, ladDropSeen = m_planDropSerial.load();
    uint32_t dropWoke = ladDropSeen;   // P773: tickWait's own copy (ladDropSeen moves only in the tick body; comparing it would spin after an early continue)
    // W3c-2: Neural Rendering Auto's cut hold. nrCuts: one monotone scene-cut count from per-source deltas (the meter's
    // cut-closed shots; pushcore's cut guard count, which counts only with frame generation: a lower reading = a new core,
    // re-based without adding, so a core reset never swallows a meter cut of the same tick)
    pm::NrCutHold nrHold; uint64_t nrCuts = 0, nrMeterSeen = m_nrMeterCuts.load(), nrCoreSeen = 0, nrCoreNow = 0; bool nrCoreRead = false;
    uint64_t nrCutWoke = nrMeterSeen;   // tickWait's own copy: a meter cut during a hold wakes the tick (no 1 s wait)
    // one tick a second; a playback-rate change wakes it within 50 ms (round 2, F9: it waited up to 1 s on the old graph); P745: so does a
    // ladder new graph / epoch-only landing (the cost code it zeroed is republished at once, not up to 1 s later); P773: and a cost give-up
    // (the same serial) and a P765 plan drop (the replan under the ask comes at once)
    auto tickWait = [&]() {
        for (int i = 0; i < 20; ++i) {
            if (WaitForSingleObject(m_hAutoStop, 50) != WAIT_TIMEOUT) return false;
            const uint32_t rNow = m_rateSerial.load(), lNow = m_ladWakeSerial.load(), dNow = m_planDropSerial.load();
            if (pm::AutoTickWakes(rateWoke, rNow, ladWoke, lNow, dropWoke, dNow)) { rateWoke = rNow; ladWoke = lNow; dropWoke = dNow; return true; }
            if (const uint64_t cNow = m_nrMeterCuts.load(); cNow != nrCutWoke) { nrCutWoke = cNow; if (nrHold.state == 1) return true; }   // W3c-2
        }
        return true;
    };
    while (tickWait()) {
        ++tick;
        if (m_quickPhase) continue;   // fast start: Auto measures and decides on the full graph, after the handover
        if (!wnd || !IsWindow(wnd)) wnd = pm::PlayerWindow();
        pm::Settings s;
        { std::lock_guard<std::mutex> lk(m_autoLock); s = m_appliedSettings; }
        const uint32_t serial = g_settingsSerial.load();
        if (serial != m_settingsSeen || tick % 2 == 0) {
            m_settingsSeen = serial;
            s = pm::LoadSettings();
            std::wstring e; if (EnvStr(L"Enable", e)) s.enable = _wtoi(e.c_str()) != 0;
        }
        // the artifact meter (shadow mode) samples only while a rule it would key is on Auto
        // W3c-2: and while Neural Rendering is on its Auto (the meter's cut-closed shots are its hold's cut signal at 1x)
        m_artInPlay = s.enable && (s.cleanUp == pm::kAuto || s.cleanUp == pm::kNrAuto || s.deband == pm::kAuto || s.vsrStyle == pm::VsrStyle::Auto || s.hdrBoost == pm::HdrBoost::Auto);
        if (g_benchSerial.load() != benchSeen) { benchSeen = g_benchSerial.load(); m_learnedLoaded = false; LoadLearned(); m_lastCostChangeQpc = 0; }
        pm::Display d = pm::QueryDisplay(wnd, s.vrr, m_gpu.nvidia());
        m_leadHz = d.refreshHz;   // P71: the deliverer's lead follows the window's display (a move, a mode change)
        {
            // the deband pass's measured cost and what pushcore runs (its own fallback when a method did not start)
            PushCoreStats st = { sizeof(st) };
            bool ok = false;
            { std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__); if (m_core && !m_faulted) ok = m_api->stats(m_core, &st) == PUSHCORE_OK; }
            m_debandMsNow = ok && st.debandActive ? st.debandMs : -1.0;
            nrCoreRead = ok && (g_coreFeatures & PUSHCORE_FEATURE_CUT_COUNT); nrCoreNow = nrCoreRead ? st.cutGuardCuts : 0;   // W3c-2
            builtMultNow = ok ? int(st.heldGraphMultiplier) : 0;   // P667: LadderTrialIsSwap's built multiplier
            const bool animeSrRuns = ok && (g_coreFeatures & PUSHCORE_FEATURE_ANIME_SR) && st.animeSrModel < uint32_t(pm::kAnimeSrModels) && st.animeSrMs > 0;
            m_animeSrModelNow = animeSrRuns ? int(st.animeSrModel) : -1; m_animeSrMsNow = animeSrRuns ? double(st.animeSrMs) : -1.0;
            {
                // round 10 ("Count the cost"): the armed held-frame route's measured work, for Decide's own term
                // (Source.route), through pm::RouteWatch (PushMpcAuto.h): counted one share window after the arm, only
                // ever higher while it stays armed, gone at the gate's disarm. Only a read of the running full graph
                // counts: during a reload (its warm-up reports the route not armed) or before the next settings are in,
                // nothing changes, so the rebuild for a new multiplier is never taken for a disarm (the gate itself
                // stays across pushcore_reload).
                const bool valid = ok && st.structSize >= PUSHCORE_STATS_SIZE_ROUTE_COST && m_mode == Mode::Active && !m_reloading && !m_settingsPending && !m_faulted;
                const pm::RouteCost rc = RouteCostOf(st, ok);
                pm::RouteWatch::Event ev;
                bool remembered = false; pm::RouteCost term;
                { std::lock_guard<std::mutex> lk(m_routeLock); ev = m_route.Observe(valid, valid && st.routeArmed != 0, rc, QpcMs(Qpc()) / 1000.0); remembered = m_route.Remembered(); term = m_route.Term(); }
                // round 15a: an arm again in this file counts the term an earlier arm measured at once (RouteWatch::Remembered)
                const pm::RouteCost& shown = ev == pm::RouteWatch::Event::Counted && remembered ? term : rc;
                if (ev == pm::RouteWatch::Event::Counted || ev == pm::RouteWatch::Event::Gone) m_qpPollReq = true;   // P370: log-only renderer counters
                if (ev == pm::RouteWatch::Event::Counted) Log(std::format("Auto: the held-frame route is armed and measured ({:.1f} ms per source frame{}: test {:.2f}, repair {:.2f} x {:.0f} %, hold compose {:.2f} x {:.0f} %{}): Auto decides again with it",
                                                                     pm::RouteMeanMs(shown), remembered ? ", the highest an earlier arm of this file measured (this arm's readings replace it when higher)" : "",
                                                                     std::max(0.0, shown.testMs), std::max(0.0, shown.repairMs), 100.0 * shown.repairShare, std::max(0.0, shown.composeMs), 100.0 * shown.composeShare, shown.lineInCompose ? ", line art in it" : ""));
                else if (ev == pm::RouteWatch::Event::Gone) Log("Auto: the held-frame route disarmed (no held drawings now): its cost is no longer counted; nothing applies at once");
                else if (ev == pm::RouteWatch::Event::Grew) Log(std::format("Auto: the held-frame route's measured work grew to {:.1f} ms per source frame (test {:.2f}, repair {:.2f} x {:.0f} %, hold compose {:.2f} x {:.0f} %{}): Auto decides again with it (a lower multiplier applies at once)",
                                                                            pm::RouteMeanMs(rc), std::max(0.0, rc.testMs), std::max(0.0, rc.repairMs), 100.0 * rc.repairShare, std::max(0.0, rc.composeMs), 100.0 * rc.composeShare, rc.lineInCompose ? ", line art in it" : ""));
            }
            if (ok && (g_coreFeatures & PUSHCORE_FEATURE_FG_METHODS)) {
                const bool changed = st.fgBackend != m_fgRun;
                m_fgRun = st.fgBackend; m_srRun = st.srMethod; m_cutGuardRun = st.cutGuardActive != 0; m_fgRunNote = Widen(st.fgNote);
                if (g_coreFeatures & PUSHCORE_FEATURE_SUBTITLE_HOLD) { m_subtitleState = st.subtitleHoldState; m_subtitlePixels = st.subtitleHoldPixels; }
                if (g_coreFeatures & PUSHCORE_FEATURE_HUD_LOCK) { m_hudState = st.hudLockState; m_hudPixels = st.hudLockPixels; }
                if ((g_coreFeatures & PUSHCORE_FEATURE_HELD_FRAMES) && st.heldActive && st.heldTested >= 96) {
                    // ~4 s of frames tested: the share of held drawings (the latest: ContentDetect's per-shot class with
                    // its hysteresis decides first; this is the fallback until it has decided)
                    const double share = st.heldRatioPermille / 1000.0;
                    m_heldShare = share;
                    if (!m_heldLogged && share >= pm::kAnimationHeldShare) {
                        m_heldLogged = true;
                        Log(std::format("held drawings: {:.1f} % of the last {} frames (animation); re-timed spans {}, held frames given no graph pair {}, graph {}x",
                                        share * 100.0, st.heldTested, st.heldSpans, st.heldDropped, st.heldGraphMultiplier));
                    }
                }
                if (changed && st.fgFallback) {
                    // the method Auto asked for did not start on this GPU: not offered again in this session
                    PushCoreSettings asked;
                    { std::lock_guard<std::mutex> lk(m_autoLock); asked = m_applied; }
                    const pm::FgMethod bad = MethodOf(asked.fgBackend);
                    if (bad != pm::FgMethod::Auto && asked.fgBackend != st.fgBackend) {
                        std::lock_guard<std::mutex> lk(m_autoLock);
                        m_gpu.available &= ~(1u << pm::CapOf(bad));
                        m_gpu.reason[pm::CapOf(bad)] = L"did not start here (" + m_fgRunNote + L")";
                        { std::lock_guard<std::mutex> sl(g_statusLock); g_gpu = m_gpu; }
                        LogW(std::format(L"Auto: {} did not start ({}); pushcore runs {}; not chosen again in this session", pm::FgMethodLabel(bad, m_gpu), m_fgRunNote,
                                         pm::FgMethodLabel(MethodOf(st.fgBackend), m_gpu)));
                    }
                }
            }
        }
        LearnCosts();
        if (tick % 30 == 0) SaveLearned();
        if (m_mode == Mode::Active && s.smoother == pm::kAuto) {
            // the delivery check: generated frames late or dropped at this multiplier although the GPU timings fit -> one
            // step lower for the rest of this file (DeliveryOverloaded); windows within 5 s of a start, rebuild or seek do not count,
            // nor (round 6) the frames late in the admission's hold-compose windows (PushMpcAdmission.h) or the end drain
            // after the stream's EndOfStream (the last frames, not steady delivery)
            const int64_t nq = Qpc();
            const uint64_t excused = m_lateExcused.load(), lateAll = m_dropGen + m_lateDelivered;
            const uint64_t late = lateAll - std::min(excused, lateAll), gen = m_delGen;
            int64_t gq; PushCoreSettings ap; { std::lock_guard<std::mutex> lk(m_autoLock); gq = m_graphQpc; ap = m_applied; }
            const bool settle = QpcMs(nq - std::max({ gq, m_flushStartQpc, m_activeQpc })) < 5000.0 || m_fgRun > PUSHCORE_FG_NVOF || m_eosSeen.load();
            // P376: the old count (late by the old stamp) for the counterfactual cap line; the excused frames are taken off
            // it too (they are counted in the rule in use, so the old figure is if anything a little high)
            const uint64_t lateOldAll = m_dropGen + m_lateDeliveredRaw, lateOld = lateOldAll - std::min(excused, lateOldAll);
            // P460: the screen evidence (delivery thread, cumulative) at this tick
            const uint64_t scrValid = m_capScrValidA.load(), scrConf = m_capScrConfA.load(), scrExp = m_capScrExpA.load(), scrMiss = m_capScrMissA.load();
            if (!m_capWinQpc || settle) { m_capWinQpc = nq; m_capLate = late; m_capGen = gen; m_capLateOld = lateOld; m_capScrValid0 = scrValid; m_capScrConf0 = scrConf; m_capScrExp0 = scrExp; m_capScrMiss0 = scrMiss; }
            else if (QpcMs(nq - m_capWinQpc) >= 10000.0) {
                const uint64_t dl = late - m_capLate, dg = gen - m_capGen;
                const bool lateNow = pm::DeliveryOverloaded(dl, dg);
                // P460: late frames cap only when the screen confirms them (P455 threshold over this window); no screen evidence -> today's rule
                const uint64_t dsv = scrValid - m_capScrValid0, dsc = scrConf - m_capScrConf0, dse = scrExp - m_capScrExp0, dsm = scrMiss - m_capScrMiss0;
                const bool lateConf = pm::DeliveryCapConfirmed(lateNow, dsv, dsc);
                if (lateNow && !lateConf && ap.multiplier > 2 && (!m_capState.cap || int(ap.multiplier) <= m_capState.cap)) {
                    ++m_capUnconfirmed;
                    if (m_capUnconfGate.Allow(QpcMs(nq), 30000.0))
                        Log(std::format("Auto: {} of {} generated frames came late in 10 s at {}x, but the screen was full ({} of {} shown): no cap [P459/P460: screen windows {}, confirming 0; not confirmed so far {}, lines held back since the last {}]",
                            dl, dg, ap.multiplier, dse - std::min(dsm, dse), dse, dsv, m_capUnconfirmed, m_capUnconfGate.TakeHeld()));
                }
                const bool over = lateConf && ap.multiplier > 2 && (!m_capState.cap || int(ap.multiplier) <= m_capState.cap);
                const uint64_t dlOld = lateOld >= m_capLateOld ? lateOld - m_capLateOld : 0;
                if (HoldExempt() && !m_heldNetOn.load() && !lateNow && pm::DeliveryOverloaded(dlOld, dg) && ap.multiplier > 2 && (!m_capState.cap || int(ap.multiplier) <= m_capState.cap)) {
                    // P376 (P375 critic a): log only, nothing changes: the old rule would have capped Auto here
                    ++m_oldWouldCap;
                    if (m_oldCapGate.Allow(QpcMs(nq), 30000.0))
                        Log(std::format("Auto: the old rule would have capped here: {} of {} generated frames late by the old stamp or dropped in 10 s at {}x ({} by the rule in use) -> it would allow at most {}x; no cap (held-on-time rule) [P376: would-be caps {}, lines held back since the last {}]",
                            dlOld, dg, ap.multiplier, dl, ap.multiplier - 1, m_oldWouldCap, m_oldCapGate.TakeHeld()));
                }
                const int was = m_capState.cap;
                if (lateConf && !over) m_capState.cleanMs = 0;   // late, but nothing to lower: not a clean stretch either
                else if (m_capState.Update(over, int(ap.multiplier), QpcMs(nq - m_capWinQpc))) {
                    if (over) Log(std::format("Auto: {} of {} generated frames came late or were dropped in 10 s at {}x although the GPU timings fit: at most {}x for now [P370: totals late by the old stamp {}, held on time {}; exemption {}]", dl, dg, ap.multiplier, m_capState.cap,
                                              m_lateDeliveredRaw, m_heldOnTime, HoldExempt() ? (m_heldNetOn.load() ? "on, safety net ON (held frames count)" : "on") : "off (old rule)"));
                    else Log(std::format("Auto: delivery clean for a while at most {}x: {}", was, m_capState.cap ? std::format("up to {}x again", m_capState.cap) : std::string("no cap")));
                }
                m_autoCap = m_capState.cap;
                m_capWinQpc = nq; m_capLate = late; m_capGen = gen; m_capLateOld = lateOld; m_capScrValid0 = scrValid; m_capScrConf0 = scrConf; m_capScrExp0 = scrExp; m_capScrMiss0 = scrMiss;
            }
        }
        s.autoCap = m_autoCap;
        pm::Source src = SourceInfo();
        {
            // P663: the half-step's Auto-side sources, written every tick (a pinned setting or a display change never leaves a
            // stale yes): Auto owns the multiplier (filter's delivery-cap gate below; Decide's pinned path "pinned values win"),
            // and Decide's own cadence test at the half of the APPLIED multiplier, tagged with that multiplier
            m_autoOwnsMult = s.smoother == pm::kAuto;
            const int k = int(m_mult.load());
            const bool even = k >= 4 && !(k & 1) && (d.vrr || pm::CadenceEven(d.refreshHz, src.fps * double(k / 2)));
            m_halfEvenFor = even ? k : 0;
        }
        // P583 (E): until an arm / disarm held pm::kRouteDwellMs, Decide sees the route term Auto last settled on (not the live
        // one), so neither the measured-cost path nor an upgrade at a disarm acts on a state that may flap back
        {
            pm::RouteWatch rw0; { std::lock_guard<std::mutex> lk(m_routeLock); rw0 = m_route; }
            if (!m_routeDwell.Settled(rw0.Counted(), QpcMs(Qpc())) && rw0.Counted() != m_routeSeen.counted) src.route = m_routeSeen.term;
        }
        // P258/P264: a content class the running plan was not made with drives a plan change only once settled
        // (pm::ContentSettleGate: held long enough, a running majority of its windows, the image model agreeing when
        // present); until then Decide sees the plan's class, so a passing false reading never fires, and a real step-down
        // for cost is not held up
        int planContent; { std::lock_guard<std::mutex> lk(m_autoLock); planContent = m_planContent; }
        const int contentKey = src.contentClass * 2 + (src.contentCg ? 1 : 0);
        bool contentChange = false;
        pm::OsdNowItem osdPicture;   // P836: the status box's picture check (the settle gate's own numbers)
        if (contentKey / 2 == 0) osdPicture.kind = pm::OsdNow::PictureMeasure;
        if (contentKey != planContent) {
            pm::ContentSettleGate::Verdict v; int gateKey;
            { std::lock_guard<std::mutex> g(m_settleMx); gateKey = m_settle.Key(); v = m_settle.Evaluate(planContent / 2 == 0); }
            if (gateKey == contentKey && !v.settled && contentKey / 2 != 0)
                osdPicture = { pm::OsdNow::PictureCheck, v.heldSec, v.needSec, Widen(pushmpc::content::ClassName(contentKey / 2)) };
            if (gateKey == contentKey && v.settled) contentChange = true;
            else { src.contentClass = planContent / 2; src.contentCg = (planContent & 1) != 0; }
            if (gateKey == contentKey && m_settleLogged[v.settled ? 1 : 0] != v.stamp) {   // once per class change and verdict
                m_settleLogged[v.settled ? 1 : 0] = v.stamp;
                Log(std::format("Auto: content change to {}{} {}: held {:.1f} s of {:.0f} s needed ({}), {:.0f} % of its windows agree (need {:.0f} %), image model {}",
                                pushmpc::content::ClassName(contentKey / 2), (contentKey & 1) ? " (rendered 3D CG)" : "", v.settled ? "passed" : "withheld",
                                v.heldSec, v.needSec, v.firstDecision ? "first decision" : v.modelPresent ? "later change" : "later change, cues only",
                                100.0 * v.share, 100.0 * pm::kContentSettleShare,
                                v.modelPresent ? std::format("present, {} ({} readings)", v.modelAgrees ? "agrees" : "disagrees", v.modelReadings) : std::string("absent")));
            }
        }
        pm::Choice c;
        bool weakPf = false;   // a weak GPU with PushFlow installed (its speed test decides PushFlow vs FSR FG)
        {   // P603 (P591 Left b): the swap behind the live rung (rung 2 on, or an FG level > 0) held >= 10 s: Auto then sees no rung 2
            // (the true tier cost -> the cheaper graph); the latch holds through the swap and clears at its retire (Rung2SwapLatch)
            const int64_t lq = Qpc();
            // P765: the copier dropped the last plan at its swap start (the ask moved): nothing of it runs or is in flight (no latch
            // rebuild, no upgrade to watch, no apply on this epoch); before the latch reads ladAskQpc
            if (const uint32_t ds = m_planDropSerial.load(); ds != ladDropSeen) { ladDropSeen = ds; ladAskQpc = 0; m_lastUpgradeQpc = 0; m_ladAppliedEpoch = -1; m_ladAppliedAsk = 0; }
            ladSerTick = m_ladWakeSerial.load();   // P749: the landing serial BEFORE the word read (published with the cost code)
            ladTickWord = LadNow();   // P659/P667: ONE read of the word per tick: the live rung (the half counts) and the ladder cap
            const bool liveOn = pm::LadderLiveRungOn(ladTickWord.pos);
            const int64_t td = m_lastTeardownQpc.load();
            // P607 (R-a): live-rung time accumulated across re-entries (kept through offs < 120 s, zeroed on a new graph: the next
            // swap needs 10 s on it); the first tick only starts the clock
            ladAcc = pm::LiveRungAccum(ladAcc, liveOn, ladPrevQ ? QpcMs(lq - ladPrevQ) : 0.0, td != ladTdSeen);
            ladPrevQ = lq; ladTdSeen = td;
            const bool was = ladSwapLatch;
            ladSwapLatch = pm::Rung2SwapLatch(was, liveOn, ladAcc.onMs, m_trSwapOpen.load(), td ? QpcMs(lq - td) : -1.0, was && td != ladLatchTd,
                                              ladAskQpc ? QpcMs(lq - ladAskQpc) : -1.0);   // P607 (R-b): an apply made while latched holds it
            // P681 (rebuild rule): a pending cost rung goes first; the latch yields to it unless its own rebuild is in flight
            const bool latchRebuild = ladAskQpc != 0 || m_trSwapOpen.load();
            const bool latchRaw = ladSwapLatch;
            ladSwapLatch = pm::LadderSwapLatchCostFirst(ladSwapLatch, ladTickWord.costPending && !(m_ladHeldAsk > 0 && m_ladHeldAsk == ladTickWord.costAsk), latchRebuild);   // P795: a held lowering builds nothing
            if (was && latchRaw && !ladSwapLatch) { ladAskQpc = 0; Log("FG ladder: swap latch cleared (the upscaler step is pending and goes first; no latch rebuild was in flight) [P681]"); }
            if (ladSwapLatch && !was) { ladLatchTd = td; ladAskQpc = 0; Log(std::format("FG ladder: live rung held {:.0f} s (summed over re-entries) -> Auto costs the running tier without rung 2 (the swap to a cheaper graph runs behind it) [P603/P607]", ladAcc.onMs / 1000.0)); }
            if (!ladSwapLatch && was && !latchRaw) { ladAskQpc = 0; Log(std::format("FG ladder: swap latch cleared ({}) [P603]", td != ladLatchTd ? "the swap retired" : "the live rung ended with no swap open or asked")); }
        }
        {
            pm::Costs costs; pm::Gpu g;
            bool nrRunning = false, nrInput = false;   // W3c-2: the running graph's NR; an input change (as inputsBase below, read before Decide)
            { std::lock_guard<std::mutex> lk(m_autoLock); costs = m_costs; g = m_gpu; m_display = d;
              nrRunning = m_mode == Mode::Active && m_applied.nr != 0;
              { pm::Settings sc = s; sc.autoCap = m_appliedSettings.autoCap;   // autoCap is re-resolved below: a cap change is no NR input
                nrInput = !(sc == m_appliedSettings) || !(d == m_appliedDisplay) || (m_appliedFps > 0 && std::fabs(src.fps - m_appliedFps) / m_appliedFps > 0.03); }
              costs.guardFlowRunning = m_applied.multiplier >= 2 ? (m_applied.cutGuard == 3 ? 1 : 0) : -1;   // P324: the guard's hysteresis
              if (m_mode == Mode::Active && KnownFg(m_fgRun)) { SetRunningTier(costs, m_applied); costs.rung2Loaded = m_rung2Avail.load() && !ladSwapLatch; }
              if (m_mode == Mode::Active) costs.nrRunningSize = m_applied.nr ? int(m_applied.nrSize) : -1; }   // NRS7: also with FG off   // P583: the running FG tier's hysteresis; P597 (B): rung 2 loaded on it; P603: not while the swap latch holds
            weakPf = pm::IsWeakGpu(g.family, g.name) && g.has(pm::kCapPushFlow);
            {
                // W3c-2: Neural Rendering Auto's switch-off for measured hand-drawn animation waits for the next scene cut
                // (pm::NrCutHold), with the class Decide sees (after the settle override above: an unsettled reading never
                // starts a hold). No cut signal (the meter not sampling, no frame generation): the hold lasts until the next
                // input change or new file. A rebuild for another reason during the hold keeps NR on (the plan is made with
                // it); the hold still ends at the next counted cut.
                if (m_nrNewFile.exchange(false)) nrHold.NewFile();
                const uint64_t mNow = m_nrMeterCuts.load();
                nrCuts += mNow - nrMeterSeen; nrMeterSeen = mNow;
                if (nrCoreRead) { if (nrCoreNow > nrCoreSeen) nrCuts += nrCoreNow - nrCoreSeen; nrCoreSeen = nrCoreNow; }
                const bool nrAuto = s.cleanUp == pm::kNrAuto && g.has(pm::kCapNr);
                const bool pickOff = nrAuto && !pm::NrAutoPick(s.nrPreset, src.contentClass, src.contentCg).on;
                const int was = nrHold.state;
                src.nrCut = nrHold.Step(nrAuto, pickOff, nrRunning, nrCuts, nrInput);
                m_nrCut = src.nrCut;
                if (src.nrCut != was) {   // W4e: the menu word (Subtle ... Maximum, or Off / Custom once it left the presets)
                    const std::string nrWord = Narrow(pm::NrPageLabel(pm::NrPageIndex(s.cleanUp, s.nrPreset)));
                    Log(src.nrCut == 1 ? std::format("Auto: Neural Rendering {}: hand-drawn animation measured: stays on until the next scene cut ({} cuts counted so far)", nrWord, nrCuts)
                        : src.nrCut == 2 ? std::format("Auto: Neural Rendering {}: scene cut ({} counted): switched off now (hand-drawn animation; until a settings change or the next file)", nrWord, nrCuts)
                        : was == 1 ? std::format("Auto: Neural Rendering {}: the hold ended before a cut (the class changed, an input changed, Neural Rendering stopped or left the presets, or Auto is off): no switch-off", nrWord)
                                   : std::format("Auto: Neural Rendering {}: the switch-off ended (an input changed, Neural Rendering left the presets or Auto is off): decided again", nrWord));
                }
            }
            // P683 (B2b-1): Auto plans under the ladder word's cost ask (pending or landed; 0 with the switch off). The multiplier hold
            // (autoCap latched at the ask) is B2b-2
            if (m_mode == Mode::Active && ladTickWord.costAsk > 0) costs.ladderUpCap = ladTickWord.costAsk;
            // P707 (B2b-2a part 2): the multiplier hold, latched at the ask; fed ONLY to Decide's settings copies (s.autoCap stays the
            // resolved cap for every settings compare: the P461/P464 keeps, "delivery check", capOnly)
            {
                const bool act = m_mode == Mode::Active;
                const int hw = m_ladMultHold.latched;
                m_ladMultHold = pm::LadderMultHoldTick(m_ladMultHold, ladTickWord.costAsk, ladTickWord.costPending, int(m_mult.load()), QpcMs(Qpc()), m_ladMultHoldClear.exchange(false), act);   // P713: the real ask; Active gates the latch + clock
                if (m_ladMultHold.latched != hw) Log(std::format("FG ladder: multiplier hold {} (the upscaler step does not raise the frame rate) [P707]", m_ladMultHold.latched ? std::format("at {}x", m_ladMultHold.latched) : std::string("cleared")));
            }
            // P667: the ladder cap (the same read as liveOn) merged into Auto's cap AFTER the latch update: Decide never plans above it, so
            // Auto does not re-raise the half until the ladder's own up-step lifts the cap. Latched, no swap asked, cap on: a trial with the
            // delivery cap only says whether dropping the ladder cap would need a new graph (LadderTrialIsSwap; built multiplier 0 = a swap)
            bool realSwap = false;
            if (ladSwapLatch && !ladAskQpc && ladTickWord.cap > 0) {
                pm::Settings ts = s; ts.autoCap = pm::LadderMultHoldCap(m_autoCap, m_ladMultHold);   // P707: + the hold
                const pm::Choice tc = pm::Decide(ts, src, d, costs, g);
                PushCoreSettings curA; { std::lock_guard<std::mutex> lk(m_autoLock); curA = m_applied; }
                realSwap = pm::LadderTrialIsSwap(curA, ToCore(ts, tc), builtMultNow, SameGraph);
            }
            ladCapRead = pm::LadderCapReadOnce(m_autoCap, ladTickWord.cap, ladSwapLatch, ladAskQpc != 0, realSwap);
            s.autoCap = ladCapRead.resolved;
            { pm::Settings sd = s; sd.autoCap = pm::LadderMultHoldCap(ladCapRead.resolved, m_ladMultHold); c = pm::Decide(sd, src, d, costs, g); }   // P707: the hold, Decide's copy only
            {   // P676 (B1): trial Decide under the next ladder upscaler cap at the running multiplier -> the cost availability
                // (P733: the delivery side passes it, kLadderCostLive on, none while a swap is open). P683: taken = the word's ask (= the landed code after landed / give-up)
                int nextCode = 0;
                const int runMult = int(m_mult.load());   // the applied multiplier (as m_halfEvenFor reads it)
                // P681 (rebuild rule): no cost code while a latch rebuild is in flight: never two rebuilds at once
                // P721: ANY open swap blocks it (not only the latch's), as does the latch's own asked rebuild
                const bool latchRebuildNow = pm::LadderCostCodeBlocked(ladSwapLatch, ladAskQpc != 0, m_trSwapOpen.load());
                if (m_mode == Mode::Active && runMult >= 2 && c.multiplier == runMult && !latchRebuildNow) {
                    pm::Settings ts = s; ts.autoCap = runMult;
                    nextCode = pm::LadderUpCapNext(c, ladTickWord.costAsk, [&](int k) { pm::Costs ct = costs; ct.ladderUpCap = k; return pm::Decide(ts, src, d, ct, g); });
                }
                m_ladderCostNext = nextCode;
                m_ladCostPubFor = ladSerTick;   // P749: after the code (the delivery side's hold ends on this)
            }
        }
        PublishNotes(s, c);
        // the speed test also runs on the cold start of a weak GPU (FSR FG first): its result decides PushFlow vs FSR FG
        if (c.multiplier >= 2 && (c.fgMethod == pm::FgMethod::PushFlow || weakPf)) MaybeBenchPushFlow(m_oi.width ? m_oi.width : c.outW, m_oi.height ? m_oi.height : c.outH);
        // the live lines of the page: rate, GPU time, what runs (method, quality, cut guard), VRR, where Auto stopped
        const int64_t q = Qpc();
        const uint64_t del = m_delivered.load();
        const double fps = (del - lastDelivered) / std::max(1e-3, QpcMs(q - lastQpc) / 1000.0);
        lastDelivered = del; lastQpc = q;
        const double interval = 1000.0 / std::max(1.0, src.fps);
        const std::wstring gpu = m_gpuMsNow > 0 ? std::format(L"GPU {:.1f} ms per source frame ({:.0f} % of {:.1f} ms)", m_gpuMsNow, 100.0 * m_gpuMsNow / interval, interval) : L"GPU time not measured yet";
        PushCoreSettings applied;
        pm::Gpu labelGpu; labelGpu.family = pm::kFamUnknown;   // P654: the method's name on this GPU (DirectML VFG off NVIDIA)
        { std::lock_guard<std::mutex> lk(m_autoLock); applied = m_applied; if (m_gpuKnown) labelGpu.family = m_gpu.family; }
        std::wstring running = L"not running";
        if (m_mode == Mode::Active) {
            const pm::FgMethod rm = MethodOf(m_fgRun);
            const int rq = rm == pm::FgMethod::PushFlow ? int(applied.fgTier) : rm == pm::FgMethod::Dlssg ? (applied.fgLite ? pm::kDlssgLiteQ : 0) : int(applied.vfgQuality);
            running = !KnownFg(m_fgRun) || applied.multiplier < 2 ? std::wstring(L"off")
                    : std::format(L"{} {}x{}, cut guard {}", pm::FgMethodLabel(rm, labelGpu), std::min<int>(int(applied.multiplier), pm::MaxMultiplier(rm)),
                                  *pm::QualityName(rm, rq) ? std::wstring(L" ") + pm::QualityName(rm, rq) : std::wstring(), m_cutGuardRun ? (c.guardNote.empty() ? std::wstring(L"on") : L"on, " + c.guardNote) : std::wstring(L"off"));
            if (applied.multiplier >= 2 && KnownFg(m_fgRun) && m_subtitleState)
                running += m_subtitleState == 1 ? (m_subtitlePixels ? std::format(L", subtitle hold on ({} px held)", m_subtitlePixels) : std::wstring(L", subtitle hold on"))
                         : m_subtitleState == 2 ? std::wstring(L", subtitle hold unavailable") : std::wstring(L", subtitle hold not with this method");
            if (applied.multiplier >= 2 && KnownFg(m_fgRun) && (m_hudState == 1 || m_hudState == 2 || m_hudState == 3))   // 4 = Auto, no still overlay found: nothing to say
                running += m_hudState == 1 ? (m_hudPixels ? std::format(L", steady logos on ({} px)", m_hudPixels) : std::wstring(L", steady logos on"))
                         : m_hudState == 2 ? std::wstring(L", steady logos unavailable") : std::wstring(L", steady logos not with this method");
            if (applied.multiplier >= 2 && m_fgRun <= PUSHCORE_FG_NVOF && applied.heldFrames && applied.heldFrames != PUSHCORE_HELD_FLASH_ONLY)
                running += c.animation ? L", animation: " + c.animNote : std::wstring(applied.heldFrames >= 2 ? L", held frames re-timed" : L", held frames re-timed when found");
            if (!m_fgRunNote.empty()) running += L" (" + m_fgRunNote + L")";
        }
        {
            // P814b: the OSD's lines through the composer (PushMpcOsdText.h): 1 what runs now with full names and versions,
            // 2 PushMPC / engine / core / driver versions (read once per session), 3 the change line for the brief window after a switch
            ReadOsdVersions();
            const bool active = s.enable && m_mode == Mode::Active;   // P869: the old composer's run line is gone (the headline says off / what runs)
            pm::OsdState st;
            if (active) {
                const pm::FgMethod rm = MethodOf(m_fgRun);
                st.fg = applied.multiplier >= 2 && KnownFg(m_fgRun);
                st.fgMethod = rm; st.multiplier = int(applied.multiplier);
                st.fgQuality = rm == pm::FgMethod::PushFlow ? int(applied.fgTier) : rm == pm::FgMethod::Dlssg ? (applied.fgLite ? pm::kDlssgLiteQ : 0) : int(applied.vfgQuality);
                st.sr = c.sr; st.srMethod = c.srMethod; st.srLevel = c.srLevel; st.animeModel = c.animeModel;
                // P871: the conversion that RUNS, not the setting; P873: fed the OUTPUT FORMAT (SetItm's input), not the display's HDR
                // flag, and st.battery restored (P871's edit had pulled it into the comment)
                bool outFmtHdr = false; { std::lock_guard<std::mutex> fl(m_fmtLock); outFmtHdr = IsHdrFmt(m_outFmt.fmt); }
                st.hdr = pm::OsdSdrToHdrOn(src.hdr, outFmtHdr, c.hdr); st.vrr = d.vrr; st.battery = d.battery;
                st.fgLevel = st.fg ? std::clamp(m_fgLevel.load(), 0, 2) : 0;   // P851: the step-down level for the change line
                ReadOsdMethodVersions(st);
                st.fgVersion = st.fg ? m_osdFgVer : std::wstring(); st.srVersion = st.sr ? m_osdSrVer : std::wstring();
            }
            // the change line: latched at the first tick the shown state differs (the reason comes from the switch's path, or
            // from the display state when no switch named one), recomputed against the current state until its window ends
            const double nowMs = QpcMs(Qpc());
            std::vector<pm::OsdSeg> change;
            bool firstText = false;
            { std::lock_guard<std::mutex> ol(m_osdLock); firstText = m_osdText.empty(); }
            if (!active || firstText || !m_osdShownSet) {
                m_osdShown = st; m_osdShownSet = active; m_osdChangeUntil = 0.0; m_osdWhy = pm::OsdWhy::None; m_osdWhyNote.clear();
            } else {
                if (!pm::OsdChangeSegments(m_osdShown, st, labelGpu, pm::OsdWhy::None).empty()) {
                    // a reason from a switch more than 15 s back belongs to a switch that never showed (a rebuild that did not happen)
                    const bool fresh = nowMs - m_osdWhyMs < 15000.0;
                    pm::OsdWhy why = fresh ? m_osdWhy : pm::OsdWhy::None;
                    if (!fresh) m_osdWhyNote.clear();
                    if (why == pm::OsdWhy::None)
                        why = m_osdShown.battery != st.battery ? (st.battery ? pm::OsdWhy::Battery : pm::OsdWhy::Mains)
                            : m_osdShown.vrr != st.vrr ? pm::OsdWhy::Vrr
                            : m_osdShown.fgLevel != st.fgLevel ? (st.fgLevel > m_osdShown.fgLevel ? pm::OsdWhy::GpuOver : pm::OsdWhy::DeliveryOk)   // P851: the step-down ladder
                            : pm::OsdWhy::None;
                    // a second step inside the window (the multiplier first, the running method a tick later): one line from
                    // the state before the first step, its reason kept unless this step names its own
                    if (nowMs >= m_osdChangeUntil) { m_osdWas = m_osdShown; m_osdChangeWhy = why; m_osdChangeNote = m_osdWhyNote; }
                    else if (why != pm::OsdWhy::None) { m_osdChangeWhy = why; m_osdChangeNote = m_osdWhyNote; }
                    m_osdShown = st;
                    m_osdWhy = pm::OsdWhy::None; m_osdWhyNote.clear();
                    m_osdChangeUntil = nowMs + 3000.0;
                    OsdBrief();   // the window starts when the switch shows (a rebuild may have used the apply's 3 s)
                }
                if (nowMs < m_osdChangeUntil) change = pm::OsdChangeRowSegments(m_osdWas, st, labelGpu, m_osdChangeWhy, m_osdChangeNote);   // P867: the redesign's change row
            }
            // P867: the redesign's composer (OsdLinesV2): headline, label / value rows, the change row last (never cut by the cap)
            pm::OsdLinesV2In in; in.versions = pm::OsdVersionsRow(m_osdVer); in.change = change;
            // P846: per-file baselines (a new file = the graph started from Stopped) and the drops over the last 10 s
            if (const uint32_t fs = m_osdFileSerial.load(); fs != m_osdFileSeen) {
                m_osdFileSeen = fs; m_osdFtBase = m_ftN.load(std::memory_order_acquire); m_osdOpenMs = nowMs;   // P867: Basic shows Versions the first 5 s
                m_osdBaseLate = m_lateDelivered; m_osdBaseGen = m_dropGen; m_osdBaseReal = m_dropReal; m_osdBaseSkip = m_skippedIngest;
                m_osdRecentGen.Reset(); m_osdRecentReal.Reset(); m_osdRecentLate.Reset();
            }
            m_osdRecentLate.Add(QpcMs(q) / 1000.0, (long long)(m_lateDelivered - m_osdBaseLate));   // P869: late counts for the 10 s warning too
            m_osdRecentGen.Add(QpcMs(q) / 1000.0, (long long)(m_dropGen - m_osdBaseGen));
            m_osdRecentReal.Add(QpcMs(q) / 1000.0, (long long)(m_dropReal - m_osdBaseReal));
            in.versionsInBasic = nowMs - m_osdOpenMs < 5000.0;
            {   // the headline: off (by choice / for an error) or what runs, "24 -> 72 fps" (the measured rate in amber when frames were late / dropped in 10 s)
                pm::OsdHeadIn hi;
                if (!s.enable) { hi.off = true; hi.offEnabled = false; }
                else if (!active) { hi.off = true; std::lock_guard<std::mutex> lk(g_statusLock); hi.offWhy = g_page.state; }
                hi.st = st; hi.srcFps = src.fps; hi.outFps = src.fps > 0 && st.fgLevel == 0 ? src.fps * std::max<uint32_t>(1, st.fg ? applied.multiplier : 1) : fps; hi.measuredFps = fps;   // stepped down: the measured rate (the multiplier stays the target)
                hi.late10s = pm::OsdLate10s(m_osdRecentLate.Recent((long long)(m_lateDelivered - m_osdBaseLate)), m_osdRecentGen.Recent((long long)(m_dropGen - m_osdBaseGen)),
                                            m_osdRecentReal.Recent((long long)(m_dropReal - m_osdBaseReal)));   // P869: late OR dropped
                in.head = pm::OsdHeadlineSegments(hi, labelGpu);
            }
            // P836: the Detail setting. Detailed: "Auto now" (what Auto is doing this moment, from the state each check keeps,
            // most important first) + the facts line; Detailed + stats: + what PushMPC itself measures (never the renderer's timing)
            if (active && s.osdDetail != pm::OsdDetail::Basic) {
                std::vector<pm::OsdNowItem> now;
                if (const int lv = m_fgLevel.load(); lv >= 2) now.push_back({ pm::OsdNow::FgLevel2 }); else if (lv == 1) now.push_back({ pm::OsdNow::FgLevel1 });
                if (m_autoCap > 0) now.push_back({ pm::OsdNow::DeliveryCap, double(m_autoCap) });
                if (m_lastUpgradeQpc && QpcMs(q - m_lastUpgradeQpc) < 10000.0) now.push_back({ pm::OsdNow::UpgradeCheck, double(applied.multiplier) });
                if (!m_ilDecided && m_ilSeen > 0) now.push_back({ pm::OsdNow::InterlaceCheck });
                if (osdPicture.kind != pm::OsdNow::None) now.push_back(osdPicture);
                if (m_gpuMsNow <= 0) now.push_back({ pm::OsdNow::GpuMeasure });
                if (g_benchRunning.load()) now.push_back({ pm::OsdNow::SpeedTest });
                double blockedMs = 0;
                for (const auto& [k, t] : m_failedUpgrades) { const double left = 300000.0 - QpcMs(q - t); if (left > 0) blockedMs = std::max(blockedMs, left); }
                if (blockedMs > 0) now.push_back({ pm::OsdNow::UpgradeBlocked, std::ceil(blockedMs / 60000.0) });
                const std::vector<std::wstring> phrases = pm::OsdNowPhrases(now);
                in.autoNow = pm::OsdAutoNowRow(phrases);
                pm::OsdFacts f;
                f.srcW = src.w; f.srcH = src.h; f.srcFps = src.fps; f.cadence = pm::OsdCadence(src.fps, m_inInterlaced, false);
                f.outW = m_oi.width; f.outH = m_oi.height; f.outFps = fps;
                f.gpuMs = m_gpuMsNow; f.intervalMs = interval;
                f.dropGen = m_osdRecentGen.Recent((long long)(m_dropGen - m_osdBaseGen)); f.dropReal = m_osdRecentReal.Recent((long long)(m_dropReal - m_osdBaseReal));
                f.hdrIn = src.hdr; f.hdrOut = d.hdr && (src.hdr || c.hdr); f.sdrToHdr = st.hdr;   // P871: one bool for headline + Picture
                if (src.contentClass != 0) f.picture = Widen(pushmpc::content::ClassName(src.contentClass));
                f.format = m_inP010 ? L"P010" : L"NV12";   // P869: Video row (Detailed); peak nits: no display-peak value is held here yet (left 0 = not shown)
                in.video = pm::OsdVideoRow(f); in.gpu = pm::OsdGpuRow(m_gpuMsNow, interval); in.picture = pm::OsdPictureRow(f.picture, phrases, pm::OsdHdrText(f));
                {   // P867: Detailed explains an amber dot: the late / dropped row (since open) when any
                    const long long late = (long long)(m_lateDelivered - m_osdBaseLate), gen = (long long)(m_dropGen - m_osdBaseGen), real = (long long)(m_dropReal - m_osdBaseReal);
                    if (late + gen + real > 0) in.drops = pm::OsdDropsRow(late, gen, real, (long long)(m_skippedIngest - m_osdBaseSkip));
                }
                if (s.osdDetail == pm::OsdDetail::Stats) {
                    pm::OsdStats st2;
                    st2.inFps = src.fps; st2.cadence = f.cadence; st2.format = m_inP010 ? L"P010" : L"NV12"; st2.outFps = fps;
                    // the output frames' Deliver starts over the last 2 s, from the ring (newest back), as intervals oldest first
                    const uint32_t n = m_ftN.load(std::memory_order_acquire);
                    std::vector<int64_t> stamps;
                    for (uint32_t k = 1; k <= std::min<uint32_t>(n - std::min(n, m_osdFtBase), kFtRing - 1); ++k) {   // P846: this file's frames only
                        const int64_t t = m_ftQpc[(n - k) % kFtRing].load(std::memory_order_relaxed);
                        if (!t || QpcMs(q - t) > 2000.0 || (!stamps.empty() && t >= stamps.back())) break;
                        stamps.push_back(t);
                    }
                    for (size_t k = stamps.size(); k-- > 1;) st2.intervalsMs.push_back(QpcMs(stamps[k - 1] - stamps[k]));
                    st2.targetMs = src.fps > 0 ? 1000.0 / (src.fps * std::max<uint32_t>(1, applied.multiplier)) : 0.0;
                    st2.late = (long long)(m_lateDelivered - m_osdBaseLate); st2.dropGen = (long long)(m_dropGen - m_osdBaseGen);   // P846: since this file started
                    st2.dropReal = (long long)(m_dropReal - m_osdBaseReal); st2.skippedIn = (long long)(m_skippedIngest - m_osdBaseSkip);
                    st2.queue = m_osdQueue.load(); st2.gpuMs = m_gpuMsNow; st2.intervalMs = interval;
                    st2.rdrDrawn = m_rdrDrawn.load(); st2.rdrDropped = m_rdrDropped.load();
                    in.stats = pm::OsdStatsRows(st2);   // P867: named windows, no Display row
                }
            }
            const std::vector<std::vector<pm::OsdSeg>> segs = pm::OsdLinesV2(s.osdDetail, in);
            // the plain joined text (no width guard; FillOsd fits it to the output): what "has something to show" means; P867: each
            // segment's own separator, colour / tab marks stripped, so any reader of m_osdText gets plain text
            const std::wstring osd = pm::OsdPlainText(segs), key = pm::OsdPlainText(segs, false);   // key keeps the marks: a colour-only change redraws
            bool first = false;
            {
                std::lock_guard<std::mutex> ol(m_osdLock); first = m_osdText.empty();
                if (key != m_osdKey) { m_osdText = osd; m_osdKey = key; m_osdSegs = segs; ++m_osdSerial; }
            }
            // Brief: the full three seconds count from when there is something to show
            if (first && QpcMs(Qpc()) < m_osdUntilMs.load()) OsdBrief();
        }
        // the updater (PushMpcUpdater.exe --auto): once per 24 h, 20 s into stable playback, never during start-up
        if (m_mode == Mode::Active && !m_updateTried && m_activeQpc && QpcMs(Qpc() - m_activeQpc) > 20000.0 && m_fgLevel == 0) {
            m_updateTried = true;
            if (pm::MaybeAutoUpdate(LocalAppData())) Log("updater started (--auto, low priority)");
        }
        SetLive(std::format(L"{:.1f} fps out ({:.3f} fps source){}\r\n{}\r\nFrame generation: {}; {}\r\n{} at {:.2f} Hz{}; VRR: {} ({})\r\nAuto stopped at: {}\r\nDropped frames: {} generated, {} real{}",
            fps, src.fps, m_fgLevel > 0 ? (m_fgLevel == 1 ? L", GPU busy: 2x for now" : L", GPU busy: no generated frames for now") : L"", gpu,
            running, m_gpu.name.empty() ? std::wstring(L"GPU unknown") : m_gpu.name + L" (" + pm::FamilyName(m_gpu.family) + L")",
            d.name, d.refreshHz, d.hdr ? L", Windows HDR on" : L"", d.vrr ? L"on" : L"off", d.vrrHow,
            c.stoppedAt.empty() ? L"-" : c.stoppedAt, m_dropGen, m_dropReal, c.batteryNote.empty() ? std::wstring() : L"\r\n" + c.batteryNote));

        if (m_mode != Mode::Active || LegacyMode() || m_reloading || m_faulted || m_settingsPending) continue;
        if (m_planDropSerial.load() != ladDropSeen) continue;   // P765: a drop since this tick's top (bumped before the pending flag cleared): the next tick clears its state first
        PushCoreSettings next = ToCore(s, c), cur;
        pm::Settings appliedS; pm::Display appliedD; double appliedFps;
        {
            std::lock_guard<std::mutex> lk(m_autoLock);
            cur = m_applied; appliedS = m_appliedSettings; appliedD = m_appliedDisplay; appliedFps = m_appliedFps;
        }
        // W3c-2: NR Auto's switch-off released at a scene cut and NR still running: applied at once (the clamp below), not
        // after the measured-cost path's waits
        const bool nrDue = pm::NrCutDue(nrHold.state, cur.nr != 0);
        // P667: a new graph or a ladder cap change since this tick's one read: the plan is stale (a k/2 apply would be classed against
        // the wrong graph); decided again at the next tick, BEFORE anything below takes the inputs as seen (m_appliedSettings)
        // P757: a cost ask (or its landing / give-up) since the read too: the latch's yield and the apply's ask bit used the old word
        if (const pm::LadderWord lw = LadNow(); pm::LadderPlanStale(ladTickWord.epoch, ladTickWord.cap, ladTickWord.costAsk, ladTickWord.costPending,
                                                                     lw.epoch, lw.cap, lw.costAsk, lw.costPending)) continue;
        // a late reload of this upgrade was taken over: its "did not hold" window starts at the take-over, not at the decision
        if (const int64_t ad = m_lateAdoptQpc.load(); m_lastUpgradeQpc && ad > m_lastUpgradeQpc && GraphKey(cur) == m_lastUpgradeKey) m_lastUpgradeQpc = ad;
        // an upgrade the GPU could not hold: back, and blocked for 5 minutes
        // P498 (e): rung 2 taken (the fast model absorbed the step) counts as a step down too: the upgrade did not hold either
        if (const pm::LadderWord lw = LadNow(); m_lastUpgradeQpc && QpcMs(q - m_lastUpgradeQpc) < 10000.0 && QpcMs(q - m_lastUpgradeQpc) > 2500.0 && (lw.pos.level > 0 || lw.pos.rung2On || lw.pos.halfOn)) {   // P648: a fall to the half too; P659: one read
            const int lvl = lw.pos.level;
            m_failedUpgrades[m_lastUpgradeKey] = q;
            const bool inPlace = pm::StepBackInPlace(lvl);
            Log(std::format("Auto: the upgrade to {} did not hold (frame generation had to step down{}): back to {}, not tried again for 5 minutes; {}", Narrow(m_lastUpgradeKey), lvl == 0 ? " to rung 2, the VFG fast model [P498]" : "", Narrow(GraphKey(beforeUpgrade)),
                inPlace ? "rebuilt in place (no generated frames now: no second graph beside it)" : lvl == 0 ? "through a seamless swap when one can open (full groups on the VFG fast model meanwhile) [P501]" : "through a seamless swap when one can open (the 2X midpoints run meanwhile)"));
            m_lastUpgradeQpc = 0;
            { std::lock_guard<std::mutex> lk(m_autoLock); m_pending = beforeUpgrade; m_applied = beforeUpgrade; m_choice = c; m_pendingLadCap = 0; m_pendingLadAsk = ladTickWord.costAsk; m_pendingLadPend = ladTickWord.costPending; }   // P667: not a ladder step; P765: the plan's ask
            m_lastCostChangeQpc = q;
            // P259: a step back from an upgrade the GPU could not hold rebuilt in place (no second graph). P333: only with no
            // generated frames left (level 2); at the 2X midpoints the GPU has room for the swap (run r3-07: the in-place
            // rebuild cost a second native upscaler create and about 1.3 s at the source rate)
            m_noSwapOnce = inPlace;
            m_holdsOnlyPending = false;
            OsdWhyIs(pm::OsdWhy::GpuOver);   // P814b: the change line's reason (the window starts when the step back shows)
            m_ladAppliedEpoch = ladTickWord.epoch;   // P690: an apply on this epoch (no "same" on it)
            m_ladAppliedAsk = ladTickWord.costPending ? ladTickWord.costAsk : 0;   // P694: under the pending ask -> its rebuild is outstanding
            m_settingsPending = true; SetEvent(m_hSubmit);
            continue;
        }
        const bool inputsBase = !(s == appliedS) || !(d == appliedD) || (appliedFps > 0 && std::fabs(src.fps - appliedFps) / appliedFps > 0.03);
        // P690 (B2b-2a): a RAISED ladder cost ask is an Auto input (the capped plan applies at once, not after the measured-cost path's
        // 10 s / 20 s gates). P756 replaced "only a raise" with "only a pending move" (below): N -> 0 (a source change clearing the word's ask, a
        // give-up's fall back; P721: a new graph keeps it) follows silently; a pending LOWERED ask (round C1) is an input. The P259 in-place rule, the boost line and the holds reset keep inputsBase
        // P756 (C1): an input only while the ask is pending and moved (a fresh down ask, or the recovery's lowered ask: its dearer graph
        // applies at once); with nothing pending the ask is followed silently both ways (a lowered ask's give-up falls back with no new swap)
        const bool askLowered = ladTickWord.costPending && ladTickWord.costAsk < m_ladAskActed;
        const bool askInput = pm::LadderAskInput(ladTickWord.costAsk, m_ladAskActed, ladTickWord.costPending);
        if (!askInput) m_ladAskActed = ladTickWord.costAsk;
        const bool inputs = inputsBase || askInput;
        // P756: the only input is the delivery cap's change (a ladder cap lift): held like no input while the ladder is off full
        const bool capOnlyInput = [&] { pm::Settings sc = s; sc.autoCap = appliedS.autoCap; return !askInput && s.autoCap != appliedS.autoCap && sc == appliedS && d == appliedD
                                                                                         && !(appliedFps > 0 && std::fabs(src.fps - appliedFps) / appliedFps > 0.03); }();
        const uint32_t rateSerial = m_rateSerial.load();
        // P820: the ladder's why names its step (pm::LadderStepName; a lowering is one code, so a lowered ask k undoes step k + 1); held here, as routeWhy
        std::string ladWhy, nrWhy;   // W4e: nrWhy holds the Neural Rendering switch-off why (the menu word)
        if (!inputsBase && askInput)
            ladWhy = askLowered ? std::format("the FG ladder's recovery: the {} ask lowered one code (dearer per-frame plan, same multiplier) [P756]", pm::LadderStepName(ladTickWord.costAsk + 1))
                                : std::format("the FG ladder's {} step (cheaper per-frame plan, same multiplier) [P690]", pm::LadderStepName(ladTickWord.costAsk));
        const char* why = !(s == appliedS) ? (s.autoCap != appliedS.autoCap ? "delivery check" : "settings") : !(d == appliedD) ? "display" : rateSerial != rateSeen ? "playback rate"
                        : !inputsBase && askInput ? ladWhy.c_str() : "measured frame rate";
        const int rateKey = int(std::lround(m_rate.load() * 100.0));
        if (inputsBase && rateSerial != rateSeen && s == appliedS && d == appliedD && pm::LadderRateRestoreOk(ladTickWord.costAsk, m_ladMultHold.latched)) {   // P713 (d)
            // R-RATE1: back at a rate this playback ran before, with the same settings and display: its graph again (it
            // was measured there), not a decision from the costs learned at the other rate
            if (const RateGraph* rg = pm::RateGraphRecall(m_rateGraphs, rateKey, s, d)) {   // P718: the lookup as a pure helper (row)
                next = rg->graph; c = rg->choice;
                why = "playback rate (the graph this rate ran before)";
            }
        }
        // P461: while the cap that kept the quality stays as it is, a later decision does not raise the FG quality or the VSR
        // level at the same multiplier either (that raise would be the swap the cap step avoided); lowering for cost stays free
        // P464: the running choice's upscaler part (method, anime model, style, level, notes) for a kept upscaler below
        auto KeepRunningSr = [&] {
            pm::Choice running; { std::lock_guard<std::mutex> lk(m_autoLock); running = m_choice; }
            c.srMethod = running.srMethod; c.animeModel = running.animeModel; c.srFamily = running.srFamily; c.srLevel = int(cur.srQuality);
            c.sharperNote = running.sharperNote; c.animeSrNote = running.animeSrNote;
        };
        const PushCoreSettings preHold = next;   // P795: the plan before Auto's holds (P464 / P461 cap keep, holds-only keep, P583 route keep)
        if (pm::CapKeepCleared(m_capKeepFor, s.autoCap)) { m_capKeepFor = 0; m_capKeepLogged = false; }
        else if (m_capKeepFor && next.multiplier == cur.multiplier && next.fgBackend == cur.fgBackend && next.sr == cur.sr && pm::CapHoldUpscaler(cur, next, PUSHCORE_SR_METHOD_PMML)) {
            KeepRunningSr();
            // the plan's FG quality was costed for the anime upscaler: it stays as it runs too (no new pairing of the two)
            next.vfgQuality = cur.vfgQuality; next.fgTier = cur.fgTier; next.fgLite = cur.fgLite;
            c.fgQuality = c.fgMethod == pm::FgMethod::PushFlow ? int(cur.fgTier) : c.fgMethod == pm::FgMethod::Dlssg ? (cur.fgLite ? pm::kDlssgLiteQ : 0) : int(cur.vfgQuality);
            if (!m_capKeepLogged) { m_capKeepLogged = true; Log(std::format("Auto: delivery cap {}x still in force: the upscaler stays as it runs (no switch to the anime upscaler at {}x for now) [P464]", s.autoCap, cur.multiplier)); }
        }
        if (m_capKeepFor && next.multiplier == cur.multiplier && next.fgBackend == cur.fgBackend && next.sr == cur.sr && next.srMethod == cur.srMethod) {
            bool held = false;
            if (next.vfgQuality > cur.vfgQuality) { next.vfgQuality = cur.vfgQuality; held = true; }
            if (next.fgTier > cur.fgTier) { next.fgTier = cur.fgTier; held = true; }
            if (cur.fgLite && !next.fgLite) { next.fgLite = cur.fgLite; held = true; }
            if (next.sr && next.srQuality > cur.srQuality) { next.srQuality = cur.srQuality; c.srLevel = int(cur.srQuality); held = true; }
            if (held) {
                c.fgQuality = c.fgMethod == pm::FgMethod::PushFlow ? int(next.fgTier) : c.fgMethod == pm::FgMethod::Dlssg ? (next.fgLite ? pm::kDlssgLiteQ : 0) : int(next.vfgQuality);
                if (!m_capKeepLogged) { m_capKeepLogged = true; Log(std::format("Auto: delivery cap {}x still in force: no FG quality / VSR level raise at {}x for now [P461]", s.autoCap, cur.multiplier)); }
            }
        }
        // P461: a cap that just tightened lowers the multiplier alone (live, liveMultiplierOk): same method and upscaler,
        // a lower multiplier -> the applied FG quality and VSR level stay for this step (Decide is stateless and may pick others)
        // P464: also the upscaler (method, anime model, style), the cut guard's optical flow and the hold flags (CapStepKeepRunning)
        if (pm::CapJustTightened(s.autoCap, appliedS.autoCap) && next.multiplier > 1 && next.multiplier < cur.multiplier && next.fgBackend == cur.fgBackend &&
            next.sr == cur.sr) {
            const bool qual = next.vfgQuality != cur.vfgQuality || next.fgTier != cur.fgTier || next.fgLite != cur.fgLite || (next.sr && next.srQuality != cur.srQuality);
            if (qual) {
                Log(std::format("Auto: delivery cap {}x: the multiplier alone changes ({}x -> {}x); quality q{} t{} lite{} and VSR level {} kept as they run (the plan wanted q{} t{} lite{} level {}) [P461]",
                                s.autoCap, cur.multiplier, next.multiplier, cur.vfgQuality, cur.fgTier, cur.fgLite, cur.srQuality, next.vfgQuality, next.fgTier, next.fgLite, next.srQuality));
                next.vfgQuality = cur.vfgQuality; next.fgTier = cur.fgTier; next.fgLite = cur.fgLite;
                if (next.sr) { next.srQuality = cur.srQuality; c.srLevel = int(cur.srQuality); }
                c.fgQuality = c.fgMethod == pm::FgMethod::PushFlow ? int(cur.fgTier) : c.fgMethod == pm::FgMethod::Dlssg ? (cur.fgLite ? pm::kDlssgLiteQ : 0) : int(cur.vfgQuality);
            }
            const uint32_t wantM = next.srMethod, wantA = next.animeSrModel, wantG = next.cutGuard, wantH = next.holdFlags;
            const unsigned kept = pm::CapStepKeepRunning(cur, next);
            if (kept & 1u) KeepRunningSr();
            if (kept & 2u) c.guardFlow = (cur.cutGuard & 2u) != 0;
            if (kept & 4u) c.holdFlags = cur.holdFlags;
            if (kept) Log(std::format("Auto: delivery cap {}x: {}x -> {}x; kept as they run:{}{}{} [P464]", s.autoCap, cur.multiplier, next.multiplier,
                                      (kept & 1u) ? std::format(" upscaler m{} asr{} (the plan wanted m{} asr{})", cur.srMethod, cur.animeSrModel, wantM, wantA) : std::string(),
                                      (kept & 2u) ? std::format(" cut guard {} (wanted {})", cur.cutGuard, wantG) : std::string(),
                                      (kept & 4u) ? std::format(" holds {} (wanted {})", cur.holdFlags, wantH) : std::string()));
            if (qual || kept) { m_capKeepFor = s.autoCap; m_capKeepLogged = false; }
        }
        if (inputs) { std::lock_guard<std::mutex> lk(m_autoLock); m_appliedSettings = s; m_appliedDisplay = d; m_appliedFps = src.fps; rateSeen = rateSerial; }
        if (inputs) m_ladAskActed = ladTickWord.costAsk;   // P690: the raised ask is taken as an input once (as the inputs above)
        if (inputsBase) { bool hdrFmt = false; { std::lock_guard<std::mutex> lk(m_fmtLock); hdrFmt = IsHdrFmt(m_outFmt.fmt); } SetItm(c, c.hdr && hdrFmt && !InputHdr()); m_sceneCll = InputHdr() && hdrFmt && !d.hdr; if (d.hdr) ConfigureMpcVr(); }   // the boost needs no rebuild
        // the display's reported peak changes with its mode (some monitors): re-read every 5 s, re-apply when it moved
        if (!m_peakCheckQpc || QpcMs(q - m_peakCheckQpc) >= 5000.0) {
            m_peakCheckQpc = q;
            float pk = 0, fl = 0; const float was = dxgiPeak_, wasFull = dxgiFull_;
            ItmDisplay(pk, fl);
            if (was > 0 && (std::fabs(dxgiPeak_ - was) >= 1.0f || std::fabs(dxgiFull_ - wasFull) >= 1.0f)) {
                Log(std::format("display peak changed: DXGI MaxLuminance {:.0f} -> {:.0f}, MaxFullFrameLuminance {:.0f} -> {:.0f}", was, dxgiPeak_, wasFull, dxgiFull_));
                bool hdrFmt = false; { std::lock_guard<std::mutex> lk(m_fmtLock); hdrFmt = IsHdrFmt(m_outFmt.fmt); }
                SetItm(c, c.hdr && hdrFmt && !InputHdr());
                if (d.hdr) ConfigureMpcVr();
            }
        }
        // round 10 ("Count the cost"): the route counted (armed and measured) or gone (the gate disarmed) since the choice
        // Auto last settled on: decided again now, not after the measured-cost path's waits (its 10 s on a graph, 20 s
        // between cost changes, the 5 % spare for an upgrade: on disarm the plan Auto made before the arm comes back). The
        // only hysteresis is the gate's own arm / disarm (pm::RouteWatch). Round 15a: a new multiplier no higher than the
        // graph's own is applied live (pushcore's live path, TryApplyLive: no drain, no rebuild); a higher one, or another
        // method, upscaler or holds, rebuilds (the drain and the reload). The disarm itself applies nothing (Due::Gone below).
        // Round 12: the counted term grew since (pm::RouteSeen::Due::Grew; src.route, from SourceInfo above, is already the
        // grown term): a lower multiplier applies now, whole (pm::RouteGrowthApplies; the user's "Allow the multiplier to
        // drop"); anything else waits for the measured-cost path below. A fixed Smoother stays the user's: no growth path.
        pm::RouteWatch rw; { std::lock_guard<std::mutex> lk(m_routeLock); rw = m_route; }
        // the frame generation part of a graph's settings as Decide's terms (method, multiplier, quality) for the growth rule
        auto FgOf = [](const PushCoreSettings& p) {
            pm::Choice x; x.multiplier = int(p.multiplier); x.fgMethod = MethodOf(p.fgBackend);
            x.fgQuality = x.fgMethod == pm::FgMethod::PushFlow ? int(p.fgTier) : x.fgMethod == pm::FgMethod::Dlssg ? (p.fgLite ? pm::kDlssgLiteQ : 0) : int(p.vfgQuality);
            return x;
        };
        pm::RouteSeen::Due routeKind = m_routeSeen.Check(rw);
        // P583 (E): an arm / disarm counts only once the gate's state held pm::kRouteDwellMs (it flapped every 2-7 s on 12-06);
        // until then nothing is taken and the measured-cost path's pacing applies. An input change still decides at once.
        if (const bool dwellOk = m_routeDwell.Settled(rw.Counted(), QpcMs(q));
            !dwellOk && !inputs && (routeKind == pm::RouteSeen::Due::Switch || routeKind == pm::RouteSeen::Due::Gone)) {
            if (!m_routeDwellLogged) { m_routeDwellLogged = true; Log(std::format("Auto: held-frame route {} {:.1f} s ago: counted for Auto after {:.0f} s in that state [P583]", rw.Counted() ? "armed" : "disarmed", (QpcMs(q) - m_routeDwell.sinceMs) / 1000.0, pm::kRouteDwellMs / 1000.0)); }
            routeKind = pm::RouteSeen::Due::None;
        } else if (dwellOk) m_routeDwellLogged = false;
        const bool routeCounted = rw.Counted();
        const bool routeDue = routeKind == pm::RouteSeen::Due::Switch;
        const bool routeGrew = routeKind == pm::RouteSeen::Due::Grew && s.smoother == pm::kAuto && !inputs;
        if (routeKind == pm::RouteSeen::Due::Grew && !routeGrew && !inputs) m_routeSeen.Take(rw);   // a fixed Smoother: nothing to decide
        const std::string routeWhy = routeDue ? (routeCounted ? std::format("held-frame route armed: its measured {:.1f} ms counted", pm::RouteMeanMs(src.route))
                                                              : std::string("held-frame route disarmed: its cost no longer counted"))
                                   : routeGrew ? std::format("held-frame route's measured work grew to {:.1f} ms", pm::RouteMeanMs(src.route)) : std::string();
        // round 12d (window 6, F2L): a growth applies any frame generation step-down Decide now asks for, whatever moved
        // with it (the learned costs too): an attribution check (12c) left 10x running late for 15 s while both the term
        // and the costs said it did not fit, waiting for the paced measured-cost path. The churn of window 5 came from
        // readings of an unrefilled share window right after a reload, which RouteWatch now holds (12c)
        // P258: mid-play, a change of the hold flags alone would rebuild the graph (pushcore's live path rebuilds for them,
        // PushCoreGpu.cpp applySettingsLive: ~1.2 s of plain source frames). Outside an input change (settings, display,
        // rate) they are kept as they run and come with the next rebuild for another reason (an input change, a new file);
        // the parts that apply live (deband, the cut guard's strength, a lower multiplier) go the regular way below. Done
        // every tick, so neither the measured-cost path nor a route switch rebuilds for them later.
        // P260: through the seamless swap when one can be tried (pm::reload::HoldsOnlyRoute; a refused or failed swap keeps
        // them as they run: HoldsSwapRefused); kept as they run here when the swap is off or was refused since the last input
        bool holdsViaSwap = false;
        if (!inputs && HoldsOnlyRebuild(cur, next) &&
            pm::reload::HoldsOnlyRoute(m_cfg.seamlessReload, LegacyMode(), m_holdsSwapRefused) == pm::reload::HoldsStep::Swap) holdsViaSwap = true;
        else if (!inputs && HoldsOnlyRebuild(cur, next)) {
            const uint32_t wanted = next.holdFlags;
            next.holdFlags = cur.holdFlags;
            if (!m_holdsDeferredLogged) {
                m_holdsDeferredLogged = true;
                Log(std::format("Auto: holds {} -> {} need a graph rebuild: kept as they run until the next rebuild (no rebuild mid-play for them alone)", cur.holdFlags, wanted));
            }
        }
        const bool growStep = routeGrew && !SameGraph(next, cur) && pm::RouteGrowthApplies(FgOf(cur), FgOf(next));
        if (routeGrew && !growStep) {
            Log(std::format("Auto: the held-frame route's measured work grew to {:.1f} ms (counted before: {:.1f} ms): frame generation still fits {}x{}",
                            pm::RouteMeanMs(src.route), m_routeSeen.ms, cur.multiplier,
                            SameGraph(next, cur) ? "; the choice stays" : "; the rest of the new choice waits for the regular decide"));
            m_routeSeen.Take(rw);
        }
        // round 15a (the user's 29.97 anime: 5x -> 6x at a disarm, the route armed again 10 s later): the route disarmed since
        // the choice Auto settled on: that choice stays, nothing applies at once. The measured-cost path below may go up
        // later, counting the disarm as a cost change (its 20 s from here), and an arm again starts with the term this file
        // measured (RouteWatch::Remembered). A change of the inputs at the same tick takes the regular way below.
        if (routeKind == pm::RouteSeen::Due::Gone && !inputs && !nrDue) {   // W3c-2: a due NR switch-off goes on below
            pm::Choice running; { std::lock_guard<std::mutex> lk(m_autoLock); running = m_choice; }
            LogChoice("held-frame route disarmed: its cost no longer counted; the choice stays", running);
            Log("Auto: the disarm applies nothing at once: a higher multiplier waits for the measured-cost path (20 s after this cost change), an arm again counts this file's measured route cost at once");
            m_routeSeen.Take(rw);
            m_lastCostChangeQpc = q;
            continue;
        }
        // P583 (E): a route switch re-decides the multiplier only: FG quality, upscaler and holds stay as they run (unless an input
        // changed at the same tick); the measured-cost path may change them later, paced
        if (routeDue && !inputs && next.multiplier >= 2 && cur.multiplier >= 2 && next.fgBackend == cur.fgBackend) {
            PushCoreSettings kept = cur; kept.multiplier = pm::NrDueRouteMultiplier(nrDue, cur.multiplier, next.multiplier);   // W3c-3: no raise rides a due NR switch-off
            if (!SameGraph(kept, next)) {
                Log(std::format("Auto ({}): only the multiplier is re-decided ({}x -> {}x{}); quality q{} t{} lite{}, VSR level {} and holds {} kept as they run (the plan wanted q{} t{} lite{} level {} holds {}) [P583]",
                                routeWhy, cur.multiplier, kept.multiplier, kept.multiplier != next.multiplier ? std::format("; the plan's {}x waits: Neural Rendering's switch-off at the scene cut changes nothing else", next.multiplier) : std::string(),
                                cur.vfgQuality, cur.fgTier, cur.fgLite, cur.srQuality, cur.holdFlags, next.vfgQuality, next.fgTier, next.fgLite, next.srQuality, next.holdFlags));
                KeepRunningSr();
                c.fgQuality = FgOf(cur).fgQuality; c.holdFlags = cur.holdFlags; c.multiplier = int(kept.multiplier);
            }
            if (nrDue) { kept.nr = 0; c.nr = false; }   // W3c-2: the released NR switch-off rides along
            next = kept;
        }
        // W3c-2: a released NR switch-off with no input change, route switch or growth this tick: the running graph minus NR
        // only (P583 style), so it is no upgrade (IsUpgrade: nr on -> off, rest equal) and no lateral trade (equal ranks):
        // the 7682 / 7692 / 7723 gates do not hold it, and the freed cost comes later through the paced measured-cost path.
        // W3c-3: hold flags deferred by P258 do NOT ride this rebuild (kept = cur keeps the running ones): the release at the cut
        // changes only Neural Rendering (every on-screen change is noticed); they come with the next input change or new file
        if (nrDue && !inputs && !routeDue && !growStep) {
            PushCoreSettings kept = cur; kept.nr = 0;
            const pm::Choice f = FgOf(cur);
            KeepRunningSr();
            c.sr = cur.sr != 0; c.fgMethod = f.fgMethod; c.fgQuality = f.fgQuality; c.multiplier = f.multiplier; c.holdFlags = cur.holdFlags; c.nr = false;
            next = kept;
        }
        const bool planSame = SameGraph(next, cur);
        if (planSame) {
            // P690 (B2b-2a): Auto's view under the pending ask: the plan equals the running graph (no swap open, not the epoch it applied on)
            const int seenCode = ladTickWord.costPending ? ladTickWord.costAsk : 0;   // P694: + applied (an apply under this ask on this epoch)
            const bool heldNow = pm::LadderCostHeldNow(true, SameGraph(preHold, cur));   // P795: same only after the holds
            m_ladCostSeen = pm::LadderCostSeenPack({ ladTickWord.epoch, seenCode, pm::LadderCostSameNow(true, m_trSwapOpen.load(), ladTickWord.epoch, m_ladAppliedEpoch),
                                                     pm::LadderCostAppliedNow(ladTickWord.epoch, seenCode, m_ladAppliedEpoch, m_ladAppliedAsk), seenCode > 0 && heldNow });
            m_ladHeldAsk = seenCode > 0 && heldNow ? seenCode : 0;
            if (routeDue) LogChoice((routeWhy + "; the choice stays").c_str(), c);
            if (routeKind != pm::RouteSeen::Due::None) m_routeSeen.Take(rw);
            std::lock_guard<std::mutex> lk(m_autoLock); m_choice = c; m_planContent = src.contentClass * 2 + (src.contentCg ? 1 : 0);
            // R-RATE1: the graph this rate holds (steady, full groups): kept for a later return to this rate
            // P667: the tick's one ladder-word read. P718: the store revived (P667 had left it inside this comment, so the tick's exit
            // had become the store's condition) and gated as the restore is (P713: not under a cost ask or a latched hold)
            const pm::LadderSameGraphOut sg = pm::LadderSameGraphTick(inputs, rateSerial == rateSeen, pm::LadderLiveRungOn(ladTickWord.pos),
                                                                      ladTickWord.cap, ladTickWord.costAsk, m_ladMultHold.latched);
            if (sg.store) m_rateGraphs[rateKey] = { cur, c, s, d };
            if (sg.leave) continue;
        }
        // P809: a held lowering's hold ended with no input: lands as the lowered-ask input (read before the clear below; one tick)
        const bool heldEnd = pm::LadderHeldEndBypass(m_ladHeldAsk, ladTickWord.costAsk, ladTickWord.costPending, !planSame, inputs, ladSwapLatch);
        // P795: the plan differs from the running graph now: a held answer from an earlier tick is taken back (the pending timer runs again)
        m_ladHeldAsk = 0;
        if (uint64_t sv = m_ladCostSeen.load(), nv = pm::LadderCostSeenPack(pm::LadderCostSeenUnheld(pm::LadderCostSeenUnpack(sv))); nv != sv)
            m_ladCostSeen.compare_exchange_strong(sv, nv);   // never over a fresh ask's zero (the delivery side's P694 store)
        // a step-down for a grown term is never an upgrade (no "did not hold" check can bring the higher multiplier back)
        // P583 (E): a lateral trade (FG quality one way, VSR level the other, same multiplier and method) is no upgrade; it applies
        // only on an input change, a content settle, or while the running plan is over budget (admission level > 0 or rung 2)
        const bool lateral = !growStep && next.multiplier == cur.multiplier && next.fgBackend == cur.fgBackend && next.sr && cur.sr &&
                             LateralRank(cur) >= 0 && pm::LateralTrade(LateralRank(cur), LateralRank(next), int(cur.srQuality), int(next.srQuality));
        // over budget admits only the trade that lowers FG quality (a raise still needs an input change or a settle)
        const bool overNow = [&] { const pm::LadderWord lw = LadNow(); return lw.pos.level > 0 || lw.pos.rung2On; }() && LateralRank(next) < LateralRank(cur);
        if (lateral && !pm::LateralApplies(inputs || heldEnd, contentChange, overNow)) {
            if (m_lateralLoggedKey != GraphKey(next)) {
                m_lateralLoggedKey = GraphKey(next);
                Log(std::format("Auto: {} -> {} is a lateral trade (FG quality and VSR level move opposite ways): kept as it runs; only an input change, a content settle or over budget applies one [P583]", Narrow(GraphKey(cur)), Narrow(GraphKey(next))));
            }
            if (routeKind != pm::RouteSeen::Due::None) m_routeSeen.Take(rw);
            { std::lock_guard<std::mutex> lk(m_autoLock); m_planContent = src.contentClass * 2 + (src.contentCg ? 1 : 0); }
            continue;
        }
        const bool up = !growStep && !lateral && IsUpgrade(cur, next);
        if (pm::AutoUpgradeHeldLadder(up, inputs || heldEnd, capOnlyInput || (askLowered && !inputsBase) || heldEnd,ladTickWord.pos.rung2On || ladTickWord.pos.halfOn, ladTickWord.pos.level > 0)) continue;   // P756: + off full (level > 0), a cap-only input no bypass there   // P667: the half too (the lift comes as an input change)   // P501: no upgrade while rung 2 (the VFG fast model) carries the load
        if (!inputs && routeDue) {
            // the route's own switch (an upgrade back after the disarm still meets the "did not hold" check below)
            const auto it = up ? m_failedUpgrades.find(GraphKey(next)) : m_failedUpgrades.end();
            if (it != m_failedUpgrades.end() && QpcMs(q - it->second) < 300000.0) {
                Log(std::format("Auto ({}): the upgrade to {} did not hold within the last 5 minutes: the choice stays ({})", routeWhy, Narrow(GraphKey(next)), Narrow(GraphKey(cur))));
                m_routeSeen.Take(rw);
                continue;
            }
            why = routeWhy.c_str();
            m_lastCostChangeQpc = q;   // the measured-cost path waits its 20 s from this switch
        } else if (growStep) {
            Log(std::format("Auto: the held-frame route's measured work grew to {:.1f} ms (counted before: {:.1f} ms): frame generation steps down to {}x {} (was {}x {})",
                            pm::RouteMeanMs(src.route), m_routeSeen.ms, next.multiplier, Narrow(pm::QualityName(FgOf(next).fgMethod, FgOf(next).fgQuality)), cur.multiplier, Narrow(pm::QualityName(FgOf(cur).fgMethod, FgOf(cur).fgQuality))));
            why = routeWhy.c_str();
            m_lastCostChangeQpc = q;   // as the route's switch: the measured-cost path waits its 20 s from here
        } else if (nrDue && !inputs) {
            nrWhy = std::format("Neural Rendering {}: hand-drawn animation, off at the scene cut", Narrow(pm::NrPageLabel(pm::NrPageIndex(s.cleanUp, s.nrPreset))));
            why = nrWhy.c_str();   // W3c-2: no measured-cost wait
            m_lastCostChangeQpc = q;
        } else if (heldEnd) {
            ladWhy =std::format("the FG ladder's recovery: a held {} ask lowering lands now that Auto's hold ended (no measured-cost wait) [P809]", pm::LadderStepName(ladTickWord.costAsk + 1));
            why = ladWhy.c_str();
        } else if (!inputs) {
            // measured costs only
            int64_t graphQpc;
            { std::lock_guard<std::mutex> lk(m_autoLock); graphQpc = m_graphQpc; }
            if (QpcMs(q - graphQpc) < 10000.0 || (m_lastCostChangeQpc && QpcMs(q - m_lastCostChangeQpc) < 20000.0)) continue;
            if (up) {
                if (c.predictedMs > c.budgetMs * 0.95) continue;
                if (auto it = m_failedUpgrades.find(GraphKey(next)); it != m_failedUpgrades.end() && QpcMs(q - it->second) < 300000.0) continue;
            }
            why = contentChange ? "content measured in the picture (settled)" : lateral ? "measured GPU cost: over budget, lateral trade [P583]" : up ? "measured GPU cost: room for more" : IsUpgrade(next, cur) ? "measured GPU cost: over budget" : "measured GPU cost";
            m_lastCostChangeQpc = q;
        }
        // P814b: the on-screen change line's plain reason for this path (shown when the switch reaches the screen); same order as the
        // why chain above (route, growth, NR cut, held ladder end, measured costs, then the inputs: settings, display, rate, ladder ask)
        static const wchar_t* const kContentWhat[] = { L"", L"hand-drawn animation", L"3D CG animation", L"live action", L"game footage" };
        if (!inputs && routeDue) OsdWhyIs(routeCounted ? pm::OsdWhy::HeldArmed : pm::OsdWhy::HeldDisarmed);
        else if (growStep) OsdWhyIs(pm::OsdWhy::HeldGrew);
        else if (nrDue && !inputs) OsdWhyIs(pm::OsdWhy::Content, kContentWhat[1]);   // W3c-2: NR off at the cut on hand-drawn animation
        else if (heldEnd) OsdWhyIs(pm::OsdWhy::GpuRoom);   // P809: a held lowered ask (the ladder's recovery) lands
        else if (!inputs) {
            if (contentChange) OsdWhyIs(pm::OsdWhy::Content, src.contentClass >= 1 && src.contentClass <= 4 ? kContentWhat[src.contentClass] : L"");
            else OsdWhyIs(up ? pm::OsdWhy::GpuRoom : IsUpgrade(next, cur) ? pm::OsdWhy::GpuOver : pm::OsdWhy::GpuCost);
        } else if (!inputsBase) OsdWhyIs(askLowered ? pm::OsdWhy::GpuRoom : pm::OsdWhy::GpuOver);   // P690 / P756: the ladder's cost ask (step or recovery)
        else if (!(s == appliedS)) {
            // the delivery check's cap: set or lowered = frames were late; lifted or raised = delivered in time again
            const bool capDown = s.autoCap != 0 && (appliedS.autoCap == 0 || s.autoCap < appliedS.autoCap);
            OsdWhyIs(s.autoCap == appliedS.autoCap ? pm::OsdWhy::Setting : capDown ? pm::OsdWhy::DeliveryCheck : pm::OsdWhy::DeliveryOk);
        }
        else if (!(d == appliedD)) OsdWhyIs(d.battery != appliedD.battery ? (d.battery ? pm::OsdWhy::Battery : pm::OsdWhy::Mains) : d.vrr != appliedD.vrr ? pm::OsdWhy::Vrr : pm::OsdWhy::Display);
        else OsdWhyIs(rateSerial != rateSeen ? pm::OsdWhy::PlaybackRate : pm::OsdWhy::SourceRate);
        if (up && !inputs && !heldEnd) { beforeUpgrade = cur; beforeUpgrade.nr = pm::NrRevertNr(nrHold.state, cur.nr != 0) ? cur.nr : 0; m_lastUpgradeQpc = q; m_lastUpgradeKey = GraphKey(next); } else m_lastUpgradeQpc = 0;   // W3c-3: a revert never turns NR back on after the cut
        { bool hdrFmt = false; { std::lock_guard<std::mutex> lk(m_fmtLock); hdrFmt = IsHdrFmt(m_outFmt.fmt); } SetItm(c, c.hdr && hdrFmt && !InputHdr()); }
        LogChoice(why, c);
        Log(std::format("Auto: applying {} (was {})", Narrow(GraphKey(next)), Narrow(GraphKey(cur))));
        if (ladSwapLatch && !ladAskQpc) ladAskQpc = Qpc();   // P607 (R-b): the swap was asked; it holds the latch until it opens / retires
        OsdBrief();
        m_routeSeen.Take(rw);
        // P690 (B2b-2a): an apply under the pending ask (its rebuild is outstanding: the delivery side waits on the 30 s timer)
        m_ladAppliedEpoch = ladTickWord.epoch;
        m_ladAppliedAsk = ladTickWord.costPending ? ladTickWord.costAsk : 0;   // P694: the applied bit (only an apply under the ask)
        m_ladCostSeen = pm::LadderCostSeenPack({ ladTickWord.epoch, m_ladAppliedAsk, false, m_ladAppliedAsk > 0 });
        { std::lock_guard<std::mutex> lk(m_autoLock); m_pending = next; m_applied = next; m_choice = c; m_pendingLadCap = pm::LadderCapCarried(ladCapRead.raw, ladCapRead.resolved); m_pendingLadEpoch = ladTickWord.epoch; m_pendingLadAsk = ladTickWord.costAsk; m_pendingLadPend = ladTickWord.costPending; m_planContent = src.contentClass * 2 + (src.contentCg ? 1 : 0); }   // P765: + the plan's ask (the swap-start check)
        // P464: a change of the delivery cap alone is no reason to try the hold flags' swap again (the cap step kept them)
        const bool capOnly = [&] { pm::Settings t = s; t.autoCap = appliedS.autoCap; return s.autoCap != appliedS.autoCap && t == appliedS && d == appliedD; }();
        if (inputsBase && !capOnly) { m_holdsDeferredLogged = false; m_holdsSwapRefused = false; }
        if (inputsBase && (!(d == appliedD) || s == appliedS)) m_noSwapOnce = true;   // P690: an ask-only input is no frame-rate change (seamless swap)   // P259: a display or frame-rate change rebuilds in place
        m_holdsOnlyPending = holdsViaSwap;
        m_settingsPending = true;
        SetEvent(m_hSubmit);
    }
}

// ------------------------------------------------------------------------------------------------ settings: watch, apply, reload
void CPushMpcFilter::StartWatcher()
{
    if (m_watcher.joinable() || m_rt.dataDir.empty() || !DirExists(m_rt.dataDir)) return;
    { std::lock_guard<std::mutex> lk(m_sigLock); m_settingsSig = SettingsSignature(m_rt.dataDir); }
    m_hWatchStop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    m_watcher = std::thread([this] { WatcherLoop(); });
}
void CPushMpcFilter::StopWatcher()
{
    if (m_hWatchStop) SetEvent(m_hWatchStop);
    if (m_watcher.joinable()) m_watcher.join();
    if (m_hWatchStop) { CloseHandle(m_hWatchStop); m_hWatchStop = nullptr; }
}
void CPushMpcFilter::WatcherLoop()
{
    const std::wstring dir = m_rt.dataDir;
    HANDLE h = FindFirstChangeNotificationW(dir.c_str(), FALSE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE);
    if (h == INVALID_HANDLE_VALUE) { Log(std::format("settings watch: FindFirstChangeNotification failed {}", GetLastError())); return; }
    LogW(L"settings watch: " + dir + L"\\chain-session.v1*");
    HANDLE hs[2] = { m_hWatchStop, h };
    for (;;) {
        DWORD w = WaitForMultipleObjects(2, hs, FALSE, INFINITE);
        if (w != WAIT_OBJECT_0 + 1) break;
        FindNextChangeNotification(h);
        while ((w = WaitForMultipleObjects(2, hs, FALSE, 400)) == WAIT_OBJECT_0 + 1) FindNextChangeNotification(h);
        if (w == WAIT_OBJECT_0) break;
        const std::wstring sig = SettingsSignature(dir);
        bool changed = false;
        { std::lock_guard<std::mutex> lk(m_sigLock); if (sig != m_settingsSig) { m_settingsSig = sig; changed = true; } }
        if (changed) { LogW(L"settings watch: chain session changed: " + sig); m_reloadWanted = true; SetEvent(m_hSubmit); }
    }
    FindCloseChangeNotification(h);
}
// Copier thread. First PushFPS's live path (pushcore_applySettings: no rebuild, nothing dropped); a change of the
// graph's shape rebuilds (1-3 s, more when the NGX key changes) while Receive delivers the source frames converted.
pm::reload::Hooks CPushMpcFilter::ReloadHooks()
{
    pm::reload::Hooks hooks;
    hooks.close = &SehClose; hooks.log = &Log; hooks.spawn = DetachSpawn();
    hooks.quit = [this] { return m_quit.load(); };
    hooks.tick = [this] { if (m_flushing) m_copierAck = m_flushGen.load(); };   // the copier's flush acknowledgement (EndFlush waits for it)
    hooks.keep = [this] { return !m_faulted && m_mode == Mode::Active; };       // under m_coreLock
    hooks.describe = &DescribePhase;                                             // pushcore's step, logged when a reload is stuck
    return hooks;
}
// Copier thread, on the source frames after a reload abandoned at the timeout: when that reload succeeded after all, its
// graph takes over (as a reload that finished in time would have), for the rest of this file
void CPushMpcFilter::AdoptLate()
{
    if (!m_veto.StillValid(m_lateGen)) {   // a fallback, a lost device or an interlaced verdict since the timeout
        Log("settings reload: the file has to stay on the source frames (vetoed since the timeout): a late reload is not taken over");
        ReleaseLate();
        return;
    }
    PushCoreOutputInfo oi = {};
    double ms = 0;
    PushCore* c = pm::reload::TakeLate(*m_late, &oi, &ms);
    if (!c) return;
    m_late.reset();
    if (m_deviceLostSeen || DeviceGone()) { CloseAsync(m_api, c, "pushcore (a late reload, device lost)"); return; }
    {
        std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
        if (m_core) { CloseAsync(m_api, c, "pushcore (a late reload, another instance runs)"); return; }
        m_core = c;
        m_coreDisc = true; m_lastSubmitPts = INT64_MIN; m_discardUpTo = INT64_MIN;
    }
    { std::lock_guard<std::mutex> sl(m_sideLock); m_sideByPts.clear(); }
    m_oi = oi;
    m_mult = oi.multiplier ? oi.multiplier : 1;
    { std::lock_guard<std::mutex> l2(m_srvLock); m_srvs.clear(); }
    { OutFmt cur; { std::lock_guard<std::mutex> lk(m_fmtLock); cur = m_outFmt; } RequestOutFmt({ cur.fmt, oi.width, oi.height }, "a late settings reload (size only)"); }
    ++m_reloads;
    m_admHistN = 0; m_admGrace = 2;
    m_waitOutQpc = 0; m_activeQpc = Qpc();   // the no-output guard counts from now
    { std::lock_guard<std::mutex> al(m_autoLock); m_autoTimings.clear(); m_graphGen++; m_graphQpc = Qpc(); }
    if (LegacyMode()) { std::lock_guard<std::mutex> lk(m_sigLock); m_settingsSig = SettingsSignature(m_rt.dataDir); }
    m_lateAdoptQpc = Qpc();   // Auto re-arms its "upgrade did not hold" window from here (its own thread)
    m_faulted = false;
    m_mode = Mode::Active;
    Log(std::format("settings reload: the late reload ({:.0f} ms) is taken over: {}; output {}x{} x{}", ms, oi.description, oi.width, oi.height, oi.multiplier));
    SetStatus(L"active: " + Widen(oi.description) + std::format(L" (settings reloaded {}x, late)", m_reloads));
}
// Copier thread: PushFPS's live path (pushcore_applySettings: no rebuild, nothing dropped); true = applied
bool CPushMpcFilter::TryApplyLive(int64_t t0)
{
    int lr = PUSHCORE_NEEDS_REBUILD;
    PushCoreOutputInfo oi = {};
    bool haveOi = false;
    {
        std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
        if (m_core && m_api->applySettings) lr = m_api->applySettings(m_core);
        if (lr == PUSHCORE_OK && m_core) haveOi = m_api->outputInfo(m_core, &oi) == PUSHCORE_OK;
    }
    if (lr != PUSHCORE_OK) return false;
    ++m_reloads;
    // round 15a: a new frame generation multiplier no higher than the graph's own runs on the graph as it is (pushcore's
    // live path, no drain, no source frames shown): the deliverer paces by the new multiplier from here, the FG admission
    // starts as on a new graph (its windows read the old multiplier's pairs; PushMpcAdmission.h AdmissionNewGraph), and the
    // route's readings of the new multiplier are held for one share window (RouteWatch::Hold, as after a reload)
    const uint32_t was = m_mult.load();
    const bool multChanged = haveOi && oi.multiplier && oi.multiplier != was;
    if (haveOi) {
        m_oi = oi;
        m_mult = oi.multiplier ? oi.multiplier : 1;
    }
    // P667: the ladder's own half-step (down: its cap landed; up: its lift) keeps the ladder (no Rung2NewGraph / AdmissionNewGraph level),
    // only on the graph (word epoch) whose cap Auto carried; the window history and grace still clear (LadderLiveApplyReset)
    int carried = 0; uint32_t carriedEpoch = 0;
    { std::lock_guard<std::mutex> lk(m_autoLock); carried = m_pendingLadCap; carriedEpoch = m_pendingLadEpoch; }
    const pm::LadderWord lwA = LadNow();   // one read: the same graph AND the word still holds the cap carried (a raise under the swap latch drops it: no ladder step)
    const bool ladderStep = multChanged && lwA.epoch == carriedEpoch && lwA.cap == carried && pm::LadderMultStep(int(was), int(oi.multiplier), m_capAtLastLiveApply.load(), carried);
    // P707 (orchestrator 12-06): the epoch-only bump only when the FG method, quality and multiplier stay (the graph's old settings are
    // m_runSettings until the copier stamps the new ones after this; m_pending is what setSettings got); core lock, then the Auto lock
    bool fgSame = false;
    {
        std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
        std::lock_guard<std::mutex> al(m_autoLock);
        fgSame = m_haveRunSettings && pm::LadderFgSame(m_runSettings, m_pending);
    }
    const pm::LiveApplyReset rs = pm::LadderLiveApplyReset(multChanged, ladderStep, lwA.costPending, fgSame);   // P694: + a live apply under the cost ask
    if (multChanged) {
        const int lvl = m_fgLevel.load();
        const pm::AdmNewGraph ng = pm::AdmissionNewGraph(lvl);
        if (rs.newGraph) Rung2NewGraph("live multiplier change", ng.level);   // P498 (c)
        m_capAtLastLiveApply = ladderStep ? carried : 0;   // P667: after Rung2NewGraph (which zeroes it)
        m_admGrace = ng.grace; m_admHistN = ng.histN; m_admGood = ng.good;
        if (ladderStep) Log(std::format("FG ladder: half-step {}x -> {}x landed live (the ladder keeps its rung; history and grace cleared) [P667]", was, oi.multiplier));
        if (rs.newGraph && lvl != ng.level && m_cfg.admission) Log(std::format("FG admission: the new multiplier starts at full groups (the old one ran {}): its own windows decide", lvl == 1 ? "2X midpoints" : "no generated frames"));
        { std::lock_guard<std::mutex> lk(m_routeLock); m_route.Hold(QpcMs(Qpc()) / 1000.0); }
        Log(std::format("settings applied live in {:.1f} ms, no rebuild: frame generation x{} (was x{}) on the running graph: {}; output {}x{} x{}", QpcMs(Qpc() - t0), oi.multiplier, was, oi.description, oi.width, oi.height, oi.multiplier));
    } else {
        // P694: a live apply under the FG ladder's pending upscaler step moves the epoch so the ask can land. P699 (orchestrator 12-06): the
        // epoch ONLY (the FG graph keeps its model: rung 2, the half-dead flag, the level, grace and window history stay)
        if (rs.epochOnly) { LadderEpochOnly(); Log("FG ladder: the upscaler step's plan applied live: the ladder's epoch moved, its rung kept (the step can land) [P699]"); }
        // P707: an FG method / quality change under the ask is a real new graph (the P694 route; level kept, grace and window history kept)
        if (rs.newGraph) { Rung2NewGraph("live FG change under the upscaler step", -1); Log("FG ladder: a live FG change under the upscaler step: a new graph for the ladder (the step can land) [P707]"); }
        Log(std::format("settings applied live in {:.1f} ms, no rebuild", QpcMs(Qpc() - t0)));
    }
    SetStatus(L"active: " + Widen(m_oi.description) + std::format(L" (settings applied {}x)", m_reloads));
    return true;
}
// Copier thread, before a rebuild (round 5): pushcore's queued source frames and its outputs go out through the old graph
// and on to the renderer first (pushcore_drain; Receive waits: pushcore takes no new source frame meanwhile). One step per
// copier pass (pm::reload::DrainVerdict): true = the reload may start (nothing inside; or what is left is late anyway;
// or a core without the drain), false = keep polling. The live path is tried first (it drops nothing and needs no drain):
// m_liveApplied then says the change is in and no reload follows.
// P260, copier (no lock held): a change of Auto's hold flags alone whose seamless swap was refused (or failed): the hold
// flags go back to what the running graph was built with and wait for the next rebuild for another reason, as fix 1 did;
// the rest of the change (a lower multiplier, deband) goes the live way. Auto asks again only after an input change.
// true = applied live (no rebuild); false = the live path still refused: the tear-down reload as before.
bool CPushMpcFilter::HoldsSwapRefused()
{
    PushCoreSettings ps;
    decltype(ps.holdFlags) running = 0, wanted = 0;
    {
        std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
        running = m_runSettings.holdFlags;
        std::lock_guard<std::mutex> al(m_autoLock);
        wanted = m_pending.holdFlags;
        m_pending.holdFlags = running; m_applied.holdFlags = running;
        ps = m_pending;
        if (m_core) m_api->setSettings(m_core, &ps);
    }
    m_holdsSwapRefused = true;
    Log(std::format("Auto: holds {} -> {}: no seamless swap: kept as they run until the next rebuild (no rebuild mid-play for them alone)", running, wanted));
    return TryApplyLive(Qpc());
}
bool CPushMpcFilter::DrainBeforeReload()
{
    const bool first = m_drainQpc == 0;
    if (first) {
        m_drainQpc = Qpc(); m_liveApplied = false;
        // P260: the "no swap once" flag belongs to this change: taken now, also when the live path then applies it
        const bool noSwap = m_noSwapOnce.exchange(false);
        if (m_settingsPending) {   // Auto's new settings: what the live path and the reload use
            PushCoreSettings ps;
            { std::lock_guard<std::mutex> lk(m_autoLock); ps = m_pending; }
            { std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__); if (m_core) m_api->setSettings(m_core, &ps); }
        }
        if (g_reloadSerial == m_reloadSeen && TryApplyLive(m_drainQpc)) { m_liveApplied = true; m_drainQpc = 0; return true; }
        // P259: a rebuild for a settings change at the same format: the new graph opens beside the running one, which keeps
        // playing (no drain, no source frames); the copier's reload branches wait (m_quickPhase) until the swap ended
        if (m_settingsPending && TryStartSwap(noSwap)) { m_drainQpc = 0; return true; }
        // P260: Auto's hold flags alone and no swap: they stay as they run (fix 1: no tear-down rebuild for them alone)
        if (m_settingsPending && m_holdsOnlyPending.exchange(false) && g_reloadSerial == m_reloadSeen && !m_reloadWanted && HoldsSwapRefused()) { m_liveApplied = true; m_drainQpc = 0; return true; }
    }
    int r = PUSHCORE_ERROR;
    std::string drainErr;
    {
        std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__);
        if (!m_core || !g_drainFn) { m_drainQpc = 0; return true; }
        r = g_drainFn(m_core, 1);
        if (r != PUSHCORE_OK && r != PUSHCORE_BUSY) { const char* e = m_api->lastError(m_core); drainErr = e ? e : ""; }
        if (first) {
            PushCoreStats st = { sizeof(st) };
            m_drainFrom = m_api->stats(m_core, &st) == PUSHCORE_OK ? st.pendingFrames : 0;
            m_drainLastPts = m_lastSubmitPts;
        }
    }
    REFERENCE_TIME now = 0;
    const bool clock = StreamNow(now);
    const pm::reload::DrainStep v = pm::reload::DrainVerdict(g_drainFn != nullptr, r, clock, now, m_drainLastPts, m_atpf);
    const double ms = QpcMs(Qpc() - m_drainQpc);
    if (v == pm::reload::DrainStep::Wait) {
        if (first) Log(std::format("settings reload: the {} frame(s) inside pushcore go out first (no new source frame until the rebuild)", m_drainFrom));
        // the no-output guard watches the drain too (no submit arms it meanwhile): 2 s without any output while frames
        // are still inside = pushcore stopped giving frames back (it falls back to the source frames, as for a submit)
        { int64_t none = 0; m_waitOutQpc.compare_exchange_strong(none, Qpc()); }
        return false;
    }
    if (v == pm::reload::DrainStep::ReloadLate) Log(std::format("settings reload: after {:.0f} ms the stream clock passed the last source frame given to pushcore (pts {:.3f} s): what is still inside would be late, the reload drops it", ms, m_drainLastPts / 1e7));
    else if (v == pm::reload::DrainStep::ReloadNoDrain && r != PUSHCORE_OK) Log(std::format("settings reload: pushcore_drain -> {} {}: the reload drops what is inside", r, drainErr));
    else if (!first) Log(std::format("settings reload: the {} frame(s) inside pushcore came out first ({:.0f} ms)", m_drainFrom, ms));
    m_drainQpc = 0;
    return true;
}
void CPushMpcFilter::DoReload(bool forced)
{
    const int64_t t0 = Qpc();
    if (!forced && TryApplyLive(t0)) return;
    m_reloading = true;
    WakeAll();
    // The frames already copied for the renderer stay (round 5: they were dropped here, and with them every pushcore
    // output, 10-18 source frames at each Auto reload of the 9bf476f retest): they come before the source frames shown
    // during the rebuild, and the deliverer drops any that are late by its own rule. DrainBeforeReload sent pushcore's.
    // F-T1: the idle quick graph is taken out here and closed BEFORE the reload, on the reload's thread (DrainCore would
    // close it on another thread at the same moment: in 4 of 5 rebuilds neither that close nor the reload returned)
    PushCore* retired = nullptr; bool retiredSwapOld = false;
    { std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__); retired = m_retired; m_retired = nullptr; m_coreDisc = true; m_lastSubmitPts = INT64_MIN;
      while (PushCore* q = m_parkedQuick.Unpark(retired)) CloseAsync(m_api, q, "an idle graph (parked through the swap)");   // P291: a parked one too (P302: each)
      retiredSwapOld = m_retiredSwapOld; m_retiredSwapOld = false; }
    if (retired) Log(retiredSwapOld ? "seamless swap: the previous swap's idle old graph closes first, then the reload (one after the other)" : "quick start: the idle quick graph closes first, then the reload (one after the other)");
    DrainCore(false);
    { std::lock_guard<std::mutex> sl(m_sideLock); m_sideByPts.clear(); }
    // The reload runs on its own thread with the core lock released (the source frames are shown meanwhile; Receive,
    // the deliverer, EndFlush and Stop never wait for it); a Stop gives it 1 s, then abandons it (its thread closes the
    // instance); after 20 s it is abandoned too and the source frames stay (no frozen picture, no hung player).
    const uint32_t veto0 = m_veto.Now();   // a late reload is kept only when nothing but the timeout vetoes it
    pm::reload::Limits limits;
    if (m_cfg.reloadTimeoutMs > 0) { limits.timeoutMs = m_cfg.reloadTimeoutMs; Log(std::format("settings reload: bound {} ms (debug ReloadTimeoutMs)", m_cfg.reloadTimeoutMs)); }
    const pm::reload::Result rr = pm::reload::Run(m_api, m_coreLock, m_core, retired, ReloadHooks(), limits);
    { std::lock_guard<std::mutex> lk(m_coreLock); CoreOwn(__LINE__); m_coreDisc = true; m_lastSubmitPts = INT64_MIN; }
    int r = rr.r;
    const PushCoreOutputInfo oi = rr.oi;
    if (rr.how == pm::reload::Outcome::Stopped || rr.how == pm::reload::Outcome::TimedOut) {
        const bool stopped = rr.how == pm::reload::Outcome::Stopped;
        Log(std::format("settings reload {} after {:.0f} ms: abandoned; the source frames are shown{}",
            stopped ? "still running at Stop" : "did not finish", rr.totalMs,
            stopped ? "; its thread closes the instance when pushcore returns" : "; should it still succeed, its graph is taken over then (this file)"));
        m_reloading = false;
        m_faulted = true;
        const uint32_t veto1 = Fallback(stopped ? L"stopped during a settings reload (the reload was abandoned)" : L"the settings reload did not finish in its bound (abandoned; taken over should it still succeed)");
        if (!stopped && rr.late && pm::reload::Veto::KeepAtTimeout(veto0, veto1, m_deviceLostSeen)) { m_late = rr.late; m_lateGen = veto1; }
        else if (rr.late) {
            if (!stopped) Log("settings reload: another fallback happened during the reload: a late success is not taken over");
            pm::reload::ReleaseLate(rr.late, m_api, ReloadHooks());
        }
        return;
    }
    if (rr.hadCore && r != PUSHCORE_OK) Log(std::format("pushcore_reload -> {} {}", r, rr.err));
    if (rr.retiredMs > 0 || rr.waitMs >= 100) Log(std::format("settings reload: quick graph closed first in {:.0f} ms, waited {:.0f} ms for other closes, rebuild {:.0f} ms", rr.retiredMs, rr.waitMs, rr.reloadMs));
    if (r == PUSHCORE_OK && !rr.reinstalled) r = PUSHCORE_ERROR;   // stopped or faulted meanwhile: the instance was closed
    if (r == PUSHCORE_OK) {
        m_oi = oi;
        m_mult = oi.multiplier ? oi.multiplier : 1;
        { std::lock_guard<std::mutex> l2(m_srvLock); m_srvs.clear(); }
        { OutFmt cur; { std::lock_guard<std::mutex> lk(m_fmtLock); cur = m_outFmt; } RequestOutFmt({ cur.fmt, oi.width, oi.height }, "settings reload (size only)"); }
        ++m_reloads;
        {   // round 14 (PushMpcAdmission.h AdmissionNewGraph): the new graph starts at full groups; its own windows decide
            const int was = m_fgLevel.load();
            const pm::AdmNewGraph ng = pm::AdmissionNewGraph(was);
            Rung2NewGraph("reload", ng.level);   // P498 (c)
            m_admGrace = ng.grace; m_admHistN = ng.histN; m_admGood = ng.good;
            if (was != ng.level && m_cfg.admission)
                Log(std::format("FG admission: the reload's new graph starts at {} (the old graph ran {}): its own windows decide", ng.level == 0 ? "full groups" : "2X midpoints", was == 1 ? "2X midpoints" : "no generated frames"));
        }
        Log(std::format("settings reloaded in {:.0f} ms: {}; output {}x{} x{}", QpcMs(Qpc() - t0), oi.description, oi.width, oi.height, oi.multiplier));
        SetStatus(L"active: " + Widen(oi.description) + std::format(L" (settings reloaded {}x)", m_reloads));
        if (LegacyMode()) { std::lock_guard<std::mutex> lk(m_sigLock); m_settingsSig = SettingsSignature(m_rt.dataDir); }
        m_reloading = false;
    } else if (r == PUSHCORE_DEVICE_LOST && rr.reinstalled) {
        m_reloading = false;
        DeviceLost(1, "pushcore_reload");
    } else {
        m_reloading = false;
        m_faulted = true;
        Fallback(L"pushcore reload failed");
    }
}

HRESULT CPushOutPin::InitAllocator(IMemAllocator** ppAlloc)
{
    if (static_cast<CPushMpcFilter*>(m_pFilter)->IsPassType(&m_mt)) return CTransformOutputPin::InitAllocator(ppAlloc); // not by subtype: the processed P010 output has the input's subtype
    HRESULT hr = S_OK;
    auto* a = new CD3D11Allocator(&hr);
    if (FAILED(hr)) { delete a; return hr; }
    ours = a;
    return a->NonDelegatingQueryInterface(IID_IMemAllocator, (void**)ppAlloc);
}

// ------------------------------------------------------------------------------------------------ property pages
// MPC-HC: Play > Filters > PushMPC Filter, or Options > External Filters > PushMPC Filter > Properties. DirectShow page
// conventions: a change marks the page dirty (PROPPAGESTATUS_DIRTY, MPC-HC enables Apply); Apply and OK write
// HKCU\Software\PushMPC and the running filter picks the new values up at once (g_settingsSerial; another MPC-HC process
// within 2 s); Cancel leaves the registry unchanged. The "Now:" notes and the status refresh once a second.
static void FillCombo(HWND dlg, int id, std::initializer_list<const wchar_t*> items)
{
    SendDlgItemMessageW(dlg, id, CB_RESETCONTENT, 0, 0);
    for (auto* s : items) SendDlgItemMessageW(dlg, id, CB_ADDSTRING, 0, (LPARAM)s);
}
static int ComboSel(HWND dlg, int id) { return int(SendDlgItemMessageW(dlg, id, CB_GETCURSEL, 0, 0)); }
static void ComboSet(HWND dlg, int id, int i) { SendDlgItemMessageW(dlg, id, CB_SETCURSEL, WPARAM(i), 0); }
// combo index <-> value: Smoother Auto 0, Off 1, n = n (2..16); Sharper Auto 0, Off 1, level n = n + 1; on/off Auto 0, Off 1, On 2
static int SmoothIdx(int v) { return v == pm::kAuto ? 0 : v == pm::kOff ? 1 : v; }
static int SmoothVal(int i) { return i <= 0 ? pm::kAuto : i == 1 ? pm::kOff : i; }
static int SharpIdx(int v) { return v == pm::kAuto ? 0 : v == pm::kOff ? 1 : v + 1; }
static int SharpVal(int i) { return i <= 0 ? pm::kAuto : i == 1 ? pm::kOff : i - 1; }
static int OnOffIdx(int v) { return v == pm::kAuto ? 0 : v == pm::kOff ? 1 : 2; }
static int OnOffVal(int i) { return i <= 0 ? pm::kAuto : i == 1 ? pm::kOff : 1; }

// Nothing may throw across the COM / Win32 boundary into MPC-HC (RC1 F4: a std::regex_error from Copy diagnostics
// ended MPC-HC): every property-page handler and exported function runs inside this.
template <class R, class F> static R Guarded(const char* where, R fail, F&& f) noexcept
{
    try { return f(); }
    catch (const std::exception& e) { try { Log(std::format("{}: exception caught ({}), MPC-HC keeps running", where, e.what())); } catch (...) {} }
    catch (...) { try { Log(std::format("{}: unknown exception caught, MPC-HC keeps running", where)); } catch (...) {} }
    return fail;
}
class CPushMpcPage : public CBasePropertyPage
{
public:
    static CUnknown* WINAPI CreateInstance(LPUNKNOWN pUnk, HRESULT* phr)
    {
        auto* p = new CPushMpcPage(pUnk, phr);
        if (!p) *phr = E_OUTOFMEMORY;
        return p;
    }
    CPushMpcPage(LPUNKNOWN pUnk, HRESULT* phr) : CBasePropertyPage(NAME("PushMPC page"), pUnk, IDD_PUSHMPC_PAGE, IDS_PUSHMPC_TITLE) { (void)phr; }
    HRESULT OnActivate() override { return Guarded("PushMPC page OnActivate", E_FAIL, [&] { return ActivateImpl(); }); }
    HRESULT OnDeactivate() override { return Guarded("PushMPC page OnDeactivate", S_OK, [&] { KillTimer(m_Dlg, 1); return S_OK; }); }
    INT_PTR OnReceiveMessage(HWND hwnd, UINT msg, WPARAM w, LPARAM l) override { return Guarded("PushMPC page message", INT_PTR(FALSE), [&] { return MessageImpl(hwnd, msg, w, l); }); }
    HRESULT OnApplyChanges() override { return Guarded("PushMPC page Apply", E_FAIL, [&] { return ApplyImpl(); }); }
    HRESULT ActivateImpl()
    {
        FillCombo(m_Dlg, IDC_PM_SMOOTH, { L"Auto", L"Off", L"2x", L"3x", L"4x", L"5x", L"6x", L"7x", L"8x", L"9x", L"10x", L"11x", L"12x", L"13x", L"14x", L"15x", L"16x" });
        FillCombo(m_Dlg, IDC_PM_SHARP, { L"Auto", L"Off", L"Level 1", L"Level 2", L"Level 3", L"Level 4" });
        // Neural Rendering's own drop-down (the general Auto never turns it on): Off, the four presets (each runs NR's own
        // Auto), Custom (pm::NrPageIndex order; W4a; the user's words without "Auto - ": W4d)
        FillCombo(m_Dlg, IDC_PM_CLEAN, { pm::NrPageLabel(0), pm::NrPageLabel(1), pm::NrPageLabel(2), pm::NrPageLabel(3), pm::NrPageLabel(4), pm::NrPageLabel(pm::kNrPageCustom) });
        FillCombo(m_Dlg, IDC_PM_HDR, { L"Auto", L"Off", L"On" });
        FillCombo(m_Dlg, IDC_PM_HDRBOOST, { L"Auto", L"Off", L"Low", L"Medium", L"High" });
        FillCombo(m_Dlg, IDC_PM_HDRMETHOD, { L"Auto (PushMPC curve)", L"RTX Video HDR" });
        FillCombo(m_Dlg, IDC_PM_DISPPEAK, { L"Auto", L"400", L"600", L"1000" });
        FillCombo(m_Dlg, IDC_PM_OSD, { L"Off", L"Brief at start", L"Always" });
        FillCombo(m_Dlg, IDC_PM_OSDDETAIL, { L"Basic", L"Detailed", L"Detailed + stats" });   // pm::OsdDetail order
        FillCombo(m_Dlg, IDC_PM_BATTERY, { L"Light", L"Same as plugged in" });
        FillCombo(m_Dlg, IDC_PM_OSDCORNER, { L"Top left", L"Top right" });   // P873: pm::OsdCorner order
        // what Auto spends the GPU on first (pm::AutoPreset order: Visuals, Smoothness)
        FillCombo(m_Dlg, IDC_PM_PRESET, { pm::AutoPresetLabel(pm::AutoPreset::Visuals), pm::AutoPresetLabel(pm::AutoPreset::Smoothness) });
        FillCombo(m_Dlg, IDC_PM_FGQ, { L"Auto", L"Low", L"Medium", L"High" });
        FillCombo(m_Dlg, IDC_PM_TARGET, { L"Screen", L"1440p", L"4K", L"5K" });
        FillCombo(m_Dlg, IDC_PM_STRENGTH, { pm::StrengthLabel(pm::CleanStrength::Subtle), pm::StrengthLabel(pm::CleanStrength::Balanced), pm::StrengthLabel(pm::CleanStrength::Strong) });   // Light / Medium / Strong (W4a)
        // RTX VSR model family: standard (balanced), high bitrate (keeps detail), streaming (cleans hardest)
        FillCombo(m_Dlg, IDC_PM_STYLE, { L"Auto", L"Standard", L"Keep detail", L"Clean hard" });
        FillCapsCombos();
        FillCombo(m_Dlg, IDC_PM_VRR, { L"Auto", L"Assume VRR", L"Assume fixed" });
        FillCombo(m_Dlg, IDC_PM_DEBAND, { L"Auto", L"Off", L"On" });
        FillCombo(m_Dlg, IDC_PM_GRAIN, { L"Auto", L"Off", L"On" });
        FillCombo(m_Dlg, IDC_PM_DBSTR, { L"Low", L"Medium", L"High" });
        FillCombo(m_Dlg, IDC_PM_ANIM, { L"Auto", L"Off", L"On" });
        FillCombo(m_Dlg, IDC_PM_ANIMMODE, { L"Auto", L"Full", L"Camera only", L"Off" });
        FillCombo(m_Dlg, IDC_PM_FLASH, { pm::kHoldTransientsAuto ? L"Auto (on)" : L"Auto (off)", L"Off", L"On" });   // HoldTransients
        FillCombo(m_Dlg, IDC_PM_POPIN, { pm::kHoldUnexplainedAuto ? L"Auto (on)" : L"Auto (off)", L"Off", L"On" });   // HoldUnexplained (P55)
        FillCombo(m_Dlg, IDC_PM_SUBHOLD, { (g_coreFeatures & PUSHCORE_FEATURE_SUBTITLE_HOLD_AUTO) && pmu::ReadUnlockMode(pmu::Unlock::SubtitleHoldAuto) != pmu::UnlockMode::Off ? L"Auto (on text)" : pm::kSubtitleHoldAuto ? L"Auto (on)" : L"Auto (off)", L"Off", L"On" });
        FillCombo(m_Dlg, IDC_PM_HUDLOCK, { (g_coreFeatures & PUSHCORE_FEATURE_HUD_LOCK) ? L"Auto (on logos)" : L"Auto (off)", L"Off", L"On" });
        // drop-down widths in dialog units (they scale with the font and the display's DPI, as the template does)
        for (int id : { IDC_PM_STYLE, IDC_PM_DEBAND, IDC_PM_DBSTR, IDC_PM_GRAIN, IDC_PM_VRR }) SendDlgItemMessageW(m_Dlg, id, CB_SETDROPPEDWIDTH, Dlu(95), 0);
        for (int id : { IDC_PM_FGMETHOD, IDC_PM_UPSCALER, IDC_PM_HDRMETHOD }) SendDlgItemMessageW(m_Dlg, id, CB_SETDROPPEDWIDTH, Dlu(175), 0);
        m_scrollY = 0;
        m_nrImported = {};
        Show(pm::LoadSettings());
        m_pushFpsData = PushFpsDataDir();
        ShowWindow(GetDlgItem(m_Dlg, IDC_PM_IMPORT), m_pushFpsData.empty() ? SW_HIDE : SW_SHOW);
        // the G-SYNC offer: NVIDIA, a VRR-capable display, and MPC-HC's driver profile without G-SYNC for windowed and full screen
        {
            bool nvidia = false; { std::lock_guard<std::mutex> lk(g_statusLock); nvidia = g_gpuKnown && g_gpu.family >= pm::kRtx50 && g_gpu.family <= pm::kGtx; }
            m_gsyncOffer = nvidia && pm::QueryDisplay(pm::PlayerWindow(), pm::VrrMode::Auto, true).vrrCapable && pm::NvGsyncState() == 0;
            if (pm::MpcBeInstalled()) SetDlgItemTextW(m_Dlg, IDC_PM_GSYNC, L"Turn on G-SYNC for MPC-HC and MPC-BE");
        }
        ShowAdvanced(false);
        m_loading = false;
        Refresh();
        SetTimer(m_Dlg, 1, 1000, nullptr);
        return S_OK;
    }
    // dialog units (horizontal) to pixels at the page's current font and DPI
    int Dlu(int x) const { RECT r = { 0, 0, x, 8 }; MapDialogRect(m_Dlg, &r); return r.right; }
    // F-UI1: the host sizes the page from the template only when it first builds the sheet, and on the first open
    // the sheet can come out shorter than the page with Advanced shown (MPC-HC grew it only after the About tab had
    // been visited). The page scrolls itself when its content is taller than the space it has, at any DPI.
    int ContentBottom() const
    {
        int bottom = 0;
        for (HWND c = GetWindow(m_Dlg, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
            if (!IsWindowVisible(c)) continue;
            RECT r; GetWindowRect(c, &r); MapWindowPoints(nullptr, m_Dlg, reinterpret_cast<POINT*>(&r), 2);
            bottom = std::max<int>(bottom, r.bottom + m_scrollY);
        }
        RECT m = { 0, 0, 0, 7 }; MapDialogRect(m_Dlg, &m);
        return bottom + m.bottom;
    }
    void ScrollTo(int y)
    {
        RECT cr; GetClientRect(m_Dlg, &cr);
        const int maxY = std::max<int>(0, ContentBottom() - (cr.bottom - cr.top));
        y = std::clamp(y, 0, maxY);
        if (y != m_scrollY) {
            ScrollWindowEx(m_Dlg, 0, m_scrollY - y, nullptr, nullptr, nullptr, nullptr, SW_SCROLLCHILDREN | SW_INVALIDATE | SW_ERASE);
            m_scrollY = y;
        }
        SCROLLINFO si = { sizeof(si) };
        si.fMask = SIF_POS; si.nPos = m_scrollY;
        SetScrollInfo(m_Dlg, SB_VERT, &si, TRUE);
    }
    void UpdateScroll()
    {
        RECT vr; GetClientRect(m_Dlg, &vr);
        if (!m_themeChecked && IsWindowVisible(m_Dlg) && ContentBottom() > vr.bottom) {
            // MPC-HC's dark theme colours the page's controls but not the page's own scroll bar: when the bar is first
            // needed, look at the page's painted background (top-left corner) and use Windows' dark scroll bar on a
            // dark one
            m_themeChecked = true;
            HDC dc = GetDC(m_Dlg);
            const COLORREF px = GetPixel(dc, 2, 2);
            ReleaseDC(m_Dlg, dc);
            if (px != CLR_INVALID && GetRValue(px) * 299 + GetGValue(px) * 587 + GetBValue(px) * 114 < 96000) {
                if (HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32))
                    if (auto set = reinterpret_cast<HRESULT(WINAPI*)(HWND, LPCWSTR, LPCWSTR)>(GetProcAddress(ux, "SetWindowTheme"))) set(m_Dlg, L"DarkMode_Explorer", nullptr);
            }
        }
        RECT cr; GetClientRect(m_Dlg, &cr);
        const int h = cr.bottom - cr.top, content = ContentBottom();
        SCROLLINFO si = { sizeof(si) };
        si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
        si.nMin = 0; si.nMax = content > h ? content - 1 : 0; si.nPage = content > h ? UINT(h) : 0; si.nPos = m_scrollY;
        SetScrollInfo(m_Dlg, SB_VERT, &si, TRUE);   // hides the bar when everything fits
        ScrollTo(m_scrollY);                         // keeps the position inside the new range
    }
    bool ScrollMessage(UINT msg, WPARAM w)
    {
        RECT one = { 0, 0, 0, 16 }; MapDialogRect(m_Dlg, &one);
        const int line = std::max<int>(1, one.bottom);
        if (msg == WM_VSCROLL) {
            RECT cr; GetClientRect(m_Dlg, &cr);
            SCROLLINFO si = { sizeof(si) }; si.fMask = SIF_ALL; GetScrollInfo(m_Dlg, SB_VERT, &si);
            int y = m_scrollY;
            switch (LOWORD(w)) {
            case SB_LINEUP: y -= line; break;
            case SB_LINEDOWN: y += line; break;
            case SB_PAGEUP: y -= cr.bottom - line; break;
            case SB_PAGEDOWN: y += cr.bottom - line; break;
            case SB_THUMBTRACK: case SB_THUMBPOSITION: y = si.nTrackPos; break;
            case SB_TOP: y = 0; break;
            case SB_BOTTOM: y = INT_MAX / 2; break;
            default: return true;
            }
            ScrollTo(y);
            return true;
        }
        if (msg == WM_MOUSEWHEEL) {
            SCROLLINFO si = { sizeof(si) }; si.fMask = SIF_PAGE; GetScrollInfo(m_Dlg, SB_VERT, &si);
            if (!si.nPage) return false;   // nothing to scroll
            ScrollTo(m_scrollY - GET_WHEEL_DELTA_WPARAM(w) * 3 * line / WHEEL_DELTA);
            return true;
        }
        return false;
    }
    INT_PTR MessageImpl(HWND hwnd, UINT msg, WPARAM w, LPARAM l)
    {
        if (msg == WM_TIMER) { Refresh(); return TRUE; }
        if ((msg == WM_VSCROLL && !l) || msg == WM_MOUSEWHEEL) { if (ScrollMessage(msg, w)) { SetWindowLongPtrW(hwnd, DWLP_MSGRESULT, 0); return TRUE; } }
        if (msg == WM_SIZE || msg == WM_DPICHANGED_AFTERPARENT) { UpdateScroll(); }
        if (msg == WM_COMMAND && !m_loading) {
            const int id = LOWORD(w), code = HIWORD(w);
            if (code == BN_CLICKED && id == IDC_PM_ADVANCED) { ShowAdvanced(!m_advanced); return TRUE; }
            if (code == BN_CLICKED && id == IDC_PM_IMPORT) { Import(); return TRUE; }
            if (code == BN_CLICKED && id == IDC_PM_GSYNC) {
                // the players' own NVIDIA profiles only (never the global one); the previous values are kept for uninstall
                std::wstring detail; const std::wstring r = pm::NvGsyncApply(&detail);
                Log("G-SYNC for the players: " + Narrow(r) + " [" + Narrow(detail) + "]");
                SetDlgItemTextW(m_Dlg, IDC_PM_GSYNC_NOTE, r.c_str());
                ShowWindow(GetDlgItem(m_Dlg, IDC_PM_GSYNC), pm::NvGsyncState() == 0 && m_advanced ? SW_SHOW : SW_HIDE);
                return TRUE;
            }
            if ((code == BN_CLICKED && (id == IDC_PM_ENABLE || id == IDC_PM_FRAMELOG || id == IDC_PM_HDRLIMIT)) || code == CBN_SELCHANGE || (code == CBN_EDITCHANGE && id == IDC_PM_DISPPEAK)) { Dirty(); if (code == CBN_SELCHANGE) { UpdateCapsNote(); if (id == IDC_PM_CLEAN) UpdateNrRows(); } return TRUE; }
        }
        return CBasePropertyPage::OnReceiveMessage(hwnd, msg, w, l);
    }
    HRESULT ApplyImpl()
    {
        const pm::Settings s = Read();
        if (pm::SaveSettings(s)) pm::NrImportApplied(m_nrImported);   // saved: the import's exact values live in the registry now
        g_settingsSerial++;
        Log(std::format("property page: settings saved (enable {}, Auto preset {}, smoother {}, sharper {}, Neural Rendering {}, SDR to HDR {}, FG quality {}, upscale to {}, Neural Rendering Custom strength {}, "
            "upscale style {}, deband {} ({}), frame log {}, FG method {}, VRR {}, upscaler {})",
            s.enable, Narrow(pm::AutoPresetStr(s.preset)), Narrow(pm::ChoiceStr(s.smoother)), Narrow(pm::ChoiceStr(s.sharper)), Narrow(pm::NrPageLabel(pm::NrPageIndex(s.cleanUp, s.nrPreset))), Narrow(pm::OnOffStr(s.sdrToHdr)),
            Narrow(pm::FgQualityStr(s.fgQuality)), Narrow(pm::TargetStr(s.target)), Narrow(pm::StrengthLabel(s.strength)),
            Narrow(pm::VsrStyleStr(s.vsrStyle)), Narrow(pm::OnOffStr(s.deband)), Narrow(pm::DebandStrengthStr(s.debandStrength)), s.frameLog,
            Narrow(pm::FgMethodStr(s.fgMethod)), Narrow(pm::VrrStr(s.vrr)), Narrow(pm::UpscalerStr(s.upscaler))));
        return S_OK;
    }
private:
    bool m_advanced = false, m_loading = true;
    int m_scrollY = 0;   // pixels the page is scrolled down (F-UI1)
    bool m_themeChecked = false;
    std::wstring m_pushFpsData;
    void Dirty() { m_bDirty = TRUE; if (m_pPageSite) m_pPageSite->OnStatusChange(PROPPAGESTATUS_DIRTY); }
    // Frame generation method and upscaler: every choice is listed; one this GPU cannot run says so in its text, the note
    // under the rows gives the reason, and choosing it anyway keeps Auto's pick (the note says that too). Before a
    // file has been played the GPU is not known yet: everything is listed as is.
    pm::Gpu m_capsGpu; bool m_capsKnown = false;
    bool m_gsyncOffer = false;
    pm::NrImported m_nrImported;   // PushFPS's exact tone / structure from the last Import (Read keeps them while the strength is unchanged)
    // Neural Rendering's strength applies to Custom only: greyed for Off and Auto
    void UpdateNrRows()
    {
        const bool custom = ComboSel(m_Dlg, IDC_PM_CLEAN) == pm::kNrPageCustom;
        EnableWindow(GetDlgItem(m_Dlg, IDC_PM_STRENGTH), custom);
        EnableWindow(GetDlgItem(m_Dlg, IDC_PM_STRENGTH_LBL), custom);
    }
    void FillCapsCombos()
    {
        { std::lock_guard<std::mutex> lk(g_statusLock); m_capsGpu = g_gpu; m_capsKnown = g_gpuKnown; }
        const int fsel = ComboSel(m_Dlg, IDC_PM_FGMETHOD), usel = ComboSel(m_Dlg, IDC_PM_UPSCALER);
        // a GPU limit and missing files are told apart (pushcore's hardware bit: the GPU could run it with its files)
        auto item = [&](const wchar_t* label, uint32_t cap) {
            return std::wstring(label) + (!m_capsKnown || m_capsGpu.has(cap) ? L"" : m_capsGpu.hw(cap) ? L" (files missing)" : L" (not on this GPU)"); };
        const std::wstring f[] = { L"Auto", item(m_capsKnown && !m_capsGpu.nativeVfg() ? L"DirectML VFG (Experimental)" : L"NVIDIA VFG", pm::kCapVfg), item(L"DLSS-G", pm::kCapDlssg), item(L"PushFlow", pm::kCapPushFlow),
                                   item(m_capsGpu.family == pm::kRdna4 ? L"FSR 4 FG" : L"FSR 3.1 FG", pm::kCapFsrFg), item(L"AMD FRC", pm::kCapFrc), item(L"NVOF FG (NVIDIA optical flow + FSR)", pm::kCapNvofFg),
                                   item(L"XeSS FG (Intel)", pm::kCapXefg), item(L"Intel VPL frame interpolation", pm::kCapVplFi) };
        SendDlgItemMessageW(m_Dlg, IDC_PM_FGMETHOD, CB_RESETCONTENT, 0, 0);
        for (const auto& s : f) SendDlgItemMessageW(m_Dlg, IDC_PM_FGMETHOD, CB_ADDSTRING, 0, (LPARAM)s.c_str());
        const std::wstring u[] = { L"Auto", item(L"RTX VSR", pm::kCapRtxVsr), item(L"FSR", pm::kCapFsrSr), item(L"NIS", pm::kCapNis),
                                   item(L"XeSS SR (Intel)", pm::kCapXessSr), item(L"Intel VSR", pm::kCapIvsr),
                                   item(L"Anime upscaler", pm::kCapAnimeSr) };
        SendDlgItemMessageW(m_Dlg, IDC_PM_UPSCALER, CB_RESETCONTENT, 0, 0);
        for (const auto& s : u) SendDlgItemMessageW(m_Dlg, IDC_PM_UPSCALER, CB_ADDSTRING, 0, (LPARAM)s.c_str());
        if (fsel >= 0) ComboSet(m_Dlg, IDC_PM_FGMETHOD, fsel);
        if (usel >= 0) ComboSet(m_Dlg, IDC_PM_UPSCALER, usel);
        // the rows this GPU has nothing to choose in are greyed out
        auto count = [&](std::initializer_list<uint32_t> caps) { int n = 0; for (uint32_t c : caps) n += m_capsGpu.has(c) ? 1 : 0; return n; };
        EnableWindow(GetDlgItem(m_Dlg, IDC_PM_FGMETHOD), !m_capsKnown || count({ pm::kCapVfg, pm::kCapDlssg, pm::kCapPushFlow, pm::kCapFsrFg, pm::kCapFrc, pm::kCapNvofFg, pm::kCapXefg, pm::kCapVplFi }) > 0);
        EnableWindow(GetDlgItem(m_Dlg, IDC_PM_UPSCALER), !m_capsKnown || count({ pm::kCapRtxVsr, pm::kCapFsrSr, pm::kCapNis, pm::kCapXessSr, pm::kCapIvsr, pm::kCapAnimeSr }) > 1);
        EnableWindow(GetDlgItem(m_Dlg, IDC_PM_STYLE), !m_capsKnown || m_capsGpu.has(pm::kCapVsrFamilies));
        EnableWindow(GetDlgItem(m_Dlg, IDC_PM_HDR), !m_capsKnown || true);
        UpdateCapsNote();
    }
    void UpdateCapsNote()
    {
        std::wstring note;
        if (!m_capsKnown) note = L"What this GPU can run shows here once a file has played.";
        else {
            const int f = ComboSel(m_Dlg, IDC_PM_FGMETHOD), u = ComboSel(m_Dlg, IDC_PM_UPSCALER);
            const uint32_t fc[] = { 0, pm::kCapVfg, pm::kCapDlssg, pm::kCapPushFlow, pm::kCapFsrFg, pm::kCapFrc, pm::kCapNvofFg, pm::kCapXefg, pm::kCapVplFi };
            const uint32_t uc[] = { 0, pm::kCapRtxVsr, pm::kCapFsrSr, pm::kCapNis, pm::kCapXessSr, pm::kCapIvsr, pm::kCapAnimeSr };
            if (f > 0 && f < int(std::size(fc)) && !m_capsGpu.has(fc[f])) note += std::format(L"{}: {}; Auto's method is used. ", f == 1 && !m_capsGpu.nativeVfg() ? L"DirectML VFG (Experimental)" : pm::FgMethodLabel(pm::FgMethod(f)), m_capsGpu.reason[fc[f]]);
            if (u > 0 && u < int(std::size(uc)) && !m_capsGpu.has(uc[u])) note += std::format(L"Upscaler: {}; Auto's is used. ", m_capsGpu.reason[uc[u]]);
            if (!m_capsGpu.has(pm::kCapVsrFamilies)) note += L"Upscale style: " + m_capsGpu.reason[pm::kCapVsrFamilies] + L". ";
            if (!m_capsGpu.has(pm::kCapNr)) note += L"Neural Rendering: " + m_capsGpu.reason[pm::kCapNr] + L". ";
            if (ComboSel(m_Dlg, IDC_PM_HDRMETHOD) == 1 && !m_capsGpu.has(pm::kCapRtxHdr)) note += L"RTX Video HDR: " + m_capsGpu.reason[pm::kCapRtxHdr] + L"; PushMPC's curve is used. ";
            if (note.empty()) note = std::format(L"{} ({}): every choice here runs on it.", m_capsGpu.name, pm::FamilyName(m_capsGpu.family));
            else note = std::format(L"{} ({}): ", m_capsGpu.name, pm::FamilyName(m_capsGpu.family)) + note;
        }
        SetIfChanged(m_Dlg, IDC_PM_CAPS_NOTE, note);
    }
    void RefreshCaps()
    {
        bool known; uint32_t avail;
        { std::lock_guard<std::mutex> lk(g_statusLock); known = g_gpuKnown; avail = g_gpu.available; }
        if (known != m_capsKnown || avail != m_capsGpu.available) { const bool was = m_loading; m_loading = true; FillCapsCombos(); m_loading = was; }
    }
    void Show(const pm::Settings& s)
    {
        CheckDlgButton(m_Dlg, IDC_PM_ENABLE, s.enable ? BST_CHECKED : BST_UNCHECKED);
        ComboSet(m_Dlg, IDC_PM_SMOOTH, SmoothIdx(s.smoother));
        ComboSet(m_Dlg, IDC_PM_SHARP, SharpIdx(s.sharper));
        ComboSet(m_Dlg, IDC_PM_CLEAN, pm::NrPageIndex(s.cleanUp, s.nrPreset));
        ComboSet(m_Dlg, IDC_PM_HDR, OnOffIdx(s.sdrToHdr));
        ComboSet(m_Dlg, IDC_PM_HDRBOOST, int(s.hdrBoost));
        ComboSet(m_Dlg, IDC_PM_HDRMETHOD, int(s.hdrMethod));
        SetDlgItemTextW(m_Dlg, IDC_PM_DISPPEAK, s.displayPeak ? std::to_wstring(s.displayPeak).c_str() : L"Auto");
        ComboSet(m_Dlg, IDC_PM_OSD, int(s.osd));
        ComboSet(m_Dlg, IDC_PM_OSDDETAIL, int(s.osdDetail));
        ComboSet(m_Dlg, IDC_PM_BATTERY, int(s.onBattery));
        ComboSet(m_Dlg, IDC_PM_OSDCORNER, int(s.osdCorner));   // P873
        ComboSet(m_Dlg, IDC_PM_PRESET, int(s.preset));
        ComboSet(m_Dlg, IDC_PM_FGQ, s.fgQuality == pm::FgQuality::Auto ? 0 : int(s.fgQuality) + 1);
        ComboSet(m_Dlg, IDC_PM_FGMETHOD, int(s.fgMethod));
        ComboSet(m_Dlg, IDC_PM_VRR, int(s.vrr));
        ComboSet(m_Dlg, IDC_PM_UPSCALER, s.upscaler == pm::Upscaler::Anime ? 6 : int(s.upscaler));
        ComboSet(m_Dlg, IDC_PM_TARGET, int(s.target));
        ComboSet(m_Dlg, IDC_PM_STRENGTH, int(s.strength));
        ComboSet(m_Dlg, IDC_PM_STYLE, s.vsrStyle == pm::VsrStyle::Auto ? 0 : int(s.vsrStyle) + 1);
        ComboSet(m_Dlg, IDC_PM_DEBAND, OnOffIdx(s.deband));
        ComboSet(m_Dlg, IDC_PM_GRAIN, OnOffIdx(s.grainRemoval));
        ComboSet(m_Dlg, IDC_PM_DBSTR, int(s.debandStrength));
        ComboSet(m_Dlg, IDC_PM_SUBHOLD, OnOffIdx(s.subtitleHold));
        ComboSet(m_Dlg, IDC_PM_HUDLOCK, OnOffIdx(s.hudLock));
        ComboSet(m_Dlg, IDC_PM_ANIM, OnOffIdx(s.animation));
        ComboSet(m_Dlg, IDC_PM_FLASH, OnOffIdx(s.holdTransients));
        ComboSet(m_Dlg, IDC_PM_POPIN, OnOffIdx(s.holdUnexplained));
        {   // the show playing now (its own choice), else the default for every show
            const std::wstring show = pm::CurrentShow();
            const int v = show.empty() ? s.animMode : pm::ReadShow(show).choice;
            ComboSet(m_Dlg, IDC_PM_ANIMMODE, v < 0 ? 0 : v + 1);
            SetDlgItemTextW(m_Dlg, IDC_PM_ANIMMODE_LBL, show.empty() ? L"Drawn motion" : L"This show");
        }
        CheckDlgButton(m_Dlg, IDC_PM_FRAMELOG, s.frameLog ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(m_Dlg, IDC_PM_HDRLIMIT, s.hdrLimit ? BST_CHECKED : BST_UNCHECKED);
        UpdateNrRows();
    }
    pm::Settings Read() const
    {
        pm::Settings s;
        s.enable = IsDlgButtonChecked(m_Dlg, IDC_PM_ENABLE) == BST_CHECKED;
        s.smoother = SmoothVal(ComboSel(m_Dlg, IDC_PM_SMOOTH));
        s.sharper = SharpVal(ComboSel(m_Dlg, IDC_PM_SHARP));
        // Off | <preset> (NR's own Auto) | Custom; Off and Custom keep the stored preset (read now, so a second Apply never resets it)
        pm::NrFromPageIndex(ComboSel(m_Dlg, IDC_PM_CLEAN), pm::LoadSettings().nrPreset, s.cleanUp, s.nrPreset);
        s.nrPriority = pm::LoadSettings().nrPriority;   // NRS7: registry only until the page has its drop-down (an Apply never resets it)
        s.sdrToHdr = OnOffVal(ComboSel(m_Dlg, IDC_PM_HDR));
        s.hdrBoost = pm::HdrBoost(std::clamp(ComboSel(m_Dlg, IDC_PM_HDRBOOST), 0, 4));
        s.hdrMethod = pm::HdrMethod(std::clamp(ComboSel(m_Dlg, IDC_PM_HDRMETHOD), 0, 1));
        s.sdrGamma24 = pm::LoadSettings().sdrGamma24;   // registry only
        s.osd = pm::OsdMode(std::clamp(ComboSel(m_Dlg, IDC_PM_OSD), 0, 2));
        s.osdDetail = pm::OsdDetail(std::clamp(ComboSel(m_Dlg, IDC_PM_OSDDETAIL), 0, 2));
        s.onBattery = pm::BatteryMode(std::clamp(ComboSel(m_Dlg, IDC_PM_BATTERY), 0, 1));
        s.osdCorner = pm::OsdCorner(std::clamp(ComboSel(m_Dlg, IDC_PM_OSDCORNER), 0, 1));   // P873
        { wchar_t b[32] = {}; GetDlgItemTextW(m_Dlg, IDC_PM_DISPPEAK, b, 32); const int p = _wtoi(b); s.displayPeak = p >= 100 && p <= 10000 ? p : 0; }
        { const int pr = ComboSel(m_Dlg, IDC_PM_PRESET); s.preset = pr == int(pm::AutoPreset::Smoothness) ? pm::AutoPreset::Smoothness : pm::AutoPreset::Visuals; }
        { const int q = ComboSel(m_Dlg, IDC_PM_FGQ); s.fgQuality = q <= 0 ? pm::FgQuality::Auto : pm::FgQuality(std::clamp(q - 1, 0, 2)); }
        s.fgMethod = pm::FgMethod(std::clamp(ComboSel(m_Dlg, IDC_PM_FGMETHOD), 0, int(pm::FgMethod::Vpl)));
        s.vrr = pm::VrrMode(std::clamp(ComboSel(m_Dlg, IDC_PM_VRR), 0, 2));
        {   // the combo's rows: Auto, RTX VSR, FSR, NIS, XeSS SR, Intel VSR, Anime (Upscaler::Anime = 7: index - 1 = PUSHCORE_SR_METHOD_PMML)
            const int sel = ComboSel(m_Dlg, IDC_PM_UPSCALER);
            s.upscaler = sel == 6 ? pm::Upscaler::Anime : pm::Upscaler(std::clamp(sel, 0, int(pm::Upscaler::IntelVsr)));
        }
        s.target = pm::UpscaleTarget(std::clamp(ComboSel(m_Dlg, IDC_PM_TARGET), 0, 3));
        s.strength = pm::CleanStrength(std::clamp(ComboSel(m_Dlg, IDC_PM_STRENGTH), 0, 2));
        pm::KeepNrExact(s, pm::LoadSettings());   // registry only: Custom's exact NrTone / NrStructure, while the strength is unchanged
        pm::KeepNrImported(s, m_nrImported);      // after an Import: PushFPS's exact values win, while the strength is the imported one
        { const int v = ComboSel(m_Dlg, IDC_PM_STYLE); s.vsrStyle = v <= 0 ? pm::VsrStyle::Auto : pm::VsrStyle(std::clamp(v - 1, 0, 2)); }
        s.deband = OnOffVal(ComboSel(m_Dlg, IDC_PM_DEBAND));
        s.grainRemoval = OnOffVal(ComboSel(m_Dlg, IDC_PM_GRAIN));
        s.debandStrength = pm::DebandStrength(std::clamp(ComboSel(m_Dlg, IDC_PM_DBSTR), 0, 2));
        s.subtitleHold = OnOffVal(ComboSel(m_Dlg, IDC_PM_SUBHOLD));
        s.hudLock = OnOffVal(ComboSel(m_Dlg, IDC_PM_HUDLOCK));
        s.animation = OnOffVal(ComboSel(m_Dlg, IDC_PM_ANIM));
        s.holdTransients = OnOffVal(ComboSel(m_Dlg, IDC_PM_FLASH));
        s.holdUnexplained = OnOffVal(ComboSel(m_Dlg, IDC_PM_POPIN));
        {
            const int v = ComboSel(m_Dlg, IDC_PM_ANIMMODE) - 1;   // -1 Auto
            const std::wstring show = pm::CurrentShow();
            if (show.empty()) s.animMode = v < 0 ? pm::kAuto : v;
            else pm::WriteShowDword(show, L"Choice", v);           // sticky for this show; the default stays as it is
        }
        s.frameLog = IsDlgButtonChecked(m_Dlg, IDC_PM_FRAMELOG) == BST_CHECKED;
        s.hdrLimit = IsDlgButtonChecked(m_Dlg, IDC_PM_HDRLIMIT) == BST_CHECKED;
        return s;
    }
    void ShowAdvanced(bool on)
    {
        m_advanced = on;
        if (!on) ScrollTo(0);   // back to the top before the section goes
        for (int id : { IDC_PM_ADV_GROUP, IDC_PM_FGQ_LBL, IDC_PM_FGQ, IDC_PM_TARGET_LBL, IDC_PM_TARGET, IDC_PM_STRENGTH_LBL, IDC_PM_STRENGTH, IDC_PM_FRAMELOG, IDC_PM_IMPORT_NOTE,
                        IDC_PM_STYLE_LBL, IDC_PM_STYLE, IDC_PM_DEBAND_LBL, IDC_PM_DEBAND, IDC_PM_DBSTR_LBL, IDC_PM_DBSTR, IDC_PM_GRAIN_LBL, IDC_PM_GRAIN, IDC_PM_DEBAND_NOW,
                        IDC_PM_FGMETHOD_LBL, IDC_PM_FGMETHOD, IDC_PM_VRR_LBL, IDC_PM_VRR, IDC_PM_UPSCALER_LBL, IDC_PM_UPSCALER, IDC_PM_CAPS_NOTE,
                        IDC_PM_HDRMETHOD_LBL, IDC_PM_HDRMETHOD, IDC_PM_HDRLIMIT, IDC_PM_DISPPEAK_LBL, IDC_PM_DISPPEAK,
                        IDC_PM_OSD_LBL, IDC_PM_OSD, IDC_PM_OSDDETAIL_LBL, IDC_PM_OSDDETAIL, IDC_PM_BATTERY_LBL, IDC_PM_BATTERY, IDC_PM_OSDCORNER_LBL, IDC_PM_OSDCORNER, IDC_PM_GSYNC_NOTE, IDC_PM_SUBHOLD_LBL, IDC_PM_SUBHOLD, IDC_PM_SUBHOLD_NOTE, IDC_PM_HUDLOCK_LBL, IDC_PM_HUDLOCK, IDC_PM_HUDLOCK_NOTE,
                        IDC_PM_ANIM_LBL, IDC_PM_ANIM, IDC_PM_ANIM_NOTE, IDC_PM_ANIMMODE_LBL, IDC_PM_ANIMMODE, IDC_PM_ANIMMODE_NOTE,
                        IDC_PM_FLASH_LBL, IDC_PM_FLASH, IDC_PM_FLASH_NOTE, IDC_PM_POPIN_LBL, IDC_PM_POPIN, IDC_PM_POPIN_NOTE })
            ShowWindow(GetDlgItem(m_Dlg, id), on ? SW_SHOW : SW_HIDE);
        ShowWindow(GetDlgItem(m_Dlg, IDC_PM_IMPORT), on && !m_pushFpsData.empty() ? SW_SHOW : SW_HIDE);
        ShowWindow(GetDlgItem(m_Dlg, IDC_PM_GSYNC), on && m_gsyncOffer ? SW_SHOW : SW_HIDE);
        SetDlgItemTextW(m_Dlg, IDC_PM_ADVANCED, on ? L"Hide advanced settings" : L"Show advanced settings");
        UpdateScroll();
    }
    static void SetIfChanged(HWND dlg, int id, const std::wstring& s)
    {
        wchar_t cur[4096] = {};
        GetDlgItemTextW(dlg, id, cur, 4096);
        if (s != cur) SetDlgItemTextW(dlg, id, s.c_str());
    }
    void Refresh()
    {
        const PageStatus st = PageSnapshot();
        // F-UI2: a "Now:" line that does not fit its space loses its explanations in brackets first ("Medium (High at
        // 5x would take ...)" -> "Medium"); the Status box keeps the full story. The rest is cut with an ellipsis.
        auto fit = [&](int id, std::wstring s) {
            HWND c = GetDlgItem(m_Dlg, id);
            if (!c || s.empty()) return s;
            RECT r; GetClientRect(c, &r);
            HDC dc = GetDC(c);
            HGDIOBJ old = SelectObject(dc, reinterpret_cast<HGDIOBJ>(SendMessageW(c, WM_GETFONT, 0, 0)));
            auto width = [&](const std::wstring& t) { SIZE z{}; GetTextExtentPoint32W(dc, t.c_str(), int(t.size()), &z); return z.cx; };
            while (width(s) > r.right) {
                size_t open = std::wstring::npos;
                for (const wchar_t* o : { L" (", L" [" }) { const size_t p = s.rfind(o); if (p != std::wstring::npos && (open == std::wstring::npos || p > open)) open = p; }
                if (open == std::wstring::npos) break;
                const wchar_t openCh = s[open + 1], closeCh = openCh == L'(' ? L')' : L']';
                int depth = 0; size_t end = std::wstring::npos;
                for (size_t i = open + 1; i < s.size(); ++i) {
                    if (s[i] == openCh) ++depth;
                    else if (s[i] == closeCh && --depth == 0) { end = i; break; }
                }
                s.erase(open, end == std::wstring::npos ? std::wstring::npos : end - open + 1);
            }
            SelectObject(dc, old);
            ReleaseDC(c, dc);
            return s;
        };
        auto now = [](const std::wstring& n) { return n.empty() ? std::wstring() : L"Now: " + n; };
        SetIfChanged(m_Dlg, IDC_PM_SMOOTH_NOW, fit(IDC_PM_SMOOTH_NOW, now(st.smoother)));
        SetIfChanged(m_Dlg, IDC_PM_SHARP_NOW, fit(IDC_PM_SHARP_NOW, now(st.sharper)));
        SetIfChanged(m_Dlg, IDC_PM_CLEAN_NOW, fit(IDC_PM_CLEAN_NOW, now(st.cleanUp)));
        SetIfChanged(m_Dlg, IDC_PM_HDR_NOW, fit(IDC_PM_HDR_NOW, now(st.sdrToHdr)));
        SetIfChanged(m_Dlg, IDC_PM_DEBAND_NOW, fit(IDC_PM_DEBAND_NOW, st.deband.empty() ? std::wstring() : L"Deband now: " + st.deband));
        SetIfChanged(m_Dlg, IDC_PM_STATUS, st.live.empty() ? st.state : st.state + L"\r\n" + st.live);
        RefreshCaps();
    }
    // Reads the installed PushFPS's saved chain session once (read-only, through pushcore with PushFPS's own store) and
    // maps it onto these settings; Apply keeps them.
    void Import()
    {
        Runtime rt = ResolveRuntime(ReadConfig());
        std::wstring err;
        const PushCoreApi* api = rt.error.empty() || FileExists(rt.corePath) ? LoadApi(rt, err) : nullptr;
        if (!api) { SetDlgItemTextW(m_Dlg, IDC_PM_IMPORT_NOTE, (L"Not imported: " + (err.empty() ? rt.error : err)).c_str()); return; }
        PushCoreSettings in = {};
        char eb[512] = {};
        if (api->importChainSession(m_pushFpsData.c_str(), &in, eb, sizeof(eb)) != PUSHCORE_OK) {
            SetDlgItemTextW(m_Dlg, IDC_PM_IMPORT_NOTE, (L"Not imported: " + Widen(eb)).c_str());
            return;
        }
        pm::Settings s = Read();
        s.smoother = in.multiplier >= 2 ? std::min(int(in.multiplier), pm::kMaxSmoother) : pm::kOff;
        s.sharper = !in.sr ? pm::kOff : in.srQuality >= 1 && in.srQuality <= 4 ? int(in.srQuality) : pm::kAuto;
        s.cleanUp = in.nr ? pm::kNrCustom : pm::kOff;
        s.sdrToHdr = in.videoHdr ? 1 : pm::kOff;
        s.fgQuality = pm::FgQuality(std::min(in.vfgQuality, 2u));
        s.target = in.srTarget == PUSHCORE_SR_TARGET_1440P ? pm::UpscaleTarget::P1440 : in.srTarget == PUSHCORE_SR_TARGET_5K ? pm::UpscaleTarget::K5 : pm::UpscaleTarget::K4;
        s.strength = pm::NearestStrength(in.nrTone, in.nrStructure);
        m_nrImported = {};
        if (in.nr) { m_nrImported = { true, s.strength, in.nrTone, in.nrStructure }; pm::KeepNrImported(s, m_nrImported); }   // PushFPS's exact look, not just the nearest preset
        s.vsrStyle = in.srFamily == PUSHCORE_SR_FAMILY_HIGH_BITRATE ? pm::VsrStyle::HighBitrate : in.srFamily == PUSHCORE_SR_FAMILY_STREAMING ? pm::VsrStyle::Streaming : pm::VsrStyle::Standard;
        m_loading = true; Show(s); m_loading = false;
        Dirty();
        SetDlgItemTextW(m_Dlg, IDC_PM_IMPORT_NOTE, L"Imported. Press Apply to keep them.");
        Log(std::format("property page: imported the PushFPS settings (multiplier {}, SR {} quality {}, Neural Rendering {}, video HDR {}); not saved until Apply",
            in.multiplier, in.sr, in.srQuality, in.nr, in.videoHdr));
    }
};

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
        for (size_t i = lines.size() > 200 ? lines.size() - 200 : 0; i < lines.size(); ++i) tail += Widen(lines[i]) + L"\r\n";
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
        const Config cfg = ReadConfig();
        const std::wstring base = pm::DataRootWin(LocalAppData());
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
        const bool have = GetFileAttributesW(pm::UpdaterPath(LocalAppData()).c_str()) != INVALID_FILE_ATTRIBUTES;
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
        if (msg == WM_TIMER && w == 77) { ShowUpdate(); return TRUE; }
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
            const bool ok = pm::LaunchUpdater(LocalAppData(), L"--check");
            SetDlgItemTextW(m_Dlg, IDC_AB_UPD_NOTE, ok ? L"Checking..." : L"The updater is not installed");
            if (ok) SetTimer(m_Dlg, 77, 3000, nullptr);
            return TRUE;
        }
        if (msg == WM_COMMAND && !m_loadingUpd && ((HIWORD(w) == BN_CLICKED && LOWORD(w) == IDC_AB_AUTOUPD) || (HIWORD(w) == CBN_SELCHANGE && LOWORD(w) == IDC_AB_CHANNEL))) {
            pm::WriteUpdatePrefs(IsDlgButtonChecked(m_Dlg, IDC_AB_AUTOUPD) == BST_CHECKED, ComboSel(m_Dlg, IDC_AB_CHANNEL) == 1 ? L"Beta" : L"Stable");
            // the updater's logon task exists only while automatic updates are on
            if (HIWORD(w) == BN_CLICKED && LOWORD(w) == IDC_AB_AUTOUPD) pm::LaunchUpdater(LocalAppData(), L"--sync-task");
            return TRUE;
        }
        if (msg == WM_COMMAND && HIWORD(w) == BN_CLICKED && LOWORD(w) == IDC_AB_OPENLOG) {
            ShellExecuteW(m_Dlg, L"open", LogDir().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return TRUE;
        }
        return CBasePropertyPage::OnReceiveMessage(hwnd, msg, w, l);
    }
};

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
    { PM_kFilterName_W L" page", &CLSID_PushMpcPage, CPushMpcPage::CreateInstance, nullptr, nullptr },
    { PM_kFilterName_W L" about page", &CLSID_PushMpcAboutPage, CPushMpcAboutPage::CreateInstance, nullptr, nullptr },
};
int g_cTemplates = 3;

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
    Guarded("RestoreNvProfile", 0, [] { std::wstring note; pm::NvGsyncRestore(&note); Log("RestoreNvProfile: " + Narrow(note)); return 0; });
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
