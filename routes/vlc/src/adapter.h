/*
 * adapter.h: PushMPC's VLC filter, its state and what its files offer each other.
 *
 * One struct per subject, and one file per struct: only that file names its members, everybody else calls one of its
 * functions (grep "sys->held." finds held_frames.c alone). The two handles the engine headers hand out (pm_engine,
 * pm_hw, pm_pc) are read through their owner's function too.
 *
 * Licence: GPL-3.0-or-later.
 */
#ifndef PUSHMPC_VLC_ADAPTER_H
#define PUSHMPC_VLC_ADAPTER_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>

#include <vlc_common.h>
#include <vlc_plugin.h>
#include <vlc_filter.h>
#include <vlc_picture.h>

#include "../../../platform/store/stored_c.h"   /* the one C read of the store */
#include "vlc_owned.h"   /* what VLC made goes back to VLC: VlcText, VlcFree */
#include "pm_engine.h"
#include "engine_pushcore.h"
#include "pm_film.h"     /* the film that plays now */
#include "shown.h"       /* what the module's own engines play, and its status text */
#include "pm_hw.h"
#include "pm_content.h"   /* what the picture is: PushMPC's content library, loaded at run time */
#include "pm_comb.h"     /* interlaced input, measured in the picture (pushmpc/content_detect.h CombMeter) */
#include "pm_deint.h"    /* interlaced input: a double-rate deinterlacer (YADIF) in front of the engine, CPU pictures */
#include "pm_ivtc.h"     /* telecine: the 2:3 pulldown removed in front of the engine, CPU pictures */
#ifdef __APPLE__
#include "pm_cvpx.h"   /* VideoToolbox pictures zero copy into the apple engine and back (guarded, see pm_cvpx.h) */
#endif
#ifdef _WIN32
# include <stdatomic.h>
# include "pm_d3d11_picsys.h"   /* zero copy with VLC's Direct3D 11 hardware decoding */
#else
#pragma GCC visibility push(hidden)   /* the functions below are the module's own: no library of the player may answer for them */
#endif

#define PM_PLANES 3             /* Y, U, V */
#define PM_K_MAX 16             /* the highest multiplier */
#define PM_POOL_FRAMES 3        /* source intervals of generated pictures on their way at once */

struct filter_sys_t;

/* ---- options.c: registered options, or the Snap bootstrap's file */
#define CFG "pushmpc-"
int64_t OptInt(vlc_object_t *o, const char *name, int64_t def);
double OptFloat(vlc_object_t *o, const char *name, double def);
vlc_object_t *VideoThread(filter_t *f);   /* whose filter it is, NULL where no video thread runs it */
double DisplayHz(vlc_object_t *o);  /* the screen's rate: the option's, else this PC's (platform/display/display_hz.cpp) */
void UserSetLook(filter_t *f, pm_store_watch *w);   /* a setting changed in PushMPC's window: the filters are made again */
int HudLockMode(vlc_object_t *o);   /* PM_HUD_LOCK_AUTO / _ON / _OFF (pm_engine.h) */

