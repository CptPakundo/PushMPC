// SPDX-License-Identifier: GPL-3.0-or-later
// PushMPC: SDR to HDR in PushMPC's fork of VLC 3's Direct3D 11 video output. VLC's filter chain cannot change a video's colours (the output
// takes its colour space from the source), so the output draws the curve itself, in the pixel shader every picture goes through; what lies over
// the film is mixed with it afterwards as in the ordinary picture. Whether, and with which numbers: the bridge's pm_pc_hdr, the same decision as in every player. The shader's text is the core's
// own (engine/shaders/sdr_curve.hlsli, built in), the bright-scene limiter too (logic/hdr/sdr_curve.h).
#ifndef PM_HDR_D3D11_H
#define PM_HDR_D3D11_H

#include "../../video_chroma/d3d11_fmt.h"
#include <vlc_vout_display.h>
#include <vlc_mtime.h>
#include <dxgi1_5.h>

#ifdef __cplusplus
extern "C" {
#endif
#include "d3d11_quad.h"

struct pm_hdr;
struct pm_pc_hdr_info;   /* pm_pushcore.h: the decision and the curve's numbers */
enum pm_hdr_method { pm_hdr_off, pm_hdr_curve, pm_hdr_rtx };

/* What the user's settings and the window's screen ask for this stream (the reason is logged). rtx: the output can run VLC's own RTX Video
 * HDR stage on these pictures. With pm_hdr_curve *out is the curve, with pm_hdr_rtx what mixes the subtitles with that stage's film; else it is untouched */
enum pm_hdr_method PM_HdrAsk(vlc_object_t *, const video_format_t *source, HWND window, bool rtx, struct pm_hdr **out);
struct pm_hdr *PM_HdrCreate(const struct pm_pc_hdr_info *numbers);
void PM_HdrDestroy(struct pm_hdr *);
bool PM_HdrSame(const struct pm_hdr *, const struct pm_hdr *);   /* the same picture from both; NULL: none is drawn */
/* The film's watch. PM_News, once after each change: PM_NEWS_HDR: a setting of the user's, another screen or its HDR switched, so PM_HdrAsk may answer otherwise
 * (never where the user has VLC's own word for HDR, asks false, nor for a film that is HDR already); PM_NEWS_SIZE: the window's screen has another size;
 * PM_NEWS_UPSCALING: PM_UpscalingOff, the user's Upscaling: Off or PushMPC off as a whole, is another. It looks every 2 seconds, however often it is asked */
struct pm_watch;
enum { PM_NEWS_HDR = 1, PM_NEWS_SIZE = 2, PM_NEWS_UPSCALING = 4 };
struct pm_watch *PM_Watch(const video_format_t *source, HWND window, bool asks);
unsigned PM_News(struct pm_watch *);
bool PM_UpscalingOff(const struct pm_watch *);   /* as the last look has it */
void PM_WatchEnd(struct pm_watch *);
/* What the screen is told of the pictures (HDR10's static metadata), as MPC-HC tells it: P3-D65 mastering at the curve's peak */
void PM_HdrDeclare(vlc_object_t *, const struct pm_hdr *, DXGI_HDR_METADATA_HDR10 *);
/* HLSL for D3D11_CompilePixelShader (display_info_t.pm_curve): float3 PmCurve(float3 sdr, float2 at, float gain); gain: the extra light */
const char *PM_HdrCurve(const struct pm_hdr *);
/* Under VLC's context lock: the extra light for the picture about to be drawn */
float PM_HdrGain(const struct pm_hdr *);
/* The bright-scene limiter. PM_HdrLimit: sums = the pixel shader compiled with PM_HdrSums (taken over; NULL: the curve keeps its own light).
 * Under VLC's context lock, once the picture is drawn: its quad once more into PM_HdrTarget (shader NULL: no limiter runs), then PM_HdrDrawn:
 * that small picture's average starts its way back, and the one of two pictures ago, read without waiting, moves the gain */
const char *PM_HdrSums(const struct pm_hdr *);
void PM_HdrLimit(vlc_object_t *, struct pm_hdr *, d3d11_device_t *, ID3D11PixelShader *sums);
struct pm_hdr_target { ID3D11PixelShader *shader; ID3D11RenderTargetView *view; D3D11_VIEWPORT port; };
struct pm_hdr_target PM_HdrTarget(const struct pm_hdr *);
void PM_HdrDrawn(struct pm_hdr *, d3d11_device_t *, mtime_t date);
/* What VLC lays over the film, whoever made its HDR. PM_HdrOverlay: HLSL as PM_HdrCurve's for its pixel shader: it is drawn as in the ordinary picture. PM_HdrOverlays, with the
 * shaders: false: this device cannot. Under VLC's context lock, while there is something: PM_HdrOver: the picture it goes into instead of the window's
 * (the window's own: no memory for one; drawn with a gain of 1 it goes through the curve, half open boxes too dark); else then PM_HdrLay: that over the film in the window's picture; film: the quad the film was drawn with */
const char *PM_HdrOverlay(const struct pm_hdr *);
bool PM_HdrOverlays(vlc_object_t *, struct pm_hdr *, const d3d11_handle_t *, d3d11_device_t *);
ID3D11RenderTargetView *PM_HdrOver(vlc_object_t *, struct pm_hdr *, d3d11_device_t *, ID3D11RenderTargetView *window);
void PM_HdrLay(struct pm_hdr *, d3d11_device_t *, const d3d_quad_t *film, ID3D11RenderTargetView *window);

#ifdef __cplusplus
}
namespace pm { struct Settings; }
const pm::Settings &PM_WatchSettings(const pm_watch *);   // the user's, as the last look has them
#endif
#endif
