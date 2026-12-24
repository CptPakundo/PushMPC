/* vlc_stand.c: see vlc_stand.h. The stand-ins do what VLC 3.0.24's own do, as far as the module can tell: pictures with a count of their holders, one lock and one
 * condition behind all of the module's (a wake-up too many is allowed), the options as registered ones. What the module calls on other paths only (converters,
 * surfaces, subpictures) is not there and says so by its answer. */
#include "../../routes/vlc/src/adapter.h"
#include <vlc_charset.h>
#include <vlc_modules.h>
#include <vlc_picture_pool.h>
#include <vlc_subpicture.h>
#include "vlc_stand.h"

int pm_filter_open(vlc_object_t *o);
void pm_filter_close(vlc_object_t *o);
int pm_out_open(vlc_object_t *o);
void pm_out_close(vlc_object_t *o);

static vlc_stand_cfg cfg;
static filter_t film, out;
static bool is_open;
static char text[1 << 16];
static size_t filled;

/* ---- the module's hand-over to the engine comes by here (CMakeLists.txt renames the call in the module's files) */
#undef pm_engine_ahead
int pm_engine_ahead(pm_engine *e, const pm_yuv *src, int follows, char *err, size_t n);
static int handed;
int vlc_stand_ahead(pm_engine *e, const pm_yuv *src, int follows, char *err, size_t n)
{
    if (++handed == cfg.refuse) { snprintf(err, n, "refused by the test"); return -1; }
    return pm_engine_ahead(e, src, follows, err, n);
}
#undef pm_engine_push
int pm_engine_push(pm_engine *e, const pm_yuv *src, int contiguous, char *err, size_t n);
static int pushed, not_taken;
int vlc_stand_failed(void) { return not_taken; }
int vlc_stand_push(pm_engine *e, const pm_yuv *src, int contiguous, char *err, size_t n)
{
    if (cfg.fails && ++pushed >= cfg.fails && (!cfg.fail_times || not_taken < cfg.fail_times)) { not_taken++; snprintf(err, n, "failed by the test"); return -1; }
    return pm_engine_push(e, src, contiguous, err, n);
}

static int Slower(void) { return cfg.clock > 1 ? cfg.clock : 1; }
#undef pm_engine_generate
int pm_engine_generate(pm_engine *e, float t, const pm_yuv_out *out);
static const pm_engine *maker;   /* the engine that made a picture last */
uint64_t vlc_stand_pairs(void) { pm_engine_stats s = { 0 }; if (maker) pm_engine_stats_get(maker, &s); return s.pairs; }
int vlc_stand_generate(pm_engine *e, float t, const pm_yuv_out *out) { maker = e; if (cfg.slow_ms) Sleep((DWORD)(cfg.slow_ms * Slower())); return pm_engine_generate(e, t, out); }

