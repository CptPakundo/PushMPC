/*
 * pm_pushcore: a small C interface to pushcore (PushMPC's Windows engine: NVIDIA VFG / DLSS-G, PushFlow, FSR FG, AMD FRC
 * and PushFPS's scene-cut guard) for the VLC module, which is built with MinGW. This DLL is built with MSVC and reuses
 * the VapourSynth plugin's pushcore host (routes/vapoursynth/src/corehost.cpp: its own D3D11 device, CPU planes in through
 * NV12/P010 upload textures, YUV 4:2:0 out through a GPU conversion and a readback) and the filter's Auto rules
 * (routes/dshow/src/PushMpcAuto.h, with the user's PushMPC settings from HKCU\Software\PushMPC).
 *
 * By default (ABI 2, and ABI 3 with sr 0 and real_out 0) the output size is the source size and super resolution is
 * off; real frames stay the player's own decoded pictures and only the generated frames come from pushcore, so per-frame
 * look changes (Neural Rendering, deband) are off too. HD/UHD sources only (BT.709 / BT.2020): pushcore's YUV output uses
 * those matrices.
 *
 * ABI 3 (appended, an ABI 2 caller keeps working):
 *  - sr 1: pushcore's own upscaler to a fixed output size for the whole stream (pushcore's target box that holds
 *    out_width x out_height, the source's shape kept; pm_pc_output gives the real size). Every picture, real ones too,
 *    then comes from pushcore. The upscaler is Video Super Resolution (RTX VSR; Intel VSR / FSR / NIS on other GPUs)
 *    or, while the picture is drawn, the anime upscaler (PUSHCORE_SR_METHOD_PMML) at the same output size;
 *  - the measured content (ContentDetect's class and CG flag) goes into Auto as on every other route: Auto's drawn
 *    treatment (held-frame re-timing, the animation mode, line art, sign hold, the anime deband preset, the anime
 *    upscaler) follows it, unless the caller sets those fields itself;
 *  - pm_pc_update: new values for a running stream (the measured class changed, another anime model), put beside
 *    the running graph while pictures play: it plays on until the new one takes over at a push, no picture is dropped. The caller limits how often.
 * Held-frame re-timing makes pushcore wait for up to a dozen source frames before it hands out a pair's frames (the
 * outputs keep their times): only a caller that lets its source run that far ahead can have it (held_frames).
 */
