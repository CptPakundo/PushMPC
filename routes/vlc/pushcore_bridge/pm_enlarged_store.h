// pm_enlarged_store.h: the bridge's enlarged pictures (pm_enlarged.h): made on demand on the player's device, drawn by the bridge, held by the texture they hang on and by the output
// that shows one. One given back goes to the next picture; one that comes back without a look at it was drawn by nobody (Unseen). The store may close while some are on their way: each of them ends with its last holder. Any thread may be that one.
#pragma once
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>
#include "pm_enlarged.h"
#include "../../../platform/gpu/adapter.h"   // kVideoMemoryLeft

namespace pmpc {

class EnlargedStore {
public:
    static constexpr int kUsual = 8;   // on their way at once with drawings held for two or three pictures; so many stay for the next ones, more are freed as they come back
    using Room = std::function<bool(uint64_t& budget, uint64_t& usage)>;   // the card's memory now (platform/gpu/adapter.h); false: not known
    struct Shape {
        uint32_t w = 0, h = 0; int bits = 8, matrix = 1, range = 1;
        bool operator==(const Shape&) const = default;
        uint64_t Bytes() const { const uint64_t luma = uint64_t(w) * h * (bits > 8 ? 2 : 1); return luma + luma / 2; }   // 4:2:0
    };
    class Picture final : public Enlarged {
    public:
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override { if (!out) return E_POINTER; *out = id == __uuidof(IUnknown) ? static_cast<IUnknown*>(this) : nullptr; if (!*out) return E_NOINTERFACE; AddRef(); return S_OK; }
        ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refs; }
        ULONG STDMETHODCALLTYPE Release() override { const ULONG left = --m_refs; if (!left) Back(this); return left; }
        void STDMETHODCALLTYPE Look(EnlargedLook* o) override { seen = true; *o = { srv[0].Get(), srv[1].Get(), shape.w, shape.h, shape.bits, shape.matrix, shape.range }; }
        Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv[2];   // luma, chroma: where the bridge draws
    private:
        friend class EnlargedStore;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv[2];
        Shape shape;
        std::atomic<bool> seen{ false };
        std::shared_ptr<struct EnlargedBooks> books;
        std::atomic<ULONG> m_refs{ 0 };
    };

    EnlargedStore() = default;
    ~EnlargedStore() { Close(); }
    EnlargedStore(const EnlargedStore&) = delete;
    EnlargedStore& operator=(const EnlargedStore&) = delete;

    void Open(ID3D11Device* dev, const Shape& s, Room room);   // another shape: a new store, what is on its way stays as it is
    void Close();
    // room for so many of them
    static bool Fits(const Room& room, const Shape& s, int n) { uint64_t budget = 0, usage = 0; return !room || !room(budget, usage) || budget >= usage + pm::kVideoMemoryLeft + s.Bytes() * uint64_t(n); }
    Microsoft::WRL::ComPtr<Picture> Take();                    // null: no room, or the device makes none
    int OnTheirWay() const;
    int Most() const;                                          // ... at once so far
    int Unseen() const;                                        // so many came back one after the other and nobody had looked at them
    double UnseenS() const;                                    // ... and for so many seconds
    void Seen();                                               // those so far say nothing: nobody was to look

private:
    static void Back(Picture* p);
    Microsoft::WRL::ComPtr<ID3D11Device> m_dev;
    Shape m_shape;
    Room m_room;
    std::shared_ptr<struct EnlargedBooks> m_books;
};

struct EnlargedBooks { std::mutex lock; std::vector<EnlargedStore::Picture*> free; int out = 0, most = 0, unseen = 0; bool open = true; std::chrono::steady_clock::time_point since; };

inline void EnlargedStore::Open(ID3D11Device* dev, const Shape& s, Room room)
{
    m_room = std::move(room);
    if (m_books && m_dev.Get() == dev && m_shape == s) return;
    Close();
    m_dev = dev; m_shape = s; m_books = std::make_shared<EnlargedBooks>();
}
inline void EnlargedStore::Close()
{
    if (!m_books) return;
    std::vector<Picture*> free;
    { const std::lock_guard<std::mutex> l(m_books->lock); m_books->open = false; free.swap(m_books->free); }
    for (Picture* p : free) delete p;
    m_books.reset(); m_dev.Reset();
}
inline void EnlargedStore::Back(Picture* p)
{
    const std::shared_ptr<EnlargedBooks> b = p->books;
    {
        const std::lock_guard<std::mutex> l(b->lock);
        --b->out;
        b->unseen = p->seen.exchange(false) ? 0 : b->unseen + 1;
        if (b->unseen == 1) b->since = std::chrono::steady_clock::now();
        if (b->open && b->free.size() < size_t(kUsual)) { b->free.push_back(p); return; }
    }
    delete p;
}
inline int EnlargedStore::OnTheirWay() const { if (!m_books) return 0; const std::lock_guard<std::mutex> l(m_books->lock); return m_books->out; }
inline int EnlargedStore::Most() const { if (!m_books) return 0; const std::lock_guard<std::mutex> l(m_books->lock); return m_books->most; }
inline void EnlargedStore::Seen() { if (!m_books) return; const std::lock_guard<std::mutex> l(m_books->lock); m_books->unseen = 0; }
inline int EnlargedStore::Unseen() const { if (!m_books) return 0; const std::lock_guard<std::mutex> l(m_books->lock); return m_books->unseen; }
inline double EnlargedStore::UnseenS() const { if (!m_books) return 0; const std::lock_guard<std::mutex> l(m_books->lock); return m_books->unseen ? std::chrono::duration<double>(std::chrono::steady_clock::now() - m_books->since).count() : 0; }
inline Microsoft::WRL::ComPtr<EnlargedStore::Picture> EnlargedStore::Take()
{
    using Microsoft::WRL::ComPtr;
    if (!m_books) return nullptr;
    Picture* p = nullptr;
    { const std::lock_guard<std::mutex> l(m_books->lock); if (!m_books->free.empty()) { p = m_books->free.back(); m_books->free.pop_back(); } }
    if (!p) {
        if (!Fits(m_room, m_shape, 1)) return nullptr;
        const bool ten = m_shape.bits > 8;
        D3D11_TEXTURE2D_DESC d = {};
        d.Width = m_shape.w; d.Height = m_shape.h; d.MipLevels = d.ArraySize = 1; d.Format = ten ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12; d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> t;
        auto made = std::make_unique<Picture>();
        bool ok = SUCCEEDED(m_dev->CreateTexture2D(&d, nullptr, &t));
        for (int i = 0; ok && i < 2; ++i) {
            const DXGI_FORMAT f = i ? (ten ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM) : ten ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM;
            D3D11_RENDER_TARGET_VIEW_DESC r = {}; r.Format = f; r.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            D3D11_SHADER_RESOURCE_VIEW_DESC v = {}; v.Format = f; v.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; v.Texture2D.MipLevels = 1;
            ok = SUCCEEDED(m_dev->CreateRenderTargetView(t.Get(), &r, &made->rtv[i])) && SUCCEEDED(m_dev->CreateShaderResourceView(t.Get(), &v, &made->srv[i]));
        }
        if (!ok) return nullptr;
        made->shape = m_shape; made->books = m_books;
        p = made.release();
    }
    { const std::lock_guard<std::mutex> l(m_books->lock); m_books->most = std::max(m_books->most, ++m_books->out); }
    return ComPtr<Picture>(p);
}

}  // namespace pmpc
