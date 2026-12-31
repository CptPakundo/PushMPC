/* vlc_stand.c: see vlc_stand.h. The stand-ins do what VLC 3.0.24's own do, as far as the module can tell: pictures with a count of their holders, one lock and one
 * condition behind all of the module's (a wake-up too many is allowed), the options as registered ones. What the module calls on other paths only (converters,
 * surfaces, subpictures) is not there and says so by its answer. */
#include "../../routes/vlc/src/adapter.h"
#include <vlc_input.h>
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

static int Slower(void) { return cfg.clock > 1 ? cfg.clock : 1; }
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
static int pushed, not_taken, taken;
int vlc_stand_failed(void) { return not_taken; }
int vlc_stand_push(pm_engine *e, const pm_yuv *src, int contiguous, char *err, size_t n)
{
    if (cfg.fails && ++pushed >= cfg.fails && (!cfg.fail_times || not_taken < cfg.fail_times)) { not_taken++; snprintf(err, n, "failed by the test"); return -1; }
    if (cfg.held_ms && ++taken % 12 == 0) Sleep((DWORD)(cfg.held_ms * Slower()));
    return pm_engine_push(e, src, contiguous, err, n);
}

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
/* VLC's memory is a heap of its own, as its C library is another one than the module's may be: what was handed out comes back by libvlc_free, or the count tells */
static HANDLE heap;
static LONG owed;
static void *Make(size_t n) { if (!heap) heap = HeapCreate(0, 0, 0); InterlockedIncrement(&owed); return HeapAlloc(heap, HEAP_ZERO_MEMORY, n); }
static char *Text(const char *s) { return strcpy(Make(strlen(s) + 1), s); }
void libvlc_free(void *p) { if (p && HeapFree(heap, 0, p)) InterlockedDecrement(&owed); }
int vlc_stand_owed(void) { return (int)owed; }
static bool Is(const char *name, const char *what) { return strcmp(name, what) == 0; }
int config_GetType(const char *name) { return Is(name, CFG "smoother") || Is(name, CFG "engine") || Is(name, CFG "content") || Is(name, CFG "warp") || Is(name, CFG "zerocopy-ring") ? VLC_VAR_INTEGER : 0; }   /* the others: their defaults */
int (var_Inherit)(vlc_object_t *o, const char *name, int type, vlc_value_t *v)
{
    (void)o;
    if (Is(name, CFG "smoother")) v->i_int = cfg.smoother;
    else if (Is(name, CFG "engine")) v->i_int = cfg.engine;
    else if (Is(name, CFG "content")) v->i_int = 0;
    else if (Is(name, CFG "warp")) v->i_int = cfg.on != VLC_STAND_CARD;
    else if (Is(name, CFG "zerocopy-ring")) v->i_int = !cfg.pool_only;
    else if (Is(name, "rate")) v->f_float = 1.0f;
    else if (Is(name, "fullscreen")) v->b_bool = false;
    else if (Is(name, "video-filter") && type == VLC_VAR_STRING) v->psz_string = Text(cfg.out_stage ? "postproc:pushmpc_out" : "postproc");
    else if (Is(name, "sout") && type == VLC_VAR_STRING) v->psz_string = Text(cfg.written ? "#transcode{vcodec=h264}" : "");
    else return VLC_EGENERIC;
    return VLC_SUCCESS;
}
int (var_GetChecked)(vlc_object_t *o, const char *name, int type, vlc_value_t *v) { (void)o; (void)name; (void)type; (void)v; return VLC_ENOVAR; }
int (var_Type)(vlc_object_t *o, const char *name) { (void)o; (void)name; return 0; }
void (var_TriggerCallback)(vlc_object_t *o, const char *name) { (void)o; (void)name; }
int (var_Create)(vlc_object_t *o, const char *name, int type) { (void)o; (void)name; (void)type; return VLC_EGENERIC; }
int (var_SetChecked)(vlc_object_t *o, const char *name, int type, vlc_value_t v) { (void)o; (void)name; (void)type; (void)v; return VLC_ENOVAR; }
vlc_list_t *(vlc_list_children)(vlc_object_t *o) { (void)o; return NULL; }   /* no video thread, no decoder: the film is what the filter is opened with */
void vlc_list_release(vlc_list_t *l) { (void)l; }
input_item_t *input_GetItem(input_thread_t *in) { (void)in; return NULL; }
double us_strtod(const char *s, char **end) { return strtod(s, end); }