/* ---- threads and the clock */
static CRITICAL_SECTION all;
static CONDITION_VARIABLE any = CONDITION_VARIABLE_INIT;
static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK Init(PINIT_ONCE o, PVOID p, PVOID *c) { (void)o; (void)p; (void)c; InitializeCriticalSection(&all); return TRUE; }
static void In(void) { InitOnceExecuteOnce(&once, Init, NULL, NULL); EnterCriticalSection(&all); }
void vlc_mutex_init(vlc_mutex_t *m) { (void)m; }
void vlc_mutex_destroy(vlc_mutex_t *m) { (void)m; }
static _Thread_local bool own;   /* a thread of the module's */
static int awaited, waits;       /* the player's threads that wait now, and how often one has */
static void Turn(void) { while (own && cfg.starved && !awaited) SleepConditionVariableCS(&any, &all, INFINITE); }   /* cfg.starved; under the lock */
static BOOL Sleeps(DWORD ms)
{
    if (!own) { awaited++; waits++; WakeAllConditionVariable(&any); }
    const BOOL woken = SleepConditionVariableCS(&any, &all, ms);
    if (!own) awaited--;
    Turn();
    return woken;
}
void vlc_mutex_lock(vlc_mutex_t *m) { (void)m; In(); Turn(); }
void vlc_mutex_unlock(vlc_mutex_t *m) { (void)m; LeaveCriticalSection(&all); }
void vlc_cond_init(vlc_cond_t *c) { (void)c; }
void vlc_cond_destroy(vlc_cond_t *c) { (void)c; }
void vlc_cond_signal(vlc_cond_t *c) { (void)c; WakeAllConditionVariable(&any); }
void vlc_cond_broadcast(vlc_cond_t *c) { (void)c; WakeAllConditionVariable(&any); }
void vlc_cond_wait(vlc_cond_t *c, vlc_mutex_t *m) { (void)c; (void)m; Sleeps(INFINITE); }
int vlc_cond_timedwait(vlc_cond_t *c, vlc_mutex_t *m, mtime_t deadline)
{
    (void)c; (void)m;
    const mtime_t left = deadline - mdate();
    return left > 0 && Sleeps((DWORD)((left / 1000 + 1) * Slower())) ? 0 : 1;
}
struct vlc_thread { HANDLE h; void *(*run)(void *); void *arg; };
static DWORD WINAPI Run(void *p) { struct vlc_thread *t = p; own = true; t->run(t->arg); return 0; }
int vlc_clone(vlc_thread_t *t, void *(*run)(void *), void *arg, int priority)
{
    (void)priority;
    struct vlc_thread *n = calloc(1, sizeof(*n));
    n->run = run; n->arg = arg; n->h = CreateThread(NULL, 0, Run, n, 0, NULL);
    *t = n;
    return n->h ? 0 : 1;
}
void vlc_join(vlc_thread_t t, void **r)
{
    (void)r;
    In(); awaited++; WakeAllConditionVariable(&any); LeaveCriticalSection(&all);
    WaitForSingleObject(t->h, INFINITE);
    In(); awaited--; LeaveCriticalSection(&all);
    CloseHandle(t->h); free(t);
}
int vlc_stand_waits(void) { return waits; }
mtime_t mdate(void) { LARGE_INTEGER f, c; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c); return (mtime_t)((double)c.QuadPart * 1e6 / (double)f.QuadPart / Slower()); }
int64_t vlc_stand_now(void) { return mdate(); }

/* ---- the log and the options */
void vlc_Log(vlc_object_t *o, int prio, const char *m, const char *file, unsigned line, const char *fn, const char *fmt, ...)
{
    (void)o; (void)prio; (void)m; (void)file; (void)line; (void)fn;
    va_list a;
    va_start(a, fmt);
    In();
    const int n = vsnprintf(text + filled, sizeof(text) - filled, fmt, a);
    if (n > 0 && filled + (size_t)n + 2 < sizeof(text)) { filled += (size_t)n; text[filled++] = '\n'; text[filled] = 0; }
    LeaveCriticalSection(&all);
    va_end(a);
}
const char *vlc_stand_log(void) { return text; }
static bool Is(const char *name, const char *what) { return strcmp(name, what) == 0; }
int config_GetType(const char *name) { return Is(name, CFG "smoother") || Is(name, CFG "engine") || Is(name, CFG "content") || Is(name, CFG "warp") ? VLC_VAR_INTEGER : cfg.no_hud && Is(name, CFG "hud-lock") ? VLC_VAR_STRING : 0; }   /* the others: their defaults */
int (var_Inherit)(vlc_object_t *o, const char *name, int type, vlc_value_t *v)
{
    (void)o;
    if (Is(name, CFG "smoother")) v->i_int = cfg.smoother;
    else if (Is(name, CFG "engine")) v->i_int = cfg.engine;
    else if (Is(name, CFG "content")) v->i_int = 0;
    else if (Is(name, CFG "warp")) v->i_int = 1;
    else if (Is(name, CFG "hud-lock") && type == VLC_VAR_STRING && cfg.no_hud) v->psz_string = strdup("off");
    else if (Is(name, "rate")) v->f_float = 1.0f;
    else if (Is(name, "fullscreen")) v->b_bool = false;
    else if (Is(name, "video-filter") && type == VLC_VAR_STRING) v->psz_string = strdup(cfg.out_stage ? "postproc:pushmpc_out" : "postproc");
    else if (Is(name, "sout") && type == VLC_VAR_STRING && cfg.written) v->psz_string = strdup("#transcode{vcodec=h264}");
    else return VLC_EGENERIC;
    return VLC_SUCCESS;
}
int (var_GetChecked)(vlc_object_t *o, const char *name, int type, vlc_value_t *v) { (void)o; (void)name; (void)type; (void)v; return VLC_ENOVAR; }
int (var_Type)(vlc_object_t *o, const char *name) { (void)o; (void)name; return 0; }
void (var_TriggerCallback)(vlc_object_t *o, const char *name) { (void)o; (void)name; }
double us_strtod(const char *s, char **end) { return strtod(s, end); }
void libvlc_free(void *p) { free(p); }

