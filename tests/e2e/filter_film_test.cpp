// filter_film_test: the built filter in a DirectShow graph of its own, on the stub core, with a film that is made here: each picture is one gray that tells which one it is, so what
// the renderer gets is checked picture by picture (sink.h: nothing is drawn, no window opens). What it asks: whatever becomes of the core or of the graphics device, the film goes on
// with its own pictures after a few seconds, seeking, stopping and closing work, the status text says why, and the film ends.
//   filter_film_test <PushMpcFilter.ax> <folder of the stub pushcore.dll> <scratch folder> [--only <part of a row's name>]
// Every row is a process of its own (a call that stands does so for its whole process) under a clock of this test's: one that is cut stands, and the last step it said is where. Several run
// side by side, since they mostly wait. Needs a graphics card by the filter's own rule (HasHardwareAdapter); without one nothing ran, and it says so.
// The device that goes is a real one: Direct3D 11 on a software Direct3D 12 device that is removed by its own call, so no graphics card is reset and none but this process has it.
#include "../../base/env.h"
#include <streams.h>
#include <d3d11_4.h>
#include <d3d11on12.h>
#include <d3d12.h>
#include <dvdmedia.h>
#include <dxgi1_6.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <intrin.h>
#include <future>
#include <string>
#include <vector>
#include <wrl/client.h>
#include <initguid.h>               // defines the side data GUIDs of the next header in this file
#include <IMediaSideData.h>
#include "../../routes/dshow/tools/sink.h"
#include "../../platform/store/registry.h"
#include "../../logic/auto/step/patience.h"   // the bound
#include "../../platform/core/change_over.h"   // kOpenBoundMs
#include "../support/live_seen.h"

CFactoryTemplate g_Templates[1] = {};
int g_cTemplates = 0;