#ifndef PM_PUSHCORE_H
#define PM_PUSHCORE_H
#include <stddef.h>
#include <stdint.h>
#include "pm_status.h"
#ifdef __cplusplus
extern "C" {
#endif

#define PM_PC_ABI 3u       /* 2: pm_pc_cfg.fullscreen appended; 3: struct_size and the fields after it */
#define PM_PC_ABI_MIN 2u   /* the oldest pm_pc_cfg this bridge still takes */

typedef struct pm_pc pm_pc;

#define PM_PC_AUTO (-1)          /* held_frames / deband / real_out: Auto decides (from the measured content) */
#define PM_PC_ANIME_AUTO (-2)    /* anime_model: Auto's pick, from the measured class and the GPU */
#define PM_PC_ANIME_NONE (-1)    /* anime_model: Video Super Resolution only */

typedef struct pm_pc_cfg {
    uint32_t abi;                 /* PM_PC_ABI (2 = a caller built before ABI 3: its struct ends at fullscreen) */
    uint32_t width, height;       /* visible source size */
    int bits;                     /* 8, or 10..16 (2 bytes per sample, little endian) */
    int fps_num, fps_den;         /* nominal source rate */
    int matrix, transfer, primaries, range;  /* H.273 codes; range 1 limited, 2 full */
    int smoother;                 /* VLC's setting: 0 Auto (PushMPC's own Smoother setting), 1 off, 2..16 */
    double display_hz;            /* 0 = the primary display */
    int warp;                     /* 1 = WARP adapter (CI with the stub core) */
    const wchar_t *core_dir;      /* folder with pushcore.dll; NULL = the PushMPC install (%LOCALAPPDATA%\PushMPC\core) */
    int fullscreen;               /* 1 = VLC plays full screen (its "fullscreen" option), 0 = windowed or not known (appended) */
    /* ---- ABI 3 ---- */
    uint32_t struct_size;         /* sizeof(pm_pc_cfg) as the caller was built (later ABIs append after this) */
    int sr;                       /* 1 = pushcore's upscaler to a fixed output size (out_width x out_height); 0 = the source size */
    uint32_t out_width, out_height;   /* sr 1: the size the picture is shown at (the screen, the source's shape kept) */
    int anime_model;              /* sr 1, while the picture is drawn: PM_PC_ANIME_AUTO, PM_PC_ANIME_NONE, or a model
                                     (PUSHCORE_ANIME_SR_*: the caller's own switch); never when the GPU cannot run it */
    int content_class;            /* ContentDetect's class (pushmpc/content_detect.h: 0 measuring, 1 drawn, 2 3D CG,
                                     3 not drawn, 4 game footage), measured in the picture */
    int content_cg;               /* 1 = drawn and rendered 3D CG (no sign hold, line art, anime deband or _DS model) */
    int held_frames;              /* PM_PC_AUTO (Auto: on with frame generation unless Animation is Off), 0 off, 1, 2
                                     (PushCoreSettings.heldFrames). Adds latency (see above): Auto here is off unless
                                     real_out is 1 and the caller says it waits (held_wait) */
    int deband;                   /* PM_PC_AUTO (Auto with the measured class: the anime preset on drawn pictures), 0 off,
                                     1 on; off whenever the real frames are the player's own (real_out 0, sr 0) */
    int real_out;                 /* 1 = the real frames also come out of pushcore (dest / done, at their source time);
                                     always with sr 1. PM_PC_AUTO: the caller can take them, and does wherever a look on
                                     each picture runs (Neural Rendering, deband, held frames; pm_pc_info.real_out says it).
                                     0: the player's own, so no such look runs */
    int held_wait;                /* 1 = the caller takes a pair's frames up to a dozen source frames later (held-frame
                                     re-timing then runs in Auto) */
    int measure;                  /* zero copy: 1 = ContentDetect measures the textures pushed, on the GPU (the cells and,
                                     once a second, the image model's thumbnail are read back, never a picture); the
                                     class in pm_pc_info.measured_class, for the caller to hand back through pm_pc_update */
    /* ---- appended (a struct_size that ends before it: 0) ---- */
    int hud_lock;                 /* Steady logos (HUD Lock): 0 PushMPC's own HudLock setting (Auto unless changed), 1 on, 2 off
                                     (pm_engine.h PM_HUD_LOCK_AUTO / _ON / _OFF: VLC's "auto" keeps the PushMPC setting) */
    float mastering_peak_nits, max_cll_nits, max_fall_nits;  /* the stream's HDR10 static metadata (mastering display peak,
                                     MaxCLL, MaxFALL) for PushCoreStreamInfo; 0 = absent (appended: an older struct_size reads 0) */
    int player;                   /* PM_PC_PLAYER_*: whose row of the route data this is (what it takes of the settings, its name in the log) */
    void *window;                 /* HWND: the video's window, whose screen pm_pc_hdr asks about; NULL = the primary display */
    int rtx_hdr;                  /* pm_pc_hdr: 1 = the caller can draw RTX Video HDR for these pictures, 0 = it cannot (the curve instead) */
    int shows_hdr10;              /* 1 = the caller can show HDR10 pictures made from an ordinary video (PQ, BT.2020, limited range, 10 bit). Where
                                     SDR to HDR then runs (the settings, Auto, the window's screen), every picture is pushcore's and 10 bit
                                     whatever the source (real_out 0 rules it out); pm_pc_info.hdr says so. 0: SDR stays SDR */
    double h264_bits;             /* the video's bits per second as H.264 would need them (the codec's factor in it); 0 = unknown */
    int most;                     /* the caller's film falls behind and gave made pictures up (logic/auto/step/film.h): at most this many pictures per source
                                     picture, 0 = no limit. Auto's own count only; while a file plays for a caller that asks pm_pc_pair */
    int waits;                    /* how many source pictures after its own the caller takes a pair's pictures (held_wait 1: PM_PC_LATE_MOST). Film grain removal needs one:
                                     where the user asks for it, every picture then comes out of pushcore (real_out 0 rules it out); pm_pc_info.late says what runs */
    int film;                     /* the caller's own number (from 1) of the film: opens with the same one are one film, whose costs go on and which is told nothing twice.
                                     0 = every open is a film of its own. Another one in pm_pc_update: the next film, which goes on in what runs */
} pm_pc_cfg;
#define PM_PC_LATE_MOST 14        /* the longest a pair's pictures take, in source pictures: held drawings (pushcore's look-ahead) */
#define PM_PC_PLAYER_VLC 0
#define PM_PC_PLAYER_KODI 1
/* the one fill of the static metadata from VLC's video_format_t, for both VLC builders (FillPcc, the output upscaler):
   mastering.max_luminance is in 0.0001 cd/m2 (VLC 3 mkv: LuminanceMax * 10000), lighting.MaxCLL / MaxFALL in cd/m2 */
#define PM_PC_CFG_STATIC_META(cfg, fmt) ((cfg)->mastering_peak_nits = (fmt)->mastering.max_luminance / 10000.0f, \
    (cfg)->max_cll_nits = (fmt)->lighting.MaxCLL, (cfg)->max_fall_nits = (fmt)->lighting.MaxFALL)