/* ---- pictures */
typedef struct held { picture_t pic; LONG refs; bool decoded; struct held *root; } held;
static LONG alive;
static held *Of(picture_t *p) { return (held *)p; }
/* the picture given back last is the next one handed out, as from a pool: whoever still knows a picture by its address meets another one there */
static held *back;
static held *Fresh(void)
{
    In();
    held *h = back;
    if (h) back = h->root;
    LeaveCriticalSection(&all);
    if (!h) h = malloc(sizeof(*h));
    memset(h, 0, sizeof(*h));
    h->refs = 1;
    InterlockedIncrement(&alive);
    return h;
}
picture_t *picture_NewFromFormat(const video_format_t *f)
{
    held *h = Fresh();
    const int bytes = f->i_chroma == VLC_CODEC_I420_10L ? 2 : 1;
    h->pic.format = *f; h->pic.i_planes = 3;
    for (int i = 0; i < 3; i++) {
        plane_t *p = &h->pic.p[i];
        p->i_pitch = (((int)(i ? (f->i_width + 1) / 2 : f->i_width) * bytes) + 63) & ~63;
        p->i_visible_pitch = (int)(i ? (f->i_visible_width + 1) / 2 : f->i_visible_width) * bytes;
        p->i_lines = p->i_visible_lines = (int)(i ? (f->i_height + 1) / 2 : f->i_height);
        p->i_pixel_pitch = bytes;
        p->p_pixels = calloc((size_t)p->i_pitch, (size_t)p->i_lines);
    }
    return &h->pic;
}
picture_t *picture_Hold(picture_t *p) { InterlockedIncrement(&Of(p)->refs); return p; }
void picture_Release(picture_t *p)
{
    if (InterlockedDecrement(&Of(p)->refs)) return;
    if (Of(p)->root) picture_Release((picture_t *)Of(p)->root); else for (int i = 0; i < 3; i++) free(p->p[i].p_pixels);
    In(); Of(p)->root = back; back = Of(p); LeaveCriticalSection(&all);
    InterlockedDecrement(&alive);
}
void picture_CopyProperties(picture_t *d, const picture_t *s)
{
    d->date = s->date; d->b_force = s->b_force; d->b_progressive = s->b_progressive; d->i_nb_fields = s->i_nb_fields; d->b_top_field_first = s->b_top_field_first;
}
picture_t *picture_Clone(picture_t *p)
{
    held *h = Fresh();
    h->pic.format = p->format; h->pic.i_planes = p->i_planes; h->decoded = Of(p)->decoded; h->root = (struct held *)picture_Hold(p);
    memcpy(h->pic.p, p->p, sizeof(p->p));
    return &h->pic;
}
void picture_Copy(picture_t *d, const picture_t *s)
{
    for (int i = 0; i < s->i_planes; i++) for (int y = 0; y < s->p[i].i_visible_lines; y++) memcpy(d->p[i].p_pixels + (size_t)y * d->p[i].i_pitch, s->p[i].p_pixels + (size_t)y * s->p[i].i_pitch, (size_t)s->p[i].i_visible_pitch);
    picture_CopyProperties(d, s);
}
int vlc_stand_alive(void) { return (int)alive; }

