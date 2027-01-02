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
#include <tlhelp32.h>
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
#include "../row_table.h"

CFactoryTemplate g_Templates[1] = {};
int g_cTemplates = 0;

namespace {

using Microsoft::WRL::ComPtr;
REFERENCE_TIME g_step = 416667; int g_fps = 24; constexpr LONG kW = 320, kH = 192;
constexpr int kGrays = 37;                                                       // no two pictures near each other have the same one
double GrayOf(int64_t picture) { return 4.0 * (5.0 + double(picture % kGrays * 11 % kGrays)) * 255 / 219; }   // 0 to 255, as the renderer gets it; whole steps of the video's own levels, so an added picture (a third of the way) is none of them
double CountOf(int64_t picture) { return GrayOf(picture / kGrays); }                       // ... and in the first quarter: with the gray it says which picture it is, over the whole film
double CornerOf(int64_t picture) { return GrayOf(picture + kGrays / 2); }                     // ... in the last quarter of its width and height: a picture that is cut, or torn by other rows, has another one there
double Now() { LARGE_INTEGER t, f; QueryPerformanceCounter(&t); QueryPerformanceFrequency(&f); return double(t.QuadPart) / double(f.QuadPart); }

int g_bad = 0; double g_from = Now();
void Step(const std::string& what) { std::printf("  %6.2f  %s\n", Now() - g_from, what.c_str()); std::fflush(stdout); }
void Check(bool ok, const std::string& what) { if (!ok) ++g_bad; Step((ok ? "ok: " : "FAIL: ") + what); }
template <class... A> std::string F(const char* f, A... a) { char b[512]; std::snprintf(b, sizeof b, f, a...); return b; }
template <class Ok> bool Until(double s, Ok&& ok) { for (const double t = Now(); Now() - t < s; Sleep(5)) if (ok()) return true; return ok(); }
void Stands(const char* call) { SetEnvironmentVariableA("PUSHCORE_STUB_STANDS", call); }
std::string Log() { std::ifstream f(FilterLog(), std::ios::binary); return { std::istreambuf_iterator<char>(f), {} }; }
bool Said(const char* words) { return Log().find(words) != std::string::npos; }

// ------------------------------------------------------------------------------------------------ the film
// a source that stands: the player has read kRead s ahead of where it plays; what lies behind `at` comes only after `seconds`, then as fast as it is taken or no faster than it plays. In film seconds
struct Hole { double at = 0, seconds = 0; bool ready = false; }; Hole g_hole; std::atomic<double> g_began{ 0 }; constexpr double kRead = 1;   // g_began: when the film began to play
double HoleEnds() { return g_began + g_hole.at - kRead + g_hole.seconds; }
bool Came(double to)
{
    if (!g_hole.seconds) return true; const double t = g_began ? Now() - g_began : 0; if (to <= g_hole.at) return to <= t + kRead;
    return g_began && Now() >= HoleEnds() && (g_hole.ready || to <= t - g_hole.seconds + kRead);
}
int g_ahead = 0;   // so many pictures ahead the decoder is at most, one that just keeps up; 0: as fast as they are taken
struct Frame { int w = kW, h = kH, ax = 5, ay = 3; bool ten = false; bool operator==(const Frame&) const = default; int Bytes() const { return w * h * 3 / 2 * (ten ? 2 : 1); } std::string Str() const { return std::to_string(w) + "x" + std::to_string(h) + " " + std::to_string(ax) + ":" + std::to_string(ay) + (ten ? " 10 bit" : ""); } };
std::vector<Frame> g_frames(1); int g_turn = 0; std::atomic<int> g_frame{ 0 };   // the film's pictures in turn: another one every g_turn pictures; 0: the one of g_frame from now on
const Frame& FrameOf(int64_t picture) { return g_frames[g_turn ? size_t(picture / g_turn) % g_frames.size() : size_t(g_frame.load())]; }
std::atomic<int> g_noRoom{ 0 };   // pictures the decoder would have written past the end of its buffer
class CFilmPin : public CSourceStream, public CSourceSeeking {
public:
    CFilmPin(HRESULT* hr, CSource* f, int64_t pictures) : CSourceStream(L"film", hr, f, L"Out"), CSourceSeeking(L"film's place", static_cast<IPin*>(this), hr, &m_place), m_pictures(pictures)
    {
        m_rtDuration = m_rtStop = pictures * g_step;
    }
    STDMETHODIMP QueryInterface(REFIID id, void** to) override { return CSourceStream::GetOwner()->QueryInterface(id, to); }
    STDMETHODIMP_(ULONG) AddRef() override { return CSourceStream::GetOwner()->AddRef(); }
    STDMETHODIMP_(ULONG) Release() override { return CSourceStream::GetOwner()->Release(); }
    STDMETHODIMP NonDelegatingQueryInterface(REFIID id, void** to) override { return id == IID_IMediaSeeking ? CSourceSeeking::NonDelegatingQueryInterface(id, to) : CSourceStream::NonDelegatingQueryInterface(id, to); }
    HRESULT GetMediaType(CMediaType* mt) override { return TypeOf(m_is, mt); }
    static HRESULT TypeOf(const Frame& f, CMediaType* mt)
    {
        static const GUID p010 = { 0x30313050, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 } };
        auto* v = reinterpret_cast<VIDEOINFOHEADER2*>(mt->AllocFormatBuffer(sizeof(VIDEOINFOHEADER2))); if (!v) return E_OUTOFMEMORY; ZeroMemory(v, sizeof *v);
        v->rcSource = v->rcTarget = { 0, 0, f.w, f.h }; v->AvgTimePerFrame = g_step; v->dwPictAspectRatioX = DWORD(f.ax); v->dwPictAspectRatioY = DWORD(f.ay);
        v->bmiHeader = { sizeof(BITMAPINFOHEADER), f.w, f.h, 1, WORD(f.ten ? 24 : 12), f.ten ? MAKEFOURCC('P', '0', '1', '0') : MAKEFOURCC('N', 'V', '1', '2'), DWORD(f.Bytes()) };
        mt->SetType(&MEDIATYPE_Video); mt->SetSubtype(f.ten ? &p010 : &MEDIASUBTYPE_NV12); mt->SetFormatType(&FORMAT_VideoInfo2); mt->SetTemporalCompression(FALSE); mt->SetSampleSize(v->bmiHeader.biSizeImage);
        return S_OK;
    }
    HRESULT DecideBufferSize(IMemAllocator* a, ALLOCATOR_PROPERTIES* p) override { p->cBuffers = 4; p->cbBuffer = m_is.Bytes(); ALLOCATOR_PROPERTIES got; return a->SetProperties(p, &got); }
    HRESULT OnThreadStartPlay() override { m_first = true; return DeliverNewSegment(m_at * g_step, m_pictures * g_step, m_dRateSeeking); }
    HRESULT FillBuffer(IMediaSample* s) override
    {
        if (m_at + m_given >= m_pictures) return S_FALSE;
        if (!m_given) m_from = Now(); if (g_ahead) while (Now() < m_from + double(m_given - g_ahead) / g_fps) Sleep(1);
        while (!Came(double(m_given + 1) / g_fps)) { Command c; if (CheckRequest(&c)) return S_FALSE; Sleep(1); }
        BYTE* p = nullptr; s->GetPointer(&p); const int64_t n = m_at + m_given; const Frame& f = FrameOf(n); const size_t w = size_t(f.w), h = size_t(f.h);
        if (s->GetSize() < f.Bytes()) ++g_noRoom; else if (f.ten) Draw(reinterpret_cast<uint16_t*>(p), w, h, n, 256); else Draw(p, w, h, n, 1);
        if (std::exchange(m_send, false)) s->SetMediaType(&m_mt);
        REFERENCE_TIME a = REFERENCE_TIME(double(m_given * g_step) / m_dRateSeeking), b = a + REFERENCE_TIME(double(g_step) / m_dRateSeeking); s->SetTime(&a, &b); s->SetSyncPoint(TRUE); s->SetDiscontinuity(std::exchange(m_first, false)); s->SetActualDataLength(std::min<long>(f.Bytes(), s->GetSize())); ++m_given;
        return S_OK;
    }
    template <class T> static void Draw(T* p, size_t w, size_t h, int64_t n, int one)
    {
        const auto code = [&](double gray) { return T(int(16 + gray * 219 / 255 + 0.5) * one); }; const T body = code(GrayOf(n)), corner = code(CornerOf(n)), count = code(CountOf(n));
        for (size_t y = 0; y < h; ++y) { T* const row = p + y * w; std::fill_n(row, w, body); if (y < h / 4) std::fill_n(row, w / 4, count); if (y >= h * 3 / 4) std::fill_n(row + w * 3 / 4, w - w * 3 / 4, corner); }
        std::fill_n(p + w * h, w * h / 2, T(128 * one));
    }
    // another picture from here on, asked for as LAV Video does it (CLAVVideo::ReconnectOutput): a new type and buffers for the connection as it stands; where that is refused, the type alone goes with
    // the picture, into a buffer it makes bigger itself; and where the type is refused as well, the new picture goes into the old buffer
    HRESULT GetDeliveryBuffer(IMediaSample** s, REFERENCE_TIME* a, REFERENCE_TIME* b, DWORD flags) override
    {
        if (const Frame& f = FrameOf(m_at + m_given); m_at + m_given < m_pictures && !(f == m_is)) {
            CMediaType mt; TypeOf(f, &mt); IPin* const peer = GetConnected(); const bool takes = peer->QueryAccept(&mt) == S_OK; HRESULT hr = peer->ReceiveConnection(this, &mt);
            for (int i = 0; hr == VFW_E_BUFFERS_OUTSTANDING && i < 10; ++i) { Sleep(10); hr = peer->ReceiveConnection(this, &mt); }
            if (FAILED(hr) && takes && f.Bytes() > m_is.Bytes()) { ALLOCATOR_PROPERTIES p, got; m_pAllocator->GetProperties(&p); m_pAllocator->Decommit(); p.cbBuffer = f.Bytes(); m_pAllocator->SetProperties(&p, &got); m_pAllocator->Commit(); }
            if (SUCCEEDED(hr) || takes) { SetMediaType(&mt); m_send = true; }
            Step(F("picture %lld is %s: %s", (long long)(m_at + m_given), f.Str().c_str(), SUCCEEDED(hr) ? "agreed" : takes ? "its type alone is taken" : "REFUSED")); m_is = f;
        }
        return CSourceStream::GetDeliveryBuffer(s, a, b, flags);
    }
protected:
    HRESULT ChangeStart() override
    {
        if (!ThreadExists()) { m_at = (m_rtStart + g_step / 2) / g_step; m_given = 0; return S_OK; }
        DeliverBeginFlush(); Stop(); DeliverEndFlush();
        m_at = (m_rtStart + g_step / 2) / g_step; m_given = 0; Run(); return S_OK;
    }
    HRESULT OnThreadCreate() override { m_given = 0; return S_OK; }
    HRESULT ChangeStop() override { return S_OK; }
    HRESULT ChangeRate() override { return S_OK; }
private:
    CCritSec m_place; const int64_t m_pictures; int64_t m_at = 0, m_given = 0; double m_from = 0; bool m_first = true, m_send = false; Frame m_is = FrameOf(0);
};
class CFilm : public CSource { public: CFilm(HRESULT* hr, int64_t pictures) : CSource(L"film", nullptr, CLSID_NULL) { new CFilmPin(hr, this, pictures); } };