/* SDR to HDR: what pm_pc_hdr decides for a player that draws it, and what the pictures of pm_pc_info are */
#define PM_PC_HDR_OFF 0
#define PM_PC_HDR_CURVE 1         /* PushMPC's curve (logic/hdr/sdr_curve.h) with these numbers */
#define PM_PC_HDR_RTX 2           /* RTX Video HDR */
typedef struct pm_pc_hdr_info {
    uint32_t struct_size;         /* sizeof(pm_pc_hdr_info) as the caller was built */
    int method;                   /* PM_PC_HDR_* */
    float gamma, white, gain;     /* the decode power; paper white, cd/m2; the extra light at the top */
    float average;                /* the bright-scene limiter's frame average, cd/m2; 0 = no limiter */
} pm_pc_hdr_info;

/* what runs (pm_pc_output) */
typedef struct pm_pc_info {
    uint32_t struct_size;         /* sizeof(pm_pc_info) as the caller was built */
    uint32_t width, height;       /* the output size: every picture pushcore hands out */
    int k;                        /* outputs per source frame */
    int sr;                       /* pushcore's upscaler runs */
    uint32_t sr_method;           /* PUSHCORE_SR_METHOD_* that runs (PushCoreStats.srMethod: 255 none, 7 plain resize) */
    int anime_model;              /* PUSHCORE_ANIME_SR_* running (sr_method PMML), else -1 */
    int held_frames;              /* PushCoreSettings.heldFrames */
    int animation_mode;           /* PUSHCORE_ANIM_* */
    uint32_t hold_flags;          /* PUSHCORE_HOLD_* */
    int deband;                   /* the deband pass runs */
    uint32_t deband_strength;     /* PUSHCORE_DEBAND_* */
    int real_out;                 /* real frames come out of pushcore */
    int content_class, content_cg;   /* what Auto was given */
    int updates;                  /* pm_pc_update calls that changed pushcore's settings */
    int measured_class, measured_cg;  /* measure 1: ContentDetect's class of the pictures so far (0 = measuring) */
    /* ---- appended (an older caller's struct ends here) ---- */
    pm_pc_hdr_info hdr;           /* shows_hdr10: how the ordinary video becomes HDR10 in the pictures handed out (method OFF: it stays as it is);
                                     white * (1 + gain) is their peak */
    int count_auto;               /* 1 = the count is Auto's: pm_pc_cfg.most can lower it; 0 = the user's own, or a bridge without the field */
    int most;                     /* pm_pc_cfg.most as it runs or is on its way (a change that was refused: what runs on) */
    int user_changes;             /* the settings the user changed so far while this film plays, the Auto preset among them, whatever they do to the pictures: at a new
                                     one what a late film gave up starts over, and its rule by the preset stored now. pm_pc_pair says 1 at it. For a caller that
                                     reads this the limit (most) is lifted with it; an older one lifts it itself, at a seek */
    int late;                     /* how many source pictures after its own a pair's pictures may come, by what runs or is on its way (held drawings, grain removal): the
                                     caller waits so long for one before it gives it up. Read it through pm_pc_late */
    int anime_waits;              /* 1 = the caller's own anime model (pm_pc_cfg.anime_model) gave way for a late film (pm_pc_came): Auto's scaler runs in its place, and it
                                     comes back by itself where there is room for it or the film breaks. pm_pc_pair says 1 at either */
    int recoloured;               /* 1 = the pictures have Colour vision assist: one that stands in for them goes through pm_pc_stand_d3d11 */
} pm_pc_info;
/* pm_pc_info.late, i as pm_pc_output filled it; an older bridge does not say it: by what it does tell */
static inline int pm_pc_late(const pm_pc_info *i)
{
    return i->struct_size >= offsetof(pm_pc_info, late) + sizeof(i->late) ? i->late : i->held_frames > 0 ? PM_PC_LATE_MOST : i->real_out ? 1 : 0;
}