/* ---- job.c: one source frame's generated pictures, and the list pushmpc_out finds them in */
#define PM_HOLD 3               /* pool size only: the repeats a span may wait (the rule's kLookahead, logic/picture HeldFrames.h) */
#define PM_JOB_MAX 64           /* pictures per job: a held span of (PM_HOLD + 1) x 16 - 1 */
#define PM_PCQ 256              /* pushcore's lag mode: pictures waiting for pushcore, in display order */
typedef struct pm_job {
    vlc_mutex_t lock;
    vlc_cond_t cond;
    int refs;
    int n;                      /* pictures to generate */
    int done;                   /* filled so far, in order */
    mtime_t in[PM_JOB_MAX];     /* when each of them was */
    bool finished, cancel, contiguous;
    mtime_t idle;               /* so long nothing was asked of us before it, and nothing was under way */
    bool failed[PM_JOB_MAX];    /* its upload failed, or it did not come: show the real frame instead */
    picture_t *src;             /* the newest source frame (pushed to the engine by the worker) */
    picture_t *real;            /* the real frame shown before them (the fallback) */
    picture_t *outs[PM_JOB_MAX];
    picture_t *stage[PM_JOB_MAX]; /* hardware formats: the CPU picture the engine writes, uploaded into outs[i] */
    float t[PM_JOB_MAX];
} pm_job;
pm_job *JobNew(picture_t *src, bool contiguous);          /* src: the job's own reference from here */
void JobHold(pm_job *j);
void JobRelease(pm_job *j);
void JobReal(pm_job *j, picture_t *real);                 /* takes a reference */
void JobAdd(pm_job *j, picture_t *out, picture_t *stage, float t);   /* before it is submitted; stage: handed over */
void JobDone(pm_job *j, int n);                           /* n pictures are in */
void JobFail(pm_job *j, int i);
void JobFinish(pm_job *j);
bool JobStopped(pm_job *j, bool all_done);                /* cancelled, or (all_done) nothing left to fill */
bool JobCancelWait(pm_job *j, bool cancel);               /* until it is finished; true: cut short */
bool JobWait(pm_job *job, int idx, mtime_t deadline, mtime_t *ready);   /* pushmpc_out, for picture idx (from 1); true: it is in (since ready) */
void RegAdd(const void *film, picture_t *p, pm_job *job, int idx);   /* film: who made the picture (its filter's sys) */
void RegForget(const void *film);                        /* its entries go: VLC has let go of all its pictures (a flush) */
bool RegTake(picture_t *p, pm_job **job, int *idx);
int OutStages(void);
void OutStageAdd(int n);

/* ---- pushmpc_vlc.c */
void LogLine(void *f, const char *line);                  /* a line of an engine or a store in VLC's log; f: the filter */

/* ---- output_stage.c: pushmpc_out, the interactive chain's filter */
int OpenOut(vlc_object_t *obj);
void CloseOut(vlc_object_t *obj);

/* ---- sub_status.c: pushmpc_status, the status text over the film */
int OpenStatus(vlc_object_t *obj);
void CloseStatus(vlc_object_t *obj);
void StatusRate(double fps);        /* the pictures per second that are to come out */
void StatusNext(bool made);         /* pushmpc_out: a picture of its own goes on; made = a generated one */

#ifdef _WIN32
/* ---- picture_ring.c: our own output textures on VLC's device */
typedef struct pm_ring pm_ring;
pm_ring *RingNew(ID3D11Texture2D *like, ID3D11DeviceContext *ctx, int size);
void RingGrow(pm_ring *r, int size);
picture_t *RingGet(pm_ring *r, const video_format_t *fmt);
void RingRelease(pm_ring *r);
#endif

/* ---- pace.c: the multiplier and the rates it was decided for */
typedef struct pm_pace {
    int k;                 /* outputs per source frame */
    int k_open;            /* k at open: the output rate and the pools were made for it (a later decision stays at or below) */
    int fs;                /* the vout's live "fullscreen" (our parent object), re-read every 30 input pictures */
    int fs_smoother;       /* what Auto decided with, for the re-decision on a fullscreen toggle */
    double fs_fps, fs_hz;
    /* the source rate measured from the picture dates (VLC 3 shows pictures by their date; the format's rate only sets
     * the late-drop threshold, src/video_output/video_output.c ThreadDisplayPreparePicture): k is re-decided from it,
     * within the pools made at open (sized for the rate 20 % below the declared one) */
    mtime_t rate_last; int rate_n; mtime_t rate_steps[16]; double rate_fps; int rate_done;
    mtime_t nominal_dt;
} pm_pace;
void PaceOpen(struct filter_sys_t *sys, int k, int k_open, int smoother, double fps, double hz, int fullscreen);
int PaceK(const struct filter_sys_t *sys);                /* a pair's pictures now */
bool PaceMakes(const struct filter_sys_t *sys);           /* the engine adds pictures: the pairs run, also while a late film takes none */
double PaceFps(const struct filter_sys_t *sys);
bool PaceFixed(const struct filter_sys_t *sys);           /* the user set the multiplier */
mtime_t PaceInterval(const struct filter_sys_t *sys);
int64_t PaceTolerance(const struct filter_sys_t *sys);    /* half an output interval in 100 ns */
bool PaceFollows(const struct filter_sys_t *sys, mtime_t dt);   /* dt after the last frame: the same run of pictures */
int PaceDecide(struct filter_sys_t *sys, double fps, char *why, size_t n);   /* Auto's multiplier for that rate */
int PaceClamp(const struct filter_sys_t *sys, int k);     /* at least x2, at most what the pools were made for */
void PaceSet(struct filter_sys_t *sys, int k, double fps);
void PacePair(struct filter_sys_t *sys, int k);           /* pushcore: the count of the pair ending at this picture */
void PaceNext(filter_t *f, struct filter_sys_t *sys, const picture_t *cur);   /* the portable engines: the same, before the push */
void PaceMeasure(filter_t *f, struct filter_sys_t *sys, mtime_t date);
void PaceFullscreen(filter_t *f, struct filter_sys_t *sys);
void PaceAgain(filter_t *f, struct filter_sys_t *sys, const char *why);   /* the count, decided once more: the engine has other work now */

