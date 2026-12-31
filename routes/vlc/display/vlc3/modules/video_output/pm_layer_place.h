// SPDX-License-Identifier: GPL-3.0-or-later
// pm_layer_place: where a finished picture of a film stands on a layer of another size than it was made for (pm_layer_macosx.m), until one is made for that size.
#ifndef PM_LAYER_PLACE_H
#define PM_LAYER_PLACE_H

#include <vlc_common.h>
#include <vlc_vout_display.h>

/* The picture, of a window of w x h, on a layer of W x H, so that the film in it stands where VLC puts it in a window of that size (window: how that one shows it, its size aside).
 * at: the picture's left, low, right and high end, 0 to 1 of the layer; what lies outside is not seen, and is black beside the film. The size it was made for: 0 0 1 1 */
static inline void PM_LayerPlace(const video_format_t *film, const vout_display_cfg_t *window, int w, int h, int W, int H, float at[4])
{
    vout_display_cfg_t cfg = *window;
    vout_display_place_t was, now;
    cfg.display.width = w;
    cfg.display.height = h;
    vout_display_PlacePicture(&was, film, &cfg, false);
    cfg.display.width = W;
    cfg.display.height = H;
    vout_display_PlacePicture(&now, film, &cfg, false);
    const float across = was.width > 0 ? (float)now.width / was.width : 1.f, up = was.height > 0 ? (float)now.height / was.height : 1.f;
    at[0] = (now.x - was.x * across) / W;
    at[2] = at[0] + w * across / W;
    at[3] = 1.f - (now.y - was.y * up) / H;    /* VLC counts from the top */
    at[1] = at[3] - h * up / H;
}

#endif