typedef struct pm_pc_planes { const uint8_t *data[3]; ptrdiff_t stride[3]; } pm_pc_planes;
typedef struct pm_pc_out { uint8_t *data[3]; ptrdiff_t stride[3]; } pm_pc_out;

/* for each generated frame pushcore hands out: return where to write it (NULL = not wanted). pts in 100 ns, on the
 * clock of the submitted pts */
typedef const pm_pc_out *(*pm_pc_dest_fn)(void *user, int64_t pts100ns);
/* after the pixels are in */
typedef void (*pm_pc_done_fn)(void *user, int64_t pts100ns);

/* NULL on failure (reason in err). *k = outputs per source frame pushcore will produce (1 = no frame generation) */
__declspec(dllexport) pm_pc *pm_pc_open(const pm_pc_cfg *cfg, int *k, char *err, size_t errsize);
/* 0 = taken, < 0 = failed (err), PM_PC_BUSY = not now: pushcore takes no picture before the ones it has finished are fetched. Whoever pushes answers that with pm_pc_push_on:
 * a caller that goes on without fetching is refused to the film's end */
#define PM_PC_BUSY 1
static inline int pm_pc_push_on(int (*push)(void *user), int (*fetch)(void *user), void *user)   /* fetch: one pm_pc_poll* as the caller always makes it; < 0: its last, there is no more time */
{
    int r, more = 1;
    while ((r = push(user)) == PM_PC_BUSY && more) more = fetch(user) >= 0;
    return r;
}
__declspec(dllexport) int pm_pc_push(pm_pc *pc, const pm_pc_planes *src, int64_t pts100ns, int discontinuity, char *err, size_t errsize);
/* hands out what pushcore has finished, waiting up to timeout_ms for the first frame; returns the number of frames
 * polled (real and generated; real ones are returned to pushcore at once) or < 0 */