/* ---- pictures.c: planes, output pictures, VLC's converter in front */
typedef struct pm_pics {
    filter_chain_t *download;  /* hardware pictures (DX11, CVPX, ...) -> I420 / I0AL with VLC's own converters */
#ifdef _WIN32
    pm_ring *ring;             /* zero copy: our own output pictures (beyond VLC's 4-picture pool) */
#endif
    int alloc;
    uint64_t pool_out, heap_out, alloc_fail, ring_out, no_surface;
} pm_pics;
typedef struct { uint64_t pool, heap, failed, ring, no_surface; } pm_pic_counts;
bool Supported(vlc_fourcc_t c, int *bits);
void PlanesIn(const picture_t *p, const video_format_t *f, int bps, pm_yuv *y);
void PlanesOut(picture_t *p, const video_format_t *f, int bps, pm_yuv_out *y);
void PicsOpen(struct filter_sys_t *sys, int alloc);
picture_t *NewOut(filter_t *f, struct filter_sys_t *sys);
void PicsMissed(struct filter_sys_t *sys);                /* an output picture another file could not make */
bool PicsCanWait(filter_t *f, const struct filter_sys_t *sys, bool zc);   /* enough output pictures for a lag */
void PicsGrow(struct filter_sys_t *sys, int size);
pm_pic_counts PicsCounts(const struct filter_sys_t *sys);
bool SetupDownload(filter_t *f, struct filter_sys_t *sys, int *bits);
bool DownloadOn(const struct filter_sys_t *sys);
picture_t *Download(struct filter_sys_t *sys, picture_t *cur);
void DownloadFlush(struct filter_sys_t *sys);
void DownloadClose(struct filter_sys_t *sys);
#ifdef _WIN32
void PicsSetRing(struct filter_sys_t *sys, pm_ring *ring);
void PicsDropRing(struct filter_sys_t *sys);
#endif