namespace {

using Microsoft::WRL::ComPtr;
constexpr REFERENCE_TIME kStep = 416667; constexpr int kFps = 24; constexpr LONG kW = 320, kH = 192;
constexpr int kGrays = 37;                                                       // no two pictures near each other have the same one
double GrayOf(int64_t picture) { return 20.0 + 5.0 * double(picture % kGrays * 11 % kGrays); }   // 0 to 255, as the renderer gets it
double Now() { return double(GetTickCount64()) / 1000; }

int g_bad = 0; double g_from = Now();
void Step(const std::string& what) { std::printf("  %6.2f  %s\n", Now() - g_from, what.c_str()); std::fflush(stdout); }
void Check(bool ok, const std::string& what) { if (!ok) ++g_bad; Step((ok ? "ok: " : "FAIL: ") + what); }
template <class... A> std::string F(const char* f, A... a) { char b[512]; std::snprintf(b, sizeof b, f, a...); return b; }
template <class Ok> bool Until(double s, Ok&& ok) { for (const double t = Now(); Now() - t < s; Sleep(5)) if (ok()) return true; return ok(); }
void Stands(const char* call) { SetEnvironmentVariableA("PUSHCORE_STUB_STANDS", call); }
std::string Log() { std::ifstream f(FilterLog(), std::ios::binary); return { std::istreambuf_iterator<char>(f), {} }; }
bool Said(const char* words) { return Log().find(words) != std::string::npos; }

// ------------------------------------------------------------------------------------------------ the film
int g_ahead = 0;   // so many pictures ahead the decoder is at most, one that just keeps up; 0: as fast as they are taken
class CFilmPin : public CSourceStream, public CSourceSeeking {
public:
    CFilmPin(HRESULT* hr, CSource* f, int64_t pictures) : CSourceStream(L"film", hr, f, L"Out"), CSourceSeeking(L"film's place", static_cast<IPin*>(this), hr, &m_place), m_pictures(pictures)
    {
        m_rtDuration = m_rtStop = pictures * kStep;
    }
    STDMETHODIMP QueryInterface(REFIID id, void** to) override { return CSourceStream::GetOwner()->QueryInterface(id, to); }
    STDMETHODIMP_(ULONG) AddRef() override { return CSourceStream::GetOwner()->AddRef(); }
    STDMETHODIMP_(ULONG) Release() override { return CSourceStream::GetOwner()->Release(); }
    STDMETHODIMP NonDelegatingQueryInterface(REFIID id, void** to) override { return id == IID_IMediaSeeking ? CSourceSeeking::NonDelegatingQueryInterface(id, to) : CSourceStream::NonDelegatingQueryInterface(id, to); }
    HRESULT GetMediaType(CMediaType* mt) override
    {
        auto* v = reinterpret_cast<VIDEOINFOHEADER2*>(mt->AllocFormatBuffer(sizeof(VIDEOINFOHEADER2))); if (!v) return E_OUTOFMEMORY; ZeroMemory(v, sizeof *v);
        v->rcSource = v->rcTarget = { 0, 0, kW, kH }; v->AvgTimePerFrame = kStep; v->dwPictAspectRatioX = 5; v->dwPictAspectRatioY = 3;
        v->bmiHeader = { sizeof(BITMAPINFOHEADER), kW, kH, 1, 12, MAKEFOURCC('N', 'V', '1', '2'), DWORD(kW * kH * 3 / 2) };
        mt->SetType(&MEDIATYPE_Video); mt->SetSubtype(&MEDIASUBTYPE_NV12); mt->SetFormatType(&FORMAT_VideoInfo2); mt->SetTemporalCompression(FALSE); mt->SetSampleSize(v->bmiHeader.biSizeImage);
        return S_OK;
    }
    HRESULT DecideBufferSize(IMemAllocator* a, ALLOCATOR_PROPERTIES* p) override { p->cBuffers = 4; p->cbBuffer = kW * kH * 3 / 2; ALLOCATOR_PROPERTIES got; return a->SetProperties(p, &got); }
    HRESULT OnThreadStartPlay() override { m_first = true; return DeliverNewSegment(m_at * kStep, m_pictures * kStep, 1.0); }
    HRESULT FillBuffer(IMediaSample* s) override
    {
        if (m_at + m_given >= m_pictures) return S_FALSE;
        if (!m_given) m_from = Now(); if (g_ahead) while (Now() < m_from + double(m_given - g_ahead) / kFps) Sleep(1);
        BYTE* p = nullptr; s->GetPointer(&p); std::memset(p, int(16 + GrayOf(m_at + m_given) * 219 / 255 + 0.5), size_t(kW) * kH); std::memset(p + size_t(kW) * kH, 128, size_t(kW) * kH / 2);
        REFERENCE_TIME a = m_given * kStep, b = a + kStep; s->SetTime(&a, &b); s->SetSyncPoint(TRUE); s->SetDiscontinuity(std::exchange(m_first, false)); s->SetActualDataLength(kW * kH * 3 / 2); ++m_given;
        return S_OK;
    }
protected:
    HRESULT ChangeStart() override
    {
        if (!ThreadExists()) { m_at = (m_rtStart + kStep / 2) / kStep; m_given = 0; return S_OK; }
        DeliverBeginFlush(); Stop(); DeliverEndFlush();
        m_at = (m_rtStart + kStep / 2) / kStep; m_given = 0; Run(); return S_OK;
    }
    HRESULT OnThreadCreate() override { m_given = 0; return S_OK; }
    HRESULT ChangeStop() override { return S_OK; }
    HRESULT ChangeRate() override { return S_OK; }
private:
    CCritSec m_place; const int64_t m_pictures; int64_t m_at = 0, m_given = 0; double m_from = 0; bool m_first = true;
};
class CFilm : public CSource { public: CFilm(HRESULT* hr, int64_t pictures) : CSource(L"film", nullptr, CLSID_NULL) { new CFilmPin(hr, this, pictures); } };

// what the renderer got: when, the picture's own time in the film, and its gray
struct Got { double s; int64_t at; double gray; bool Own() const { const int64_t r = at % kStep; return r < 50 || r > kStep - 50; } int64_t Picture() const { return (at + kStep / 2) / kStep; } };
class CShown : public CSink {
public:
    explicit CShown(HRESULT* hr) : CSink(hr) {}
    HRESULT DoRenderSample(IMediaSample* s) override
    {
        REFERENCE_TIME a = 0, b = 0; s->GetTime(&a, &b);
        Got g{ Now(), a + pin->CurrentStartTime(), Gray(s) };
        const std::lock_guard<std::mutex> lk(m_lock); m_got.push_back(g); return S_OK;
    }
    std::vector<Got> All() { const std::lock_guard<std::mutex> lk(m_lock); return m_got; }
    size_t Count() { const std::lock_guard<std::mutex> lk(m_lock); return m_got.size(); }
private:
    double Gray(IMediaSample* s)   // the middle of it; -1: not to be read
    {
        ComPtr<IMediaSampleD3D11> d; ComPtr<ID3D11Texture2D> t; UINT slice = 0; if (FAILED(s->QueryInterface(IID_PPV_ARGS(&d))) || FAILED(d->GetD3D11Texture(0, &t, &slice))) return -1;
        ComPtr<ID3D11Device> dev; t->GetDevice(&dev); ComPtr<ID3D11DeviceContext> x; dev->GetImmediateContext(&x); D3D11_TEXTURE2D_DESC td; t->GetDesc(&td);
        D3D11_TEXTURE2D_DESC sd{ 1, 1, 1, 1, td.Format, { 1, 0 }, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0 }; ComPtr<ID3D11Texture2D> st; if (FAILED(dev->CreateTexture2D(&sd, nullptr, &st))) return -1;
        const D3D11_BOX one{ td.Width / 2, td.Height / 2, 0, td.Width / 2 + 1, td.Height / 2 + 1, 1 }; x->CopySubresourceRegion(st.Get(), 0, 0, 0, 0, t.Get(), slice, &one);
        D3D11_MAPPED_SUBRESOURCE m{}; if (FAILED(x->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) return -1; const double g = static_cast<const BYTE*>(m.pData)[1]; x->Unmap(st.Get(), 0); return g;
    }
    std::mutex m_lock; std::vector<Got> m_got;
};

// ------------------------------------------------------------------------------------------------ the graph
std::wstring g_ax; HMODULE g_mod = nullptr;
struct Player {
    ComPtr<IGraphBuilder> graph; ComPtr<IMediaControl> mc; ComPtr<IMediaEvent> me; ComPtr<IMediaSeeking> ms; ComPtr<IBaseFilter> film, pm; CShown* sink = nullptr; bool ok = false, aborted = false, ended = false;
    explicit Player(double seconds = 600)
    {
        HRESULT hr = S_OK; if (!g_mod) g_mod = LoadLibraryExW(g_ax.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        const auto get = g_mod ? reinterpret_cast<HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, void**)>(GetProcAddress(g_mod, "DllGetClassObject")) : nullptr; if (!get) { Step("the filter does not load"); return; }
        ComPtr<IClassFactory> cf; get(kPushMpc, IID_PPV_ARGS(&cf)); if (!cf || FAILED(cf->CreateInstance(nullptr, IID_PPV_ARGS(&pm)))) { Step("no filter"); return; }
        sink = new CShown(&hr); sink->AddRef(); film = new CFilm(&hr, int64_t(seconds * kFps));
        if (FAILED(CoCreateInstance(CLSID_FilterGraph, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&graph)))) { Step("no graph"); return; }
        graph->AddFilter(film.Get(), L"film"); graph->AddFilter(pm.Get(), L"filter"); graph->AddFilter(sink, L"sink");
        const auto link = [&](IBaseFilter* a, IBaseFilter* b) { Com<IPin> o, i; o.p = FindPin(a, PINDIR_OUTPUT); i.p = FindPin(b, PINDIR_INPUT); return o && i && SUCCEEDED(graph->ConnectDirect(o.p, i.p, nullptr)); };
        ok = link(film.Get(), pm.Get()) && link(pm.Get(), sink) && sink->pin->activations > 0; graph.As(&mc); graph.As(&me); graph.As(&ms); if (!ok) Step("the graph does not connect on the processed way");
    }
    ~Player() { Close(); }
    void Events() { long e = 0; LONG_PTR a = 0, b = 0; while (me && me->GetEvent(&e, &a, &b, 0) == S_OK) { me->FreeEventParams(e, a, b); aborted |= e == EC_ERRORABORT; ended |= e == EC_COMPLETE; } }
    double Timed(const std::function<void()>& what) { const double t = Now(); what(); return Now() - t; }
    double Stop() { Step("Stop"); return Timed([&] { mc->Stop(); }); }
    double Seek(double s) { Step(F("seek to %.0f s", s)); LONGLONG at = LONGLONG(s * 1e7); return Timed([&] { ms->SetPositions(&at, AM_SEEKING_AbsolutePositioning, nullptr, AM_SEEKING_NoPositioning); }); }
    double Close()
    {
        if (!sink) return 0;
        Step("close"); return Timed([&] { if (mc) mc->Stop(); mc.Reset(); me.Reset(); ms.Reset(); if (graph) for (IBaseFilter* f : { static_cast<IBaseFilter*>(sink), pm.Get(), film.Get() }) if (f) graph->RemoveFilter(f); graph.Reset(); pm.Reset(); film.Reset(); sink->Release(); sink = nullptr; });
    }
    size_t Made() { size_t n = 0; for (const Got& g : sink->All()) n += !g.Own(); return n; }
    // it plays with added pictures
    bool Plays() { mc->Run(); const bool yes = Until(25, [&] { return Made() > 24; }); Check(yes, F("the film plays with added pictures (%zu of %zu)", Made(), sink->Count())); return yes; }
};
// from its picture `from` on: every one is itself, in order, none twice; made ones lie between their two
void Whole(const std::vector<Got>& got, size_t from, const std::string& id)
{
    int order = 0, other = 0; for (size_t i = from; i < got.size(); ++i) {
        const Got& g = got[i]; order += i > from && got[i - 1].at >= g.at; const double a = GrayOf(g.at / kStep), b = GrayOf(g.at / kStep + 1), t = double(g.at % kStep) / kStep, want = g.Own() ? GrayOf(g.Picture()) : a + (b - a) * t;
        other += g.gray < 0 || std::fabs(g.gray - want) > 4;
    }
    Check(!order && !other, F("%s: %d pictures, %d out of order or twice, %d not their own", id.c_str(), int(got.size() - from), order, other));
}
double Longest(const std::vector<Got>& got, double since, double until) { double last = since, most = 0; for (const Got& g : got) if (g.s >= since && g.s <= until) { most = std::max(most, g.s - last); last = g.s; } return std::max(most, until - last); }

// ------------------------------------------------------------------------------------------------ rows
constexpr double kBound = pm::step::Patience::kLeastMs / 1000, kSlack = 1.5, kStop = 1.0, kClose = 5.0, kOwed = 2.0;   // the bound once a film plays; what a full PC may add; what a stop leaves a call, and a close; output owed so long: source pictures
enum class Then { Plays, Seeks, Stops, Closes };
struct Standing { const char* call; Then then; double most; bool raises = false; };   // most: the longest the renderer waits for a picture; raises: a driver's fault in that call, in place of a stand
bool Reads(const char* words, double s = 3) { return Until(s, [&] { return LiveSeen().find(words) != std::string::npos; }); }
void Change(int smoother) { pm::UpdateSettings([&](pm::Settings& s) { s.smoother = smoother; }); }
uint32_t CallsAway() { const HMODULE m = GetModuleHandleW(L"pushcore.dll"); const auto n = m ? reinterpret_cast<uint32_t (*)()>(GetProcAddress(m, "pushcore_stub_standing")) : nullptr; return n ? n() : 0; }
// the film is closed while a call stands, and the player lets go of the filter's library as well: the thread that is in it finds it there when the call comes back. The filter's exit watch
// (exit_watch.cpp) holds the library for five seconds behind a close, so it is looked at for longer; and the C runtime holds it for each std::thread that began in it, for as long as that one runs
void LetGo()
{
    const std::wstring name = std::filesystem::path(g_ax).filename().wstring(); Step("the player unloads the filter"); FreeLibrary(std::exchange(g_mod, nullptr));
    const bool gone = Until(9, [&] { return !GetModuleHandleW(name.c_str()); }); const uint32_t away = CallsAway(); Check(away && !gone, F("%u call stands, the library is %s", away, gone ? "gone" : "there"));
    Stands(nullptr); Check(Until(5, [] { return !CallsAway(); }), "the call comes back"); Sleep(1000); Step(F("and its thread has ended, the library is %s", GetModuleHandleW(name.c_str()) ? "there" : "gone"));
}
void Ends(Player& p, double stop, double close) { const double a = p.Stop(); Check(a < stop, F("Stop took %.1f s", a)); const double b = p.Close(); Check(b < close, F("the close took %.1f s", b)); }

void Stand(const Standing& r)
{
    Player p; if (!p.ok || !p.Plays()) { ++g_bad; return; }
    const std::string call = r.call; const double t0 = Now(); size_t from = p.sink->Count();
    Step("from now on " + call + (r.raises ? " raises a fault" : " stands")); if (r.raises) SetEnvironmentVariableA("PUSHCORE_STUB_RAISES", r.call); else Stands(r.call);
    if (call == "apply") Change(2);
    if (call == "close") { const double c = p.Close(); Check(c < kClose + kStop + kSlack, F("the close took %.1f s", c)); if (!r.raises) return LetGo(); }
    if (call == "flush") { const double s = p.Seek(60); Check(s < r.most + kSlack, F("the seek took %.1f s", s)); from = p.sink->Count(); }
    const auto stood = [&] { return Until(5, [&] { return Said("copier") && CallsAway() > 0; }); };
    if (r.raises) Check(Until(5, [&] { return Said(" raised 0xC0000005 at "); }), "the log says where it was raised"); else Check(stood(), "a call stands");
    if (call == "close") { SetEnvironmentVariableA("PUSHCORE_STUB_RAISES", nullptr); Player next; if (next.ok) { (void)next.Plays(); Ends(next, kSlack, kClose + kSlack); } else ++g_bad; return; }   // the graph is gone, and the core let go of what it held: the next film has it
    if (r.then == Then::Seeks) { Sleep(500); const double s = p.Seek(60); Check(s < kBound + kSlack, F("the seek took %.1f s", s)); from = p.sink->Count(); }
    if (r.then == Then::Stops) { Sleep(500); const double s = p.Stop(); Check(s < 2 * kStop + kSlack, F("Stop took %.1f s", s)); p.mc->Run(); from = p.sink->Count(); }
    if (r.then == Then::Closes) { Sleep(500); const double s = p.Close(); Check(s < kClose + kStop + kSlack, F("the close took %.1f s", s)); return LetGo(); }
    // three seconds at the film's own rate behind the stand
    const auto goes = [&] { const auto g = p.sink->All(); const double t = Now(); return t - t0 > r.most && size_t(std::count_if(g.begin() + ptrdiff_t(from), g.end(), [&](const Got& x) { return x.s > t - 3; })) >= size_t(3 * kFps * 0.9); };
    Check(Until(r.most + 12, goes), F("the film goes on: %zu pictures since", p.sink->Count() - from));
    const auto got = p.sink->All(); const double gap = Longest(got, t0, Now()); Check(gap < r.most + kSlack, F("the renderer waited %.1f s at most", gap));
    Whole(got, from, "behind the stand");
    Check(Reads("does not answer", pm::step::CallTime::kMostMs / 1000), "the status text: " + LiveSeen());   // a live change may take as long as a start
    { const double t = Now(); (void)p.Seek(120); Check(Now() - t < kSlack, "a seek behind it is quick"); const size_t n = p.sink->Count(); Check(Until(3, [&] { return p.sink->Count() > n + 24; }), "and the film plays there"); Whole(p.sink->All(), n, "behind the seek"); }
    Ends(p, kSlack, kStop + kSlack);
    { Player next; if (next.ok) { next.mc->Run(); Check(Until(5, [&] { return next.sink->Count() > 48; }) && !next.Made(), "the next film plays with its own pictures"); Check(Reads("does not answer"), "its status text: " + LiveSeen()); Ends(next, kSlack, kStop + kSlack); } else ++g_bad; }
    if (r.raises) { std::ifstream f(pm_env_str("PUSHCORE_STUB_LOG")); std::string last; for (std::string l; std::getline(f, l);) last = l; Check(last.find(call + " raises") == 0, "nothing of the core was called behind it: " + last); }
}
// a call that was only slow: the film has the engine again, once
void Slow()
{
    Player p; if (!p.ok || !p.Plays()) { ++g_bad; return; }
    const auto stand = [&] { Stands("submit"); Check(Until(12, [&] { return LiveSeen().find("does not answer") != std::string::npos; }), "left: " + LiveSeen()); Stands(nullptr); return p.Made(); };
    size_t made = stand(); Check(Until(15, [&] { return p.Made() > made + 24; }), "added pictures come again"); const bool says = Until(3, [] { return LiveSeen().find("does not answer") == std::string::npos; }); Check(says, "the status text: " + LiveSeen());   // it changes once a second
    const size_t from = p.sink->Count(); Sleep(2000); Whole(p.sink->All(), from, "the engine again");
    made = stand(); const size_t n = p.sink->Count(); Sleep(6000); Check(p.Made() <= made + 8 && p.sink->Count() > n + 5 * kFps, F("the second time it stays out: %zu added, %zu pictures", p.Made() - made, p.sink->Count() - n));
    Ends(p, kSlack, kStop + kSlack);
}
// the engine is back: the status text says so with Auto's next look, once a second (AutoLoop)
void SaysBack() { const bool back = Until(3, [] { return LiveSeen().find("PushMPC (") == std::string::npos; }); Check(back, "the status text: " + LiveSeen()); }
// the film before is closed while a call of it is away: the next one opens with its own pictures, and has the engine as soon as that call is back
void Next()
{
    { Player p; if (!p.ok || !p.Plays()) { ++g_bad; return; } Stands("submit"); Check(Until(5, [] { return CallsAway() > 0; }), "a submit is away"); (void)p.Close(); }
    Player p; if (!p.ok) { ++g_bad; return; } p.mc->Run(); Check(Reads("does not answer", 10), "the next film's status text: " + LiveSeen()); Sleep(3000); const size_t own = p.sink->Count(); Check(own > 2 * kFps && !p.Made(), F("its own pictures: %zu, %zu added", own, p.Made()));
    Stands(nullptr); Check(Until(15, [&] { return p.Made() > 24; }), F("the call is back: %zu added pictures", p.Made())); SaysBack(); Whole(p.sink->All(), 0, "without and with the engine");
    Ends(p, kSlack, kClose + kSlack);
}
// ... and where only the end of its graph is slow, the next film has the engine at once: the core lets an open wait its turn itself (engine/src/graph_turn.h; the stub needs none)
void Closing()
{
    { Player p; if (!p.ok || !p.Plays()) { ++g_bad; return; } Stands("close"); (void)p.Close(); Check(CallsAway() > 0, "its end is under way"); }
    Player p; if (!p.ok) { ++g_bad; return; } (void)p.Plays(); Check(CallsAway() > 0 && !Said("does not answer"), "beside that end; the status text: " + LiveSeen()); Stands(nullptr); Ends(p, kSlack, kClose + kSlack);
}
// the filter's own import of a function, before its first film
bool Hook(const char* dll, const char* name, void* ours)
{
    g_mod = LoadLibraryExW(g_ax.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH); auto* base = reinterpret_cast<BYTE*>(g_mod); if (!base) return false;
    const auto& dir = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew)->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    void* const real = reinterpret_cast<void*>(GetProcAddress(GetModuleHandleA(dll), name)); if (!real) return false;
    for (auto* i = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); i->Name; ++i) for (auto* t = reinterpret_cast<void**>(base + i->FirstThunk); *t; ++t) if (*t == real) { DWORD was; VirtualProtect(t, sizeof *t, PAGE_READWRITE, &was); *t = ours; VirtualProtect(t, sizeof *t, was, &was); return true; }
    return false;
}
size_t Times(const char* words) { const std::string log = Log(); size_t n = 0; for (size_t at = 0; (at = log.find(words, at)) != std::string::npos; ++at) ++n; return n; }
// a full PC: the thread that takes the engine's pictures begins when the graph of behind the stop has been running for a moment. timeBeginPeriod is its first call, and the one of the thread
// that delivers them; that one asks for the player's class next, so in the film's first run it says which of the two places is its own
std::atomic<size_t> g_lateBehind{ 0 }; std::atomic<void*> g_delivers{ nullptr }; thread_local void* t_from = nullptr;   // so many graphs ran before; 0: it begins at once
HANDLE WINAPI Delivers(LPCWSTR task, LPDWORD index) { g_delivers = t_from; return reinterpret_cast<decltype(&Delivers)>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"avrt.dll"), "AvSetMmThreadCharacteristicsW")))(task, index); }
MMRESULT WINAPI BeginsLate(UINT ms) { t_from = _ReturnAddress(); if (const size_t n = t_from != g_delivers ? g_lateBehind.exchange(0) : 0) { Until(10, [&] { return Times("pushcore ACTIVE") > n; }); Sleep(300); } return timeBeginPeriod(ms); }
// a changed setting needs another graph, and its rebuild takes longer than anybody waits: the film goes on and the status text says why. Back soon, that graph is taken over; back later still, the film takes the engine again
void Rebuild(bool soon)
{
    SetEnvironmentVariableW(L"PUSHMPC_FILTER_SeamlessReload", L"0"); Player p; if (!p.ok || !p.Plays()) { ++g_bad; return; }
    Stands("reload"); Change(4); Check(Until(10, [] { return CallsAway() > 0; }), "the rebuild stands"); Check(Reads("does not answer", pm::kOpenBoundMs / 1000 + 5), "the status text: " + LiveSeen());
    if (!soon) Check(Until(20, [] { return Said("reload has not come back for "); }), "the call is given up");
    const size_t from = p.sink->Count(), made = p.Made(); Sleep(3000); Check(p.sink->Count() - from > 2.7 * kFps && p.Made() == made, F("the film goes on: %zu pictures in 3 s, %zu added", p.sink->Count() - from, p.Made() - made)); Stands(nullptr);
    Check(Until(15, [&] { return p.Made() > made + 24; }), F("the call is back: %zu added pictures", p.Made() - made)); Check(Said("is taken over: ") == soon, soon ? "the late graph is taken over" : "the engine is opened again");
    SaysBack(); Whole(p.sink->All(), from, "behind the rebuild"); Ends(p, kSlack, kClose + kSlack);
}
// Stop and on again while that rebuild stands, before the film gave it up or behind that: the film has the engine again
void RebuildStops(bool late, bool full = false)
{
    if (full) Check(Hook("winmm.dll", "timeBeginPeriod", reinterpret_cast<void*>(&BeginsLate)) && Hook("avrt.dll", "AvSetMmThreadCharacteristicsW", reinterpret_cast<void*>(&Delivers)), "the filter's thread can begin late");
    SetEnvironmentVariableW(L"PUSHMPC_FILTER_SeamlessReload", L"0"); Player p; if (!p.ok || !p.Plays()) { ++g_bad; return; }
    Stands("reload"); Change(4); Check(Until(10, [] { return CallsAway() > 0; }), "the rebuild stands"); if (late) Check(Reads("does not answer", pm::kOpenBoundMs / 1000 + 5), "the status text: " + LiveSeen()); else Sleep(500);
    const double s = p.Stop(); Check(s < 2 * kStop + kSlack, F("Stop took %.1f s", s)); const size_t made = p.Made(); Stands(nullptr); if (full) g_lateBehind = Times("pushcore ACTIVE"); p.mc->Run(); Check(Until(15, [&] { return p.Made() > made + 24; }), F("on again: %zu added pictures", p.Made() - made));
    Check(!Said("output health: "), "and nobody took it for dead"); SaysBack(); Ends(p, kSlack, kClose + kSlack);
}
// a rebuild that fails: the film takes the engine anew, once; the second time it stays out
void Fails()
{
    SetEnvironmentVariableW(L"PUSHMPC_FILTER_SeamlessReload", L"0"); SetEnvironmentVariableA("PUSHCORE_STUB_FAIL", "3"); Player p; if (!p.ok || !p.Plays()) { ++g_bad; return; }
    const auto fails = [&](int smoother, size_t times) { Change(smoother); Check(Until(10, [&] { return Times("pushcore_reload -> ") >= times; }), F("rebuild %zu fails", times)); return p.Made(); };
    size_t made = fails(4, 1); Check(Until(15, [&] { return p.Made() > made + 24; }), F("the engine is opened anew: %zu added pictures", p.Made() - made)); SaysBack();
    const size_t from = p.sink->Count(); Sleep(2000); Whole(p.sink->All(), from, "the engine again");
    made = fails(5, 2); const size_t n = p.sink->Count(); Sleep(6000); Check(p.Made() <= made + 8 && p.sink->Count() > n + 5 * kFps, F("the second time it stays out: %zu added, %zu pictures", p.Made() - made, p.sink->Count() - n));
    Check(Reads("pushcore reload failed"), "the status text: " + LiveSeen()); Ends(p, kSlack, kStop + kSlack);
}
// the film's end arrives though the graph was lost behind the last picture: a change that needs another graph is under way when the film ends, and comes to nothing
void End()
{
    SetEnvironmentVariableW(L"PUSHMPC_FILTER_SeamlessReload", L"0"); SetEnvironmentVariableA("PUSHCORE_STUB_RELOAD_MS", "9000");
    Player p(6); if (!p.ok || !p.Plays()) { ++g_bad; return; }
    Change(4); Check(Until(6, [] { return Said("go out first") || Said("reload"); }), "the change is under way"); SetEnvironmentVariableA("PUSHCORE_STUB_FAIL", "2");
    Check(Until(8, [&] { return Said("EndOfStream from upstream"); }), "the film's last picture is given"); Check(Until(12, [] { return Said("pushcore reload failed") || Said("pushcore_reload -> "); }), "the change came to nothing");
    Check(Until(12, [&] { p.Events(); return p.ended; }), "the film ends"); const std::string log = Log(); size_t ends = 0; for (size_t i = 0; (i = log.find("delivering EndOfStream", i)) != std::string::npos; ++i) ++ends; Check(ends == 1, F("%zu end markers", ends));
    Ends(p, kSlack, kClose + kStop + kSlack);
}
// Direct3D 11 for the filter on a software Direct3D 12 device that this process can remove
ComPtr<ID3D12Device5> g_dev12;
HRESULT WINAPI Create11(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT flags, const D3D_FEATURE_LEVEL*, UINT, UINT, ID3D11Device** dev, D3D_FEATURE_LEVEL* level, ID3D11DeviceContext** ctx)
{
    ComPtr<IDXGIFactory4> f; ComPtr<IDXGIAdapter> warp; CreateDXGIFactory1(IID_PPV_ARGS(&f)); f->EnumWarpAdapter(IID_PPV_ARGS(&warp)); ComPtr<ID3D12Device5> d;
    if (const HRESULT hr = D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&d)); FAILED(hr)) return hr;
    ComPtr<ID3D12CommandQueue> q; const D3D12_COMMAND_QUEUE_DESC qd{}; d->CreateCommandQueue(&qd, IID_PPV_ARGS(&q)); IUnknown* queue = q.Get();
    const HRESULT hr = D3D11On12CreateDevice(d.Get(), flags & D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, &queue, 1, 0, dev, ctx, level); if (SUCCEEDED(hr)) g_dev12 = d; return hr;
}
// the graphics device goes while the film shows source pictures: opening (a core that takes its time), playing, or after a fallback
void Gone(const char* when)
{
    const std::string w = when; Check(Hook("d3d11.dll", "D3D11CreateDevice", reinterpret_cast<void*>(&Create11)), "the filter gets the device that can go"); if (w == "opening") SetEnvironmentVariableA("PUSHCORE_STUB_OPEN_MS", "20000"); if (w == "source pictures") SetEnvironmentVariableA("PUSHCORE_STUB_FAIL", "2");
    Player p; if (!p.ok) { ++g_bad; return; }
    if (w == "playing") { if (!p.Plays()) return; } else { p.mc->Run(); Check(Until(10, [&] { return p.sink->Count() > 24; }), "the film plays"); }
    if (w == "source pictures") Check(Said("runtime fallback"), "without the engine");
    Check(g_dev12 != nullptr, "its device is ours"); if (!g_dev12) return;
    p.mc->Pause(); Sleep(300); Step("the device goes"); g_dev12->RemoveDevice(); p.mc->Run();   // in a pause: the software adapter's own threads draw on in what a removed device lets go of
    Check(Until(4, [&] { p.Events(); return p.aborted; }), "the player hears of it");   // this program is no player that can open its film again: it is told that the film stops
    Check(Reads("device was lost"), "the status text: " + LiveSeen()); Ends(p, kSlack, kClose + kSlack);
}

