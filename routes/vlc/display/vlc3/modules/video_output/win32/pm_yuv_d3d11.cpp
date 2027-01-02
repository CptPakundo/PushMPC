// SPDX-License-Identifier: GPL-3.0-or-later
#include <vlc_common.h>
#include <vlc_es.h>
#include "pm_yuv_d3d11.h"
#include "../../../../../../../logic/picture/out_yuv.h"

static_assert(PM_YUV_BT709 == pm::YuvColour::kBt709 && PM_YUV_BT601 == pm::YuvColour::kBt601 && PM_YUV_BT2020 == pm::YuvColour::kBt2020);

int PM_YuvMatrix(const video_format_t *film)
{
    video_format_t f = *film;
    video_format_AdjustColorSpace(&f);   // VLC's own rule where the film does not say it
    return f.space == COLOR_SPACE_BT601 ? pm::YuvColour::kBt601 : f.space == COLOR_SPACE_BT2020 ? pm::YuvColour::kBt2020 : pm::YuvColour::kBt709;
}

pm_yuv PM_YuvOf(const video_format_t *film, int bits)
{
    constexpr int kByte = 8, kWord = 16;
    const pm::YuvCodes codes = pm::CodesOf(film->b_color_range_full ? pm::YuvColour::kFull : pm::YuvColour::kLimited, bits);
    const pm::ChromaShare c = pm::ChromaShareOf(PM_YuvMatrix(film));
    const double texel = bits > kByte ? double(1 << (kWord - bits)) / ((1 << kWord) - 1) : 1.0 / ((1 << kByte) - 1);   // one code's step in it
    return { codes.black * texel, 1 / (codes.luma * texel), codes.mid * texel, 1 / (codes.chroma * texel), c.rv, c.gu, c.gv, c.bu };
}