/* ---- engine_io.c: the portable engine, the hardware path (VA-API / VDPAU) and what the engine reads and writes */
typedef struct pm_io {
    pm_engine *eng;
    pm_hw *hw;                 /* Linux VA-API / VDPAU: the hardware format kept on both sides (pm_hw.h) */
    bool hw_ready, hw_failed;
    uint64_t hw_down_fail, hw_up_fail;
    bool zc_hw;                /* VA-API zero copy: surfaces as dmabufs into the GPU engine and back (no CPU copies) */
    uint64_t zc_in, zc_out, zc_fail;
    int bits, bps;
    video_format_t wfmt;
} pm_io;
void IoFormat(struct filter_sys_t *sys, int bits, const video_format_t *fmt);   /* the format the engine works in */
void IoSetHw(struct filter_sys_t *sys, pm_hw *hw);
void IoSetEngine(struct filter_sys_t *sys, pm_engine *eng);
pm_engine *Eng(const struct filter_sys_t *sys);
pm_hw *Hw(const struct filter_sys_t *sys);
bool HwFailed(const struct filter_sys_t *sys);
bool HwZeroCopy(const struct filter_sys_t *sys);
int WorkBits(const struct filter_sys_t *sys);
int WorkBps(const struct filter_sys_t *sys);
const video_format_t *WorkFormat(const struct filter_sys_t *sys);
void HwUploadFailed(struct filter_sys_t *sys);
void JobUpload(struct filter_sys_t *sys, pm_job *j, int i);
bool EnginePush(struct filter_sys_t *sys, picture_t *src, bool contiguous, bool makes);   /* makes: pictures are made between it and the one before. true: the engine has it; else it is told, or said, there */
int EngineAhead(struct filter_sys_t *sys, picture_t *src, bool follows, char *err, size_t n);   /* pm_engine_ahead */
int EngineReal(struct filter_sys_t *sys, picture_t *out, char *err, size_t n);                  /* pm_engine_real */
int EngineGenerate(struct filter_sys_t *sys, float t, picture_t *out);                          /* pm_engine_generate, into memory */
int EngineGenerateHw(struct filter_sys_t *sys, float t, picture_t *out);
void EngineSurfaceDone(struct filter_sys_t *sys, int r, picture_t *pic, pm_dmabuf *d);   /* ... and its surface, which is closed once the call is over */
int EngineLent(struct filter_sys_t *sys, int r, picture_t *pic);   /* the picture a call had that answered r: where the call was left it has it until it is back */
int EngineCheck(struct filter_sys_t *sys, picture_t *src, bool contiguous);
void HwOpen(filter_t *f, struct filter_sys_t *sys, picture_t *cur);   /* with the first picture: its device, and whether zero copy goes */
picture_t *HwIn(filter_t *f, struct filter_sys_t *sys, picture_t *cur);
void HwClose(filter_t *f, struct filter_sys_t *sys);

/* ---- worker.c: generation, on the worker thread or in line */
typedef struct pm_worker {
    bool on, exit;
    vlc_thread_t thread;
    vlc_mutex_t lock;
    vlc_cond_t cond;
    pm_job *queued;             /* handed to the worker, not yet taken */
    pm_job *active;             /* the last job submitted (the worker may still run it) */
    uint64_t async_jobs, cancelled;
    mtime_t last;               /* when it was done with the job before (inline too) */
} pm_worker;
void WorkerStart(struct filter_sys_t *sys);
void WorkerStop(struct filter_sys_t *sys);
bool WorkerOn(const struct filter_sys_t *sys);
void WorkerCounts(const struct filter_sys_t *sys, uint64_t *jobs, uint64_t *cancelled);
void WorkerIdle(struct filter_sys_t *sys, bool cancel);
void Submit(struct filter_sys_t *sys, pm_job *j);
void RunJob(struct filter_sys_t *sys, pm_job *j);
picture_t *JobDst(pm_job *j, int i);
/* the generated pictures between a and the frame dt later, span source intervals apart, linked behind tail: */
picture_t *JobFillPair(filter_t *f, struct filter_sys_t *sys, pm_job *j, picture_t *a, mtime_t dt, int span, bool async, picture_t *tail);   /* empty, the job's */
picture_t *GeneratePair(filter_t *f, struct filter_sys_t *sys, picture_t *a, mtime_t dt, int span, picture_t *tail, mtime_t begun);   /* made here; begun: the pair's push */

/* ---- grain.c: film grain removal: a picture waits for the one after it */
typedef struct pm_grain {
    bool on;
    picture_t *cur, *work;     /* the one that waits, and what the engine reads of it */
    bool broken;               /* a picture could not be handed over: none is any more (GrainAhead) */
    uint64_t cleaned, failed;
} pm_grain;
bool GrainFew(filter_t *f, const struct filter_sys_t *sys);   /* VLC has no picture for one that waits (pm_engine_cfg few_pictures) */
void GrainLeft(filter_t *f, struct filter_sys_t *sys, pm_engine *e);
pm_engine *GrainEngine(filter_t *f, bool wanted, const pm_engine_cfg *c, char *err, size_t n);
void GrainOpen(struct filter_sys_t *sys);                 /* after the engine */
void GrainOffCard(filter_t *f, struct filter_sys_t *sys); /* zero copy does not go here: the processor may take the grain out after all */
bool GrainOn(const struct filter_sys_t *sys);
void GrainAhead(filter_t *f, struct filter_sys_t *sys, picture_t *cur, picture_t *work);
bool GrainNext(filter_t *f, struct filter_sys_t *sys, picture_t **cur, picture_t **work);
picture_t *GrainAlone(struct filter_sys_t *sys, picture_t *cur, picture_t *work);
picture_t *GrainTake(struct filter_sys_t *sys);
void GrainFlush(struct filter_sys_t *sys);
void GrainClose(filter_t *f, struct filter_sys_t *sys);