__declspec(dllexport) int pm_pc_poll(pm_pc *pc, uint32_t timeout_ms, pm_pc_dest_fn dest, pm_pc_done_fn done, void *user, char *err, size_t errsize);
__declspec(dllexport) int pm_pc_flush(pm_pc *pc);
__declspec(dllexport) void pm_pc_close(pm_pc *pc);
/* one line: what runs (pushcore's description and the Auto decision) */
__declspec(dllexport) const char *pm_pc_describe(pm_pc *pc);

/* Zero copy (VLC's Direct3D 11 hardware decoding, 'DX11' / 'DX10' pictures): pushcore runs on the player's own D3D11
 * device and reads the decoder's texture slices; each generated frame is converted to NV12 / P010 on that device and
 * copied into a texture slice of the player's (a picture of VLC's pool). context_mutex is VLC's lock on the immediate
 * context (GUID_CONTEXT_MUTEX, may be NULL), which the caller does not hold when it calls here: every use of the context holds it, a wait or a build never, and the conversion runs in its
 * own device context state, so VLC's pipeline state is untouched. */
typedef struct pm_pc_tex { void *texture; unsigned slice; } pm_pc_tex;   /* ID3D11Texture2D *, array slice */
typedef const pm_pc_tex *(*pm_pc_dest_tex_fn)(void *user, int64_t pts100ns);
__declspec(dllexport) pm_pc *pm_pc_open_d3d11(const pm_pc_cfg *cfg, void *d3d11_device, void *context_mutex, int *k, char *err, size_t errsize);
__declspec(dllexport) int pm_pc_push_d3d11(pm_pc *pc, void *texture, unsigned slice, int64_t pts100ns, int discontinuity, char *err, size_t errsize);
__declspec(dllexport) int pm_pc_poll_d3d11(pm_pc *pc, uint32_t timeout_ms, pm_pc_dest_tex_fn dest, pm_pc_done_fn done, void *user, char *err, size_t errsize);
/* a generated picture pushcore did not deliver in time: the real frame copied into it, on the GPU */
__declspec(dllexport) int pm_pc_copy_d3d11(pm_pc *pc, void *src, unsigned src_slice, void *dst, unsigned dst_slice);
typedef int (*pm_pc_copy_d3d11_fn)(pm_pc *, void *, unsigned, void *, unsigned);
/* the same where the pictures are HDR10 made from an ordinary video (pm_pc_info.hdr) or have Colour vision assist (recoloured): the decoder's picture (NV12 / P010 at the source size, a slice
 * of any texture) with the core's own curve, light as the limiter sets it for this picture alone, and the assist, into dst (as pushcore's pictures come, the output size, a staging
 * texture too). Additive: on a bridge without it a caller leaves shows_hdr10 0. 0, or < 0 with the reason in err. */
__declspec(dllexport) int pm_pc_stand_d3d11(pm_pc *pc, void *src, unsigned src_slice, void *dst, unsigned dst_slice, char *err, size_t errsize);
typedef int (*pm_pc_stand_d3d11_fn)(pm_pc *, void *, unsigned, void *, unsigned, char *, size_t);

typedef pm_pc *(*pm_pc_open_d3d11_fn)(const pm_pc_cfg *, void *, void *, int *, char *, size_t);
typedef int (*pm_pc_push_d3d11_fn)(pm_pc *, void *, unsigned, int64_t, int, char *, size_t);
typedef int (*pm_pc_poll_d3d11_fn)(pm_pc *, uint32_t, pm_pc_dest_tex_fn, pm_pc_done_fn, void *, char *, size_t);

