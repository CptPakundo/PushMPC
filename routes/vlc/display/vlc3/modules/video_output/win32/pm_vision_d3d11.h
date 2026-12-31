/* pm_vision_d3d11.h: Colour vision assist (logic/picture/colour_vision.h) in PushMPC's Direct3D 11 output for VLC: the last step of the pixel shader every picture of the film goes through, whoever
 * made or enlarged it, on what the screen gets. What VLC lays over the film has a shader of its own and stays as it is. */
#ifndef PM_VISION_D3D11_H
#define PM_VISION_D3D11_H
#include <stdbool.h>
#include <vlc_common.h>
#include <vlc_es.h>
#ifdef __cplusplus
extern "C" {
#endif
struct pm_watch;    /* pm_hdr_d3d11.h: the user's settings */
struct pm_vision;   /* the assist as the shader made last has it; NULL: none was made yet */
/* HLSL for D3D11_CompilePixelShader (display_info_t.pm_vision): float3 PmVision(float3 shown), by the settings as the last look has them, for a window that takes its light so
 * and its codes in that range. NULL: off. The text lives until the next call */
const char *PM_VisionShader(struct pm_vision **, const struct pm_watch *, video_transfer_func_t, bool full_range);
/* What that text needs before it, where the SDR to HDR curve's (which has it) is not there */
const char *PM_VisionLight(void);
bool PM_VisionNew(const struct pm_vision *, const struct pm_watch *);   /* the user chose otherwise since the shader was made */
void PM_VisionEnd(struct pm_vision *);
#ifdef __cplusplus
}
#endif
#endif
