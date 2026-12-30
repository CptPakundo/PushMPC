/*
 * pm_engine: the thin C interface between a player's module (VLC, Kodi) and a portable frame generation engine.
 *
 * Kept deliberately small so the engine behind it can change without touching the player's side; each route builds its own
 * engine_portable.cpp behind it. Kodi's holds the CPU engine alone (its GPU engine and both engines' plan have a C++ door,
 * kodi_engine.h) and none of the calls marked VLC; VLC's holds all and runs:
 *   - vsplugin's portable GPU engine (engines/gpu: Vulkan 1.2 compute, MoltenVK on macOS) when a Vulkan device answers,
 *     else its CPU engine (engines/portable): PushFPS's portable core (block-matching motion both ways, motion-
 *     compensated interpolation, the scene-cut rule; the GPU engine adds PushMPC's cut guard), engine_portable.cpp;
 *   - Windows: pushcore (pm_pushcore.dll) is a separate path in both modules, not behind this interface, because it
 *     runs its own multiplier and timing.
 * Pictures are planar YUV 4:2:0, 8 bits (1 byte per sample) or 9..16 bits (2 bytes, little endian), as VLC's
 * I420 / J420 / YV12 / I0AL hold them.
 */
#ifndef PM_ENGINE_H
#define PM_ENGINE_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct pm_engine pm_engine;

typedef struct pm_engine_cfg {
    int width, height, bits; /* visible size; bits 8..16 */
    int threads;             /* 0 = hardware threads (at most 16) */
    int quality;             /* the PortableQuality value: 0 fast, 1 balanced (the GPU engine: its MotionLevel) */
    int engine;              /* PM_ENGINE_AUTO: the GPU engine (Vulkan) when a device answers, else the CPU engine; Kodi does not read it */
    int hud_lock;            /* HUD Lock (steady logos): PM_HUD_LOCK_AUTO (0, also when left unset), _ON, _OFF */
    int transcode;           /* VLC: nobody watches, so the film is never late (pm_engine_came) */
    double fps;              /* the film's pictures a second as it says at the open (0: it does not): grain removal that is too slow for it stays off */
    int on_card;             /* VLC: the decoder's surfaces go in by zero copy, so nothing on the processor sees them; pm_engine_off_card where that turns out otherwise */
    int few_pictures;        /* VLC: it has no picture to spare for one that waits: grain removal stays off */
} pm_engine_cfg;
#define PM_ENGINE_AUTO 0
#define PM_ENGINE_CPU 1
#define PM_ENGINE_GPU 2
#include "../../logic/settings/settings_abi.h"   /* PM_HUD_LOCK_AUTO / _ON / _OFF, PM_SMOOTHER_AUTO / _OFF (the schema's abi column) */

typedef struct pm_yuv {      /* read-only source planes */
    const uint8_t *data[3];
    ptrdiff_t stride[3];
} pm_yuv;

typedef struct pm_yuv_out {  /* destination planes, same size and depth as the source */
    uint8_t *data[3];
    ptrdiff_t stride[3];
} pm_yuv_out;

typedef struct pm_engine_stats {
    uint64_t pushed, pairs, cuts, generated;
    double me_ms, gen_ms;    /* running means: motion (both ways) per pair, one generated frame */
} pm_engine_stats;

/* VLC: a typed HUD Lock word (the HudLock row's words and aliases, any case) as its PM_HUD_LOCK_ code; an unknown word = Auto's code
 * and a note naming it in note, the first time in the process only (pm::wire::TellOnce; empty otherwise; an empty word is Auto, no note) */
int pm_hud_lock_word(const char *word, char *note, size_t notesize);
/* NULL on failure, with a reason in err */
pm_engine *pm_engine_open(const pm_engine_cfg *cfg, char *err, size_t errsize);
void pm_engine_close(pm_engine *e);
/* a new source frame; contiguous = it directly follows the previous one (else the pair starts over). 0 = ok */
/* under 0: it failed. PM_ENGINE_STUCK, of any call that is given a picture: the call has not come back in the time a film can wait and may still read or write that picture, which the caller gives
 * into its keeping (pm_engine_keep: release(its) once the call is back, on a thread of the engine's). VLC: once in a film; from then on every call answers at once, there is no pair, and
 * pm_engine_rests is 1 to the film's end. pm_engine_away: that is why an engine is not opened for the next film; lack: the app's line of it */