/* ---- held_frames.c: repeats of a drawing */
typedef struct pm_held {
    /* held frames (HeldStep): repeats of the waiting frame until the next drawing, a still, the last frame's date */
    bool dedup, dedup_set;
    mtime_t held_last;
    uint64_t still_out;               /* pictures that showed a still at the output rate */
    uint64_t repeats, stills;
} pm_held;
void HeldOpen(struct filter_sys_t *sys);                  /* after the engine: the duplicate test on */
void HeldSet(struct filter_sys_t *sys, bool on);
bool HeldOn(const struct filter_sys_t *sys);
bool HeldStep(struct filter_sys_t *sys, picture_t *cur, picture_t *work, int *span, int *contig, picture_t **out);
bool HeldReset(struct filter_sys_t *sys);                 /* no repeat waits any more; true: a still was on (the waiting frame was shown) */
void HeldRestart(struct filter_sys_t *sys, mtime_t date);
void HeldCloseRepeats(filter_t *f, struct filter_sys_t *sys);

/* ---- pushcore_path.c: PushMPC's core through pm_pushcore.dll (Windows) */
typedef struct pm_pcpath {
    pm_pc *pc;                 /* Windows: pushcore through pm_pushcore.dll (else the portable engine, eng) */
    bool zc;                   /* pc runs on VLC's D3D11 device with 'DX11'/'DX10' pictures (no download) */
    uint64_t zc_fallback;      /* generated pictures pushcore did not deliver in time (the real frame copied in) */
    uint64_t errors, busy, routed, unrouted;   /* busy: pictures pushcore did not take in their time, no error of its */
    char err[240];
    char lack[PM_LACK_LINE];   /* why it did not open though it has work, for the app; "": it did, or that is no news */
    int64_t miss_pts, miss_want;
    pm_pc_cfg cfg;             /* what pushcore was opened with (ABI 3: the measured class goes back through pm_pc_update) */
    int cls, cg;               /* the class pushcore was last given */
    mtime_t class_at;          /* ... and when (at most once per 10 s) */
    uint64_t updates;
    /* pushcore's lag mode (PcLagFilter): every picture from pushcore (real_out), held frames while drawn is measured */
    bool lag;                  /* on (stays on: the pictures waiting keep their order) */
    bool held;                 /* pushcore re-times held frames now */
    int late;                  /* a pair's pictures may come this many source frames after it (held frames, grain removal): the bridge's word */
    mtime_t held_at;           /* the last held-frame switch (at most once per 30 s) */
    struct { mtime_t date, asked; picture_t *pic, *routing, *fb; int age; bool real; } pcq[PM_PCQ];   /* asked: when its pair was pushed */
    int pcn;
    picture_t *fb;             /* the last source frame's copy (stands in for its interval's missing pictures) */
    mtime_t prev_date;
    bool have_prev;
    uint64_t lag_out, lag_missed, lag_still, held_switches;
    mtime_t big_at;           /* the last picture given out came enlarged too: its time; 0: it did not */
} pm_pcpath;
#ifdef _WIN32
int PcOpenZeroCopy(filter_t *f, struct filter_sys_t *sys, int *bits, char *why, size_t nwhy);   /* the multiplier (0: not used) */
#endif
int PcOpen(filter_t *f, struct filter_sys_t *sys, int engine, int smoother, int bits, double hz, char *why, size_t nwhy);   /* the multiplier */
bool PcOn(const struct filter_sys_t *sys);
bool PcZeroCopy(const struct filter_sys_t *sys);
bool PcMeasures(const struct filter_sys_t *sys);          /* the bridge measures the content on VLC's textures */
bool PcLagging(const struct filter_sys_t *sys);
void PcLagStart(filter_t *f, struct filter_sys_t *sys);   /* after the pace is known: lag mode where pushcore hands out the real pictures too */
void PcRunJob(struct filter_sys_t *sys, pm_job *j);
void PcContent(filter_t *f, struct filter_sys_t *sys);
void PcPair(filter_t *f, struct filter_sys_t *sys, const picture_t *cur);   /* before the pair's pictures are made; a new graph that took over is told here */
picture_t *PcLagFilter(filter_t *f, struct filter_sys_t *sys, picture_t *cur, picture_t *work);
void PcLagDrop(struct filter_sys_t *sys);
picture_t *PcLagTake(struct filter_sys_t *sys);           /* the film's own pictures that wait there, as one list, the caller's from here; the added ones go */
void PcFlush(struct filter_sys_t *sys);
void PcLook(struct filter_sys_t *sys, double ms);   /* what finding out what a picture is took, for pushcore's account */
void PcCloseLag(filter_t *f, struct filter_sys_t *sys);
void PcClose(filter_t *f, struct filter_sys_t *sys);