// a live change and the first picture behind a seek take six seconds each, as on a full PC: longer than a call in a film may, but no engine that hangs. Source pictures meanwhile, and it is not left
void Longer()
{
    Player p; if (!p.ok || !p.Plays()) { ++g_bad; return; }
    const auto slow = [&](const char* call, const std::function<void()>& what) {
        Stands(call); what(); const double t = Now(); Sleep(6000); const size_t made = p.Made(); Stands(nullptr);
        Check(Until(5, [&] { return p.Made() > made + 24; }) && !Said("does not answer"), F("%s: added pictures again %.1f s behind it", call, Now() - t));
    };
    slow("apply", [] { Change(2); }); slow("submit", [&] { p.Seek(60); }); Ends(p, kSlack, kClose + kSlack);
}
// how often the core is asked, by the filter's own line every ten seconds: a film that is paused asks it next to nothing, and goes on at once
void Rests()
{
    Player p; if (!p.ok || !p.Plays()) { ++g_bad; return; }
    const auto lines = [] { std::vector<double> n; const std::string log = Log(); const char* const words = " calls into pushcore a second"; for (size_t at = 0; (at = log.find(words, at)) != std::string::npos; ++at) n.push_back(std::atof(log.c_str() + log.rfind(' ', at - 1))); return n; };
    Until(13, [&] { return !lines().empty(); }); const double plays = lines().empty() ? -1 : lines().back(); p.mc->Pause(); Step("paused"); const size_t n = lines().size(), got = p.sink->Count();
    Until(25, [&] { return lines().size() > n; }); p.mc->Run(); const bool goes = Until(1, [&] { return p.sink->Count() > got + 24; });   // a delivery thread that sits in the paused renderer says it behind the pause
    Until(3, [&] { return lines().size() > n; }); const double rests = lines().size() > n ? lines()[n] : -1; Check(plays > 0 && rests >= 0 && rests < 45, F("calls into the core a second: playing %.0f, paused %.0f", plays, rests));
    Check(goes, "it goes on at once"); Whole(p.sink->All(), 0, "with the pause in it"); Ends(p, kSlack, kClose + kSlack);
}