/* ABI 3. pm_pc_abi: the newest pm_pc_cfg this bridge takes (an older bridge has no such export: ABI 2).
 * pm_pc_update: the stream's settings again from cfg (same source, output size and sr as at the open: only
 * content_class, content_cg, anime_model, held_frames, deband, held_wait, most and real_out are read; real_out switches where
 * the real frames come from at the next picture, so a caller turns held frames on only once it needs them); returns 0 = taken (it runs
 * from here where no picture was pushed since the open or a seek; while pictures play the new graph opens beside the running one, pm_pc_output tells at once of
 * what is on its way, and pm_pc_pair answers 1 once it runs, or once it could not and what ran plays on), 1 = nothing
 * changed, < 0 = refused or failed (the open settings keep running). The multiplier stays
 * as it is unless most moves; at a seek (pm_pc_flush) a caller that asks pm_pc_pair may get another one, by what the film's pictures cost; at that multiplier Auto's frame generation method follows the class (animation: DLSS-G after PushFlow).
 * pm_pc_output: what runs; 0 or < 0.
 * Without pushcore's upscaler (sr 0) Auto never takes the frame generation step it would give up for the anime upscaler
 * (P416): the decision is made as on a GPU without it. */
__declspec(dllexport) uint32_t pm_pc_abi(void);
__declspec(dllexport) int pm_pc_update(pm_pc *pc, const pm_pc_cfg *cfg, char *err, size_t errsize);
__declspec(dllexport) int pm_pc_output(pm_pc *pc, pm_pc_info *info);
typedef uint32_t (*pm_pc_abi_fn)(void);
typedef int (*pm_pc_update_fn)(pm_pc *, const pm_pc_cfg *, char *, size_t);
typedef int (*pm_pc_output_fn)(pm_pc *, pm_pc_info *);

/* Sharing the process's one pushcore (additive exports, no ABI change: a caller looks them up and keeps its older
 * behaviour on a bridge without them). The host hands the core to the instance that opened it last; the previous one's
 * calls then fail ("taken over").
 * pm_pc_decide: the open's decision (the same configuration checks, the user's settings, Auto) up to the multiplier,
 *   without taking the core or a device; *k = the multiplier Auto asks pushcore for (the open's own k can still differ:
 *   honour it). 0; 1 = x1, but every picture is still pushcore's work beside its upscaler (Neural Rendering): worth an open; < 0 with
 *   the reason in err (on 0 and 1, err holds a short summary).
 * pm_pc_busy: 1 while an instance holds the core (lock-free; also 1 when that instance is the caller's own).
 * pm_pc_measure_open / pm_pc_measure_push: ContentDetect alone on the caller's D3D11 device and immediate context (read
 *   back as with measure), without the core; the class in pm_pc_output's measured_class / measured_cg; pm_pc_close
 *   ends it. Only width, height, bits and range of cfg are read. */
__declspec(dllexport) int pm_pc_decide(const pm_pc_cfg *cfg, int *k, char *err, size_t errsize);
__declspec(dllexport) int pm_pc_busy(void);
__declspec(dllexport) pm_pc *pm_pc_measure_open(const pm_pc_cfg *cfg, void *d3d11_device, void *context_mutex, char *err, size_t errsize);
__declspec(dllexport) int pm_pc_measure_push(pm_pc *pc, void *texture, unsigned slice, int64_t pts100ns, int discontinuity, char *err, size_t errsize);
typedef int (*pm_pc_decide_fn)(const pm_pc_cfg *, int *, char *, size_t);
typedef int (*pm_pc_busy_fn)(void);
/* pm_pc_lack (additive): why no open is taken now, though PushMPC is on: 1 = a call of a film before has not come back, and lack holds the line for the
 *   app (logic/status/lack.h), to be said in the film's one record, by whatever plays it instead; 0 = nothing. Asked after an open that was refused */
__declspec(dllexport) int pm_pc_lack(char *lack, size_t n);
typedef int (*pm_pc_lack_fn)(char *, size_t);
typedef pm_pc *(*pm_pc_measure_open_fn)(const pm_pc_cfg *, void *, void *, char *, size_t);
typedef int (*pm_pc_measure_push_fn)(pm_pc *, void *, unsigned, int64_t, int, char *, size_t);
/* pm_pc_anime_step (additive): whether Auto's anime upscaler may be armed on this open stream once the picture is
 *   measured as drawn, by the user's Auto preset (the MPC filter's rule, decide.h AnimeStepKept): 1 yes (Prefer
 *   visuals, or no frame generation step is lost), 0 no (Prefer smoothness keeps the higher step with the next
 *   upscaler; the reason in err), < 0 an error. Only for Auto's own arming: a pinned model never asks. A bridge
 *   without it: arm as before. */
