// sink_host: an OFFSCREEN DirectShow host for test runs of the build's filter on real files. It loads PushMpcFilter.ax from
// the given path (LoadLibrary + DllGetClassObject, no registration), builds clip -> (the system's splitter) -> LAV Video Decoder ->
// that filter -> a sink renderer of its own, and plays at the graph's clock for N seconds. The sink draws nothing and
// opens no window: its input pin offers what the filter's processed output needs from MPC Video Renderer
// (ID3D11DecoderConfiguration: the filter's own D3D11 device is accepted; the filter's own D3D11 sample allocator is
// used) and accepts the processed output formats only (Y416, Y410, ARGB32), so the filter cannot fall back to its
// pass-through without the run saying so. The decoder is LAV Video by rule (the players' own decoder), linked pin to pin, never the PC's merit
// order: Intelligent Connect put the Microsoft DTV-DVD decoder on H.264 here (STEPPER-20 R37); no LAV = the run does not play. Other source pins (audio, subtitles) are left unconnected: nothing is heard.
// The host writes the user setting Smoother only for --smoother (through the filter's own settings writer, into the run's root
// PUSHMPC_REG_ROOT only: refused without it); the filter writes its own values (HKCU\Software\PushMPC: Learned costs, Shows, Session):
// run it through routes/dshow/tools/sink_host_run.ps1, which exports that key before, applies test settings (-Set Smoother=Off)
// and afterwards deletes, re-imports and byte-compares it.
//
// Usage: sink_host <PushMpcFilter.ax> <clip> [seconds=15] [side trace file] [--start=<seconds>] [--slow=<n>] [--late=<from>:<to>:<ms>]
//        [--smoother=<s>:<k>] [--stop-on=<text>] [--reconnect=<in|out|both>] [--next=<clip>]
//   --late: from <from> to <to> s of stream time the sink holds each sample <ms> ms before it returns, so the filter's deliveries come
//   back late on purpose (a lateness that does not depend on the PC's load: the admission steps down, the upscaler step is asked)
//   --smoother=<s>:<k>: at <s> s of the run the Smoother setting becomes <k> (a live apply or a rebuild mid-run, as a user's change)
//   --stop-on=<text>: the run stops as soon as this process's filter log holds <text> (a graph torn down at that moment)
//   --reconnect=<in|out|both>: after that run the graph stops, those pins of the SAME filter instance are disconnected and connected again
//   (both: as for a next file), and it plays the clip once more from its start, as long as before; --next: that second time it plays this clip
//   --slow: the graph runs on a clock n times slower than real time, so a frame has n times the time before it is late (route-smoke.sh)
//   --start: seek the graph there (IMediaSeeking::SetPositions, absolute, stop untouched) while stopped, before Run; the
//   hr and the position read back are printed; a failed seek ends the run with exit 1 (it never plays from 0 silently).
//   side trace file: set as PUSHMPC_SIDE_TRACE for the filter (before it is loaded); use a fresh file per run. The host
//   then also writes <side trace file>.sink.csv: one line per sample the sink received, in order: start time (ms), whether
//   the sample answers IMediaSideData (1/0) and the pm::Fnv1a32 hashes of its HDR10+, Dolby Vision metadata and RPU bytes
//   ("-" = absent), so a check can tell the traced samples from the delivered ones (the trace is written before the
//   filter's late drops) and check the side data the renderer would get, independently of the filter's own trace lines.
// Test switches (environment): PUSHMPC_TEST_SPLIT_TAP=<csv>: an in-place tap between the source's video output and the decoder
//   writes start/stop (ms), discontinuity and sync point of every sample (the splitter's times, ahead of the decoder) and
//   counts samples before / after the host's Stop call and deliveries the downstream refused;
//   PUSHMPC_TEST_PTS_POISON=<n>: that tap sets sample n's start to kWild (the LOCK-R4b i2 value), stop = start + its duration
//   (the known answer for the filter's input-time check); PUSHMPC_TEST_SINK_PASS=1: the sink takes NV12/P010 instead of the
//   processed types, so the filter connects its pass-through (exit 2).
// Prints "result ..." with the samples the sink received and the counted filter log lines.
// Exit 0: played and the filter's processed path was connected; 2: played in pass-through; 1: did not play.
// Build: routes/dshow/CMakeLists.txt target sink_host (BaseClasses from the MPC Video Renderer source tree)
#include "../../../base/env.h"   // the one environment reader
#include <streams.h>
#include <d3d11.h>
#include <shlobj.h>
#include <ID3DVideoMemoryConfiguration.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include <initguid.h>               // defines the side data GUIDs of the next header in this file
#include <IMediaSideData.h>         // MPC Video Renderer's Include folder
#include "../../../logic/hdr/side_trace.h"
#include "../../../engine/include/pushmpc/pm_data_root.h"   // pm::DataPath, PM_kFilterName (names table)
#include "../src/PushMpcSettings.h"   // pm::UpdateSettings: --smoother writes through the filter's own settings writer