/* ---- content_measure.c: what the picture is */
typedef struct pm_measure {
    /* ContentMeasure: the content library's context, the last state seen, the frame dates */
    pm_content *lib;
    bool tried, disc;
    mtime_t last;
    uint32_t serial;
    pmc_state state;
    uint64_t gpu;               /* frames not measured: zero-copy GPU pictures (no CPU planes) */
    /* VA-API zero copy: the GPU engine's tap (ContentTap) */
    bool tap_ready, tap_off;
    uint32_t *tap_words;
    size_t tap_cap;
    double tap_clip_next;
    uint64_t tap_frames, tap_fail;
} pm_measure;
void ContentMeasure(filter_t *f, struct filter_sys_t *sys, picture_t *cur, const picture_t *work);
void ContentClass(const struct filter_sys_t *sys, int *cls, int *cg);
void ContentSet(struct filter_sys_t *sys, int cls, int cg);   /* measured elsewhere: pushcore's bridge */
void ContentRestart(struct filter_sys_t *sys);            /* a seek: the detector's window starts over */
void ContentClose(filter_t *f, struct filter_sys_t *sys);

/* ---- interlace.c: interlaced and telecine input */
typedef struct pm_il {
    /* interlaced input (pm_comb.h): measured in the picture on the first pictures (IlMeasure); aside: PushMPC steps
     * aside and the pictures pass through at the source rate */
    void *comb;
    int seen, flagged;
    bool done, aside, switched;
    /* interlaced input on the CPU path: our own double-rate deinterlacer in front of the engine (pm_deint.h; IlDeint) */
    pm_deint *deint;
    bool deint_on;
    picture_t *deint_src;       /* the input picture whose two fields come out next */
    bool deint_feed;            /* FilterPic is given our progressive pictures (no converter in front) */
    picture_t *feed_work;       /* hardware path: the CPU picture of our own the engine reads (FilterPic skips the surface read) */
    mtime_t fp;                 /* time spent in frame generation (FilterPic) since the cost check's start: not the deinterlacer's */
    bool hw_noted;              /* the hardware path's step-aside logged */
    /* telecine (pm_comb_cadence, pm_ivtc.h): the phase and field order measured, the pulldown removal, its watchdog */
    bool telecine, ivtc_on, ivtc_tried;
    int phase, tff, cad_frames;
    bool tc_prior, tc_noted;    /* after a seek: the telecine verdict waits for its cycle again (pm_il_keep_prior); its keep logged */
    int tc_rearms;              /* measurements started again for that prior */
    pm_ivtc *ivtc;
    void *ivtc_watch;
    mtime_t ivtc_date, ivtc_last;
    double src_fps;             /* the signal's rate and multiplier before a deinterlace / pulldown removal changed them */
    int src_k;
    double deint_ms;            /* its cost per input picture (average), against the source interval */
    uint64_t deint_in;
    uint64_t fail;
#ifdef _WIN32
    ID3D11Texture2D *stage; /* D3D11 zero copy: the luma crop the meter reads (staging, only while measuring) */
#endif
} pm_il;
void *IlMeter(filter_t *f, struct filter_sys_t *sys, const picture_t *cur);   /* a picture to measure: the comb meter (NULL: measuring is over) */
void IlDecide(filter_t *f, struct filter_sys_t *sys, int v);
void IlMeasure(filter_t *f, struct filter_sys_t *sys, picture_t *cur, picture_t *work);
bool IlSteppedAside(const struct filter_sys_t *sys);
picture_t *IlAside(filter_t *f, struct filter_sys_t *sys, picture_t *cur, picture_t *work);
bool IlActive(const struct filter_sys_t *sys);            /* the input goes through IlDeint */
picture_t *IlDeint(filter_t *f, struct filter_sys_t *sys, picture_t *cur);
bool IlTakeOver(filter_t *f, struct filter_sys_t *sys, picture_t *cur, picture_t *work, picture_t **out);   /* measured just now: from cur on */
bool IlFeeding(const struct filter_sys_t *sys);           /* FilterPic's picture is ours, in the work format */
picture_t *IlTakeWork(struct filter_sys_t *sys);
void IlFlush(struct filter_sys_t *sys);
void IlClose(filter_t *f, struct filter_sys_t *sys);

