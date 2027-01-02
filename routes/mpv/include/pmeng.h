/* pmeng.h: the PushMPC engine module's interface (C only). FFmpeg's vf_pushmpc loads the module at run time
 * (pushmpc_engine.dll / libpushmpc_engine.so / .dylib) and drives it through this table; the module holds the engines
 * (pushcore on D3D11, the portable engine on the CPU, later the portable Vulkan engine of track T1).
 *
 * Why a separate module: the FFmpeg side stays a small, stable C file that compiles against any libavfilter 9..12
 * (our own FFmpeg build, and the per-version builds of the runtime hook), while the engines, Auto and the warm pushcore
 * instance live in one C++ binary that ships and updates with PushMPC. No CRT object, STL type or FILE* crosses this
 * boundary (the Windows module is MSVC /MT, FFmpeg is MinGW).
 *
 * Frame flow (one instance, one thread at a time; the filter serialises calls):
 *   open(device, stream, options) -> output description (memory, format, size, multiplier, colour)
 *   for each source frame: submit(src, pts_us, flags)   (PMENG_BUSY: take outputs first, then retry)
 *   while peek(&out, timeout) == 1: the filter allocates a frame of the output description, write(dst) fills it
 *   seek / discontinuity: submit with PMENG_SUBMIT_DISCONTINUITY (or flush)
 *   end of stream: pending() > 0 -> peek with a timeout until it is 0
 * Output order: for source s, the generated frames of the pair (s - 1, s) (subframe 1..multiplier-1), then the real
 * frame s (subframe 0). The filter computes the pts from the pair's real pts (exact for VFR sources too).
 */
#ifndef PMENG_H
#define PMENG_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "../../../engine/include/pushmpc/abi_rules.h"   /* pmAgree, pmTake, pmGive, pmSized: the rules of every interface of ours */