#define PM_ENGINE_STUCK (-3)
void pm_engine_keep(pm_engine *e, void (*release)(void *its), void *its);
int pm_engine_away(char *lack, size_t lacksize);
int pm_engine_push(pm_engine *e, const pm_yuv *src, int contiguous, char *err, size_t errsize);
int pm_engine_have_pair(const pm_engine *e);  /* two contiguous frames pushed: Generate is meaningful */
int pm_engine_pair_is_cut(const pm_engine *e);
/* the frame at phase t of the current pair (0 = previous, 1 = current); the nearer real frame on a cut. 0 = ok; else out is as it was, and pm_engine_tell's
 * line says why, once */
int pm_engine_generate(pm_engine *e, float t, const pm_yuv_out *out);
/* the engine failed in the film (a push that did not come through; a picture it could not make it tells itself): the film goes on with its own pictures, with one line of
 * pm_engine_tell's log and in the status text. The next seek (pm_engine_pair first) tries it once more, or, with transcode, some seconds of the film (failed.h); after a second failure it stays out as long as this pm_engine lives. Until
 * then pm_engine_rests is 1, pm_engine_pair answers 1, and there is nothing to push */
void pm_engine_failed(pm_engine *e, const char *why);
int pm_engine_rests(const pm_engine *e);
void pm_engine_forget(pm_engine *e);          /* a seek or a gap: no pair until two frames are pushed again */
void pm_engine_stats_get(const pm_engine *e, pm_engine_stats *out);
int pm_engine_threads(const pm_engine *e);

/* VLC, from here through the dmabuf calls: Auto for an open engine (logic/auto/portable_k.h DecidePortable): its own measured
 * costs, cached per size; smoother: 0 Auto, 1 off, 2..8 fixed; display_hz <= 0: unknown; why: a one-line explanation for the log */
int pm_engine_decide(pm_engine *e, int smoother, double src_fps, double display_hz, char *why, size_t whysize);
/* the most pictures a pair can take after that decision, where a slower cadence comes up (24p in a file tagged 30p): what the caller makes room for */
int pm_engine_most(pm_engine *e);
/* every picture of the stream before its push (a file that switches between 24p and 30p keeps one on-screen rate, logic/auto/portable_k.h PortablePace):
 * date_us: its date, first: after the open or a seek, speed: the playback speed. The count of the pair ending at it, at most pm_engine_most's;
 * 0: pm_engine_decide's count stands. why: filled where another plan runs from here on (else empty). A film that falls behind takes fewer (logic/auto/step/playing.h), down to 1: the
 * pairs go on being asked for, or the count would never come back; what went and came back is a line of pm_engine_tell's log */
int pm_engine_pair(pm_engine *e, int64_t date_us, int first, double speed, char *why, size_t whysize);
/* the work of one pair, us, as it was timed (logic/auto/step/film.h PairWork): wanted, made: pictures between the two, fewer made where the pair's time was over (both 0: nothing was cut
 * short); search: before the first of them; make: for those made; span: the pair's own time, 0: a picture's; in_time: it was begun before that was over;
 * idle: so long nothing was asked of us before it and nothing was under way */
typedef struct pm_pair_work { int wanted, made; int64_t search_us, make_us, span_us; int in_time; int64_t idle_us; } pm_pair_work;
/* the film keeps up, or not: the n pictures made for one pair, when each was due and when it was there (us, the caller's one clock, which its dates are on), and what the pair took.
 * One that a seek cut short is not told */
void pm_engine_came(pm_engine *e, const int64_t *due_us, const int64_t *there_us, int n, const pm_pair_work *work);
/* 1 = the player is full screen, 0 = windowed, -1 = unknown (before pm_engine_decide; Auto counts a window's composition) */
void pm_engine_set_fullscreen(pm_engine *e, int fullscreen);
const char *pm_engine_name(const pm_engine *e);
/* the open log line of HUD Lock as the running engine has it: "HUD Lock: auto" / "on" / "off" (and why it does not run) */
const char *pm_engine_hud(const pm_engine *e);