#ifdef __APPLE__
/* ---- cvpx_path.c: VideoToolbox pictures through the apple engine */
typedef struct pm_cvpath {
    pm_cvpx_eng *eng;           /* the apple engine on VLC's CVPX pictures, zero copy (else the one-copy path) */
    pm_shown *shown;            /* ... for PushMPC's window and the status text */
    bool off;                   /* a picture failed the checks: pass-through from there on */
    uint64_t gen, err;
} pm_cvpath;
int CvpxOpen(filter_t *f, struct filter_sys_t *sys, int *bits, char *why, size_t nwhy);   /* the multiplier (0: not used) */
picture_t *FilterCvpx(filter_t *f, struct filter_sys_t *sys, picture_t *cur);
void CvpxFlush(struct filter_sys_t *sys);
void CvpxClose(filter_t *f, struct filter_sys_t *sys);
bool CvpxOn(const struct filter_sys_t *sys);
#else
#define CvpxOn(sys) false
#endif

/* ---- frames.c: the way of one picture through the filter, the frame that waits for its successor, the counters */
typedef struct pm_frames {
    picture_t *prev;
    uint64_t in, out, generated, restarts;   /* generated and restarts: also those of pushcore, the repair, CVPX */
    mtime_t asked, left;                     /* the filter's call that runs, and the end of the one before */
} pm_frames;
picture_t *Filter(filter_t *f, picture_t *cur);
picture_t *FilterPic(filter_t *f, picture_t *cur);
void Flush(filter_t *f);
picture_t *PrevWaiting(const struct filter_sys_t *sys);
picture_t *PrevTake(struct filter_sys_t *sys);            /* the waiting frame, the caller's from here */
picture_t *PrevSwap(struct filter_sys_t *sys, picture_t *cur);   /* cur waits now; the one that waited */
void FramesIn(struct filter_sys_t *sys);
void FramesOut(struct filter_sys_t *sys, int n);
void FramesGenerated(struct filter_sys_t *sys);
void FramesRestart(struct filter_sys_t *sys);
pm_frames FramesCounts(const struct filter_sys_t *sys);

void LackSay(filter_t *f, struct filter_sys_t *sys, const char *lack);   /* what is wanted and does not run (pm_engine_lack's line), in the film's one record: with the engine that plays, or alone */

struct filter_sys_t {
    bool watched;              /* somebody watches: no transcode, where slower than the film's own time is normal */
    pm_io io;
    pm_pics pics;
    pm_pace pace;
    pm_worker worker;
    pm_grain grain;
    pm_held held;
    pm_pcpath pc;
    pm_measure content;
    pm_il il;
#ifdef __APPLE__
    pm_cvpath cvpx;
#endif
    pm_frames frames;
    pm_shown *shown;            /* no engine plays: why, for the app and the status text */
    pm_store_watch *set;        /* the user's changes, for every engine but pushcore (its bridge has its own) */
};
#ifndef _WIN32
#pragma GCC visibility pop
#endif
#endif
