/* pm_enlarged.h: a film's picture enlarged by PushMPC's core, on its way to the output that draws it, past a player whose chain knows one size alone (VLC 3). Direct3D 11
 * carries it: what one side says lies as private data on an object both have, under these three names. No side needs the other: without a wish nothing is enlarged,
 * without a mark nothing is hung up, without an enlarged picture the output enlarges the ordinary one, which is always whole.
 *   the wish      on the device they share, from the output: the size it draws, and the model where the user pinned one (pm_pcsr_core.h; read by the bridge at each picture)
 *   the mark      on a texture that is one picture (no array: private data belongs to all of a texture), from who made it: it may carry one, and he takes it off when the
 *                 picture is given back (picture_ring.c)
 *   the picture   on that texture, from the bridge: the one writer of marked textures, so each write brings the new one or takes the old one off (pm_enlarged_store.h)
 * The enlarged picture is drawn on the player's own immediate context, right behind the ordinary one and under the player's lock: whoever may read the one there may read the
 * other. Licence: GPL-3.0-or-later. */
#ifndef PM_ENLARGED_H
#define PM_ENLARGED_H
#include <d3d11.h>
#include <stdint.h>
#ifdef __cplusplus
#include <wrl/client.h>
#endif

static const GUID PM_ENLARGED_WISH = { 0x8d1f6c52, 0x3b0e, 0x4b55, { 0x9a, 0x61, 0x1e, 0x7c, 0x42, 0xd8, 0x90, 0x11 } };
static const GUID PM_ENLARGED_MARK = { 0x8d1f6c53, 0x3b0e, 0x4b55, { 0x9a, 0x61, 0x1e, 0x7c, 0x42, 0xd8, 0x90, 0x11 } };
static const GUID PM_ENLARGED_PICTURE = { 0x8d1f6c54, 0x3b0e, 0x4b55, { 0x9a, 0x61, 0x1e, 0x7c, 0x42, 0xd8, 0x90, 0x11 } };

typedef struct pm_enlarged_wish {
    uint32_t width, height;     /* the size to enlarge to; 0: none */
    int32_t model;              /* the user's own anime model (logic/auto/anime_sr.h), for every picture; -1: Auto's, while the film is drawn */
    uint32_t driver;            /* 1: what enlarges there otherwise is the graphics driver's Super Resolution: Auto's own rules put that first for some films */
    uint32_t film;              /* the output's number of the film that plays: another one is the next film in the same output */
    uint32_t reserved;
    uint64_t who;               /* the output that asks: nobody else takes its wish back */
} pm_enlarged_wish;

#ifdef __cplusplus
#define PM_ENLARGED_SET(o, name, size, data) (o)->SetPrivateData(name, size, data)
#else
#define PM_ENLARGED_SET(o, name, size, data) ID3D11Texture2D_SetPrivateData(o, &name, size, data)
#endif
static inline void pm_enlarged_mark(ID3D11Texture2D *t) { const uint8_t yes = 1; PM_ENLARGED_SET(t, PM_ENLARGED_MARK, sizeof(yes), &yes); }
static inline void pm_enlarged_drop(ID3D11Texture2D *t) { PM_ENLARGED_SET(t, PM_ENLARGED_PICTURE, 0, NULL); }   /* Direct3D lets go of what lay there */
#ifdef __cplusplus
static inline int pm_enlarged_there(ID3D11Texture2D *t) { UINT n = 0; return SUCCEEDED(t->GetPrivateData(PM_ENLARGED_PICTURE, &n, nullptr)) && n; }
#else
static inline int pm_enlarged_there(ID3D11Texture2D *t) { UINT n = 0; return SUCCEEDED(ID3D11Texture2D_GetPrivateData(t, &PM_ENLARGED_PICTURE, &n, NULL)) && n; }
#endif

#ifdef __cplusplus
namespace pmpc {

// the picture as its reader sees it: 4:2:0, the planes' views, how its codes are meant. The views live as long as the object
struct EnlargedLook { ID3D11ShaderResourceView *y, *uv; uint32_t w, h; int bits, matrix, range; };
struct Enlarged : IUnknown { virtual void STDMETHODCALLTYPE Look(EnlargedLook* out) = 0; };

inline bool EnlargedMarked(ID3D11Texture2D* t) { uint8_t yes = 0; UINT n = sizeof(yes); return SUCCEEDED(t->GetPrivateData(PM_ENLARGED_MARK, &n, &yes)) && n == sizeof(yes); }
// the one that hangs there; null: none. Taken as it lies, with the reference Direct3D gave: the Attach of MinGW-w64 before 12 adds one more, which nobody gives back
inline Microsoft::WRL::ComPtr<Enlarged> EnlargedOf(ID3D11Texture2D* t)
{
    Microsoft::WRL::ComPtr<Enlarged> its; Enlarged* e = nullptr; UINT n = sizeof(e);
    if (t && SUCCEEDED(t->GetPrivateData(PM_ENLARGED_PICTURE, &n, &e)) && n == sizeof(e)) *its.GetAddressOf() = e;
    return its;
}
inline pm_enlarged_wish WishOf(ID3D11Device* dev)
{
    pm_enlarged_wish w = {}; UINT n = sizeof(w);
    return dev && SUCCEEDED(dev->GetPrivateData(PM_ENLARGED_WISH, &n, &w)) && n == sizeof(w) ? w : pm_enlarged_wish{};
}
inline void Wish(ID3D11Device* dev, const pm_enlarged_wish& w)
{
    if (w.width) dev->SetPrivateData(PM_ENLARGED_WISH, sizeof(w), &w);
    else if (WishOf(dev).who == w.who) dev->SetPrivateData(PM_ENLARGED_WISH, 0, nullptr);
}

}  // namespace pmpc
#endif
#endif