/* ---- zero copy (Linux): a VA-API surface exported as a dmabuf (DRM PRIME 2, separate layers) goes straight into the GPU
 * engine, and a generated frame straight into one (pm_dmabuf_vk.cpp: VK_EXT_external_memory_dma_buf +
 * VK_EXT_image_drm_format_modifier, any modifier the driver can import). The caller keeps the fds (the engine dups
 * what it imports). Without the GPU engine or the driver support, pm_engine_dmabuf_ok says why and the caller copies. */
typedef struct pm_dmabuf {
    int width, height, bits;            /* the picture (visible) size, from the surface origin; 8 (NV12) or 10 (P010) */
    int nobjects;
    int fd[4];
    uint64_t size[4], modifier[4];
    int nlayers;                        /* 2: luma (DRM R8 / R16), chroma (GR88 / GR1616), one plane each */
    struct { uint32_t drm_format; int object; uint32_t offset, pitch; } layer[2];
} pm_dmabuf;
int pm_engine_dmabuf_ok(const pm_engine *e, const char **why);
int pm_engine_push_dmabuf(pm_engine *e, const pm_dmabuf *src, int contiguous, char *err, size_t errsize);
/* ContentDetect's GPU tap on a dmabuf (the zero-copy pictures the module cannot read on the CPU): its packed cells (cw x ch
 * words) and with clip the image model's 224 x 224 thumbnail after them, as the content library's pmc_push_cells /
 * pmc_offer_clip take them. Returns the words written, -1 on failure (err). pm_engine_tap_ok: 1 when this engine can. */
int pm_engine_tap_ok(pm_engine *e);
int pm_engine_tap_dmabuf(pm_engine *e, const pm_dmabuf *src, int clip, uint32_t *words, size_t cap, int *cw, int *ch, char *err, size_t errsize);
/* the frame at phase t of the current pair into dst (written and finished when this returns). 0 = ok */
int pm_engine_generate_dmabuf(pm_engine *e, float t, const pm_dmabuf *dst, char *err, size_t errsize);

/* ---- held frames (anime drawn on twos, threes, fours). Off until pm_engine_set_dedup(e, 1). Then a frame that
 * repeats the last DISTINCT frame pushed (PushFPS's duplicate test: the GPU engine's Duplicate pass, the CPU engine's
 * quarter-size luma) does not advance the pair: the pair stays (last distinct, the one before) and the module makes
 * the held span from the next distinct frame's pair. pm_engine_check_dup runs the test alone, before the push (the
 * worker mode must know before it hands out pictures): 1 = a repeat (do not push it), 0 = a new picture (push the SAME
 * frame next: the GPU engine keeps its upload for that push), -1 = the test failed (treated as a new picture). Not
 * contiguous: never a repeat. pm_engine_push runs the test itself when no check came first; pm_engine_last_dup says
 * whether the last push / check was a repeat. pm_engine_forget drops the held state. */
void pm_engine_set_dedup(pm_engine *e, int on);
int pm_engine_check_dup(pm_engine *e, const pm_yuv *src, int contiguous, char *err, size_t errsize);
int pm_engine_check_dup_dmabuf(pm_engine *e, const pm_dmabuf *src, int contiguous, char *err, size_t errsize);
int pm_engine_last_dup(const pm_engine *e);
/* a probe that pushes one picture twice and generates at once (the zero-copy round trip): 1 sets held frames aside, 0
 * forgets the probe's frames and puts them back */
void pm_engine_plain(pm_engine *e, int on);
/* VLC: the span / still rule of held frames: the one rule of every route (logic/picture/HeldFrames.h Retimer), one call per
 * source frame after its duplicate test (reset by pm_engine_set_dedup). repeat: it repeats the last distinct frame;
 * gap: not contiguous (a seek, the first frame). PM_HELD_NEW: a new picture whose pair spans *span source intervals;
 * PM_HELD_STILL_END: the same, after a still (only its last interval moves); PM_HELD_REPEAT / PM_HELD_STILL_START: the
 * frame is consumed, *shown source intervals show the last distinct picture now (0: it waits for the next drawing). */