// a card that takes its time for each picture and has room for one alone, behind a decoder that just keeps up: whoever does not ask for it gives it no room for the next, and the film stands
void Behind()
{
    SetEnvironmentVariableA("PUSHCORE_STUB_READY_MS", "25"); SetEnvironmentVariableA("PUSHCORE_STUB_ROOM", "1"); g_ahead = 2; Player p; if (!p.ok || !p.Plays()) { ++g_bad; return; }
    const size_t from = p.sink->Count(), made = p.Made(); const double t = Now(); Sleep(8000); const double s = Now() - t; const size_t all = p.sink->Count() - from, added = p.Made() - made;
    Check(double(all) > 0.9 * 3 * kFps * s && double(added) > 0.9 * 2 * kFps * s, F("%zu pictures in %.1f s, %zu of them added", all, s, added)); Whole(p.sink->All(), from, "behind"); Ends(p, kSlack, kClose + kSlack);
}

struct Row { std::string id; std::function<void()> run; double limit; };
std::vector<Row> Rows()
{
    std::vector<Row> rows; const auto stand = [&](const char* id, Standing s) { rows.push_back({ id, [s] { Stand(s); }, 75 }); };
    stand("submit stands, the film plays", { "submit", Then::Plays, kBound }); stand("poll stands, the film plays", { "poll", Then::Plays, kOwed + kStop }); stand("presented stands, the film plays", { "presented", Then::Plays, kBound });
    stand("a live change stands, the film plays", { "apply", Then::Plays, kOwed + kStop }); stand("submit stands, a seek", { "submit", Then::Seeks, kBound }); stand("poll stands, a seek", { "poll", Then::Seeks, kBound });
    stand("a seek's own call stands", { "flush", Then::Plays, kBound }); stand("submit stands, Stop and on again", { "submit", Then::Stops, kBound }); stand("poll stands, Stop and on again", { "poll", Then::Stops, kBound });
    stand("submit stands, the film is closed", { "submit", Then::Closes, kBound }); stand("poll stands, the film is closed", { "poll", Then::Closes, kBound }); stand("the close stands", { "close", Then::Closes, kBound });
    for (const char* c : { "submit", "poll", "apply", "close" }) rows.push_back({ std::string("a driver's fault in ") + c, [c] { Stand({ c, Then::Plays, 0, true }); }, 75 });
    rows.push_back({ "slow once, then twice", Slow, 75 }); rows.push_back({ "a film behind one whose call is slow", Next, 60 }); rows.push_back({ "a film behind one whose close is slow", Closing, 60 }); rows.push_back({ "a rebuild that is late", [] { Rebuild(true); }, 75 }); rows.push_back({ "a rebuild that stands and comes back", [] { Rebuild(false); }, 90 }); for (const bool late : { false, true }) rows.push_back({ late ? "a rebuild is late, Stop and on again" : "a rebuild stands, Stop and on again", [late] { RebuildStops(late); }, 75 }); rows.push_back({ "a rebuild is late, Stop and on again on a full PC", [] { RebuildStops(true, true); }, 75 }); rows.push_back({ "a rebuild that fails", Fails, 60 }); rows.push_back({ "slow where it may be", Longer, 60 }); rows.push_back({ "a card that takes its time", Behind, 60 }); rows.push_back({ "a paused film asks nothing", Rests, 60 }); rows.push_back({ "the film ends behind a lost graph", End, 60 });
    for (const char* w : { "opening", "playing", "source pictures" }) rows.push_back({ std::string("the device goes, ") + w, [w] { Gone(w); }, 60 });
    return rows;
}
// one row in this process
int One(const Row& r, const std::wstring& ax, const std::wstring& core)
{
    g_ax = ax; for (const auto& [name, value] : { std::pair{ L"PUSHMPC_FILTER_CoreFolder", core }, { L"PUSHMPC_FILTER_RuntimeRoot", core }, { L"PUSHMPC_TEST_PC_SCREEN", std::wstring(L"SDR") } }) SetEnvironmentVariableW(name, value.c_str());
    pm::UpdateSettings([](pm::Settings& s) { s.smoother = 3; s.sharper = pm::kOff; s.sdrToHdr = pm::kOff; s.grainRemoval = pm::kOff; s.animation = pm::kOff; });
    CoInitializeEx(nullptr, COINIT_MULTITHREADED); r.run(); Step(g_bad ? "red" : "done"); return g_bad ? 1 : 0;
}

}  // namespace