/* ---- pictures */
typedef struct held { picture_t pic; LONG refs; bool decoded; struct held *root; pm_va_pic_context surface; pm_d3d11_picsys pooled; void (*destroy)(picture_t *); unsigned at; } held;   /* surface: a decoder's picture on the device, the one numbered at; pooled: VLC's own there; destroy: the module's own, which gives the picture back itself */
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
/* ---- the device VLC's hardware decoder and its output share, and the decoder's pictures there */
#define SURFACES 24
#define SLICES 2   /* of one texture: Windows' software device makes none with more */
static struct { int on; ID3D11Device *dev; ID3D11DeviceContext *ctx; HANDLE mutex; ID3D11Texture2D *decoder[SURFACES / SLICES], *read; bool used[SURFACES]; } device;
static bool OnDevice(const video_format_t *f) { return f->i_chroma == VLC_CODEC_D3D11_OPAQUE || f->i_chroma == VLC_CODEC_D3D11_OPAQUE_10B; }
static ID3D11Texture2D *Texture(unsigned slices, bool read)
{
    D3D11_TEXTURE2D_DESC d = { .Width = (UINT)cfg.width, .Height = (UINT)cfg.height, .MipLevels = 1, .ArraySize = slices, .Format = cfg.bits > 8 ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12, .SampleDesc = { 1, 0 },
        .Usage = read ? D3D11_USAGE_STAGING : D3D11_USAGE_DEFAULT, .BindFlags = read ? 0 : D3D11_BIND_SHADER_RESOURCE, .CPUAccessFlags = read ? D3D11_CPU_ACCESS_READ : 0 };
    ID3D11Texture2D *t = NULL;
    return SUCCEEDED(ID3D11Device_CreateTexture2D(device.dev, &d, NULL, &t)) ? t : NULL;
}
static void Surfaces(void) { for (int i = 0; i < SURFACES / SLICES; i++) if (device.decoder[i]) { ID3D11Texture2D_Release(device.decoder[i]); device.decoder[i] = NULL; } if (device.read) ID3D11Texture2D_Release(device.read); device.read = NULL; }
static bool Device(void)   /* one for all films there, as one VLC has: the core stays open between them */
{
    if (cfg.on == VLC_STAND_MEMORY) return true;
    Surfaces();
    if (device.on != cfg.on) {
        if (device.ctx) { ID3D11DeviceContext_Release(device.ctx); ID3D11Device_Release(device.dev); device.ctx = NULL; device.dev = NULL; device.on = 0; }
        const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_1;
        ID3D10Multithread *mt = NULL;
        if (FAILED(D3D11CreateDevice(NULL, cfg.on == VLC_STAND_WARP ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, NULL, D3D11_CREATE_DEVICE_VIDEO_SUPPORT, &level, 1, D3D11_SDK_VERSION, &device.dev, NULL, &device.ctx)) &&
            FAILED(D3D11CreateDevice(NULL, cfg.on == VLC_STAND_WARP ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, NULL, 0, &level, 1, D3D11_SDK_VERSION, &device.dev, NULL, &device.ctx))) return false;
        if (SUCCEEDED(ID3D11DeviceContext_QueryInterface(device.ctx, &IID_ID3D10Multithread, (void **)&mt))) { ID3D10Multithread_SetMultithreadProtected(mt, TRUE); ID3D10Multithread_Release(mt); }
        if (!device.mutex) device.mutex = CreateMutexExW(NULL, NULL, 0, SYNCHRONIZE);
        ID3D11DeviceContext_SetPrivateData(device.ctx, &PM_GUID_CONTEXT_MUTEX, sizeof(device.mutex), &device.mutex);
        device.on = cfg.on;
    }
    device.read = Texture(1, true);
    bool there = device.read != NULL;
    for (int i = 0; i < SURFACES / SLICES; i++) there = (device.decoder[i] = Texture(SLICES, false)) != NULL && there;
    return there;
}
static void Lock(void) { WaitForSingleObjectEx(device.mutex, INFINITE, FALSE); }
static void Unlock(void) { ReleaseMutex(device.mutex); }
static pm_d3d11_picsys Sys(ID3D11Texture2D *t, unsigned slice) { return (pm_d3d11_picsys){ .texture = { t, t }, .context = device.ctx, .slice_index = slice, .formatTexture = cfg.bits > 8 ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12 }; }
/* a decoded picture into a surface nobody holds */
static picture_t *Decode(const uint8_t *const plane[3], const int pitch[3])
{
    unsigned s = 0;
    while (s < SURFACES && device.used[s]) s++;
    if (s == SURFACES) { fprintf(stderr, "the module holds every surface of the decoder\n"); abort(); }
    device.used[s] = true;
    const size_t w = (size_t)cfg.width, h = (size_t)cfg.height, bytes = cfg.bits > 8 ? 2 : 1;
    uint8_t *nv = malloc(w * h * bytes * 3 / 2);
    for (size_t y = 0; y < h * 3 / 2; y++) for (size_t x = 0; x < w; x++) {
        const int p = y < h ? 0 : 1 + (int)(x & 1);
        const uint8_t *from = plane[p] + (p ? y - h : y) * (size_t)pitch[p] + (p ? x / 2 : x) * bytes;
        if (bytes == 1) nv[y * w + x] = *from; else ((uint16_t *)nv)[y * w + x] = (uint16_t)(*(const uint16_t *)from << 6);
    }
    Lock(); ID3D11DeviceContext_UpdateSubresource(device.ctx, (ID3D11Resource *)device.decoder[s / SLICES], s % SLICES, NULL, nv, (UINT)(w * bytes), 0); Unlock();
    free(nv);
    held *p = Fresh();
    p->pic.format = film.fmt_in.video; p->surface.picsys = Sys(device.decoder[s / SLICES], s % SLICES); p->at = s; p->pic.context = &p->surface.s;
    return &p->pic;
}
/* a picture there into planes */
static void Read(picture_t *q, uint8_t *const plane[3], const int pitch[3])
{
    pm_d3d11_picsys *at = PicSys(q);
    const size_t w = (size_t)cfg.width, h = (size_t)cfg.height, bytes = cfg.bits > 8 ? 2 : 1;
    D3D11_MAPPED_SUBRESOURCE m;
    Lock();
    ID3D11DeviceContext_CopySubresourceRegion(device.ctx, (ID3D11Resource *)device.read, 0, 0, 0, 0, (ID3D11Resource *)at->texture[0], at->slice_index, NULL);
    if (FAILED(ID3D11DeviceContext_Map(device.ctx, (ID3D11Resource *)device.read, 0, D3D11_MAP_READ, 0, &m))) { fprintf(stderr, "a picture cannot be read\n"); abort(); }
    for (size_t y = 0; y < h * 3 / 2; y++) for (size_t x = 0; x < w; x++) {
        const uint8_t *row = (const uint8_t *)m.pData + y * m.RowPitch;
        const int p = y < h ? 0 : 1 + (int)(x & 1);
        uint8_t *to = plane[p] + (p ? y - h : y) * (size_t)pitch[p] + (p ? x / 2 : x) * bytes;
        if (bytes == 1) *to = row[x]; else *(uint16_t *)to = ((const uint16_t *)row)[x] >> 6;
    }
    ID3D11DeviceContext_Unmap(device.ctx, (ID3D11Resource *)device.read, 0);
    Unlock();
}
/* a picture as the screen gets it, in the planes of cfg.shown */
static void Show(picture_t *q, int made)
{
    const size_t w = (size_t)cfg.width, h = (size_t)cfg.height, bytes = cfg.bits > 8 ? 2 : 1;
    uint8_t *own = malloc(w * h * bytes * 3 / 2), *const plane[3] = { own, own + w * h * bytes, own + w * h * bytes * 5 / 4 };
    const int pitch[3] = { (int)(w * bytes), (int)(w / 2 * bytes), (int)(w / 2 * bytes) };
    if (cfg.texture) { Lock(); cfg.texture(cfg.user, device.ctx, PicSys(q)->texture[0]); Unlock(); }
    Read(q, plane, pitch);
    cfg.shown(cfg.user, q->date, made, (const uint8_t *const *)plane, pitch);
    free(own);
}
picture_t *picture_NewFromResource(const video_format_t *f, const picture_resource_t *r)
{
    held *h = Make(sizeof(*h));   /* never handed out again: destroy gives it back */
    h->refs = 1; h->pic.format = *f; h->pic.p_sys = r->p_sys; h->destroy = r->pf_destroy;
    InterlockedIncrement(&alive);
    return &h->pic;
}
picture_t *picture_NewFromFormat(const video_format_t *f)
{
    held *h = Fresh();
    if (OnDevice(f)) { h->pic.format = *f; h->pooled = Sys(Texture(1, false), 0); h->pic.p_sys = (picture_sys_t *)&h->pooled; return &h->pic; }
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
    if (Of(p)->destroy) { InterlockedDecrement(&alive); Of(p)->destroy(p); return; }
    if (Of(p)->root) picture_Release((picture_t *)Of(p)->root);
    else if (p->context) device.used[Of(p)->at] = false;
    else if (p->p_sys) ID3D11Texture2D_Release(Of(p)->pooled.texture[0]);
    else for (int i = 0; i < 3; i++) free(p->p[i].p_pixels);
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
    memcpy(h->pic.p, p->p, sizeof(p->p)); h->pic.p_sys = p->p_sys; h->pic.context = p->context;
    return &h->pic;
}
void picture_Copy(picture_t *d, const picture_t *s)
{
    for (int i = 0; i < s->i_planes; i++) for (int y = 0; y < s->p[i].i_visible_lines; y++) memcpy(d->p[i].p_pixels + (size_t)y * d->p[i].i_pitch, s->p[i].p_pixels + (size_t)y * s->p[i].i_pitch, (size_t)s->p[i].i_visible_pitch);
    picture_CopyProperties(d, s);
}
int vlc_stand_alive(void) { return (int)alive; }