/* ---- what this stand has not */
picture_t *picture_NewFromResource(const video_format_t *f, const picture_resource_t *r) { (void)f; (void)r; return NULL; }
picture_pool_t *picture_pool_NewFromFormat(const video_format_t *f, unsigned n) { (void)f; (void)n; return NULL; }
picture_t *picture_pool_Get(picture_pool_t *p) { (void)p; return NULL; }
void picture_pool_Release(picture_pool_t *p) { (void)p; }
#undef filter_chain_NewVideo
filter_chain_t *filter_chain_NewVideo(vlc_object_t *o, bool b, const filter_owner_t *w) { (void)o; (void)b; (void)w; return NULL; }
void filter_chain_Delete(filter_chain_t *c) { (void)c; }
void filter_chain_Reset(filter_chain_t *c, const es_format_t *a, const es_format_t *b) { (void)c; (void)a; (void)b; }
int filter_chain_AppendConverter(filter_chain_t *c, const es_format_t *a, const es_format_t *b) { (void)c; (void)a; (void)b; return -1; }
picture_t *filter_chain_VideoFilter(filter_chain_t *c, picture_t *p) { (void)c; return p; }
void filter_chain_VideoFlush(filter_chain_t *c) { (void)c; }
int es_format_Copy(es_format_t *d, const es_format_t *s) { *d = *s; return 0; }
void es_format_Clean(es_format_t *f) { (void)f; }
const vlc_chroma_description_t *vlc_fourcc_GetChromaDescription(vlc_fourcc_t c)
{
    static const vlc_chroma_description_t planar[2] = { { .plane_count = 3, .pixel_size = 1, .pixel_bits = 8 }, { .plane_count = 3, .pixel_size = 2, .pixel_bits = 10 } };
    return c == VLC_CODEC_I420 ? &planar[0] : c == VLC_CODEC_I420_10L ? &planar[1] : NULL;
}
subpicture_region_t *subpicture_region_New(const video_format_t *f) { (void)f; return NULL; }
subpicture_t *subpicture_New(const subpicture_updater_t *u) { (void)u; return NULL; }
void subpicture_Delete(subpicture_t *s) { (void)s; }

/* ---- the stream */
static picture_t *New(filter_t *f) { return picture_NewFromFormat(&f->fmt_out.video); }
static void Format(es_format_t *e)
{
    memset(e, 0, sizeof(*e));
    e->i_cat = VIDEO_ES; e->i_codec = e->video.i_chroma = cfg.bits > 8 ? VLC_CODEC_I420_10L : VLC_CODEC_I420;
    e->video.i_width = e->video.i_visible_width = (unsigned)cfg.width; e->video.i_height = e->video.i_visible_height = (unsigned)cfg.height;
    e->video.i_sar_num = e->video.i_sar_den = 1; e->video.i_frame_rate = (unsigned)(cfg.fps * 1000 + 0.5); e->video.i_frame_rate_base = 1000;
}
int vlc_stand_open(const vlc_stand_cfg *c)
{
    cfg = *c; handed = 0; pushed = not_taken = 0; filled = 0; text[0] = 0;
    for (int i = 0; i < 2; i++) { filter_t *f = i ? &out : &film; memset(f, 0, sizeof(*f)); Format(&f->fmt_in); Format(&f->fmt_out); f->owner.video.buffer_new = New; }
    if (cfg.out_stage && pm_out_open((vlc_object_t *)&out) != VLC_SUCCESS) return -1;
    if (pm_filter_open((vlc_object_t *)&film) != VLC_SUCCESS) return -1;
    is_open = true;
    return 0;
}
int vlc_stand_put(const uint8_t *const plane[3], const int pitch[3], int64_t date_us)
{
    picture_t *p = picture_NewFromFormat(&film.fmt_in.video);
    Of(p)->decoded = true; p->date = date_us; p->b_progressive = true;
    for (int i = 0; i < 3; i++) for (int y = 0; y < p->p[i].i_visible_lines; y++) memcpy(p->p[i].p_pixels + (size_t)y * p->p[i].i_pitch, plane[i] + (size_t)y * (size_t)pitch[i], (size_t)p->p[i].i_visible_pitch);
    int n = 0;
    for (picture_t *q = film.pf_video_filter(&film, p), *next; q; q = next, n++) {
        next = q->p_next; q->p_next = NULL;
        const int made = !Of(q)->decoded;
        if (cfg.out_stage) q = out.pf_video_filter(&out, q);
        const uint8_t *at[3]; int row[3];
        for (int i = 0; i < 3; i++) { at[i] = q->p[i].p_pixels; row[i] = q->p[i].i_pitch; }
        cfg.shown(cfg.user, q->date, made, at, row);
        picture_Release(q);
    }
    return n;
}
void vlc_stand_flush(void) { if (film.pf_flush) film.pf_flush(&film); }
void vlc_stand_close(void)
{
    if (is_open) pm_filter_close((vlc_object_t *)&film);
    if (cfg.out_stage) pm_out_close((vlc_object_t *)&out);
    is_open = false;
}

