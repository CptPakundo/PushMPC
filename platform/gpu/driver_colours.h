/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* platform/gpu/driver_colours.h - what a Direct3D 11 video processor is told of a film's colours, for all who let the graphics driver make R'G'B' of a decoder's
 * YUV: VLC's output (C++) and mpv's D3D11 pictures in OpenGL (C; add-to-mpv.py puts this file beside it).
 * Untold it guesses: an RTX card takes BT.709's matrix for every film, with too much chroma where the range is limited. Told, it does the matrix and gives the full
 * range. The older call names BT.601 and BT.709 and nothing of primaries, which are the player's to change. BT.2020 has the newer one alone, with a pair of colour
 * spaces; the transfer is the same on both sides, so a signal of any kind (SDR, HLG, PQ) goes through unchanged, whichever pair it is. The driver is asked for one:
 * what it cannot do it does wrong, without a word (an RTX card, 10 bit, gamma 2.2 on both sides: 204 of 1023 off; HDR10's pair: 1) */
#ifndef PM_DRIVER_COLOURS_H
#define PM_DRIVER_COLOURS_H
#include <windows.h>
#include <d3d11_1.h>

enum { PM_TOLD_NOT, PM_TOLD_MATRIX, PM_TOLD_PAIR };   /* NOT: BT.2020, and the driver says yes to no pair: whoever has another way takes that */
typedef struct pm_told { int by; D3D11_VIDEO_PROCESSOR_COLOR_SPACE in, out; DXGI_COLOR_SPACE_TYPE from, to; } pm_told;

#ifdef __cplusplus
#define PM_COM(o, call, ...) (o)->call(__VA_ARGS__)
#define PM_AS(o, id, to) SUCCEEDED((o)->QueryInterface(id, reinterpret_cast<void **>(to)))
#define PM_LET_GO(o) (o)->Release()
#else
#define PM_COM(o, call, ...) (o)->lpVtbl->call(o, __VA_ARGS__)
#define PM_AS(o, id, to) SUCCEEDED((o)->lpVtbl->QueryInterface(o, &(id), (void **)(to)))
#define PM_LET_GO(o) (o)->lpVtbl->Release(o)
#endif

/* matrix: H.273's code (1 BT.709, 6 BT.601, 9 BT.2020); in, out: the pictures' formats; w, h: the film's */
static inline pm_told pm_told_of(ID3D11VideoDevice *dev, int matrix, int full, DXGI_FORMAT in, DXGI_FORMAT out, UINT w, UINT h)
{
    static const GUID sizes1 = { 0x465217f2, 0x5568, 0x43cf, { 0xb5, 0xb9, 0xf6, 0x1d, 0x54, 0x53, 0x1c, 0xa1 } };   /* ID3D11VideoProcessorEnumerator1 */
    static const struct { int full; DXGI_COLOR_SPACE_TYPE from, to; } pairs[] = {   /* the first one the driver says yes to */
        { 0, DXGI_COLOR_SPACE_YCBCR_STUDIO_G2084_LEFT_P2020, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 },
        { 0, DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P2020, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P2020 },
        { 1, DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P2020, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P2020 } };
    enum { BT601 = 6, BT2020 = 9, RATE = 24 };   /* H.273's codes; a film's rate: the answer does not hang on it */
    pm_told t;
    ZeroMemory(&t, sizeof(t));
    t.by = matrix == BT2020 ? PM_TOLD_NOT : PM_TOLD_MATRIX;
    t.in.YCbCr_Matrix = matrix != BT601;
    t.in.Nominal_Range = full ? D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255 : D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
    t.out.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
    if (matrix != BT2020) return t;
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc;
    ZeroMemory(&desc, sizeof(desc));
    desc.InputFrameRate.Numerator = desc.OutputFrameRate.Numerator = RATE; desc.InputFrameRate.Denominator = desc.OutputFrameRate.Denominator = 1;
    desc.InputWidth = desc.OutputWidth = w; desc.InputHeight = desc.OutputHeight = h;
    ID3D11VideoProcessorEnumerator *sizes = NULL;
    ID3D11VideoProcessorEnumerator1 *asks = NULL;
    if (FAILED(PM_COM(dev, CreateVideoProcessorEnumerator, &desc, &sizes))) return t;
    if (PM_AS(sizes, sizes1, &asks))
    {
        for (size_t i = 0; t.by == PM_TOLD_NOT && i < sizeof(pairs) / sizeof(pairs[0]); ++i)
        {
            BOOL can = FALSE;
            if (!!pairs[i].full != !!full || FAILED(PM_COM(asks, CheckVideoProcessorFormatConversion, in, pairs[i].from, out, pairs[i].to, &can)) || !can) continue;
            t.by = PM_TOLD_PAIR; t.from = pairs[i].from; t.to = pairs[i].to;
        }
        PM_LET_GO(asks);
    }
    PM_LET_GO(sizes);
    return t;
}
static inline void pm_tell(const pm_told *t, ID3D11VideoContext *ctx, ID3D11VideoProcessor *to)
{
    static const GUID context1 = { 0xa7f026da, 0xa5f8, 0x4487, { 0xa5, 0x64, 0x15, 0xe3, 0x43, 0x57, 0x65, 0x1e } };   /* ID3D11VideoContext1 */
    ID3D11VideoContext1 *ctx1 = NULL;
    if (t->by == PM_TOLD_MATRIX)
    {
        PM_COM(ctx, VideoProcessorSetStreamColorSpace, to, 0, &t->in);
        PM_COM(ctx, VideoProcessorSetOutputColorSpace, to, &t->out);
    }
    else if (t->by == PM_TOLD_PAIR && PM_AS(ctx, context1, &ctx1))
    {
        PM_COM(ctx1, VideoProcessorSetStreamColorSpace1, to, 0, t->from);
        PM_COM(ctx1, VideoProcessorSetOutputColorSpace1, to, t->to);
        PM_LET_GO(ctx1);
    }
}
#undef PM_COM
#undef PM_AS
#undef PM_LET_GO
#endif
