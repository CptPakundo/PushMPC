// SPDX-License-Identifier: GPL-3.0-or-later
// rtx_stand.cpp: VLC's stage for RTX Video HDR in the output's test programs: VLC's own file, which needs such a card, or, while stand::rtx holds a picture of the film's size (HDR10),
// one that makes that picture of any film, on every device
#include <cstdint>
#include <vector>
#define D3D11_TonemapperCreate PM_CardsCreate
#define D3D11_TonemapperProcess PM_CardsProcess
#include "../vlc3/modules/video_output/win32/d3d11_tonemap.cpp"
#undef D3D11_TonemapperCreate
#undef D3D11_TonemapperProcess

namespace stand { std::vector<uint32_t> rtx; }

extern "C" d3d11_tonemapper *D3D11_TonemapperCreate(vlc_object_t *vd, d3d11_device_t *d, const video_format_t *in)
{
    if (stand::rtx.empty()) return PM_CardsCreate(vd, d, in);
    if (!is_d3d11_opaque(in->i_chroma) || stand::rtx.size() != size_t(in->i_width) * in->i_height) return nullptr;
    d3d11_tonemapper *t = new d3d11_tonemapper();
    t->d3d_fmt = D3D11_RenderFormat(DXGI_FORMAT_R10G10B10A2_UNORM, false); t->Width = in->i_width; t->Height = in->i_height;
    D3D11_TEXTURE2D_DESC of = {}; of.Width = t->Width; of.Height = t->Height; of.MipLevels = of.ArraySize = of.SampleDesc.Count = 1; of.Format = DXGI_FORMAT_R10G10B10A2_UNORM; of.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA px = { stand::rtx.data(), UINT(t->Width * sizeof(uint32_t)), 0 };
    ComPtr<ID3D11Texture2D> picture;
    if (FAILED(d->d3ddevice->CreateTexture2D(&of, &px, &picture)) || FAILED(d->d3ddevice->CreateShaderResourceView(picture.Get(), nullptr, &t->SRV))) { delete t; return nullptr; }
    t->picsys.context = d->d3dcontext; t->picsys.texture[0] = picture.Get(); t->picsys.resourceView[0] = t->SRV.Get();   // the view keeps the picture
    return t;
}
extern "C" HRESULT D3D11_TonemapperProcess(vlc_object_t *vd, d3d11_tonemapper *t, picture_sys_t *film) { return t->processor ? PM_CardsProcess(vd, t, film) : S_OK; }