/* ---- VLC's own converter from the device into normal memory, the one chain the module makes */
struct filter_chain_t { filter_owner_t owner; };
#undef filter_chain_NewVideo
filter_chain_t *filter_chain_NewVideo(vlc_object_t *o, bool b, const filter_owner_t *w) { (void)o; (void)b; filter_chain_t *c = calloc(1, sizeof(*c)); c->owner = *w; return c; }
void filter_chain_Delete(filter_chain_t *c) { free(c); }
picture_t *filter_chain_VideoFilter(filter_chain_t *c, picture_t *p)
{
    filter_t f = { .owner = c->owner };
    picture_t *o = c->owner.video.buffer_new(&f);
    uint8_t *const plane[3] = { o->p[0].p_pixels, o->p[1].p_pixels, o->p[2].p_pixels };
    const int pitch[3] = { o->p[0].i_pitch, o->p[1].i_pitch, o->p[2].i_pitch };
    Read(p, plane, pitch);
    picture_CopyProperties(o, p);
    picture_Release(p);
    return o;
}

/* ---- what this stand has not */
picture_pool_t *picture_pool_NewFromFormat(const video_format_t *f, unsigned n) { (void)f; (void)n; return NULL; }
picture_t *picture_pool_Get(picture_pool_t *p) { (void)p; return NULL; }
void picture_pool_Release(picture_pool_t *p) { (void)p; }
void filter_chain_Reset(filter_chain_t *c, const es_format_t *a, const es_format_t *b) { (void)c; (void)a; (void)b; }
int filter_chain_AppendConverter(filter_chain_t *c, const es_format_t *a, const es_format_t *b) { (void)c; (void)b; return OnDevice(&a->video) ? 0 : -1; }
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
static video_palette_t palettes[4];   /* each format's own, VLC's */
static picture_t *New(filter_t *f) { return picture_NewFromFormat(&f->fmt_out.video); }
static void Format(es_format_t *e)
{
    memset(e, 0, sizeof(*e));
    e->i_cat = VIDEO_ES; e->i_codec = e->video.i_chroma = cfg.on ? (cfg.bits > 8 ? VLC_CODEC_D3D11_OPAQUE_10B : VLC_CODEC_D3D11_OPAQUE) : cfg.bits > 8 ? VLC_CODEC_I420_10L : VLC_CODEC_I420;
    if (cfg.hdr) { e->video.transfer = TRANSFER_FUNC_SMPTE_ST2084; e->video.primaries = COLOR_PRIMARIES_BT2020; e->video.space = COLOR_SPACE_BT2020; }
    e->video.i_width = e->video.i_visible_width = (unsigned)cfg.width; e->video.i_height = e->video.i_visible_height = (unsigned)cfg.height;
    e->video.i_sar_num = e->video.i_sar_den = 1; e->video.i_frame_rate = (unsigned)(cfg.fps * 1000 + 0.5); e->video.i_frame_rate_base = 1000;
}
int vlc_stand_open(const vlc_stand_cfg *c)
{
    cfg = *c; handed = 0; pushed = not_taken = taken = 0; filled = 0; text[0] = 0;
    if (!Device()) { fprintf(stderr, "no such device for the film\n"); return -1; }
    for (int i = 0; i < 2; i++) { filter_t *f = i ? &out : &film; memset(f, 0, sizeof(*f)); Format(&f->fmt_in); Format(&f->fmt_out); f->fmt_in.video.p_palette = &palettes[2 * i]; f->fmt_out.video.p_palette = &palettes[2 * i + 1]; f->owner.video.buffer_new = New; }
    if (cfg.out_stage && pm_out_open((vlc_object_t *)&out) != VLC_SUCCESS) return -1;
    if (pm_filter_open((vlc_object_t *)&film) != VLC_SUCCESS) return -1;
    is_open = true;
    return 0;
}
int vlc_stand_put(const uint8_t *const plane[3], const int pitch[3], int64_t date_us)
{
    picture_t *p = cfg.on ? Decode(plane, pitch) : picture_NewFromFormat(&film.fmt_in.video);
    Of(p)->decoded = true; p->date = date_us; p->b_progressive = true;
    if (!cfg.on) for (int i = 0; i < 3; i++) for (int y = 0; y < p->p[i].i_visible_lines; y++) memcpy(p->p[i].p_pixels + (size_t)y * p->p[i].i_pitch, plane[i] + (size_t)y * (size_t)pitch[i], (size_t)p->p[i].i_visible_pitch);
    int n = 0;
    for (picture_t *q = film.pf_video_filter(&film, p), *next; q; q = next, n++) {
        next = q->p_next; q->p_next = NULL;
        const int made = !Of(q)->decoded;
        if (cfg.out_stage) q = out.pf_video_filter(&out, q);
        if (OnDevice(&q->format)) Show(q, made);   /* else the module gave planes: VLC converts them for its output */
        else {
            const uint8_t *at[3]; int row[3];
            for (int i = 0; i < 3; i++) { at[i] = q->p[i].p_pixels; row[i] = q->p[i].i_pitch; }
            cfg.shown(cfg.user, q->date, made, at, row);
        }
        picture_Release(q);
    }
    return n;
}
void *vlc_stand_device(void) { return device.dev; }
void vlc_stand_flush(void) { if (film.pf_flush) film.pf_flush(&film); }
void vlc_stand_close(void)
{
    if (is_open) pm_filter_close((vlc_object_t *)&film);
    if (cfg.out_stage) pm_out_close((vlc_object_t *)&out);
    for (int i = 0; is_open && i < 2; i++) { const filter_t *f = i ? &out : &film; owed += f->fmt_in.video.p_palette != &palettes[2 * i]; owed += f->fmt_out.video.p_palette != &palettes[2 * i + 1]; }
    is_open = false;
    Surfaces();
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