// BaseClasses' DLL entry code expects a factory table; this exe has none
CFactoryTemplate g_Templates[1] = {};
int g_cTemplates = 0;

namespace {

const CLSID kPushMpc = { 0x798D4EC3, 0xE59C, 0x4A4E, { 0xA2, 0xEE, 0xC8, 0x04, 0xAE, 0xAE, 0x04, 0xCC } };
// {6E7C1D3A-2B8F-4C55-9D61-3A0F5B2E7C11}: this sink's class id (not registered anywhere)
const CLSID kSink = { 0x6E7C1D3A, 0x2B8F, 0x4C55, { 0x9D, 0x61, 0x3A, 0x0F, 0x5B, 0x2E, 0x7C, 0x11 } };
const CLSID kLavVideo = { 0xEE30215D, 0x164F, 0x4A92, { 0xA4, 0xEB, 0x9D, 0x4C, 0x13, 0x39, 0x0F, 0x9F } };   // LAV Video Decoder
const GUID kY410 = { 0x30313459, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 } };
const GUID kY416 = { 0x36313459, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 } };

class CSink;

// the split tap (PUSHMPC_TEST_SPLIT_TAP / PUSHMPC_TEST_PTS_POISON): video only, any subtype, samples passed on untouched except poison
const CLSID kTap = { 0x6E7C1D3A, 0x2B8F, 0x4C55, { 0x9D, 0x61, 0x3A, 0x0F, 0x5B, 0x2E, 0x7C, 0x12 } };
constexpr REFERENCE_TIME kWild = 690000000000000;   // 6.9e10 ms in 100 ns
std::atomic<bool> g_stopping{ false };   // set by the host just before Stop: the tap counts the samples that still arrive
class CTap : public CTransInPlaceFilter {
public:
    CTap(HRESULT* phr, long poison) : CTransInPlaceFilter(L"PushMPC test tap", nullptr, kTap, phr, false), m_poison(poison) {}
    HRESULT CheckInputType(const CMediaType* mt) override { return *mt->Type() == MEDIATYPE_Video ? S_OK : VFW_E_TYPE_NOT_ACCEPTED; }
    HRESULT Receive(IMediaSample* s) override { const HRESULT hr = CTransInPlaceFilter::Receive(s); if (hr != S_OK) ++m_refused; return hr; }
    HRESULT Transform(IMediaSample* s) override
    {
        Row r{ ++m_n };
        REFERENCE_TIME t0 = 0, t1 = 0;
        const HRESULT hr = s->GetTime(&t0, &t1);
        if (m_n == m_poison && SUCCEEDED(hr)) { t1 = kWild + (hr == S_OK ? t1 - t0 : 0); t0 = kWild; s->SetTime(&t0, hr == S_OK ? &t1 : nullptr); r.poisoned = true; }
        r.timed = SUCCEEDED(hr); r.stopped = hr == S_OK; r.t0 = t0; r.t1 = t1;
        r.disc = s->IsDiscontinuity() == S_OK; r.sync = s->IsSyncPoint() == S_OK;
        if (g_stopping) ++m_after; else if (r.timed) m_lastBefore = t0;
        m_rows.push_back(r);   // streaming thread only; read after Stop
        return S_OK;
    }
    void Write(const wchar_t* path) const
    {
        FILE* f = _wfopen(path, L"w");
        if (!f) return;
        std::fprintf(f, "n,start_ms,stop_ms,disc,sync,poisoned\n");
        for (const Row& r : m_rows) {
            if (r.timed) std::fprintf(f, "%ld,%.3f,", r.n, r.t0 / 1e4); else std::fprintf(f, "%ld,-,", r.n);
            if (r.stopped) std::fprintf(f, "%.3f,", r.t1 / 1e4); else std::fprintf(f, "-,");
            std::fprintf(f, "%d,%d,%d\n", r.disc, r.sync, r.poisoned);
        }
        std::fclose(f);
        std::printf("split tap: %ld samples, %ld before Stop (last time %.3f ms), %ld after; %ld refused downstream -> %ls\n",
                    m_n, m_n - m_after, m_lastBefore / 1e4, m_after, m_refused, path);
    }
private:
    struct Row { long n = 0; bool timed = false, stopped = false, disc = false, sync = false, poisoned = false; REFERENCE_TIME t0 = 0, t1 = 0; };
    std::vector<Row> m_rows;
    long m_n = 0, m_poison = 0, m_after = 0, m_refused = 0;
    REFERENCE_TIME m_lastBefore = 0;
};