__declspec(dllexport) int pm_pc_anime_step(pm_pc *pc, char *err, size_t errsize);
typedef int (*pm_pc_anime_step_fn)(pm_pc *, char *, size_t);
/* pm_pc_reopen_drawn (additive, no ABI change; a caller that never calls it runs exactly as opened): the one reopen of an
 *   instance opened without the anime upscaler (sr 0, or sr 1 with anime_model NONE as Kodi opens), at the first "drawn"
 *   verdict. cfg: the open's source again with
 *   sr 1, out_width / out_height, anime_model (PM_PC_ANIME_AUTO: Auto's pick), the measured content_class / content_cg
 *   and the drawn switches (held_frames, deband, held_wait); real_out becomes 1. Auto decides again at the output size
 *   under the user's preset: only when that runs the anime upscaler is the instance reopened, its frame generation
 *   step the preset's, never above the open's (Prefer visuals can lower it for the anime upscaler; a higher one keeps the
 *   open's). Returns 0 = reopened (*k the outputs per source frame that run now, pm_pc_output the new size; at the size that runs it goes
 *   as pm_pc_update and no frame is dropped, at another size the frames in flight are, as at a seek; err holds a summary), 1 = not reopened, the open keeps running
 *   (Prefer smoothness keeps the driver's Video Super Resolution, no anime model fits, the anime upscaler runs already, a second call; the reason in err),
 *   < 0 = refused or failed (the open settings keep running; -2: they did not come back either). The process's log
 *   says whether the loaded core was reused (setSettings + reload) or opened cold, and how long it took. */
__declspec(dllexport) int pm_pc_reopen_drawn(pm_pc *pc, const pm_pc_cfg *cfg, int *k, char *err, size_t errsize);
typedef int (*pm_pc_reopen_drawn_fn)(pm_pc *, const pm_pc_cfg *, int *, char *, size_t);
/* pm_pc_pair (additive, no ABI change): a file whose cadence changes (24p and 30p in one file) plays at ONE on-screen rate. The caller gives every
 *   source picture's time (100 ns, as its push) BEFORE it makes the pictures of the pair ending at it: *k = that pair's count (its real picture and
 *   k - 1 generated ones), *most = the most a pair has until the next 1. speed: the player's playback speed where its times are divided by it, else 1.
 *   0 = as it runs; 1 = other settings run from here (the file's cadences, an update, a setting of the user's: the pair goes on, nothing was dropped), or
 *   the ones asked for were refused: pm_pc_output again; < 0 an error (what ran goes on). A caller that never asks keeps one fixed count, as before. */
__declspec(dllexport) int pm_pc_pair(pm_pc *pc, int64_t pts100ns, int discontinuity, double speed, int *k, int *most, char *err, size_t errsize);
typedef int (*pm_pc_pair_fn)(pm_pc *, int64_t, int, double, int *, int *, char *, size_t);
/* pm_pc_plan (additive): the film falls behind and its caller gives made pictures up (pm_pc_cfg.most): what Auto would plan now with at most `most` pictures per
 *   source picture, by what this film's pictures cost. Nothing changes. Returns how many, *load = the share of the preset's budget they take (1: all of it);
 *   0 = no plan: the count is the user's own, or another instance has the core. */
