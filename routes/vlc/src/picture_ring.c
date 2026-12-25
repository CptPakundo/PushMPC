/*
 * picture_ring.c: our own D3D11 output pictures (Windows).
 *
 * Licence: GPL-3.0-or-later.
 */
#include "adapter.h"

#ifdef _WIN32
#include "../pushcore_bridge/pm_enlarged.h"   /* a slot's texture is one picture: it may carry an enlarged one */
/* Zero copy above x4: VLC's private pool holds 4 pictures, so generated pictures come from a ring of our own textures on
 * VLC's device, made like the pictures of VLC's Direct3D 11 pool (same size, format, bind flags; one texture each, with
 * the luma and chroma shader views VLC's outputs draw from). A picture holds its slot and the ring until VLC releases
 * it, so pictures may outlive the filter. */
#define PM_RING_MAX 128  /* 3 x 16 + 4: VFG 16x; pushcore's lag mode grows the ring up to this (RingGrow) */
struct pm_ring {
    atomic_int refs;
    ID3D11Device *dev;
    ID3D11DeviceContext *ctx;
    D3D11_TEXTURE2D_DESC desc;
    DXGI_FORMAT view_fmt[2];
    struct { ID3D11Texture2D *tex; ID3D11ShaderResourceView *srv[2]; atomic_bool busy; } slot[PM_RING_MAX];
    int size;
};
typedef struct { pm_d3d11_picsys sys; pm_ring *ring; int idx; } pm_ring_pic;   /* sys first: VLC reads it as its own */

void RingRelease(pm_ring *r)
{
    if (atomic_fetch_sub(&r->refs, 1) != 1) return;
    for (int i = 0; i < r->size; i++) {
        for (int v = 0; v < 2; v++) if (r->slot[i].srv[v]) ID3D11ShaderResourceView_Release(r->slot[i].srv[v]);
        if (r->slot[i].tex) ID3D11Texture2D_Release(r->slot[i].tex);
    }
    ID3D11DeviceContext_Release(r->ctx);
    ID3D11Device_Release(r->dev);
    free(r);
}

pm_ring *RingNew(ID3D11Texture2D *like, ID3D11DeviceContext *ctx, int size)
{
    pm_ring *r = calloc(1, sizeof(*r));
    if (!r) return NULL;
    atomic_init(&r->refs, 1);
    ID3D11Texture2D_GetDesc(like, &r->desc);
    r->desc.ArraySize = 1;
    r->desc.MipLevels = 1;
    r->desc.BindFlags |= D3D11_BIND_SHADER_RESOURCE;
    r->desc.Usage = D3D11_USAGE_DEFAULT;
    r->desc.CPUAccessFlags = 0;
    r->desc.MiscFlags = 0;
    const bool p010 = r->desc.Format == DXGI_FORMAT_P010;
    r->view_fmt[0] = p010 ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM;
    r->view_fmt[1] = p010 ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM;
    ID3D11DeviceContext_GetDevice(ctx, &r->dev);
    r->ctx = ctx;
    ID3D11DeviceContext_AddRef(ctx);
    r->size = size > PM_RING_MAX ? PM_RING_MAX : size;
    for (int i = 0; i < r->size; i++) atomic_init(&r->slot[i].busy, false);
    return r;
}

/* more slots (textures are made on first use); only the filter's thread changes the size */
void RingGrow(pm_ring *r, int size)
{
    if (size > PM_RING_MAX) size = PM_RING_MAX;
    for (int i = r->size; i < size; i++) atomic_init(&r->slot[i].busy, false);
    if (size > r->size) r->size = size;
}

static void RingPicDestroy(picture_t *p)
{
    pm_ring_pic *rp = (pm_ring_pic *)p->p_sys;
    pm_enlarged_drop(rp->sys.texture[0]);
    atomic_store(&rp->ring->slot[rp->idx].busy, false);
    RingRelease(rp->ring);
    free(rp);
    VlcFree(p);
}

/* a free slot as a 'DX11'/'DX10' picture, NULL when all are on their way to the display */
picture_t *RingGet(pm_ring *r, const video_format_t *fmt)
{
    for (int i = 0; i < r->size; i++) {
        bool expected = false;
        if (!atomic_compare_exchange_strong(&r->slot[i].busy, &expected, true)) continue;
        if (!r->slot[i].tex) {   /* made on first use */
            if (FAILED(ID3D11Device_CreateTexture2D(r->dev, &r->desc, NULL, &r->slot[i].tex))) {
                r->slot[i].tex = NULL; atomic_store(&r->slot[i].busy, false); return NULL;
            }
            pm_enlarged_mark(r->slot[i].tex);
            for (int v = 0; v < 2; v++) {
                D3D11_SHADER_RESOURCE_VIEW_DESC sd;
                memset(&sd, 0, sizeof(sd));
                sd.Format = r->view_fmt[v];
                sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
                sd.Texture2D.MipLevels = 1;
                if (FAILED(ID3D11Device_CreateShaderResourceView(r->dev, (ID3D11Resource *)r->slot[i].tex, &sd, &r->slot[i].srv[v])))
                    r->slot[i].srv[v] = NULL;
            }
        }
        pm_ring_pic *rp = calloc(1, sizeof(*rp));
        if (!rp) { atomic_store(&r->slot[i].busy, false); return NULL; }
        rp->sys.texture[0] = rp->sys.texture[1] = r->slot[i].tex;   /* as VLC's pool: one texture for both planes */
        rp->sys.context = r->ctx;
        rp->sys.slice_index = 0;
        rp->sys.resourceView[0] = r->slot[i].srv[0];
        rp->sys.resourceView[1] = r->slot[i].srv[1];
        rp->sys.formatTexture = r->desc.Format;
        rp->ring = r;
        rp->idx = i;
        picture_resource_t res;
        memset(&res, 0, sizeof(res));
        res.p_sys = (picture_sys_t *)rp;
        res.pf_destroy = RingPicDestroy;
        picture_t *p = picture_NewFromResource(fmt, &res);
        if (!p) { free(rp); atomic_store(&r->slot[i].busy, false); return NULL; }
        atomic_fetch_add(&r->refs, 1);
        return p;
    }
    return NULL;
}
#endif
