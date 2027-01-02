// sink.h: the renderer of the offscreen DirectShow hosts (sink_host, filter_film_test). It draws nothing and opens no window; its input pin offers what the filter's processed output needs from
// MPC Video Renderer (ID3D11DecoderConfiguration: the filter's own D3D11 device and sample allocator are taken) and it takes the processed formats only, so no run passes the film through unsaid.
// Needs BaseClasses (streams.h) and MPC Video Renderer's Include folder; the includer defines the side data GUIDs once (initguid.h before IMediaSideData.h).
#pragma once
#include <streams.h>
#include <d3d11.h>
#include <dvdmedia.h>
#include <ID3DVideoMemoryConfiguration.h>
#include <IMediaSideData.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>
#include "../../../base/env.h"
#include "../../../logic/hdr/side_trace.h"
#include "graph_tool.h"

namespace {

// {6E7C1D3A-2B8F-4C55-9D61-3A0F5B2E7C11}: this sink's class id (not registered anywhere)
const CLSID kSink = { 0x6E7C1D3A, 0x2B8F, 0x4C55, { 0x9D, 0x61, 0x3A, 0x0F, 0x5B, 0x2E, 0x7C, 0x11 } };
const GUID kY410 = { 0x30313459, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 } };
const GUID kY416 = { 0x36313459, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 } };

inline bool SinkPasses() { static const bool pass = pm_wenv(L"PUSHMPC_TEST_SINK_PASS") != nullptr; return pass; }   // the pass-through leg: the source formats only
inline VIDEOINFOHEADER2* Vih2(const CMediaType& mt) { return mt.formattype == FORMAT_VideoInfo2 && mt.cbFormat >= sizeof(VIDEOINFOHEADER2) ? reinterpret_cast<VIDEOINFOHEADER2*>(mt.pbFormat) : nullptr; }
// The pass-through leg's buffers, as MPC Video Renderer has them (CCustomAllocator): a picture whose rows are not on its step gets wider ones, and the type that says so comes with the buffer
class CSinkBuffers : public CMemAllocator {
public:
    explicit CSinkBuffers(HRESULT* phr) : CMemAllocator(L"PushMPC test sink buffers", nullptr, phr) {}
    STDMETHODIMP GetBuffer(IMediaSample** s, REFERENCE_TIME* a, REFERENCE_TIME* b, DWORD flags) override { const HRESULT hr = CMemAllocator::GetBuffer(s, a, b, flags); if (SUCCEEDED(hr) && wider.cbFormat) (*s)->SetMediaType(&wider); return hr; }
    STDMETHODIMP SetProperties(ALLOCATOR_PROPERTIES* want, ALLOCATOR_PROPERTIES* got) override { ALLOCATOR_PROPERTIES p = *want; p.cbBuffer = std::max(p.cbBuffer, long(wider.GetSampleSize())); return CMemAllocator::SetProperties(&p, got); }
    CMediaType wider;
};

class CSinkPin : public CRendererInputPin, public ID3D11DecoderConfiguration {
public:
    CSinkPin(CBaseRenderer* r, HRESULT* phr) : CRendererInputPin(r, phr, L"In") {}
    ~CSinkPin() { if (m_dev) m_dev->Release(); if (m_buffers) m_buffers->Release(); }
    DECLARE_IUNKNOWN
    STDMETHODIMP NonDelegatingQueryInterface(REFIID riid, void** ppv) override
    {
        if (riid == __uuidof(ID3D11DecoderConfiguration)) return GetInterface(static_cast<ID3D11DecoderConfiguration*>(this), ppv);
        return CRendererInputPin::NonDelegatingQueryInterface(riid, ppv);
    }
    // the filter brings its own allocator (D3D11 samples), but on the pass-through leg
    STDMETHODIMP GetAllocator(IMemAllocator** pp) override
    {
        if (pp) *pp = nullptr;
        if (!SinkPasses()) return VFW_E_NO_ALLOCATOR;
        HRESULT hr = S_OK; if (!m_buffers) { m_buffers = new CSinkBuffers(&hr); m_buffers->AddRef(); }
        Propose(); return m_buffers->QueryInterface(IID_IMemAllocator, reinterpret_cast<void**>(pp));
    }
    // another type while it is connected (CVideoRendererInputPin::ReceiveConnection): its buffers are made anew, and the type is taken at once
    STDMETHODIMP ReceiveConnection(IPin* from, const AM_MEDIA_TYPE* mt) override
    {
        CAutoLock lk(m_pLock); if (!IsConnected() || !SinkPasses() || !m_buffers) return CRendererInputPin::ReceiveConnection(from, mt);
        const CMediaType next(*mt); if (FAILED(CheckMediaType(&next))) return VFW_E_TYPE_NOT_ACCEPTED;
        ++renewed; ALLOCATOR_PROPERTIES p = {}, got = {}; const VIDEOINFOHEADER2* const v = Vih2(next); m_buffers->Decommit(); m_buffers->GetProperties(&p); m_buffers->wider.ResetFormatBuffer();
        p.cbBuffer = v ? long(Step(v->bmiHeader.biWidth)) * labs(v->bmiHeader.biHeight) * v->bmiHeader.biBitCount / 8 : 0;
        if (FAILED(m_buffers->SetProperties(&p, &got)) || FAILED(m_buffers->Commit())) return E_FAIL;
        if (SetMediaType(&next) != S_OK) return VFW_E_TYPE_NOT_ACCEPTED;
        Propose(); return S_OK;
    }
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
    const CMediaType& Type() const { return m_mt; }
    int activations = 0, renewed = 0;   // renewed: how often its buffers were made anew while it was connected
private:
    static LONG Step(LONG w) { return (w + 63) & ~63; }
    void Propose()
    {
        CMediaType w(m_mt); m_buffers->wider.ResetFormatBuffer(); VIDEOINFOHEADER2* const v = Vih2(w); if (!v || Step(v->bmiHeader.biWidth) == v->bmiHeader.biWidth) return;
        v->bmiHeader.biWidth = Step(v->bmiHeader.biWidth); v->bmiHeader.biSizeImage = DWORD(v->bmiHeader.biWidth * labs(v->bmiHeader.biHeight) * v->bmiHeader.biBitCount / 8); w.SetSampleSize(v->bmiHeader.biSizeImage);
        if (m_Connected && m_Connected->QueryAccept(&w) == S_OK) m_buffers->wider = w;
    }
    ID3D11Device* m_dev = nullptr; CSinkBuffers* m_buffers = nullptr;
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
        const bool pass = SinkPasses();
        static const GUID kP010 = { 0x30313050, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 } };
        if (pass ? (s == MEDIASUBTYPE_NV12 || s == kP010) : (s == kY416 || s == kY410 || s == MEDIASUBTYPE_ARGB32)) { lastSubtype = s; return S_OK; }
        ++refused;
        return VFW_E_TYPE_NOT_ACCEPTED;
    }
    // when a picture is drawn, as MPC Video Renderer has it (CBaseVideoRenderer2::ShouldDrawSampleNow): at once where it is due within 8 ms by what the clock says, late ones too; else the clock wakes it
    HRESULT ShouldDrawSampleNow(IMediaSample*, REFERENCE_TIME* from, REFERENCE_TIME* to) override
    {
        constexpr REFERENCE_TIME kEarly = 80000; if (*from >= kEarly) { *from -= kEarly; *to -= kEarly; }
        REFERENCE_TIME now = 0; m_pClock->GetTime(&now); return now - m_tStart >= *from ? S_OK : S_FALSE;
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

}  // namespace