/* ---- the register of made pictures by itself: one address, entered again and again */
const char *vlc_stand_register(void)
{
    const char *bad = NULL;
    pm_job *old = JobNew(NULL, false), *now = JobNew(NULL, false), *got = NULL;
    picture_t *p = picture_NewFromFormat(&(video_format_t){ .i_chroma = VLC_CODEC_I420, .i_width = 2, .i_height = 2, .i_visible_width = 2, .i_visible_height = 2 });
    int idx = 0;
    const char *const film = "this film", *const other_film = "another film";
    RegAdd(film, p, NULL, 0);
    if (RegTake(p, &got, &idx)) bad = "a picture is entered though no stage is there to take it";
    OutStageAdd(1);
    JobFinish(old);
    JobHold(old); JobHold(now);
    RegAdd(film, p, NULL, 0); RegAdd(film, p, old, 1); RegAdd(film, p, now, 2);
    if (!RegTake(p, &got, &idx) || got != now || idx != 2) bad = bad ? bad : "an address entered again gives an older entry";
    if (got) JobRelease(got);
    if (RegTake(p, &got, &idx)) { bad = bad ? bad : "an older entry stays behind the one that was taken"; if (got) JobRelease(got); }
    /* a seek: everybody lets go of a made picture that never came to the stage. Its entry's job still holds it, so no other picture, a decoder's or a filter's, gets its address */
    JobAdd(old, p, NULL, 0.5f); JobHold(old); RegAdd(film, p, old, 1); JobRelease(old); JobRelease(now); picture_Release(p);
    picture_t *other = picture_NewFromFormat(&(video_format_t){ .i_chroma = VLC_CODEC_I420, .i_width = 2, .i_height = 2, .i_visible_width = 2, .i_visible_height = 2 });
    if (RegTake(other, &got, &idx)) { bad = bad ? bad : "another picture has the address of an entry that still stands"; if (got) JobRelease(got); }
    /* the flush of a film gives its own entries back, with all they hold, and no other film's */
    JobHold(old); RegAdd(other_film, other, old, 7);
    RegForget(film);
    if (!RegTake(other, &got, &idx) || got != old || idx != 7) bad = bad ? bad : "a film's flush takes another film's entry";
    if (got) JobRelease(got);
    picture_Release(other);
    if (vlc_stand_alive()) bad = bad ? bad : "a film's flush leaves its pictures held";
    OutStageAdd(-1);
    if (!bad && vlc_stand_alive()) bad = "the last stage is gone and the register still holds a picture";
    return bad;
}