class CSinkPin : public CRendererInputPin, public ID3D11DecoderConfiguration {
public:
    CSinkPin(CBaseRenderer* r, HRESULT* phr) : CRendererInputPin(r, phr, L"In") {}
    ~CSinkPin() { if (m_dev) m_dev->Release(); }
    DECLARE_IUNKNOWN
    STDMETHODIMP NonDelegatingQueryInterface(REFIID riid, void** ppv) override
    {
        if (riid == __uuidof(ID3D11DecoderConfiguration)) return GetInterface(static_cast<ID3D11DecoderConfiguration*>(this), ppv);
        return CRendererInputPin::NonDelegatingQueryInterface(riid, ppv);
    }
    // the filter brings its own allocator (D3D11 samples)
    STDMETHODIMP GetAllocator(IMemAllocator** pp) override { if (pp) *pp = nullptr; return VFW_E_NO_ALLOCATOR; }
    HRESULT STDMETHODCALLTYPE ActivateD3D11Decoding(ID3D11Device* dev, ID3D11DeviceContext*, HANDLE, UINT) override
    {
        if (!dev) return E_POINTER;
        dev->AddRef();
        if (m_dev) m_dev->Release();
        m_dev = dev;
        ++activations;
        return S_OK;
    }
    UINT STDMETHODCALLTYPE GetD3D11AdapterIndex() override { return 0; }
    int activations = 0;
private:
    ID3D11Device* m_dev = nullptr;
};

// the graph's clock for --slow=<n>
class CSlowClock : public CBaseReferenceClock {
public:
    CSlowClock(HRESULT* phr, int n) : CBaseReferenceClock(L"PushMPC slow clock", nullptr, phr), m_n(n) {}
    REFERENCE_TIME GetPrivateTime() override { return CBaseReferenceClock::GetPrivateTime() / m_n; }
private:
    const int m_n;
};

