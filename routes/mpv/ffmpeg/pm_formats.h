/*
 * pm_formats.h: the pixel formats vf_pushmpc takes and gives, and their numbers in the engine's interface (pmeng.h). Read by vf_pushmpc.c alone, behind its PM_HAVE_* switches.
 * Part of FFmpeg as patched by PushMPC, under the same licence as vf_pushmpc.c.
 */
#ifndef PM_FORMATS_H
#define PM_FORMATS_H

static const enum AVPixelFormat pix_fmts[] = {
#if CONFIG_D3D11VA
    AV_PIX_FMT_D3D11,
#endif
#if PM_HAVE_VULKAN
    AV_PIX_FMT_VULKAN,
#endif
#if PM_HAVE_CUDA
    AV_PIX_FMT_CUDA,
#endif
    AV_PIX_FMT_YUV420P, AV_PIX_FMT_YUV420P10, AV_PIX_FMT_NV12, AV_PIX_FMT_P010, AV_PIX_FMT_NONE
};

static uint32_t pmeng_fmt_of(enum AVPixelFormat f)
{
    switch (f) {
    case AV_PIX_FMT_YUV420P:   return PMENG_FMT_YUV420P;
    case AV_PIX_FMT_YUV420P10: return PMENG_FMT_YUV420P10;
    case AV_PIX_FMT_NV12:      return PMENG_FMT_NV12;
    case AV_PIX_FMT_P010:      return PMENG_FMT_P010;
    case AV_PIX_FMT_P016:      return PMENG_FMT_P010;
    case AV_PIX_FMT_BGRA:      return PMENG_FMT_BGRA;
    case AV_PIX_FMT_X2BGR10:   return PMENG_FMT_X2BGR10;
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(57, 33, 101)
    case AV_PIX_FMT_RGBAF16:   return PMENG_FMT_RGBAF16;
#endif
    default:                   return PMENG_FMT_NONE;
    }
}

static enum AVPixelFormat av_fmt_of(uint32_t f)
{
    switch (f) {
    case PMENG_FMT_YUV420P:   return AV_PIX_FMT_YUV420P;
    case PMENG_FMT_YUV420P10: return AV_PIX_FMT_YUV420P10;
    case PMENG_FMT_NV12:      return AV_PIX_FMT_NV12;
    case PMENG_FMT_P010:      return AV_PIX_FMT_P010;
    case PMENG_FMT_BGRA:      return AV_PIX_FMT_BGRA;
    case PMENG_FMT_X2BGR10:   return AV_PIX_FMT_X2BGR10;
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(57, 33, 101)
    case PMENG_FMT_RGBAF16:   return AV_PIX_FMT_RGBAF16;
#endif
    default:                  return AV_PIX_FMT_NONE;
    }
}

/* the same planes with 10 bits a sample, for an ordinary film that leaves in HDR; NONE: no format of 8 bits in host memory */
static enum AVPixelFormat ten_of(enum AVPixelFormat f)
{
    return f == AV_PIX_FMT_YUV420P ? AV_PIX_FMT_YUV420P10 : f == AV_PIX_FMT_NV12 ? AV_PIX_FMT_P010 : AV_PIX_FMT_NONE;
}

#endif
