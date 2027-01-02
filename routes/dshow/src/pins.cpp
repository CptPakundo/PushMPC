#include "routes/dshow/src/pins.h"
#include "routes/dshow/src/filter.h"   // the output pin asks the filter which of its types pass through
#include "routes/dshow/src/log.h"

STDMETHODIMP CSideSample::QueryInterface(REFIID riid, void** ppv)
{
    if (riid == __uuidof(IMediaSideData)) { *ppv = static_cast<IMediaSideData*>(this); AddRef(); return S_OK; }
    if (riid == __uuidof(IPushMpcSideClear)) { *ppv = static_cast<IPushMpcSideClear*>(this); AddRef(); return S_OK; }
    return CMediaSample::QueryInterface(riid, ppv);
}
STDMETHODIMP CSideSample::GetSideData(GUID g, const BYTE** pp, size_t* pn)
{
    if (!pp || !pn) return E_POINTER;
    auto it = side.m.find(g);
    if (it == side.m.end()) return E_FAIL;
    *pp = it->second.data(); *pn = it->second.size();
    return S_OK;
}
HRESULT CSideMemAllocator::Alloc()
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
STDMETHODIMP CPushInPin::GetAllocator(IMemAllocator** pp)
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
// buffers of at least so many bytes; nobody may hold one meanwhile (else VFW_E_BUFFERS_OUTSTANDING, and they stay as they are)
static HRESULT MakeRoom(IMemAllocator* a, long bytes, bool streams)
{
    ALLOCATOR_PROPERTIES p = {}, got = {};
    HRESULT hr = a ? a->GetProperties(&p) : VFW_E_NO_ALLOCATOR;
    if (SUCCEEDED(hr) && p.cbBuffer < bytes) {
        p.cbBuffer = bytes;
        a->Decommit();
        hr = a->SetProperties(&p, &got);
        if (SUCCEEDED(hr) && got.cbBuffer < bytes) hr = E_FAIL;
        Log(std::format("buffers for another picture: {} of {} bytes -> 0x{:08X}", got.cBuffers, got.cbBuffer, uint32_t(hr)));
    }
    const HRESULT on = a && streams ? a->Commit() : S_OK;   // also where a renderer let go of its buffers and then refused
    return FAILED(hr) ? hr : on;
}
HRESULT CPushInPin::CheckMediaType(const CMediaType* mt)
{
    return IsConnected() ? static_cast<CPushMpcFilter*>(m_pFilter)->CheckInputChange(mt) : CTransformInputPin::CheckMediaType(mt);
}
STDMETHODIMP CPushInPin::ReceiveConnection(IPin* from, const AM_MEDIA_TYPE* mt)
{
    CAutoLock lck(m_pLock);
    if (!IsConnected() || !from || !mt || !IsEqualObject(from, m_Connected)) return CTransformInputPin::ReceiveConnection(from, mt);
    const CMediaType next(*mt);
    HRESULT hr = CheckMediaType(&next);
    if (hr == S_OK) hr = MakeRoom(m_pAllocator, CPushMpcFilter::BytesOf(next), !IsStopped());
    if (SUCCEEDED(hr)) { m_agreed = next; m_hasAgreed = true; }
    return hr;
}
bool CPushInPin::TakeAgreed(CMediaType& mt)
{
    CAutoLock lck(m_pLock);
    if (!std::exchange(m_hasAgreed, false)) return false;
    mt = m_agreed;
    return true;
}
STDMETHODIMP CD3D11Sample::QueryInterface(REFIID riid, void** ppv)
{
    if (riid == __uuidof(IMediaSampleD3D11)) { *ppv = static_cast<IMediaSampleD3D11*>(this); AddRef(); return S_OK; }
    if (riid == __uuidof(IMediaSideData)) { *ppv = static_cast<IMediaSideData*>(this); AddRef(); return S_OK; }
    return CMediaSample::QueryInterface(riid, ppv);
}
STDMETHODIMP CD3D11Sample::GetD3D11Texture(int nView, ID3D11Texture2D** ppTexture, UINT* pArraySlice)
{
    if (nView != 0 || !ppTexture || !tex) return E_INVALIDARG;
    *ppTexture = tex.Get(); tex->AddRef();
    if (pArraySlice) *pArraySlice = 0;
    return S_OK;
}
STDMETHODIMP CD3D11Sample::GetSideData(GUID g, const BYTE** pp, size_t* pn)
{
    if (!pp || !pn) return E_POINTER;
    auto it = side.m.find(g);
    if (it == side.m.end()) return E_FAIL;
    *pp = it->second.data(); *pn = it->second.size();
    return S_OK;
}
HRESULT CD3D11Allocator::EnsureTexture(ID3D11Device* dev, CD3D11Sample* s, const OutFmt& f)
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
HRESULT CD3D11Allocator::Alloc()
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
void CD3D11Allocator::ReallyFree()
{
    CMediaSample* s;
    while ((s = m_lFree.RemoveHead()) != nullptr) delete s;
    m_lAllocated = 0;
}

ComPtr<IBaseFilter> FilterOf(IPin* pin)
{
    ComPtr<IBaseFilter> f;
    PIN_INFO pi = {};
    if (pin && SUCCEEDED(pin->QueryPinInfo(&pi))) f.Attach(pi.pFilter);
    return f;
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
HRESULT CPushOutPin::Renew(const CMediaType& mt, long bytes)
{
    constexpr int kTries = 10; constexpr DWORD kTryMs = 10;   // as long as LAV Video waits for a renderer that still holds a picture
    HRESULT hr = m_Connected->ReceiveConnection(this, &mt);
    for (int i = 0; hr == VFW_E_BUFFERS_OUTSTANDING && i < kTries; ++i) { Sleep(kTryMs); hr = m_Connected->ReceiveConnection(this, &mt); }
    const HRESULT taken = SUCCEEDED(hr) ? S_OK : m_Connected->QueryAccept(&mt);   // a renderer without that call takes the type with the picture
    const HRESULT room = MakeRoom(m_pAllocator, taken == S_OK ? bytes : 0, !IsStopped());
    Log(std::format("another picture for the renderer: ReceiveConnection -> 0x{:08X}{}, buffers -> 0x{:08X}", uint32_t(hr), SUCCEEDED(hr) ? std::string() : std::format(", QueryAccept -> 0x{:08X}", uint32_t(taken)), uint32_t(room)));
    if (taken != S_OK) return FAILED(taken) ? taken : VFW_E_TYPE_NOT_ACCEPTED;
    return FAILED(room) ? room : SetMediaType(&mt);
}