class CSink : public CBaseRenderer {
public:
    explicit CSink(HRESULT* phr) : CBaseRenderer(kSink, L"PushMPC test sink", nullptr, phr) {}
    CBasePin* GetPin(int n) override
    {
        CAutoLock lk(&m_ObjectCreationLock);
        if (n != 0) return nullptr;
        if (!m_pInputPin) {
            HRESULT hr = NOERROR;
            auto* p = new CSinkPin(this, &hr);
            if (FAILED(hr)) { delete p; return nullptr; }
            m_pInputPin = p;
            pin = p;
        }
        return m_pInputPin;
    }
    HRESULT CheckMediaType(const CMediaType* mt) override
    {
        ++typeChecks;
        if (*mt->Type() != MEDIATYPE_Video) return VFW_E_TYPE_NOT_ACCEPTED;
        const GUID& s = *mt->Subtype();
        static const bool pass = pm_wenv(L"PUSHMPC_TEST_SINK_PASS") != nullptr;   // the pass-through leg: the source formats only
        static const GUID kP010 = { 0x30313050, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 } };
        if (pass ? (s == MEDIASUBTYPE_NV12 || s == kP010) : (s == kY416 || s == kY410 || s == MEDIASUBTYPE_ARGB32)) { lastSubtype = s; return S_OK; }
        ++refused;
        return VFW_E_TYPE_NOT_ACCEPTED;
    }
    // one delivered sample: start time and the side data it carries, hashed like the filter's trace (pm::Fnv1a32 over the
    // GetSideData bytes); sideIf = the sample answered QI IMediaSideData (false: no interface, so every hash is absent)
    struct Delivered {
        REFERENCE_TIME t = INT64_MIN;
        bool sideIf = false, h10p = false, dovi = false, rpu = false;
        uint32_t h10pHash = 0, doviHash = 0, rpuHash = 0;
    };
    // draws nothing; keeps the start time and side data hashes (written after Stop, no file I/O here; the side data
    // pointers are only valid during this call, so they are hashed here)
    HRESULT DoRenderSample(IMediaSample* s) override
    {
        Delivered d;
        REFERENCE_TIME t0 = 0, t1 = 0;
        if (s && SUCCEEDED(s->GetTime(&t0, &t1))) d.t = t0;
        IMediaSideData* sd = nullptr;
        if (s && SUCCEEDED(s->QueryInterface(__uuidof(IMediaSideData), reinterpret_cast<void**>(&sd))) && sd) {
            d.sideIf = true;
            auto hash = [sd](const GUID& g, bool& on, uint32_t& h) {
                const BYTE* p = nullptr; size_t n = 0;
                if (SUCCEEDED(sd->GetSideData(g, &p, &n)) && p && n) { on = true; h = pm::Fnv1a32(p, n); }
            };
            hash(IID_MediaSideDataHDR10Plus, d.h10p, d.h10pHash);
            hash(IID_MediaSideDataDOVIMetadataV2, d.dovi, d.doviHash);
            hash(IID_MediaSideDataDOVIRPU, d.rpu, d.rpuHash);
            sd->Release();
        }
        { std::lock_guard<std::mutex> l(m_ptsLock); pts.push_back(d); }
        if (d.t >= lateFrom && d.t < lateTo) Sleep(lateMs);   // --late
        ++rendered;
        return S_OK;
    }
    std::vector<Delivered> TakePts() { std::lock_guard<std::mutex> l(m_ptsLock); return std::move(pts); }
    std::atomic<long> rendered{ 0 };
    std::vector<Delivered> pts;
    std::mutex m_ptsLock;
    long typeChecks = 0, refused = 0;
    REFERENCE_TIME lateFrom = 0, lateTo = 0; DWORD lateMs = 0;
    GUID lastSubtype = GUID_NULL;
    CSinkPin* pin = nullptr;
};

template <class T> struct Com {
    T* p = nullptr;
    ~Com() { if (p) p->Release(); }
    T** operator&() { return &p; }
    T* operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
};

IPin* FindPin(IBaseFilter* f, PIN_DIRECTION want)
{
    Com<IEnumPins> e;
    if (FAILED(f->EnumPins(&e))) return nullptr;
    IPin* pin = nullptr;
    while (e->Next(1, &pin, nullptr) == S_OK) {
        PIN_DIRECTION d; pin->QueryDirection(&d);
        Com<IPin> peer;
        if (d == want && FAILED(pin->ConnectedTo(&peer))) return pin;
        pin->Release();
    }
    return nullptr;
}