enum { PM_HELD_NEW = 0, PM_HELD_REPEAT = 1, PM_HELD_STILL_END = 2, PM_HELD_STILL_START = 3 };
int pm_engine_held_step(pm_engine *e, int repeat, int gap, int *span, int *shown);
int pm_engine_held_reset(pm_engine *e);   /* the waiting repeats go; 1: a still was on */

/* ---- VLC: film grain removal, on either engine. A picture's grain can leave it once the picture after it is here, so the caller hands each
 * picture over AHEAD of its turn and goes on with the one before it: its test and its push then take what was handed over, and the
 * pictures made from it are without grain too. A caller that opens with pm_engine_open has none of this.
 * pm_engine_grain_asked: the route's stored settings want it. pm_engine_open_grain: as pm_engine_open, with it; say: a line for the
 * log (that it is on, or why not), also later, from the thread that calls the engine. pm_engine_later: 1 while pictures are to be
 * handed over ahead (one answer from pm_engine_decide on), else 0: it is off.
 * pm_engine_grain_runs: would it for that film, on a path whose pictures lie in memory? By the same rule, and nothing is opened: 1, or 0; then lack is the app's line of
 * why (logic/status/lack.h) and why the log's, both "" where nobody asked for it. pm_engine_lack: that line of an open engine; 1: there is one. */
int pm_engine_grain_asked(void);
typedef void (*pm_engine_say)(void *user, const char *line);
void pm_engine_tell(pm_engine *e, pm_engine_say say, void *user);   /* where the lines about a late film go (pm_engine_came) */
pm_engine *pm_engine_open_grain(const pm_engine_cfg *cfg, pm_engine_say say, void *user, char *err, size_t errsize);
int pm_engine_later(const pm_engine *e);
int pm_engine_grain_runs(const pm_engine_cfg *cfg, char *lack, size_t lacksize, char *why, size_t whysize);
int pm_engine_lack(const pm_engine *e, char *lack, size_t lacksize);
#define PM_LACK_LINE 96   /* room for it */
/* ... and one that its host knows of: told with what this engine plays */
void pm_engine_lacks(pm_engine *e, const char *lack);
/* opened with on_card: 1 = removal is off for that alone (the card is too slow for it, the processor is not). pm_engine_off_card, before the first picture: the
 * surfaces do not go in by zero copy, so the engine is opened again for pictures from normal memory; 1 = removal runs now, and pm_engine_decide counts it */
int pm_engine_left_on_card(const pm_engine *e);
int pm_engine_off_card(pm_engine *e);
/* the next picture of the stream; follows: directly after the one handed over last. 0 = ok. -1: not taken (a dmabuf may come again as
 * planes). They are known by their order alone: after one that was not taken in the end, the caller hands none over until pm_engine_ahead_drop
 * with all; what was not handed over is pushed as it came */
void pm_engine_ahead_date(pm_engine *e, int64_t date_us);   /* first: its date, by which it gets the same grain put back each time it is shown */
int pm_engine_ahead(pm_engine *e, const pm_yuv *src, int follows, char *err, size_t errsize);
int pm_engine_ahead_dmabuf(pm_engine *e, const pm_dmabuf *src, int follows, char *err, size_t errsize);
/* the oldest picture handed over (the one whose turn is now): 1 = it is not as it came any more, pm_engine_real has it. 0 = ok */
int pm_engine_cleaned(const pm_engine *e);
int pm_engine_real(pm_engine *e, const pm_yuv_out *out, char *err, size_t errsize);
int pm_engine_real_dmabuf(pm_engine *e, const pm_dmabuf *dst, char *err, size_t errsize);
/* pictures handed over that are not pushed: the oldest one (nothing is made from it), or all (a seek; pm_engine_forget leaves them) */
void pm_engine_ahead_drop(pm_engine *e, int all);

#ifdef __cplusplus
}
#endif
#endif
