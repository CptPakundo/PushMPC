// The status text on a Direct3D 11 picture: the painter's parts (logic/status/status_box.h) as one texture, and where it lies and what the film keeps
// under it: t2 and b5 of filter_output.hlsl, whose OsdApply lays it. Copied to the card only when it is another picture. The filter's and osd_picture's.
#pragma once
#include <algorithm>
#include <iterator>
#include <utility>
#include <d3d11.h>
#include <wrl/client.h>
#include "../../../logic/status/status_box.h"

namespace pm {

class OsdLayer {
public:
    // the box for the pictures drawn from now on, null = none. ctx: the immediate context, where the draws end up. false = the card refused: said
    // once a device
    bool Take(ID3D11Device* dev, ID3D11DeviceContext* ctx, const std::shared_ptr<const StatusPicture>& now)
    {
        if (now == m_now && dev == m_dev) return true;
        if (dev != m_dev) *this = OsdLayer();   // a new device: nothing of the old one's serves
        m_now = now; m_dev = dev;
        if (!now) { m_tex.Reset(); m_view.Reset(); }
        Place p;
        const CD3D11_BUFFER_DESC bd(sizeof(Place), D3D11_BIND_CONSTANT_BUFFER);
        const bool ok = (m_place || SUCCEEDED(dev->CreateBuffer(&bd, nullptr, &m_place))) && (!now || Copy(dev, ctx, { now->text.get(), now->graphs.get() }, p));
        if (!ok) p = {};
        if (m_place) ctx->UpdateSubresource(m_place.Get(), 0, nullptr, &p, 0, 0);
        return ok || std::exchange(m_said, true);
    }
    void Bind(ID3D11DeviceContext* to, bool compute) const
    {
        ID3D11Buffer* const b = m_place.Get(); ID3D11ShaderResourceView* const v = m_view.Get();
        if (compute) { to->CSSetConstantBuffers(kPlaceSlot, 1, &b); to->CSSetShaderResources(kCanvasSlot, 1, &v); } else { to->PSSetConstantBuffers(kPlaceSlot, 1, &b); to->PSSetShaderResources(kCanvasSlot, 1, &v); }
    }

private:
    static constexpr UINT kPlaceSlot = 5, kCanvasSlot = 2;   // b5, t2
    struct alignas(16) Place { int x = 0, y = 0, w = 0, h = 0; OsdUnder under; };   // cbuffer O
    static_assert(sizeof(Place) == 32, "cbuffer O: int4 osdAt, float3 osdUnder");
    bool Copy(ID3D11Device* dev, ID3D11DeviceContext* ctx, const StatusPart* const (&parts)[2], Place& p)
    {
        int x1 = 0, y1 = 0;
        for (const StatusPart* s : parts) if (s && s->canvas.w > 0) {
            const OsdCanvas& c = s->canvas; const bool first = p.w == 0;
            p.x = first ? c.x : std::min(p.x, c.x); p.y = first ? c.y : std::min(p.y, c.y); x1 = std::max(x1, c.x + c.w); y1 = std::max(y1, c.y + c.h);
            p.w = x1 - p.x; p.h = y1 - p.y; p.under = s->under;
        }
        if (!p.w) return true;
        if (D3D11_TEXTURE2D_DESC had{}; !m_tex || (m_tex->GetDesc(&had), int(had.Width) != p.w || int(had.Height) != p.h)) {
            m_tex.Reset(); m_view.Reset(); std::fill(std::begin(m_serial), std::end(m_serial), 0);
            const CD3D11_TEXTURE2D_DESC td(DXGI_FORMAT_B8G8R8A8_UNORM, UINT(p.w), UINT(p.h), 1, 1, D3D11_BIND_SHADER_RESOURCE);
            const std::vector<uint8_t> none(size_t(p.w) * size_t(p.h) * 4); const D3D11_SUBRESOURCE_DATA sd{ none.data(), UINT(p.w) * 4, 0 };
            if (FAILED(dev->CreateTexture2D(&td, &sd, &m_tex)) || FAILED(dev->CreateShaderResourceView(m_tex.Get(), nullptr, &m_view))) return false;
        }
        for (size_t i = 0; i < std::size(parts); ++i) if (const StatusPart* s = parts[i]; s && s->canvas.w > 0 && s->serial != m_serial[i]) {
            const OsdCanvas& c = s->canvas; const CD3D11_BOX at(c.x - p.x, c.y - p.y, 0, c.x - p.x + c.w, c.y - p.y + c.h, 1);
            ctx->UpdateSubresource(m_tex.Get(), 0, &at, c.bgra.data(), UINT(c.w) * 4, 0); m_serial[i] = s->serial;
        }
        return true;
    }
    template <class T> using Com = Microsoft::WRL::ComPtr<T>;
    Com<ID3D11Texture2D> m_tex; Com<ID3D11ShaderResourceView> m_view; Com<ID3D11Buffer> m_place;
    uint64_t m_serial[2] = {}; std::shared_ptr<const StatusPicture> m_now; ID3D11Device* m_dev = nullptr; bool m_said = false;
};

}  // namespace pm