// this process's filter log: <data root>\logs\filter-<date>-<time>-<pid>.log
std::wstring FilterLog()
{
    const std::wstring dir = pm::DataPath(L"logs\\");
    if (dir.empty()) return dir;
    WIN32_FIND_DATAW fd{};
    const std::wstring pat = dir + L"filter-2*-" + std::to_wstring(GetCurrentProcessId()) + L".log";
    HANDLE h = FindFirstFileW(pat.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return std::wstring();
    FindClose(h);
    return dir + fd.cFileName;
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    // the named switches may stand anywhere; they are taken out before the positional arguments are read
    double startSec = 0, late[3] = {}, smoothAt = 0; int slow = 1, smoothK = 0; std::string stopOn; std::wstring reconnect, next;
    {
        int w = 1;
        for (int r = 1; r < argc; ++r) {
            if (std::wcsncmp(argv[r], L"--start=", 8) == 0) { startSec = std::clamp(_wtof(argv[r] + 8), 0.0, 86400.0); continue; }
            if (std::wcsncmp(argv[r], L"--late=", 7) == 0) { swscanf_s(argv[r] + 7, L"%lf:%lf:%lf", &late[0], &late[1], &late[2]); continue; }
            if (std::wcsncmp(argv[r], L"--slow=", 7) == 0) { slow = std::clamp(_wtoi(argv[r] + 7), 1, 100); continue; }
            if (std::wcsncmp(argv[r], L"--smoother=", 11) == 0) { wchar_t* e = nullptr; smoothAt = std::wcstod(argv[r] + 11, &e); smoothK = *e == L':' ? _wtoi(e + 1) : 0; continue; }
            if (std::wcsncmp(argv[r], L"--reconnect=", 12) == 0) { reconnect = argv[r] + 12; continue; }
            if (std::wcsncmp(argv[r], L"--next=", 7) == 0) { next = argv[r] + 7; continue; }
            if (std::wcsncmp(argv[r], L"--stop-on=", 10) == 0) { for (const wchar_t* c = argv[r] + 10; *c; ++c) stopOn += char(*c); continue; }
            argv[w++] = argv[r];
        }
        argc = w;
    }
    if (smoothK && !pm_env(PM_REG_ROOT_ENV)) { std::printf("result played=0 state=--smoother without " PM_REG_ROOT_ENV " (it never writes the user's key)\n"); return 1; }
    if (argc < 3) { std::fwprintf(stderr, L"usage: sink_host <PushMpcFilter.ax> <clip> [seconds=15] [side trace file] [--start=<seconds>] [--slow=<n>] [--late=<from>:<to>:<ms>]\n"); return 1; }
    const std::wstring ax = argv[1], clip = argv[2];
    const int seconds = argc > 3 ? std::clamp(_wtoi(argv[3]), 1, 600) : 15;
    if (argc > 4) SetEnvironmentVariableW(L"PUSHMPC_SIDE_TRACE", argv[4]);   // before the filter (static CRT) is loaded
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;
    std::string state = "start";
    bool played = false;
    long rendered = 0, typeChecks = 0, refused = 0, activations = 0;
    GUID subtype = GUID_NULL;
    {
        HMODULE mod = LoadLibraryExW(ax.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        auto getObj = mod ? reinterpret_cast<HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, void**)>(GetProcAddress(mod, "DllGetClassObject")) : nullptr;
        if (!getObj) { std::printf("result played=0 state=cannot load %ls (error %lu)\n", ax.c_str(), GetLastError()); CoUninitialize(); return 1; }

        HRESULT shr = S_OK;
        CSink* sink = new CSink(&shr);
        sink->AddRef();
        sink->lateFrom = REFERENCE_TIME(late[0] * 1e7); sink->lateTo = REFERENCE_TIME(late[1] * 1e7); sink->lateMs = DWORD(std::clamp(late[2], 0.0, 1000.0));
        const wchar_t* tapCsv = pm_wenv(L"PUSHMPC_TEST_SPLIT_TAP");
        const long poison = pm_wenv(L"PUSHMPC_TEST_PTS_POISON") ? _wtol(pm_wenv(L"PUSHMPC_TEST_PTS_POISON")) : 0;
        CTap* tap = (tapCsv || poison > 0) ? new CTap(&shr, poison) : nullptr;
        if (tap) tap->AddRef();
        Com<IGraphBuilder> graph; Com<IBaseFilter> source, pm, dec; Com<IClassFactory> cf;
        auto step = [&](HRESULT hr, const char* what) { if (FAILED(hr)) { char b[160]; std::snprintf(b, sizeof(b), "%s failed 0x%08lX", what, hr); state = b; } return SUCCEEDED(hr); };
        bool ok = step(shr, "sink")
               && step(CoCreateInstance(CLSID_FilterGraph, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&graph)), "FilterGraph")
               && step(getObj(kPushMpc, IID_IClassFactory, reinterpret_cast<void**>(&cf)), "DllGetClassObject (the build's filter)")
               && step(cf->CreateInstance(nullptr, IID_IBaseFilter, reinterpret_cast<void**>(&pm)), "CreateInstance " PM_kFilterName)
               && step(graph->AddFilter(pm.p, PM_kFilterName_W),"AddFilter PushMPC")
               && step(graph->AddFilter(sink, L"PushMPC test sink"), "AddFilter sink")
               && step(CoCreateInstance(kLavVideo, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dec)), "LAV Video Decoder")
               && step(graph->AddFilter(dec.p, L"LAV Video Decoder"), "AddFilter LAV Video Decoder")
               && (!tap || step(graph->AddFilter(tap, L"PushMPC test tap"), "AddFilter tap"));
        Com<IPin> pmIn, pmOut, decIn, decOut;
        if (ok) { pmIn.p = FindPin(pm.p, PINDIR_INPUT); decIn.p = FindPin(dec.p, PINDIR_INPUT); decOut.p = FindPin(dec.p, PINDIR_OUTPUT); ok = pmIn.p && decIn.p && decOut.p; if (!ok) state = "no filter or decoder pin"; }
        auto link = [&](const std::wstring& file) {   // the file's video -> the tap, if any -> the decoder; the file before it goes
            if (source) { graph->RemoveFilter(source.p); source.p->Release(); source.p = nullptr; }
            if (!step(graph->AddSourceFilter(file.c_str(), L"source", &source), "AddSourceFilter")) return false;
            bool linked = false;
            Com<IEnumPins> e;
            if (SUCCEEDED(source->EnumPins(&e))) {
                IPin* pin = nullptr;
                while (e->Next(1, &pin, nullptr) == S_OK) {
                    PIN_DIRECTION d; pin->QueryDirection(&d);
                    if (d == PINDIR_OUTPUT && !linked && SUCCEEDED(graph->ConnectDirect(pin, tap ? tap->GetPin(0) : decIn.p, nullptr))) linked = true;
                    pin->Release();   // other pins stay unconnected (no audio)
                }
            }
            if (!linked) state = "no source pin connects to the decoder";
            return linked;
        };
        ok = ok && link(clip) && (!tap || step(graph->ConnectDirect(tap->GetPin(1), decIn.p, nullptr), "tap -> decoder"))   // the decoder goes after the tap
                && step(graph->ConnectDirect(decOut.p, pmIn.p, nullptr), "LAV Video Decoder -> filter");
        if (ok) {
            pmOut.p = FindPin(pm.p, PINDIR_OUTPUT);
            ok = pmOut && step(graph->ConnectDirect(pmOut.p, sink->GetPin(0), nullptr), "filter -> sink");
        }
        auto seek = [&] {   // while stopped, before Run; a failed seek ends the run (never plays from 0 silently)
            Com<IMediaSeeking> ms;
            bool ok = step(graph->QueryInterface(IID_PPV_ARGS(&ms)), "IMediaSeeking");
            if (ok) {
                LONGLONG pos = LONGLONG(startSec * 1e7 + 0.5);
                const HRESULT hr = ms->SetPositions(&pos, AM_SEEKING_AbsolutePositioning, nullptr, AM_SEEKING_NoPositioning);
                LONGLONG got = -1; const HRESULT gr = ms->GetCurrentPosition(&got);
                std::printf("start: SetPositions %.3f s -> 0x%08lX; position read back %.3f s (0x%08lX)\n", startSec, hr, got / 1e7, gr);
                ok = step(hr, "SetPositions (start)");
            }
            return ok;
        };
        if (ok && startSec > 0) ok = seek();
        Com<IReferenceClock> clock; Com<IMediaFilter> mf;
        if (ok && slow > 1) {
            auto* c = new CSlowClock(&shr, slow); c->AddRef(); clock.p = c;
            ok = step(shr, "slow clock") && step(graph->QueryInterface(IID_PPV_ARGS(&mf)), "IMediaFilter") && step(mf->SetSyncSource(clock.p), "SetSyncSource");
        }
        Com<IMediaControl> mc; Com<IMediaEvent> me;
        if (ok) ok = step(graph->QueryInterface(IID_PPV_ARGS(&mc)), "IMediaControl");
        if (ok) graph->QueryInterface(IID_PPV_ARGS(&me));
        auto play = [&] {
            if (!step(mc->Run(), "Run")) return false;
            g_stopping = false;
            played = true; state = "played";
            const ULONGLONG t0 = GetTickCount64(), end = t0 + ULONGLONG(seconds) * 1000;
            while (GetTickCount64() < end) {
                if (smoothK && GetTickCount64() - t0 >= ULONGLONG(smoothAt * 1000)) {   // --smoother: once, as a user's change
                    const pm::StoreSave sv = pm::UpdateSettings([&](pm::Settings& s) { s.smoother = smoothK; });
                    std::printf("smoother: %d at %.1f s (saved %d)\n", smoothK, (GetTickCount64() - t0) / 1000.0, int(sv)); smoothK = 0;
                }
                if (!stopOn.empty()) {   // --stop-on: the filter log holds the text: stop now
                    std::ifstream f(FilterLog()); const std::string all((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
                    if (all.find(stopOn) != std::string::npos) { std::printf("stop-on: \"%s\" at %.1f s\n", stopOn.c_str(), (GetTickCount64() - t0) / 1000.0); break; }
                }
                MSG msg; while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
                if (me) { long ev = 0; LONG_PTR a = 0, b = 0; while (me->GetEvent(&ev, &a, &b, 0) == S_OK) { me->FreeEventParams(ev, a, b); if (ev == EC_ERRORABORT) state = "error abort"; else if (ev == EC_COMPLETE) state = "played to the end"; } }
                Sleep(20);
            }
            const ULONGLONG s0 = GetTickCount64();
            g_stopping = true;
            mc->Stop();
            std::printf("stop took %llu ms\n", GetTickCount64() - s0);
            return true;
        };
        ok = ok && play();
        if (ok && !reconnect.empty()) {
            std::printf("reconnect %ls: %ld samples delivered before it\n", reconnect.c_str(), long(sink->rendered));
            const bool in = reconnect != L"out", out = reconnect != L"in";
            if (in) { graph->Disconnect(decOut.p); graph->Disconnect(pmIn.p); }
            if (out) { graph->Disconnect(pmOut.p); graph->Disconnect(sink->GetPin(0)); }
            ok = (next.empty() || link(next)) && (!in || step(graph->ConnectDirect(decOut.p, pmIn.p, nullptr), "LAV Video Decoder -> filter, again"))
              && (!out || step(graph->ConnectDirect(pmOut.p, sink->GetPin(0), nullptr), "filter -> sink, again")) && seek() && play();
            if (!ok) played = false;
        }
        rendered = sink->rendered; typeChecks = sink->typeChecks; refused = sink->refused; subtype = sink->lastSubtype;
        activations = sink->pin ? sink->pin->activations : 0;
        if (argc > 4) {
            const std::vector<CSink::Delivered> pts = sink->TakePts();
            if (FILE* f = _wfopen((std::wstring(argv[4]) + L".sink.csv").c_str(), L"w")) {
                std::fprintf(f, "pts_ms,side_if,h10p,dovi,rpu\n");
                auto hx = [](bool on, uint32_t h) { char b[16]; if (on) std::snprintf(b, sizeof b, "%08x", h); else std::snprintf(b, sizeof b, "-"); return std::string(b); };
                for (const CSink::Delivered& d : pts) {
                    if (d.t == INT64_MIN) std::fprintf(f, "-,"); else std::fprintf(f, "%.3f,", d.t / 1e4);
                    std::fprintf(f, "%d,%s,%s,%s\n", d.sideIf ? 1 : 0, hx(d.h10p, d.h10pHash).c_str(), hx(d.dovi, d.doviHash).c_str(), hx(d.rpu, d.rpuHash).c_str());
                }
                std::fclose(f);
                std::printf("delivered list: %zu samples -> %ls.sink.csv\n", pts.size(), argv[4]);
            }
        }
        if (tap && tapCsv) tap->Write(tapCsv);
        if (graph) { graph->RemoveFilter(sink); if (tap) graph->RemoveFilter(tap); }
        sink->Release();
        if (tap) tap->Release();
    }   // graph and filter released here
    const std::wstring log = FilterLog();
    std::map<std::string, int> count;
    const char* keys[] = { "ActivateD3D11Decoding(", "D3D11 samples", "processed type refused", "pass-through", "opening pushcore",
                           "runtime fallback: ", "device lost (" };
    if (!log.empty()) {
        std::ifstream f(log);
        for (std::string line; std::getline(f, line);) {
            bool shown = false;
            for (const char* k : keys) if (line.find(k) != std::string::npos) { ++count[k]; if (!shown && count[k] <= 3) { std::printf("  log: %s\n", line.substr(0, 300).c_str()); shown = true; } }
        }
    }
    wchar_t g[64] = L"-"; StringFromGUID2(subtype, g, 64);
    std::printf("result played=%d state=%s rendered=%ld activations=%ld typechecks=%ld refused=%ld subtype=%ls log=%ls", played ? 1 : 0, state.c_str(),
                rendered, activations, typeChecks, refused, g, log.empty() ? L"(not found)" : log.c_str());
    for (const char* k : keys) std::printf(" [%s]=%d", k, count[k]);
    std::printf("\n");
    CoUninitialize();
    if (!played || state == "error abort") return 1;
    return activations > 0 ? 0 : 2;
}