int wmain(int argc, wchar_t** argv)
{
    if (argc < 4) { std::printf("usage: filter_film_test <PushMpcFilter.ax> <stub core folder> <scratch folder> [--only <words>]\n"); return 2; }
    const auto full = [](const wchar_t* p) { return std::filesystem::absolute(p).make_preferred().wstring(); }; const std::wstring ax = full(argv[1]), core = full(argv[2]), scratch = full(argv[3]);
    const std::vector<Row> rows = Rows();
    if (argc > 5 && !std::wcscmp(argv[4], L"--row")) return One(rows[size_t(_wtoi(argv[5]))], ax, core);
    std::string only; if (argc > 5 && !std::wcscmp(argv[4], L"--only")) for (const wchar_t* c = argv[5]; *c; ++c) only += char(*c);
    { ComPtr<IDXGIFactory1> f; ComPtr<IDXGIAdapter1> a; bool card = false; CreateDXGIFactory1(IID_PPV_ARGS(&f)); for (UINT i = 0; f && SUCCEEDED(f->EnumAdapters1(i, &a)); ++i, a.Reset()) { DXGI_ADAPTER_DESC1 d; a->GetDesc1(&d); card |= !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && d.VendorId != 0x1414; }
      if (!card) { std::printf("NOT EXERCISED: no graphics card, and the filter passes every film through\nfilter_film_test: 0 of 0 rows pass\n"); return 0; } }
    const std::wstring files = scratch + L"\\stub"; std::filesystem::create_directories(files + L"\\shaders"); std::filesystem::copy_file(core + L"\\pushcore.dll", files + L"\\pushcore.dll", std::filesystem::copy_options::overwrite_existing);
    std::ofstream(files + L"\\manifest.txt") << "version=9.9.9\nengine=Stub engine\n";
    struct Said { bool ok; std::string text; };
    const auto start = [&](size_t i) {
        const std::wstring d = scratch + L"\\row" + std::to_wstring(i), out = d + L"\\said.txt"; std::filesystem::create_directories(d + L"\\data");
        std::wstring env; for (const wchar_t *all = GetEnvironmentStringsW(), *e = all; *e; e += std::wcslen(e) + 1) { bool ours = false; for (const wchar_t* n : { L"LOCALAPPDATA=", L"PUSHMPC_DATA_DIR=", L"PUSHMPC_REG_ROOT=", L"PUSHCORE_STUB_LOG=" }) ours = ours || !_wcsnicmp(e, n, std::wcslen(n)); if (!ours) env += std::wstring(e) + L'\0'; }
        env += L"LOCALAPPDATA=" + d + L'\0'; env += L"PUSHMPC_DATA_DIR=" + d + L"\\data" + L'\0'; env += L"PUSHMPC_REG_ROOT=" + pm_env_wstr(L"PUSHMPC_REG_ROOT") + L"\\row" + std::to_wstring(i) + L'\0'; env += L"PUSHCORE_STUB_LOG=" + d + L"\\core.txt" + L'\0'; env += L'\0';
        wchar_t self[MAX_PATH]; GetModuleFileNameW(nullptr, self, MAX_PATH); std::wstring line = L"\"" + std::wstring(self) + L"\" \"" + ax + L"\" \"" + files + L"\" \"" + scratch + L"\" --row " + std::to_wstring(i);
        SECURITY_ATTRIBUTES sa{ sizeof sa, nullptr, TRUE }; const HANDLE h = CreateFileW(out.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, 0, nullptr);
        STARTUPINFOW si{ sizeof si }; si.dwFlags = STARTF_USESTDHANDLES; si.hStdOutput = si.hStdError = h; PROCESS_INFORMATION run{};
        if (!CreateProcessW(self, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, env.data(), nullptr, &si, &run)) { CloseHandle(h); return Said{ false, "did not start\n" }; }
        const bool cut = WaitForSingleObject(run.hProcess, DWORD(rows[i].limit * 1000)) != WAIT_OBJECT_0; if (cut) TerminateProcess(run.hProcess, 99); WaitForSingleObject(run.hProcess, INFINITE);
        DWORD rc = 0; GetExitCodeProcess(run.hProcess, &rc); CloseHandle(run.hProcess); CloseHandle(run.hThread); CloseHandle(h);
        std::ifstream f(out, std::ios::binary); std::string text{ std::istreambuf_iterator<char>(f), {} }; if (cut) text += F("  CUT after %.0f s: it stands there\n", rows[i].limit); else if (rc && text.find("  red\n") == std::string::npos && text.find("  red\r\n") == std::string::npos) text += F("  the program ended with 0x%08lX\n", rc);
        return Said{ !cut && !rc, text };
    };
    constexpr size_t kBeside = 6; std::vector<std::pair<size_t, std::future<Said>>> runs; int ran = 0, good = 0;
    const auto take = [&] { auto [i, run] = std::move(runs.front()); runs.erase(runs.begin()); const Said s = run.get(); ++ran; good += s.ok; std::printf("%s %s\n%s", s.ok ? "ok  " : "FAIL", rows[i].id.c_str(), s.ok ? "" : s.text.c_str()); std::fflush(stdout); };
    for (size_t i = 0; i < rows.size(); ++i) { if (rows[i].id.find(only) == std::string::npos) continue; if (runs.size() >= kBeside) take(); runs.emplace_back(i, std::async(std::launch::async, start, i)); }
    while (!runs.empty()) take();
    std::printf("filter_film_test: %d of %d rows pass\n", good, ran); return good == ran && ran ? 0 : 1;
}