// the film's sound: silence, 20 ms a packet
class CPcmPin : public CSourceStream {
public:
    CPcmPin(HRESULT* hr, CSource* f) : CSourceStream(L"sound", hr, f, L"Out") {}
    HRESULT GetMediaType(CMediaType* mt) override { const WAVEFORMATEX w{ WAVE_FORMAT_PCM, 1, 8000, 16000, 2, 16, 0 }; return CreateAudioMediaType(&w, mt, TRUE); }
    HRESULT DecideBufferSize(IMemAllocator* a, ALLOCATOR_PROPERTIES* p) override { p->cBuffers = 4; p->cbBuffer = 320; ALLOCATOR_PROPERTIES got; return a->SetProperties(p, &got); }
    HRESULT OnThreadStartPlay() override { return DeliverNewSegment(0, 36000000000, 1.0); }
    HRESULT FillBuffer(IMediaSample* s) override
    {
        while (!Came(double(m_given + 1) / 50)) { Command c; if (CheckRequest(&c)) return S_FALSE; Sleep(1); }
        BYTE* p = nullptr; s->GetPointer(&p); ZeroMemory(p, 320); s->SetActualDataLength(320); REFERENCE_TIME a = m_given++ * 200000, b = a + 200000; s->SetTime(&a, &b); s->SetSyncPoint(TRUE); return S_OK;
    }
private:
    int64_t m_given = 0;
};
class CPcm : public CSource { public: explicit CPcm(HRESULT* hr) : CSource(L"sound", nullptr, CLSID_NULL) { new CPcmPin(hr, this); } };
// A sound renderer that gives the graph its clock and plays nothing: what it is given is heard in real time, one packet behind the other. When it has run dry, the next packet is heard as it comes,
// and the clock takes that as its time. Two kinds: Back, its clock has run on meanwhile and is set back, so it stands for as long (CBaseReferenceClock gives no time twice): Windows' DirectSound
// renderer (measured) and MPC Audio Renderer (its source); Stands, its clock stands while nothing is heard: Sanear (its source, with Windows' own sound position, which stops)
enum class Dry { Back, Stands };
class CSound : public CBaseFilter {
    class Clock : public CBaseReferenceClock {
    public:
        Clock(CSound* of, HRESULT* hr) : CBaseReferenceClock(L"sound clock", of->GetOwner(), hr), m_of(of) {}
        REFERENCE_TIME GetPrivateTime() override { return m_of ? m_of->Private() : 0; }
    private:
        CSound* const m_of;
    };
    class In : public CBaseInputPin {
    public:
        In(CSound* f, HRESULT* hr) : CBaseInputPin(L"sound in", f, &f->m_state, hr, L"In"), m_of(f) {}
        HRESULT CheckMediaType(const CMediaType* mt) override { return *mt->Type() == MEDIATYPE_Audio ? S_OK : VFW_E_TYPE_NOT_ACCEPTED; }
        STDMETHODIMP Receive(IMediaSample* s) override { const HRESULT hr = CBaseInputPin::Receive(s); if (hr != S_OK) return hr; REFERENCE_TIME a = 0, b = 0; s->GetTime(&a, &b); return m_of->Take(double(a) / 1e7, double(b) / 1e7); }
    private:
        CSound* const m_of;
    };
public:
    CSound(Dry kind, HRESULT* hr) : CBaseFilter(L"test sound", nullptr, &m_state, CLSID_NULL), m_kind(kind), m_clock(this, hr), m_in(this, hr) {}
    int GetPinCount() override { return 1; }
    CBasePin* GetPin(int n) override { return n ? nullptr : &m_in; }
    STDMETHODIMP NonDelegatingQueryInterface(REFIID id, void** to) override { return id == IID_IReferenceClock ? m_clock.NonDelegatingQueryInterface(id, to) : CBaseFilter::NonDelegatingQueryInterface(id, to); }
    STDMETHODIMP Run(REFERENCE_TIME start) override
    {
        { const std::lock_guard<std::mutex> lk(m_lock); m_runs = true; m_tStart = double(start) / 1e7; m_heard = m_tStart - m_off + m_from; }
        return CBaseFilter::Run(start);
    }
    STDMETHODIMP Stop() override { { const std::lock_guard<std::mutex> lk(m_lock); m_runs = false; m_stops = true; } return CBaseFilter::Stop(); }
    double Heard() { const std::lock_guard<std::mutex> lk(m_lock); const double t = Now(); return m_runs && t >= m_heard && t <= Dries() ? m_from + t - m_heard : NAN; }   // the film's second that is heard now; none: silence
private:
    static constexpr double kQueue = 0.5, kSoon = 0.02;   // so much it takes ahead; so long until a packet is heard that came into the silence (Windows' took 4 to 37 ms)
    double Dries() const { return m_heard + m_to - m_from; }
    REFERENCE_TIME Private() { const std::lock_guard<std::mutex> lk(m_lock); double t = Now(); if (m_kind == Dry::Stands && m_runs) t = std::min(t, std::max(Dries(), m_heard)); return std::llround((t + m_off) * 1e7); }
    HRESULT Take(double a, double b)
    {
        for (;; Sleep(2)) {
            const std::lock_guard<std::mutex> lk(m_lock); if (m_stops) return S_FALSE; const double t = Now(); if ((m_runs ? Dries() - t : m_to - m_from) > kQueue) continue;
            if (m_runs && t > Dries()) { m_from = a; m_heard = t + kSoon; m_off = m_tStart + a - m_heard; }
            m_to = b; return S_OK;
        }
    }
    CCritSec m_state; std::mutex m_lock; const Dry m_kind; bool m_runs = false, m_stops = false;
    double m_from = 0, m_to = 0, m_heard = 0, m_tStart = 0, m_off = 0;   // what it has: the film's seconds from .. to, the first heard at m_heard (real); its clock is real time and m_off
    Clock m_clock; In m_in;
};