#ifdef __cplusplus
extern "C" {
#endif

/* Versions are ranges: a side speaks every number from PMENG_OLDEST to PMENG_NOW, and the lower `now` is spoken when both
 * sides can, else the module is not used (pmAgree). NOW goes up by one with every addition; OLDEST only when something
 * is taken away or changes meaning.
 * For ever: the export pmeng_get_api, and the first 8 bytes of every struct here. structSize is what the side that made the
 * struct holds (its sizeof), and structs grow at the end only:
 *   - whoever reads one needs its PMENG_*_1_0 bytes, else it refuses in words, and takes what both sides hold; the rest of
 *     its own copy is 0 (pmTake). A later field therefore reads 0 from an older caller: give 0 that meaning;
 *   - whoever fills one writes no byte past the size it states (pmGive);
 *   - the module's table is taken the same way (pmeng_take_api), so what a module lacks is a null function, and a null
 *     optional function is not there. Optional: finish, describe, set, without, patience, end, lent, the comb_ group (comb_new null = none of it).
 * pmeng_vk_plane never grows (pmeng_image holds three of them inline); no call hands over an array of structs.
 * A module that does not know a memory kind answers through pmeng_output.mem (PMENG_MEM_CPU: the filter's copy
 * fallback) or fails open (the filter retries with PMENG_MEM_CPU). */
#define PMENG_NOW 6u   /* 2: set; 3: without; 4: patience; 5: PMENG_STUCK, to who gives wait_ms, and end; 6: lacks, in pmeng_output and through set */
#define PMENG_OLDEST 1u

#if defined(_WIN32)
#define PMENG_EXPORT __declspec(dllexport)
#else
#define PMENG_EXPORT __attribute__((visibility("default")))
#endif

/* memory kinds */
#define PMENG_MEM_CPU    0u
#define PMENG_MEM_D3D11  1u   /* ID3D11Texture2D + array slice (FFmpeg AV_PIX_FMT_D3D11) */
#define PMENG_MEM_VULKAN 2u   /* AVVkFrame-style image + timeline semaphore (FFmpeg AV_PIX_FMT_VULKAN) */
#define PMENG_MEM_CUDA   3u   /* CUDA device memory in the decoder's CUcontext (FFmpeg AV_PIX_FMT_CUDA: NVDEC / nvdec) */

/* pixel formats (the software format for hardware memory) */
#define PMENG_FMT_NONE      0u
#define PMENG_FMT_YUV420P   1u   /* 8-bit planar */
#define PMENG_FMT_YUV420P10 2u   /* 10-bit planar, LSB-aligned 16-bit words */
#define PMENG_FMT_NV12      3u
#define PMENG_FMT_P010      4u   /* 10-bit, MSB-aligned 16-bit words */
#define PMENG_FMT_BGRA      5u   /* DXGI_FORMAT_B8G8R8A8_UNORM / AV_PIX_FMT_BGRA */
#define PMENG_FMT_X2BGR10   6u   /* DXGI_FORMAT_R10G10B10A2_UNORM / AV_PIX_FMT_X2BGR10 */
#define PMENG_FMT_RGBAF16   7u   /* DXGI_FORMAT_R16G16B16A16_FLOAT / AV_PIX_FMT_RGBAF16 */

/* return codes */
#define PMENG_OK     0
#define PMENG_BUSY   1    /* submit: outputs must be taken first; how long the host waits for one: patience */
#define PMENG_ERROR  (-1) /* last_error has the reason; go on without it (`without`), or close the instance */
#define PMENG_DEVICE_LOST (-2)
#define PMENG_STUCK  (-3) /* the call has not come back in time and never may. The engine may still read or write what it was lent: the picture of this call, pictures in the decoder's
                             or the player's own memory that it has not given out yet, and their pool and device (a picture in host memory is read inside its submit alone). The host
                             keeps those as they are until `lent` says that they are free, or to the end of the program. The answer of any call that returns a number, `end` and `without`
                             among them, to a host that opened with wait_ms alone; for the rest as PMENG_ERROR */

#define PMENG_SUBMIT_DISCONTINUITY 1u  /* first frame after open / seek / a cut in the timestamps: no pair across it */

typedef struct pmeng_image {
    uint32_t structSize;
    uint32_t mem, fmt, width, height;
    /* colour of this frame (input only; FFmpeg enums, 0 / 2 = unspecified) */
    int32_t range, matrix, primaries, transfer;
    /* CPU */
    uint8_t* data[4];
    ptrdiff_t linesize[4];
    /* D3D11 */
    void* d3d11_texture;          /* ID3D11Texture2D* */
    uint32_t d3d11_slice;
    /* Vulkan: one entry per plane (an FFmpeg AVVkFrame translated by the filter, so the module needs no FFmpeg headers).
       The module waits for each semaphore at `value`, leaves the image in VK_IMAGE_LAYOUT_GENERAL and signals value + 1, where submit or write answers PMENG_OK and only there;
       the filter then updates the AVVkFrame (sem_value, layout, access, queue family) under its frame lock. */
    struct pmeng_vk_plane {
        void* image;               /* VkImage */
        uint32_t aspect;           /* VK_IMAGE_ASPECT_COLOR_BIT, or VK_IMAGE_ASPECT_PLANE_n_BIT of a multi-planar image */
        int32_t layout;            /* its VkImageLayout now */
        void* semaphore;           /* its timeline semaphore */
        uint64_t value;            /* the semaphore's current value */
    } vk[3];
    uint32_t vk_planes;            /* 2 (NV12 / P010) or 3 (YUV 4:2:0 three-plane) */
    /* CUDA: the planes as CUdeviceptr values with their pitches, in pmeng_device's
       cuda_ctx. Input: ready once cuda_stream has run up to now (the module orders itself after it). Output: written
       by the time write() returns. */
    uint64_t cuda_ptr[3];
    ptrdiff_t cuda_pitch[3];
    uint32_t cuda_planes;          /* 2 (NV12 / P010) or 3 */
    /* Input only: this frame's HDR10 static metadata (mastering display peak, MaxCLL, MaxFALL);
       0 = the frame has none (absent, never the previous stream's) */
    float mastering_peak_nits, max_cll_nits, max_fall_nits;
    /* Input only: this frame's Dolby Vision RPU as the decoder parsed it (libavutil dovi_meta.h
       AVDOVIRpuDataHeader). dovi: 0 = none, 1 = parsed (vdr_rpu_profile, bl_video_full_range_flag below), 2 = an RPU the
       decoder left unparsed (profile unknown). What the output keeps: logic/hdr/side_trace.h DvOfRpu + OutputSideRule. */
    uint32_t dovi, dovi_rpu_profile, dovi_bl_full_range;
} pmeng_image;

/* The one fill of those fields from an FFmpeg frame, for every host that has one (vf_pushmpc, the IINA bridge):
   defined only where the host already includes libavutil's frame.h, mastering_display_metadata.h and dovi_meta.h, so
   pmeng.h stays FFmpeg-free. */
#if defined(AVUTIL_FRAME_H) && defined(AVUTIL_MASTERING_DISPLAY_METADATA_H) && defined(AVUTIL_DOVI_META_H)
/* what a frame says of this one picture's own light and colours: it no longer fits a picture whose colours were changed. For every host that changes one, in every FFmpeg major that one is built for:
   libavutil 56 (FFmpeg 4: the IINA bridge's av56 build) has no Dolby Vision on frames, HDR Vivid came within 57 */
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(57, 28, 100)
#define PMENG_PICTURE_LIGHT AV_FRAME_DATA_DOVI_RPU_BUFFER, AV_FRAME_DATA_DOVI_METADATA, AV_FRAME_DATA_DYNAMIC_HDR_PLUS, AV_FRAME_DATA_DYNAMIC_HDR_VIVID
#elif LIBAVUTIL_VERSION_MAJOR >= 57
#define PMENG_PICTURE_LIGHT AV_FRAME_DATA_DOVI_RPU_BUFFER, AV_FRAME_DATA_DOVI_METADATA, AV_FRAME_DATA_DYNAMIC_HDR_PLUS
#else
#define PMENG_PICTURE_LIGHT AV_FRAME_DATA_DYNAMIC_HDR_PLUS
#endif
static inline void pmeng_image_hdr_meta(pmeng_image* im, const AVFrame* f)
{
    const AVFrameSideData* m = av_frame_get_side_data(f, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA);
    const AVFrameSideData* c = av_frame_get_side_data(f, AV_FRAME_DATA_CONTENT_LIGHT_LEVEL);
    const AVMasteringDisplayMetadata* md = m ? (const AVMasteringDisplayMetadata*)m->data : NULL;
    const AVContentLightMetadata* cl = c ? (const AVContentLightMetadata*)c->data : NULL;
    im->mastering_peak_nits = md && md->has_luminance && md->max_luminance.den ? (float)av_q2d(md->max_luminance) : 0.0f;
    im->max_cll_nits = cl ? (float)cl->MaxCLL : 0.0f;
    im->max_fall_nits = cl ? (float)cl->MaxFALL : 0.0f;
#if LIBAVUTIL_VERSION_MAJOR >= 57
    {
        const AVFrameSideData* d = av_frame_get_side_data(f, AV_FRAME_DATA_DOVI_METADATA);
        const AVDOVIRpuDataHeader* h = d ? av_dovi_get_header((const AVDOVIMetadata*)d->data) : NULL;
        im->dovi = h ? 1u : av_frame_get_side_data(f, AV_FRAME_DATA_DOVI_RPU_BUFFER) ? 2u : 0u;
        im->dovi_rpu_profile = h ? h->vdr_rpu_profile : 0u;
        im->dovi_bl_full_range = h ? h->bl_video_full_range_flag : 0u;
    }
#else   /* libavutil 56 (FFmpeg 4: the IINA bridge's av56 build) puts no Dolby Vision RPU on frames: none to carry */
    im->dovi = im->dovi_rpu_profile = im->dovi_bl_full_range = 0u;
#endif
}
#endif

typedef struct pmeng_device {
    uint32_t structSize;
    uint32_t mem;                 /* PMENG_MEM_* of the input frames */
    /* D3D11: the decoder's device (FFmpeg's AVD3D11VADeviceContext); lock/unlock guard the immediate context */
    void* d3d11_device;           /* ID3D11Device* */
    void (*lock)(void* ctx);
    void (*unlock)(void* ctx);
    void* lock_ctx;
    /* Vulkan: the decoder's device (FFmpeg's AVVulkanDeviceContext, translated); the engine runs on it, on a compute
       queue the filter names; vk_lock_queue / vk_unlock_queue guard that queue (FFmpeg's lock_queue; NULL = none) */
    void* vk_instance;             /* VkInstance */
    void* vk_physical_device;      /* VkPhysicalDevice */
    void* vk_device;               /* VkDevice */
    void* vk_get_instance_proc_addr; /* PFN_vkGetInstanceProcAddr */
    uint32_t vk_queue_family, vk_queue_index;
    void (*vk_lock_queue)(void* ctx, uint32_t family, uint32_t index);
    void (*vk_unlock_queue)(void* ctx, uint32_t family, uint32_t index);
    void* vk_lock_ctx;
    /* CUDA: the decoder's CUDA context and stream (FFmpeg's AVCUDADeviceContext:
       cuda_ctx, stream; NULL stream = the context's default stream) */
    void* cuda_ctx;                /* CUcontext */
    void* cuda_stream;             /* CUstream */
} pmeng_device;

typedef struct pmeng_stream {
    uint32_t structSize;
    uint32_t width, height;       /* visible size */
    uint32_t fmt;                 /* PMENG_FMT_* (the software format) */
    int32_t fps_num, fps_den;     /* nominal source rate, 0 = unknown */
    /* FFmpeg enum values: AVColorRange, AVColorSpace, AVColorPrimaries, AVColorTransferCharacteristic */
    int32_t range, matrix, primaries, transfer;
    float mastering_peak_nits, max_cll_nits, max_fall_nits;  /* 0 = absent */
} pmeng_stream;

typedef struct pmeng_output {
    uint32_t structSize;
    uint32_t mem;                 /* memory the module writes: equals the input memory, or PMENG_MEM_CPU (the filter
                                     then downloads the input and uploads the output: the copy fallback) */
    uint32_t fmt, width, height;  /* output frames */
    uint32_t multiplier;          /* outputs per source frame in steady state (1 = pass-through rate) */
    int32_t range, matrix, primaries, transfer;  /* output colour (FFmpeg enums) */
    uint32_t hdr_output;          /* 1 = HDR10 output (PQ, BT.2020) */
    uint32_t keep_dynamic_hdr;    /* 1 = the source's per-frame HDR / Dolby Vision metadata still applies: it is about light, so another size
                                     keeps it; 0 where the engine changed the light (HDR it made, a curve) */
    float mastering_peak_nits, mastering_min_nits, max_cll_nits, max_fall_nits; /* output static metadata, 0 = keep */
    char engine[32];              /* "pushcore", "portable-cpu", "portable-vulkan" */
    char description[512];        /* one line for the log */
    uint32_t unused;              /* 0. What follows keeps its place */
    /* 1 = the engine rewrote the picture's HDR (pushcore's hdrMetaRewritten): the frame's mastering and
       content light level side data are REPLACED by the static metadata above (logic/hdr/side_trace.h OutputSideRule) */
    uint32_t replace_static_hdr;
    /* describe only: 1 = the user changed a setting that this open cannot take (another output size, PushMPC switched off, no
       graphics memory for a second graph): the player opens the filter again now. Nobody does: the next seek or file takes it */
    uint32_t reopen;
    char lacks[96];               /* what the user switched on and does not run here, and why, for the app: a line of logic/status/lack.h (WithLack: several apart by ';') */
} pmeng_output;

typedef struct pmeng_out_info {
    uint32_t structSize;
    uint32_t subframe;            /* 0 = the real frame `source`; j > 0 = generated, between source - 1 and source */
    uint32_t multiplier;          /* phase = subframe / multiplier */
    uint32_t generated;           /* 1 = generated (a held real frame on a cut still counts as generated) */
    uint64_t source;              /* submit sequence number of the source frame (0-based since open) */
} pmeng_out_info;

typedef struct pmeng_api {
    uint32_t structSize;
    uint16_t now, oldest;
    const char* (*version)(void);
    /* options: "key=value" lines separated by newlines (smoother, sharper, backend, display_fps, display_hdr, core_dir, adapter ...;
       source_bits=-1 when the
       player converts every stream to 10 bits and the source depth is unknown: the engine decides at the first frame).
       own_pictures=1: the host shows the film's own pictures as they came and takes the made ones alone, so nothing that changes every picture runs (the noise filter, film
       grain removal, Colour vision assist): changed pictures would take turns with the film's own. A host that does that itself around this says what it takes: grain_ms for a picture of the
       film, grain_back_ms for a finished one that gets its grain again, seen_ms for a finished one with the assist; the apple engine leaves that much of its time. And why it does not run here, for the app: lacks
       (pmeng_output's line), through set. An open that was refused since a call of an earlier film stands in its engine says so in the same line: the open that follows it in the same film,
       on other memory, is given it.
       wait_ms: the host's own longest wait for one call, and that it takes PMENG_STUCK for an answer; without it a call takes as long as it takes.
       ask=hdr10: nothing is opened; err says "leaves as HDR10" where an ordinary film of 8 bits would leave in HDR by the user's settings and the screen. A host that then makes its output
       10 bits deep opens with out_depth=10: every picture leaves in 10 bits (fmt), whatever the film turns out to be.
       takes_hdr10=1: the host tells its player the colour of each picture (describe), so an ordinary film may leave as HDR10. display_hdr (1 / 0, not said: unknown), display_peak: what the
       player's screen shows now and its peak, cd/m2; said again through set, it counts for the film that plays only where HDR has to go.
       Returns NULL on failure (err holds the reason). */
    void* (*open)(const pmeng_device* dev, const pmeng_stream* stream, const char* options, pmeng_output* out,
                  char* err, uint32_t err_size);
    /* PMENG_OK = the picture was taken in, whatever becomes of it: a failure behind that is the next call's answer. PMENG_BUSY, PMENG_ERROR: nothing of it was touched */
    int (*submit)(void* h, const pmeng_image* src, int64_t pts_us, uint32_t flags);
    /* 1 = an output is ready (described in *info), 0 = none within timeout_ms, < 0 = error */
    int (*peek)(void* h, pmeng_out_info* info, uint32_t timeout_ms);
    int (*write)(void* h, const pmeng_image* dst);   /* fills dst with the peeked output and pops it */
    int (*skip)(void* h);                            /* pops the peeked output without writing it */
    uint32_t (*pending)(void* h);                    /* outputs still to come for frames already submitted */
    int (*flush)(void* h);                           /* drops everything; the next submit starts a new pair */
    void (*close)(void* h);                          /* warm state (pushcore) may stay for the next open */
    const char* (*last_error)(void* h);
    int (*stats)(void* h, char* buf, uint32_t size); /* one line for the log */
    /* from here on optional. End of stream: settle what the engine still holds back (Dedup's lookahead); the outputs then
       arrive through peek */
    int (*finish)(void* h);
    /* interlaced input, measured in the picture with the meter every PushMPC route uses (content_detect.h
       CombMeter: field order judged on moving areas of the native luma over 24 moving frames; interlaced when one order
       holds half or more of them and the other at most a third of that).
       No engine instance is needed. The filter hands the luma of each frame in host memory (bytes_per_sample 1 or 2;
       shift: what takes a sample to 8 bits, 0 for 8-bit, 2 for 10-bit LSB-aligned words, 8 for P010) until a verdict:
       comb_push returns 0 while measuring, 1 progressive, 2 interlaced. */
    void* (*comb_new)(void);
    int (*comb_push)(void* c, const uint8_t* luma, ptrdiff_t stride_bytes, uint32_t width, uint32_t height, uint32_t bytes_per_sample, uint32_t shift);
    void (*comb_counts)(void* c, int* measured, int* combed);
    void (*comb_free)(void* c);
    /* telecine (2:3 pulldown) measured on the same frames (cadence_detect.h CadenceMeter: the combed frames on
       two neighbouring phases of a cycle of five); fed by comb_push while it measures. 0 measuring, 1 none, 2 telecine;
       measured / combed: moving frames; phase: the first of the two phases; tff: 1 top field first, 0 bottom field first
       (measured: the field the first combed frame repeats). */
    int (*comb_cadence)(void* c, int* measured, int* combed, int* phase, int* tff);
    /* the field-order counts the combing verdict is made of (CombMeter): moving frames judged, and those that
       sided with top / bottom field first. For the log. */
    void (*comb_order)(void* c, int* judged, int* top, int* bottom);
    /* comb_flag: the stream's own interlace flag for the frame the NEXT comb_push hands over (+1 interlaced,
       0 a progressive the stream states, -1 unknown); it applies to that one push, so set it before every push. It only
       breaks the tie on line-doubled frames that a 1-line-per-field roll shares with a doubled progressive scroll
       (content_detect.h CombMeter); a caller that never calls it gives the meter -1.
       comb_skipped: those frames left unjudged for want of a flag (CombMeter::skippedDoubled); 24 or more at the give-up
       = doubled-ambiguous, not a still. */
    void (*comb_flag)(void* c, int flag);
    int (*comb_skipped)(void* c);
    /* the output description as it stands now (pushcore: its output info by generation, e.g. a live HDR curve
       change; lacks that came in the film). 1 = *out filled, 0 = the engine's open-time description stands. The filter takes only the colour
       (range, matrix, primaries, transfer, hdr_output) and the HDR fields (keep_dynamic_hdr, the static metadata, replace_static_hdr) per emitted frame. */
    int (*describe)(void* h, pmeng_output* out);
    /* options open() took, changed while the stream runs, in open()'s words: the engine takes them without a stop, as a setting
       the user changes. They stand for every later open of this process whose options are older: say=N in both counts the
       player's changes (the filter's own options keep the old values). 1 = taken, 0 = this engine cannot: open it again.
         display_fps, display_fs   the player's display
         speed                     how fast it plays (1 = normal; not said: unknown). Every engine takes it
         most                      so many different pictures a source picture. From a caller that judges by itself whether its
                                   film is late, which opens with watched=0; Apple's engine takes it */
    int (*set)(void* h, const char* options);
    /* the film goes on without this engine: it failed, or the host cannot keep what it makes. Called for each picture the host hands on by itself from
       there on, with the reason: the first call frees the engine, and the status text and the app say why as long as the film plays. Only this, last_error,
       stats and close may follow. Where one of the engine's own calls failed, or it stayed busy, an open in the same film (options: file) takes it once more, after a second failure the
       next one; what else kept the host from going on is not held against it. 1 = the user has changed a
       setting since then: the player opens the filter again now, and any engine may run. 2 = the engine itself failed, the film is written to a file (failed.h Written) and some
       seconds of it have passed: no seek will come, so the host opens an engine again where it stands, once; that takes its time, and nobody waits for a picture */
    int (*without)(void* h, const char* why);
    /* how long, ms, the engine may be busy without taking a picture or giving one before the film goes on without it (`without`): by what it has shown in this film
       (logic/auto/step/patience.h). 0 = busy, starting: it has given nothing yet, or it makes another graph, and nobody can say how long that takes: the host's own longest wait */
    uint32_t (*patience)(void* h);
    /* close, with an answer: PMENG_OK, or PMENG_STUCK: it did not come to its end, and what it was lent stays lent. h is gone either way */
    int (*end)(void* h);
    /* said once behind the open, by a host that gives wait_ms. After a PMENG_STUCK the module calls back(its) once, on a thread of its own, as soon as the call has come back and the engine
       is gone: nothing uses what was lent any more. It may do so before the host has the PMENG_STUCK in hand, and long after h is gone. Never without a PMENG_STUCK */
    void (*lent)(void* h, void (*back)(void* its), void* its);
} pmeng_api;

/* always the module's table, whatever the caller's PMENG_NOW: the caller judges it (pmeng_take_api) and can say why not */
typedef const pmeng_api* (*pmeng_get_api_fn)(uint32_t callerNow);
PMENG_EXPORT const pmeng_api* pmeng_get_api(uint32_t callerNow);

/* what each struct a side reads holds since 1.0: these never change */
#define PMENG_END(type, last) ((uint32_t)(offsetof(type, last) + sizeof(((type*)0)->last)))
#define PMENG_IMAGE_1_0  PMENG_END(pmeng_image, dovi_bl_full_range)
#define PMENG_DEVICE_1_0 PMENG_END(pmeng_device, cuda_stream)
#define PMENG_STREAM_1_0 PMENG_END(pmeng_stream, max_fall_nits)
#define PMENG_API_1_0    PMENG_END(pmeng_api, stats)

/* the same pictures come out of both: what an engine that takes over in a film has to keep. A later field that says how an output looks belongs here too */
static inline int pmeng_same_pictures(const pmeng_output* a, const pmeng_output* b)
{
    return a->mem == b->mem && a->fmt == b->fmt && a->width == b->width && a->height == b->height && a->multiplier == b->multiplier && a->range == b->range &&
           a->matrix == b->matrix && a->primaries == b->primaries && a->transfer == b->transfer && a->hdr_output == b->hdr_output;
}

/* the module's table as a caller that speaks [oldest, now] knows it. 0 = it cannot be used; why says so */
static inline int pmeng_take_api(pmeng_api* mine, const pmeng_api* theirs, uint32_t now, uint32_t oldest, char* why, size_t whySize)
{
    pmTake(mine, sizeof(*mine), theirs);
    if (!theirs)
        snprintf(why, whySize, "it has no PushMPC engine interface");
    else if (!theirs->oldest || theirs->oldest > theirs->now)
        snprintf(why, whySize, "its range of engine interface numbers is broken (oldest %u, now %u)", (unsigned)theirs->oldest, (unsigned)theirs->now);
    else if (!pmAgree(now, oldest, theirs->now, theirs->oldest))
        snprintf(why, whySize, "it speaks engine interface %u to %u, this player's side %u to %u: update the older one", (unsigned)theirs->oldest,
                 (unsigned)theirs->now, (unsigned)oldest, (unsigned)now);
    else if (mine->structSize < PMENG_API_1_0 || !mine->version || !mine->open || !mine->submit || !mine->peek || !mine->write ||
             !mine->skip || !mine->pending || !mine->flush || !mine->close || !mine->last_error || !mine->stats)
        snprintf(why, whySize, "its engine interface is incomplete");
    else {
        if (!mine->comb_push || !mine->comb_counts || !mine->comb_free || !mine->comb_cadence || !mine->comb_order || !mine->comb_flag || !mine->comb_skipped)
            mine->comb_new = NULL;
        return 1;
    }
    return 0;
}

#ifdef __cplusplus
}
#endif
#endif
