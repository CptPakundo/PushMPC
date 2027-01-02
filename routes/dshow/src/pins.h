// The filter's pins, allocators and samples: input samples that carry side data, output samples that are D3D11 textures, and the
// output formats those textures have.
#pragma once
#include <streams.h>
#include <d3d11_4.h>
#include <wrl/client.h>
#include <format>
#include <string>
#include "ID3DVideoMemoryConfiguration.h"
#include "IMediaSideData.h"
#include "routes/dshow/src/PushMpcHdrOut.h"   // SideData

using Microsoft::WRL::ComPtr;

// ------------------------------------------------------------------------------------------------ output formats
// NV12/P010 = the source format (pass-through); Y416/Y410/P010H = processed HDR10 output (in that order of preference)
enum class Fmt { None, BGRA, Y410, NV12, P010, P010H, Y416 };
inline const char* FmtName(Fmt f) { switch (f) { case Fmt::BGRA: return "ARGB32 (BGRA)"; case Fmt::Y410: return "Y410"; case Fmt::Y416: return "Y416"; case Fmt::NV12: return "NV12"; case Fmt::P010: return "P010"; case Fmt::P010H: return "P010 (HDR10 output)"; default: return "none"; } }
inline DXGI_FORMAT Dxgi(Fmt f) { switch (f) { case Fmt::BGRA: return DXGI_FORMAT_B8G8R8A8_UNORM; case Fmt::Y410: return DXGI_FORMAT_Y410; case Fmt::Y416: return DXGI_FORMAT_Y416; case Fmt::NV12: return DXGI_FORMAT_NV12; case Fmt::P010: case Fmt::P010H: return DXGI_FORMAT_P010; default: return DXGI_FORMAT_UNKNOWN; } }
inline constexpr int kHalfRows420 = 3;   // rows of a 4:2:0 picture in half heights: luma 2, chroma 1
inline bool IsHdrFmt(Fmt f) { return f == Fmt::Y410 || f == Fmt::Y416 || f == Fmt::P010H; }
struct OutFmt {
    Fmt fmt = Fmt::None;
    UINT w = 0, h = 0;
    DWORD arX = 0, arY = 0;   // the shape on the screen
    bool operator==(const OutFmt&) const = default;
    std::string Str() const { return std::format("{} {}x{} ({}:{})", FmtName(fmt), w, h, arX, arY); }
};
// Input side: LAV attaches side data (HDR mastering metadata, content light level, Dolby Vision RPU) only to samples
// that implement IMediaSideData, i.e. samples of the downstream pin's allocator. The input pin's allocator is a memory
// allocator whose samples carry it; the filter clears it after each frame (samples are recycled).
interface __declspec(uuid("6D3A6E2B-5B0B-4C9E-9F43-2B3C8B6C1A71")) IPushMpcSideClear : public IUnknown { STDMETHOD_(void, ClearSide)() PURE; };
class CSideSample : public CMediaSample, public IMediaSideData, public IPushMpcSideClear
{
public:
    CSideSample(CBaseAllocator* a, HRESULT* phr, LPBYTE buf, LONG len) : CMediaSample(NAME("PushMpc input sample"), a, phr, buf, len) {}
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override;
    STDMETHODIMP_(ULONG) AddRef() override { return CMediaSample::AddRef(); }
    STDMETHODIMP_(ULONG) Release() override { return CMediaSample::Release(); }
    STDMETHODIMP SetSideData(GUID g, const BYTE* p, size_t n) override { if (!p || !n) return E_POINTER; side.m[g] = std::vector<BYTE>(p, p + n); return S_OK; }
    STDMETHODIMP GetSideData(GUID g, const BYTE** pp, size_t* pn) override;
    STDMETHODIMP_(void) ClearSide() override { side.m.clear(); }
    SideData side;
};
class CSideMemAllocator : public CMemAllocator
{
public:
    CSideMemAllocator(HRESULT* phr) : CMemAllocator(NAME("PushMpc input allocator"), nullptr, phr) {}
protected:
    HRESULT Alloc() override;
};
class CPushInPin : public CTransformInputPin
{
public:
    CPushInPin(CTransformFilter* f, HRESULT* phr) : CTransformInputPin(NAME("PushMpc input"), f, phr, L"Input") {}
    STDMETHODIMP GetAllocator(IMemAllocator** pp) override;
    // While connected, a new type for the film that plays (another size, shape or bit depth): the decoder asks here on its streaming thread, before the first picture of that type. It is taken
    // whenever the filter takes its format, and the buffers are agreed anew for it: a decoder that is refused (LAV Video) writes the new picture into the old, smaller buffer all the same
    STDMETHODIMP ReceiveConnection(IPin* from, const AM_MEDIA_TYPE* mt) override;
    HRESULT CheckMediaType(const CMediaType* mt) override;
    bool TakeAgreed(CMediaType& mt);   // the type agreed that way, once: for the next sample, should that carry none itself
    void SetMt(const CMediaType& mt) { CAutoLock lck(m_pLock); m_mt = mt; }
private:
    CMediaType m_agreed; bool m_hasAgreed = false;   // under m_pLock
};

class CD3D11Sample : public CMediaSample, public IMediaSampleD3D11, public IMediaSideData
{
public:
    CD3D11Sample(CBaseAllocator* a, HRESULT* phr) : CMediaSample(NAME("PushMpc D3D11 sample"), a, phr, nullptr, 0) {}
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override;
    STDMETHODIMP_(ULONG) AddRef() override { return CMediaSample::AddRef(); }
    STDMETHODIMP_(ULONG) Release() override { return CMediaSample::Release(); }
    STDMETHODIMP GetD3D11Texture(int nView, ID3D11Texture2D** ppTexture, UINT* pArraySlice) override;
    STDMETHODIMP SetSideData(GUID g, const BYTE* p, size_t n) override { if (!p || !n) return E_POINTER; side.m[g] = std::vector<BYTE>(p, p + n); return S_OK; }
    STDMETHODIMP GetSideData(GUID g, const BYTE** pp, size_t* pn) override;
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
    static HRESULT EnsureTexture(ID3D11Device* dev, CD3D11Sample* s, const OutFmt& f);
protected:
    void Free() override { ReallyFree(); }
    HRESULT Alloc() override;
    void ReallyFree();
};

// ------------------------------------------------------------------------------------------------ pins
class CPushOutPin : public CTransformOutputPin
{
public:
    CPushOutPin(CTransformFilter* f, HRESULT* phr) : CTransformOutputPin(NAME("PushMpc output"), f, phr, L"Output") {}
    HRESULT InitAllocator(IMemAllocator** ppAlloc) override;
    CD3D11Allocator* ours = nullptr; // set by InitAllocator in processed mode (the pin's m_pAllocator holds the reference)
    void SetMt(const CMediaType& mt) { CAutoLock lck(m_pLock); m_mt = mt; }
    HRESULT Renew(const CMediaType& mt, long bytes);   // the connection goes on with this type and buffers of at least so many bytes, as a decoder asks its renderer for it (streaming thread)
};
ComPtr<IBaseFilter> FilterOf(IPin* pin);   // the filter a pin belongs to; none for no pin