__declspec(dllexport) int pm_pc_plan(pm_pc *pc, int most, double *load);
typedef int (*pm_pc_plan_fn)(pm_pc *, int, double *);
/* pm_pc_came (additive): the caller leaves the late film to this bridge (logic/auto/step/film.h, for a caller with no such rule of its own): it tells of every picture it expected
 *   from pushcore, a made one, and a real one where they are pushcore's too, whether it came in the time the caller can wait, and how long that was, from the push to the
 *   picture or to giving it up (a picture asked for too late says nothing of the work here). Where the film falls behind, pictures and picture steps give way in the preset's order
 *   and come back where the film breaks (pm_pc_flush, another speed in pm_pc_pair, the user's change); pm_pc_pair tells of the count. pm_pc_cfg.most is not read from then on.
 *   0; 1 = something gives way from here; < 0 = nothing is counted (no instance, another one has the core). A caller that never calls it: as before. */
__declspec(dllexport) int pm_pc_came(pm_pc *pc, int64_t pts100ns, int came, double waited_ms);
typedef int (*pm_pc_came_fn)(pm_pc *, int64_t, int, double);
/* pm_pc_alone (additive): 1 = the graph that has the picture pushed last did not have the one before it (it opened again in the film, or in the place of another), so nothing will come between
 *   the two, whatever the caller said of the pair: it need not wait for them, and that they do not come is no sign of a late film. A caller that never asks waits as long as it ever does */
__declspec(dllexport) int pm_pc_alone(pm_pc *pc);
typedef int (*pm_pc_alone_fn)(pm_pc *);
/* pm_pc_broke (additive): the film broke and its pictures' times do not show it: a pause, another playing speed where they do not run at it. What a late film gave up comes back
 *   there. what: a word for the log ("a pause"). 0; < 0 = no instance */
__declspec(dllexport) int pm_pc_broke(pm_pc *pc, const char *what);
typedef int (*pm_pc_broke_fn)(pm_pc *, const char *);
/* pm_pc_work (additive, any thread): what the caller's own threads spent on the picture just pushed, in ms of the processor, for the core's account of
 *   what this PC can do. work: PM_PC_WORK_COPY = its copy of the picture towards the push (a bridge that takes planes counts its own), PM_PC_WORK_LOOK =
 *   finding out what the picture is. 0; -1 = no such work, no time, or another instance has the core: nothing is counted. */
#define PM_PC_WORK_COPY 20
#define PM_PC_WORK_LOOK 24
__declspec(dllexport) int pm_pc_work(pm_pc *pc, int work, double ms);
typedef int (*pm_pc_work_fn)(pm_pc *, int, double);

/* pm_pc_hdr (additive): SDR to HDR for a player whose own output draws it: the same decision as on every route (the user's
 *   settings, Auto, the light of the screen the window is on) for cfg's source, without taking the core or a device (the
 *   core is loaded only where RTX Video HDR is asked for). 0 = decided: out, and the reason in err; < 0 as pm_pc_decide. */
__declspec(dllexport) int pm_pc_hdr(const pm_pc_cfg *cfg, pm_pc_hdr_info *out, char *err, size_t errsize);
typedef int (*pm_pc_hdr_fn)(const pm_pc_cfg *, pm_pc_hdr_info *, char *, size_t);

/* pm_pc_status (additive, any thread): the status text over what pushcore plays here (pm_status.h); no instance is needed. */
__declspec(dllexport) int pm_pc_status(const pm_status_ask *ask, pm_status_put_fn put, void *user);

typedef pm_pc *(*pm_pc_open_fn)(const pm_pc_cfg *, int *, char *, size_t);
typedef int (*pm_pc_push_fn)(pm_pc *, const pm_pc_planes *, int64_t, int, char *, size_t);
typedef int (*pm_pc_poll_fn)(pm_pc *, uint32_t, pm_pc_dest_fn, pm_pc_done_fn, void *, char *, size_t);
typedef int (*pm_pc_flush_fn)(pm_pc *);
typedef void (*pm_pc_close_fn)(pm_pc *);
typedef const char *(*pm_pc_describe_fn)(pm_pc *);

#ifdef __cplusplus
}
#endif
#endif