// what the renderer got: when, the picture's own time in the film, its gray in the middle and in its corner, and its type: size and shape
struct Got { double s; int64_t at; double gray, corner; int w, h, ax, ay; double late, count = -1, sound = NAN;   // late: behind its time on the graph's clock, ms; count: the first quarter's gray; sound: the second of the film that is heard then, where it has sound
    int64_t Number() const   // by its grays alone; -1: none of the film's own
    {
        const auto is = [](double want, double g) { return std::fabs(want - g - 0.5) < 0.7; };   // what was processed is cut to whole numbers
        const auto place = [&](double g) { for (int i = 0; i < kGrays; ++i) if (is(GrayOf(i), g)) return i; return -1; };
        const int64_t n = int64_t(place(count)) * kGrays + place(gray); return count >= 0 && place(count) >= 0 && place(gray) >= 0 && is(CornerOf(n), corner) ? n : -1;
    }
    bool Own() const { const int64_t r = at % g_step; return r < 50 || r > g_step - 50; } int64_t Picture() const { return (at + g_step / 2) / g_step; } };
class CShown : public CSink {
public:
    explicit CShown(HRESULT* hr) : CSink(hr) {}
    CSound* sound = nullptr;   // the film's, where it has one
    HRESULT DoRenderSample(IMediaSample* s) override
    {
        REFERENCE_TIME a = 0, b = 0; s->GetTime(&a, &b);
        Got g{ Now(), a + pin->CurrentStartTime(), -1, -1 }; if (sound) g.sound = sound->Heard(); if (const VIDEOINFOHEADER2* const v = Vih2(pin->Type())) { g.w = int(v->rcSource.right); g.h = int(v->rcSource.bottom); g.ax = int(v->dwPictAspectRatioX); g.ay = int(v->dwPictAspectRatioY); }
        if (REFERENCE_TIME now = 0; m_pClock && SUCCEEDED(m_pClock->GetTime(&now))) g.late = double(now - m_tStart - a) / 1e4;
        if (SinkPasses()) Plain(s, g); else { g.gray = Gray(s, 4); g.corner = Gray(s, 7); g.count = Gray(s, 1); }
        const std::lock_guard<std::mutex> lk(m_lock); m_got.push_back(g); return S_OK;
    }
    std::vector<Got> All() { const std::lock_guard<std::mutex> lk(m_lock); return m_got; }
    size_t Count() { const std::lock_guard<std::mutex> lk(m_lock); return m_got.size(); }
private:
    void Plain(IMediaSample* s, Got& g)   // passed through: in memory, in the film's own format
    {
        BYTE* p = nullptr; const VIDEOINFOHEADER2* const v = Vih2(pin->Type()); if (!v || FAILED(s->GetPointer(&p)) || s->GetActualDataLength() < long(v->bmiHeader.biSizeImage)) return;
        const int wide = v->bmiHeader.biCompression == MAKEFOURCC('P', '0', '1', '0') ? 2 : 1;
        const auto at = [&](int x8) { return (p[(size_t(g.h * x8 / 8) * size_t(v->bmiHeader.biWidth) + size_t(g.w * x8 / 8)) * size_t(wide) + size_t(wide - 1)] - 16) * 255.0 / 219; }; g.gray = at(4); g.corner = at(7); g.count = at(1);
    }
    double Gray(IMediaSample* s, UINT x8)   // so many eighths of its width and height; -1: not to be read
    {
        ComPtr<IMediaSampleD3D11> d; ComPtr<ID3D11Texture2D> t; UINT slice = 0; if (FAILED(s->QueryInterface(IID_PPV_ARGS(&d))) || FAILED(d->GetD3D11Texture(0, &t, &slice))) return -1;
        ComPtr<ID3D11Device> dev; t->GetDevice(&dev); ComPtr<ID3D11DeviceContext> ctx; dev->GetImmediateContext(&ctx); D3D11_TEXTURE2D_DESC td; t->GetDesc(&td);
        D3D11_TEXTURE2D_DESC sd{ 1, 1, 1, 1, td.Format, { 1, 0 }, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0 }; ComPtr<ID3D11Texture2D> st; if (FAILED(dev->CreateTexture2D(&sd, nullptr, &st))) return -1;
        const UINT x = td.Width * x8 / 8, y = td.Height * x8 / 8; const D3D11_BOX one{ x, y, 0, x + 1, y + 1, 1 }; ctx->CopySubresourceRegion(st.Get(), 0, 0, 0, 0, t.Get(), slice, &one);
        D3D11_MAPPED_SUBRESOURCE m{}; if (FAILED(ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) return -1; const double g = static_cast<const BYTE*>(m.pData)[1]; ctx->Unmap(st.Get(), 0); return g;
    }
    std::mutex m_lock; std::vector<Got> m_got;
};

// ------------------------------------------------------------------------------------------------ the graph
std::wstring g_ax; HMODULE g_mod = nullptr;
struct Player {
    ComPtr<IGraphBuilder> graph; ComPtr<IMediaControl> mc; ComPtr<IMediaEvent> me; ComPtr<IMediaSeeking> ms; ComPtr<IBaseFilter> film, pm, pcm, sound; CShown* sink = nullptr; bool ok = false, aborted = false, ended = false;
    explicit Player(double seconds = 600, const Dry* dry = nullptr)   // dry: it has sound, and that clock
    {
        HRESULT hr = S_OK; if (!g_mod) g_mod = LoadLibraryExW(g_ax.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        const auto get = g_mod ? reinterpret_cast<HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, void**)>(GetProcAddress(g_mod, "DllGetClassObject")) : nullptr; if (!get) { Step("the filter does not load"); return; }
        /*BARE*/ ComPtr<IClassFactory> cf; get(kPushMpc, IID_PPV_ARGS(&cf)); if (!cf || FAILED(cf->CreateInstance(nullptr, IID_PPV_ARGS(&pm)))) { Step("no filter"); return; }
        sink = new CShown(&hr); sink->AddRef(); film = new CFilm(&hr, int64_t(seconds * g_fps));
        if (FAILED(CoCreateInstance(CLSID_FilterGraph, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&graph)))) { Step("no graph"); return; }
        graph->AddFilter(film.Get(), L"film"); graph->AddFilter(pm.Get(), L"filter"); graph->AddFilter(sink, L"sink");
        const auto link = [&](IBaseFilter* a, IBaseFilter* b) { Com<IPin> o, i; o.p = FindPin(a, PINDIR_OUTPUT); i.p = FindPin(b, PINDIR_INPUT); return o && i && SUCCEEDED(graph->ConnectDirect(o.p, i.p, nullptr)); };
        ok = link(film.Get(), pm.Get()) && link(pm.Get(), sink) && (SinkPasses() || sink->pin->activations > 0); if (dry) { pcm = new CPcm(&hr); CSound* const s = new CSound(*dry, &hr); sound = s; sink->sound = s; graph->AddFilter(pcm.Get(), L"pcm"); graph->AddFilter(s, L"sound"); ComPtr<IMediaFilter> mf; graph.As(&mf); ComPtr<IReferenceClock> c; sound.As(&c); ok = ok && link(pcm.Get(), s) && SUCCEEDED(mf->SetSyncSource(c.Get())); }
        graph.As(&mc); graph.As(&me); graph.As(&ms); if (!ok) Step(SinkPasses() ? "the graph does not connect" : "the graph does not connect on the processed way");
    }
    ~Player() { Close(); }
    void Events() { long e = 0; LONG_PTR a = 0, b = 0; while (me && me->GetEvent(&e, &a, &b, 0) == S_OK) { me->FreeEventParams(e, a, b); aborted |= e == EC_ERRORABORT; ended |= e == EC_COMPLETE; } }
    double Timed(const std::function<void()>& what) { const double t = Now(); what(); return Now() - t; }
    double Stop() { Step("Stop"); return Timed([&] { mc->Stop(); }); }
    double Seek(double s) { Step(F("seek to %.0f s", s)); LONGLONG at = LONGLONG(s * 1e7); return Timed([&] { ms->SetPositions(&at, AM_SEEKING_AbsolutePositioning, nullptr, AM_SEEKING_NoPositioning); }); }
    double Close()
    {
        if (!sink) return 0;
        Step("close"); return Timed([&] { if (mc) mc->Stop(); mc.Reset(); me.Reset(); ms.Reset(); if (graph) for (IBaseFilter* f : { static_cast<IBaseFilter*>(sink), pm.Get(), film.Get(), pcm.Get(), sound.Get() }) if (f) graph->RemoveFilter(f); graph.Reset(); sink->sound = nullptr; pcm.Reset(); sound.Reset(); pm.Reset(); film.Reset(); sink->Release(); sink = nullptr; });
    }
    size_t Made() { size_t n = 0; for (const Got& g : sink->All()) n += !g.Own(); return n; }
    // it plays with added pictures
    bool Plays() { mc->Run(); g_began = Now(); const bool yes = Until(25, [&] { return Made() > 24; }); Check(yes, F("the film plays with added pictures (%zu of %zu)", Made(), sink->Count())); return yes; }
};
// from its picture `from` on: every one is itself, in order, none twice; made ones lie between their two
void Whole(const std::vector<Got>& got, size_t from, const std::string& id)
{
    int order = 0, other = 0; for (size_t i = from; i < got.size(); ++i) {
        const Got& g = got[i]; order += i > from && got[i - 1].at >= g.at; const double t = double(g.at % g_step) / g_step;
        const auto is = [&](double (*of)(int64_t), double gray) { const double a = of(g.at / g_step), b = of(g.at / g_step + 1); return gray >= 0 && std::fabs(gray - (g.Own() ? of(g.Picture()) : a + (b - a) * t)) <= 4; };
        other += !is(GrayOf, g.gray) || !is(CornerOf, g.corner);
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
    const auto goes = [&] { const auto g = p.sink->All(); const double t = Now(); return t - t0 > r.most && size_t(std::count_if(g.begin() + ptrdiff_t(from), g.end(), [&](const Got& x) { return x.s > t - 3; })) >= size_t(3 * g_fps * 0.9); };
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
    made = stand(); const size_t n = p.sink->Count(); Sleep(6000); Check(p.Made() <= made + 8 && p.sink->Count() > n + 5 * g_fps, F("the second time it stays out: %zu added, %zu pictures", p.Made() - made, p.sink->Count() - n));
    Ends(p, kSlack, kStop + kSlack);
}
// the engine is back: the status text says so with Auto's next look, once a second (AutoLoop)
void SaysBack() { const bool back = Until(3, [] { return LiveSeen().find("PushMPC (") == std::string::npos; }); Check(back, "the status text: " + LiveSeen()); }
// the film before is closed while a call of it is away: the next one opens with its own pictures, and has the engine as soon as that call is back
void Next()
{
    { Player p; if (!p.ok || !p.Plays()) { ++g_bad; return; } Stands("submit"); Check(Until(5, [] { return CallsAway() > 0; }), "a submit is away"); (void)p.Close(); }
    Player p; if (!p.ok) { ++g_bad; return; } p.mc->Run(); Check(Reads("does not answer", 10), "the next film's status text: " + LiveSeen()); Sleep(3000); const size_t own = p.sink->Count(); Check(own > 2 * g_fps && !p.Made(), F("its own pictures: %zu, %zu added", own, p.Made()));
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
std::atomic<int> g_left{ THREAD_PRIORITY_IDLE }; MMRESULT WINAPI Leaves(UINT ms) { if (t_from != g_delivers) g_left = GetThreadPriority(GetCurrentThread()); return timeEndPeriod(ms); }   // the same thread's last call
// ... and one that gives this program hardly a turn: all its threads but this one stand for 900 ms, again and again
class Starved {
public:
    Starved() : m_thread([this] {
        std::vector<HANDLE> all; all.reserve(256); const HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0); THREADENTRY32 t{ sizeof t };
        for (BOOL more = Thread32First(s, &t); more; more = Thread32Next(s, &t)) if (t.th32OwnerProcessID == GetCurrentProcessId() && t.th32ThreadID != GetCurrentThreadId()) if (const HANDLE h = OpenThread(THREAD_SUSPEND_RESUME, FALSE, t.th32ThreadID)) all.push_back(h);
        CloseHandle(s); while (!m_ends) { for (const HANDLE h : all) SuspendThread(h); Sleep(900); for (const HANDLE h : all) ResumeThread(h); Sleep(20); }   // nothing in between that another thread may hold
        for (const HANDLE h : all) CloseHandle(h);
    }) {}
    ~Starved() { m_ends = true; m_thread.join(); }
private:
    std::atomic<bool> m_ends{ false }; std::thread m_thread;
};
void StopsStarved()
{
    Player p; if (!p.ok || !p.Plays()) { ++g_bad; return; } Stands("submit"); Check(Until(5, [] { return CallsAway() > 0; }), "a call stands"); double s = 0; { const Starved full; s = p.Stop(); }
    constexpr double kTurn = 0.92; Check(s < 2 * kStop + 4 * kTurn, F("Stop took %.1f s by the user's clock", s));   // a turn until Stop has begun, one until the look that ends the wait, one each for the two threads it then hands over to Stands(nullptr); const double c = p.Close(); Check(c < kClose + kSlack, F("the close took %.1f s", c));
}
// a changed setting needs another graph, and its rebuild takes longer than anybody waits: the film goes on and the status text says why. Back soon, that graph is taken over; back later still, the film takes the engine again
void Rebuild(bool soon)
{
    SetEnvironmentVariableW(L"PUSHMPC_FILTER_SeamlessReload", L"0"); Player p; if (!p.ok || !p.Plays()) { ++g_bad; return; }
    Stands("reload"); Change(4); Check(Until(10, [] { return CallsAway() > 0; }), "the rebuild stands"); Check(Reads("does not answer", pm::kOpenBoundMs / 1000 + 5), "the status text: " + LiveSeen());
    if (!soon) Check(Until(20, [] { return Said("reload has not come back for "); }), "the call is given up");
    const size_t from = p.sink->Count(), made = p.Made(); Sleep(3000); Check(p.sink->Count() - from > 2.7 * g_fps && p.Made() == made, F("the film goes on: %zu pictures in 3 s, %zu added", p.sink->Count() - from, p.Made() - made)); Stands(nullptr);
    Check(Until(15, [&] { return p.Made() > made + 24; }), F("the call is back: %zu added pictures", p.Made() - made)); Check(Said("is taken over: ") == soon, soon ? "the late graph is taken over" : "the engine is opened again");
    SaysBack(); Whole(p.sink->All(), from, "behind the rebuild"); Ends(p, kSlack, kClose + kSlack);
}
// Stop and on again while that rebuild stands, before the film gave it up or behind that: the film has the engine again
void RebuildStops(bool late, bool full = false)
{
    if (full) Check(Hook("winmm.dll", "timeBeginPeriod", reinterpret_cast<void*>(&BeginsLate)) && Hook("avrt.dll", "AvSetMmThreadCharacteristicsW", reinterpret_cast<void*>(&Delivers)) && Hook("winmm.dll", "timeEndPeriod", reinterpret_cast<void*>(&Leaves)), "the filter's thread can begin late");
    SetEnvironmentVariableW(L"PUSHMPC_FILTER_SeamlessReload", L"0"); Player p; if (!p.ok || !p.Plays()) { ++g_bad; return; }
    Stands("reload"); Change(4); Check(Until(10, [] { return CallsAway() > 0; }), "the rebuild stands"); if (late) Check(Reads("does not answer", pm::kOpenBoundMs / 1000 + 5), "the status text: " + LiveSeen()); else Sleep(500);
    const double s = p.Stop(); Check(s < 2 * kStop + kSlack, F("Stop took %.1f s", s)); if (full) Check(g_left >= THREAD_PRIORITY_HIGHEST, F("the thread that Stop waited for left ahead of others: %d", g_left.load())); const size_t made = p.Made(); Stands(nullptr); if (full) g_lateBehind = Times("pushcore ACTIVE"); p.mc->Run(); Check(Until(15, [&] { return p.Made() > made + 24; }), F("on again: %zu added pictures", p.Made() - made));
    Check(!Said("output health: "), "and nobody took it for dead"); SaysBack(); Ends(p, kSlack, kClose + kSlack);
}
// a rebuild that fails: the film takes the engine anew, once; the second time it stays out
void Fails()
{
    SetEnvironmentVariableW(L"PUSHMPC_FILTER_SeamlessReload", L"0"); SetEnvironmentVariableA("PUSHCORE_STUB_FAIL", "3"); Player p; if (!p.ok || !p.Plays()) { ++g_bad; return; }
    const auto fails = [&](int smoother, size_t times) { Change(smoother); Check(Until(10, [&] { return Times("pushcore_reload -> ") >= times; }), F("rebuild %zu fails", times)); return p.Made(); };
    size_t made = fails(4, 1); Check(Until(15, [&] { return p.Made() > made + 24; }), F("the engine is opened anew: %zu added pictures", p.Made() - made)); SaysBack();
    const size_t from = p.sink->Count(); Sleep(2000); Whole(p.sink->All(), from, "the engine again");
    made = fails(5, 2); const size_t n = p.sink->Count(); Sleep(6000); Check(p.Made() <= made + 8 && p.sink->Count() > n + 5 * g_fps, F("the second time it stays out: %zu added, %zu pictures", p.Made() - made, p.sink->Count() - n));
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
// the core is told the film's own time of every picture, by which a film that is read ahead is found again: from the start, behind a seek, and at double speed
void FilmTimes()
{
    Player p; if (!p.ok || !p.Plays()) { ++g_bad; return; }
    const auto goes = [&] { const size_t made = p.Made(); return Until(15, [&] { return p.Made() > made + 24; }); };
    p.Seek(60); Check(goes(), "added pictures behind the seek"); Check(SUCCEEDED(p.ms->SetRate(2.0)), "double speed"); Check(goes(), "added pictures at double speed where it was"); p.Seek(120); Check(goes(), "added pictures at double speed"); Ends(p, kSlack, kClose + kSlack);
    struct Part { int64_t first = 0; int pictures = 0, wrong = 0; double speed = 0; }; std::vector<Part> parts;
    std::ifstream f(pm_env_str("PUSHCORE_STUB_LOG")); int64_t wasPts = 0, wasFilm = 0;
    for (std::string l; std::getline(f, l);) {
        long long pts = 0, film = 0; int disc = 0; unsigned ahead = 0; if (sscanf_s(l.c_str(), "submit pts %lld disc %d film %lld ahead %u", &pts, &disc, &film, &ahead) != 4) continue;
        if (parts.empty() || film < wasFilm || film - wasFilm > 20 * g_step) parts.push_back({ film });
        else {
            const double speed = double(film - wasFilm) / double(pts - wasPts), had = parts.back().speed;
            if (disc && had && std::fabs(speed - had) > 0.01) parts.push_back({ film });   // another speed from the same place on
            else { Part& x = parts.back(); ++x.pictures; x.speed = had ? had : speed; x.wrong += std::fabs(speed - x.speed) > 0.01; }
        }
        parts.back().wrong += std::llabs(film - (film + g_step / 2) / g_step * g_step) > 50 || ahead; wasPts = pts; wasFilm = film;   // ahead: nothing is read here
    }
    for (const Part& x : parts) Step(F("from %.2f s: %d pictures, %.2f of the film a second, %d wrong", double(x.first) / 1e7, x.pictures, x.speed, x.wrong));
    const auto is = [&](size_t i, double from, double until, double speed) { return i < parts.size() && parts[i].pictures >= 8 && !parts[i].wrong && parts[i].first >= int64_t(from * 1e7) - g_step && parts[i].first < int64_t(until * 1e7) && std::fabs(parts[i].speed - speed) < 0.01; };
    Check(parts.size() == 4 && is(1, 60, 62, 1) && is(2, 60, 120, 2) && is(3, 120, 122, 2) && !parts[0].wrong && parts[0].speed > 0.99 && parts[0].speed < 1.01, "every picture went with its own time in the film");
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
    Check(double(all) > 0.9 * 3 * g_fps * s && double(added) > 0.9 * 2 * g_fps * s, F("%zu pictures in %.1f s, %zu of them added", all, s, added)); Whole(p.sink->All(), from, "behind"); Ends(p, kSlack, kClose + kSlack);
}

// what a stream does to the film that plays (data/streams.txt), on both of the filter's ways
struct Turning { std::vector<Frame> frames; double least; bool pass; };
void Turns(const Turning& r)
{
    constexpr int kTurns = 5; const int kTurn = 4 * g_fps; g_frames = r.frames; g_turn = kTurn; g_ahead = 12; if (r.pass) _wputenv_s(L"PUSHMPC_TEST_SINK_PASS", L"1");
    Player p(double(kTurn * kTurns) / g_fps); if (!p.ok) { ++g_bad; return; } p.mc->Run(); Check(Until(kTurn * kTurns / g_fps + 8, [&] { p.Events(); return p.ended || p.aborted; }) && !p.aborted, "the film plays to its end");
    const auto got = p.sink->All(); Whole(got, 0, "the film"); Check(!g_noRoom, F("the decoder has room for every picture (none for %d)", g_noRoom.load()));
    std::vector<size_t> own(kTurns), made(kTurns); size_t all = 0, wrong = 0; std::string first;
    for (const Got& g : got) {
        const size_t turn = std::min<size_t>(size_t(g.at / g_step / kTurn), kTurns - 1); const Frame& f = FrameOf(g.Picture()); ++(g.Own() ? own : made)[turn]; all += g.Own();
        const bool right = (!r.pass || (g.w == f.w && g.h == f.h)) && g.ax * f.ay == g.ay * f.ax; if (right || !g.Own()) continue;
        if (!wrong++) first = F("picture %lld, %s: shown as %dx%d %d:%d", (long long)g.Picture(), f.Str().c_str(), g.w, g.h, g.ax, g.ay);
    }
    Check(!wrong, F("%zu pictures of another size or shape %s", wrong, first.c_str())); const double share = double(all) / (kTurn * kTurns); Check(share >= r.least, F("%.3f of the film's own pictures", share));
    for (size_t i = 0; i < kTurns; ++i) { const double part = double(made[i]) / (2 * kTurn); Check(r.pass ? !made[i] : part > 0.5, F("turn %zu: %zu of its own, %zu added", i, own[i], made[i])); }
    Ends(p, kSlack, kClose + kSlack);
}
// the graph's clock runs ahead in one step: to the film the same as a source that stood for as long
struct Lateness { double seconds; int ahead; double least; };
void Late(const Lateness& r)
{
    g_ahead = r.ahead; Player p; HRESULT hr = S_OK; if (!p.ok) { ++g_bad; return; } CBaseReferenceClock* const clock = new CBaseReferenceClock(L"film's clock", nullptr, &hr); clock->AddRef();
    { ComPtr<IMediaFilter> mf; p.graph.As(&mf); mf->SetSyncSource(clock); } if (!p.Plays()) { clock->Release(); return; }
    Step(F("the clock runs %.0f s ahead", r.seconds)); clock->SetTimeDelta(REFERENCE_TIME(r.seconds * 1e7)); Sleep(3000); const size_t from = p.sink->Count(); Sleep(5000); auto got = p.sink->All(); got.erase(got.begin(), got.begin() + ptrdiff_t(from));
    const std::string log = Log(); const char* const words = "the film plays "; const size_t at = log.rfind(words); const double by = at == std::string::npos ? 0 : std::atof(log.c_str() + at + std::strlen(words));
    size_t own = 0; int order = 0; int64_t last = -1; for (const Got& g : got) if (const int64_t n = g.Number(); n >= 0) { ++own; order += n <= last; last = n; } Check(!order, F("%d out of order or twice", order)); const double share = double(own) / (5 * g_fps);
    Check(share >= r.least && got.size() - own > own, F("%.2f of the film's own pictures, %zu added", share, got.size() - own)); Check(r.ahead ? by > r.seconds * 900 : !by, F("the film plays %.0f ms behind the clock", by));
    std::sort(got.begin(), got.end(), [](const Got& a, const Got& b) { return a.late < b.late; }); const double late = got.empty() ? 1e9 : got[got.size() / 2].late; Check(late < 50, F("the renderer has them on its clock's time: %.1f ms late in the middle", late));
    { ComPtr<IMediaFilter> mf; p.graph.As(&mf); (void)p.Stop(); mf->SetSyncSource(nullptr); } (void)p.Close(); clock->Release();
}
// the source stands, for picture and sound: behind that they are together again, by what the two renderers say alone, and the film has its pictures
struct Holed { Dry dry; Hole hole; int fps; double most; };
void Holes(const Holed& r)
{
    g_hole = r.hole; g_fps = r.fps; g_step = (10000000 + r.fps / 2) / r.fps;
    Player p(600, &r.dry); if (!p.ok || !p.Plays()) { ++g_bad; return; }
    constexpr int kBefore = 2, kBehind = 8, kAgain = 2; const double ends = HoleEnds(); Until(ends + kBehind - Now() + 0.5, [&] { LONGLONG at = 0; p.ms->GetCurrentPosition(&at); return false; });   // as a player does all the time: a clock stands only behind a time that somebody was told
    const auto got = p.sink->All(); std::string line; double worst = 0; int poor = 0;
    for (int i = -kBefore; i < kBehind; ++i) {   // second by second
        std::vector<double> apart; int own = 0, made = 0; for (const Got& g : got) if (g.s >= ends + i && g.s < ends + i + 1) { const int64_t n = g.Number(); ++(n < 0 ? made : own); if (n >= 0 && !std::isnan(g.sound)) apart.push_back((g.sound - double(n) / g_fps) * 1000); }
        std::sort(apart.begin(), apart.end()); const double mid = apart.empty() ? NAN : apart[apart.size() / 2]; line += F(" %d:%.0f/%d+%d", i, mid, own, made);
        if (i >= kAgain) { worst = std::max(worst, apart.empty() ? 1e9 : std::max(std::fabs(apart.front()), std::fabs(apart.back()))); poor += own < 0.9 * g_fps || (r.hole.ready && made < own); }
    }
    Step("second behind the hole: the sound's lead in ms / own pictures + added:" + line); Check(worst <= r.most, F("from %d s behind it on they are %.0f ms apart at most", kAgain, worst)); Check(!poor, F("%d of those seconds miss pictures", poor));
    Ends(p, kSlack, kClose + kSlack);
}
// its picture changes while the engine's graph is rebuilt for a changed setting, twice: the rebuilt graph is for a picture that is gone, and that is no fault of the engine's
void TurnsInRebuild()
{
    SetEnvironmentVariableW(L"PUSHMPC_FILTER_SeamlessReload", L"0"); g_frames = { {}, { 640, 384 } }; g_ahead = 12; Player p(40); if (!p.ok || !p.Plays()) { ++g_bad; return; }
    for (const auto& [smoother, frame] : { std::pair{ 4, 1 }, { 5, 0 } }) {
        const size_t turns = Times("pushcore is opened again for it"), gone = Times("the film needs that graph no more"); Stands("reload"); Change(smoother); Check(Until(10, [] { return CallsAway() > 0; }), "a rebuild is under way");
        g_frame = frame; Check(Until(5, [&] { return Times("pushcore is opened again for it") > turns; }), "the picture changes in the middle of it"); Sleep(300); Stands(nullptr);
        Check(Until(5, [&] { return Times("the film needs that graph no more") > gone; }), "the rebuilt graph goes"); const size_t made = p.Made(); Check(Until(5, [&] { return p.Made() > made + 24; }), F("added pictures come again: %zu", p.Made() - made));
    }
    Check(!Said("runtime fallback"), "the engine is not given up"); Whole(p.sink->All(), 0, "the film"); Ends(p, kSlack, kClose + kSlack);
}
Frame FrameFrom(const std::string& cell)   // <width>x<height>[:<shape>][:10]
{
    Frame f; f.ax = f.ay = 0; int n = 0; if (sscanf_s(cell.c_str(), "%dx%d%n", &f.w, &f.h, &n) != 2) return f; f.ten = cell.ends_with(":10");
    if (sscanf_s(cell.c_str() + n, ":%dx%d", &f.ax, &f.ay) != 2) f.ax = f.w, f.ay = f.h; return f;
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
    rows.push_back({ "the time of each picture in the film", FilmTimes, 75 });
    rows.push_back({ "slow once, then twice", Slow, 75 }); rows.push_back({ "a film behind one whose call is slow", Next, 60 }); rows.push_back({ "a film behind one whose close is slow", Closing, 60 }); rows.push_back({ "a rebuild that is late", [] { Rebuild(true); }, 75 }); rows.push_back({ "a rebuild that stands and comes back", [] { Rebuild(false); }, 90 }); for (const bool late : { false, true }) rows.push_back({ late ? "a rebuild is late, Stop and on again" : "a rebuild stands, Stop and on again", [late] { RebuildStops(late); }, 75 }); rows.push_back({ "a rebuild is late, Stop and on again on a full PC", [] { RebuildStops(true, true); }, 75 }); rows.push_back({ "a call stands, Stop on a full PC", StopsStarved, 60 }); rows.push_back({ "a rebuild that fails", Fails, 60 }); rows.push_back({ "slow where it may be", Longer, 60 }); rows.push_back({ "a card that takes its time", Behind, 60 }); rows.push_back({ "a paused film asks nothing", Rests, 60 }); rows.push_back({ "the film ends behind a lost graph", End, 60 });
    rows.push_back({ "a stream: another picture in a rebuild", TurnsInRebuild, 75 });
    const int read = rows::ForEach(rows::Table("streams.txt"), "", [&](const rows::Row& r) {
        if (r.rule == "late") { Lateness l{}; r.in >> l.seconds >> l.ahead; l.least = std::atof(r.want.c_str()); rows.push_back({ "a stream: " + r.id, [l] { Late(l); }, 75 }); }
        if (r.rule == "hole") {
            Holed h{}; std::string dry, then; r.in >> dry >> h.hole.seconds >> h.fps >> then; h.dry = dry == "back" ? Dry::Back : Dry::Stands; h.hole.at = 5; h.hole.ready = then == "ready"; h.most = std::atof(r.want.c_str());
            rows.push_back({ "a stream: " + r.id, [h] { Holes(h); }, 75 });
        }
        if (r.rule != "turns") return; Turning t{ {}, std::atof(r.want.c_str()), false }; for (std::string cell; r.in.Next(cell);) t.frames.push_back(FrameFrom(cell));
        for (const bool pass : { false, true }) { t.pass = pass; rows.push_back({ "a stream: " + r.id + (pass ? ", passed through" : ""), [t] { Turns(t); }, 60 }); }
    }); if (read <= 0) rows.push_back({ "the table of streams", [] { Check(false, "data/streams.txt is not there"); }, 5 });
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
