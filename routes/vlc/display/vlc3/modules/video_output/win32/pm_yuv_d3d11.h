// SPDX-License-Identifier: GPL-3.0-or-later
// pm_yuv_d3d11: which YUV a film is in, and the numbers that make full range R'G'B' of its texels, for all who convert in this output: VLC's quad, NIS and
// the driver's scaler. The numbers are the project's own (logic/picture/out_yuv.h, H.273).
#ifndef PM_YUV_D3D11_H
#define PM_YUV_D3D11_H

#include "../../video_chroma/d3d11_fmt.h"

#ifdef __cplusplus
extern "C" {
#endif

/* out_yuv.h's matrix of the film (H.273) */
enum { PM_YUV_BT709 = 1, PM_YUV_BT601 = 6, PM_YUV_BT2020 = 9 };
int PM_YuvMatrix(const video_format_t *film);

/* Y = (texel - black) * luma, U and V = (texel - mid) * chroma; R' = Y + rv V, G' = Y + gu U + gv V, B' = Y + bu U */
typedef struct { double black, luma, mid, chroma, rv, gu, gv, bu; } pm_yuv;
/* bits: 8, or more in a texture of 16 bits, the code in its upper ones (P010, and VLC's planar formats behind its x 64) */
pm_yuv PM_YuvOf(const video_format_t *film, int bits);

#ifdef __cplusplus
}
#endif
#endif
