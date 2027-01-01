/*
 * pm_vlc_memory_test: what VLC made goes back to VLC (vlc_owned.h), on Windows and without VLC: options.c, picture_ring.c and sub_status.c
 * run against stand-ins for libvlccore and libvlc whose memory is a heap of its own, as VLC's msvcrt heap is. Each row hands out pieces and
 * wants them back by VLC's own calls, once. A piece given to the module's own free() never comes back (or ends the program in the heap).
 * The status text's rows also want it where it belongs: made for the shown size, a part that stands not made again, nothing when it is off.
 */
#include "adapter.h"
#include <vlc_charset.h>
#include <vlc_subpicture.h>

static HANDLE heap;
static int out, back;           /* pieces handed out, pieces VLC got back */
static const char *text;        /* the option's text */
static void *Make(size_t n) { out++; return HeapAlloc(heap, HEAP_ZERO_MEMORY, n); }
void libvlc_free(void *p) { if (p && HeapFree(heap, 0, p)) back++; }

/* what the two files call of VLC and of the module's other files */
const char vlc_module_name[] = "pm_vlc_memory_test";
int config_GetType(const char *name) { (void)name; return VLC_VAR_STRING; }
int (var_Inherit)(vlc_object_t *o, const char *name, int type, vlc_value_t *v)
{
    (void)o; (void)name;
    if (type != VLC_VAR_STRING || !text) return VLC_EGENERIC;
    v->psz_string = strcpy(Make(strlen(text) + 1), text);
    return VLC_SUCCESS;
}
static int shows_hdr;   /* what PushMPC's video output says of itself; -1: another output runs */
static bool blind;      /* ... and that it cannot draw Colour vision assist */
int (var_GetChecked)(vlc_object_t *o, const char *name, int type, vlc_value_t *v) { (void)o; (void)type; const bool scaler = !strcmp(name, PM_STATUS_SCALER); if (blind && !strcmp(name, PM_STATUS_VISION)) { v->i_int = 1; return VLC_SUCCESS; } if (shows_hdr < 0 || (!scaler && strcmp(name, PM_STATUS_HDR))) return VLC_ENOVAR; v->i_int = scaler ? shows_hdr * PM_STATUS_SCALER_NIS : shows_hdr; return VLC_SUCCESS; }
int (var_Type)(vlc_object_t *o, const char *name) { (void)o; return shows_hdr >= 0 && !strcmp(name, PM_STATUS_HDR) ? VLC_VAR_INTEGER : 0; }
void (var_TriggerCallback)(vlc_object_t *o, const char *name) { (void)o; (void)name; }
double us_strtod(const char *s, char **end) { return strtod(s, end); }
void vlc_Log(vlc_object_t *o, int prio, const char *m, const char *file, unsigned line, const char *fn, const char *fmt, ...) { (void)o; (void)prio; (void)m; (void)file; (void)line; (void)fn; (void)fmt; }
const char *pm_snap_conf(const char *key) { (void)key; return NULL; }
double pm_display_hz(const char **of) { (void)of; return 0; }
static void (*destroy)(picture_t *);
picture_t *picture_NewFromResource(const video_format_t *fmt, const picture_resource_t *res)
{
    (void)fmt;
    picture_t *p = Make(sizeof(*p));
    p->p_sys = res->p_sys;
    destroy = res->pf_destroy;
    return p;
}

/* subpictures, as src/misc/subpicture.c and picture.c have them */
typedef struct { picture_t pic; int refs; } Held;
static int made;                /* pictures */
picture_t *picture_NewFromFormat(const video_format_t *fmt)
{
    Held *h = Make(sizeof(*h));
    h->refs = 1; h->pic.format = *fmt; h->pic.i_planes = 1; made++;
    h->pic.p[0].i_pitch = (int)fmt->i_width * 4 + 64; h->pic.p[0].i_lines = (int)fmt->i_height;
    h->pic.p[0].p_pixels = Make((size_t)h->pic.p[0].i_pitch * fmt->i_height);
    return &h->pic;
}
picture_t *picture_Hold(picture_t *p) { ((Held *)p)->refs++; return p; }
void picture_Release(picture_t *p) { if (--((Held *)p)->refs == 0) { libvlc_free(p->p[0].p_pixels); libvlc_free(p); } }
subpicture_region_t *subpicture_region_New(const video_format_t *fmt)
{
    subpicture_region_t *r = Make(sizeof(*r));
    r->fmt = *fmt;
    if (fmt->i_chroma != VLC_CODEC_TEXT) r->p_picture = picture_NewFromFormat(fmt);
    return r;
}
static void NoRegions(subpicture_t *s)
{
    for (subpicture_region_t *r = s->p_region, *n; r; r = n) { n = r->p_next; if (r->p_picture) picture_Release(r->p_picture); libvlc_free(r); }
    s->p_region = NULL;
}
subpicture_t *subpicture_New(const subpicture_updater_t *u) { subpicture_t *s = Make(sizeof(*s)); if (u) s->updater = *u; return s; }
void subpicture_Delete(subpicture_t *s) { NoRegions(s); if (s->updater.pf_destroy) s->updater.pf_destroy(s); libvlc_free(s); }
static subpicture_t *NewSub(filter_t *f) { (void)f; subpicture_t *s = subpicture_New(NULL); s->i_channel = 7; return s; }

/* pushcore's bridge: a box in the output's lower right corner, parts[i] = the serial; n < 0: nobody plays there */
static struct { int n; uint64_t serial[PM_STATUS_PARTS]; pm_status_ask asked; } box;
int pmx_status(const pm_status_ask *ask, pm_status_put_fn put, void *user)
{
    box.asked = *ask;
    for (int i = 0; i < box.n; i++) {
        const pm_status_part p = { .x = ask->width - 300, .y = ask->height - 200 + 100 * i, .w = 300, .h = 100, .serial = box.serial[i] };
        ptrdiff_t stride = 0;
        uint8_t *to = put(user, i, &p, &stride);
        for (int y = 0; to && y < p.h; y++) memset(to + y * stride, (int)box.serial[i], (size_t)p.w * 4);
    }
    return box.n;
}
/* one shown picture: true = the regions are new */
static bool Show(subpicture_t *s, unsigned w, unsigned h, bool dst_changed)
{
    video_format_t film, shown;
    video_format_Init(&film, VLC_CODEC_I420); film.i_visible_width = 1920; film.i_visible_height = 1080;
    video_format_Init(&shown, VLC_CODEC_I420); shown.i_visible_width = w; shown.i_visible_height = h;
    if (s->updater.pf_validate(s, false, &film, dst_changed, &shown, 0) == VLC_SUCCESS) return false;
    NoRegions(s);
    s->updater.pf_update(s, &film, &shown, 0);
    return true;
}
static bool Lies(const subpicture_t *s, int w, int h)   /* the box pixel for pixel where it was made for */
{
    int n = 0; bool right = s->i_original_picture_width == w && s->i_original_picture_height == h && box.asked.width == w && box.asked.height == h;
    for (const subpicture_region_t *r = s->p_region; r; r = r->p_next, n++)
        right = right && n < box.n && r->i_x == w - 300 && r->i_y == h - 200 + 100 * n && r->fmt.i_visible_width == 300 && r->fmt.i_visible_height == 100 && r->fmt.i_chroma == VLC_CODEC_RGBA
                && !r->fmt.i_sar_num && r->i_align == (SUBPICTURE_ALIGN_LEFT | SUBPICTURE_ALIGN_TOP) && r->p_picture->p[0].p_pixels[99 * r->p_picture->p[0].i_pitch + 1199] == box.serial[n];
    return right && n == box.n;
}

static uint8_t *Take(void *user, int i, const pm_status_part *p, ptrdiff_t *stride) { (void)user; (void)i; static uint8_t *px; free(px); px = malloc((size_t)p->w * (size_t)p->h * 4); *stride = (ptrdiff_t)p->w * 4; return px; }
/* no engine plays and the output shows the film in HDR: the module says that much itself, and only as long as it is so */
static bool Alone(void)
{
    pm_status_ask a = { .struct_size = sizeof(a), .width = 1920, .height = 1080, .picture = PM_STATUS_FILM, .rate = 24 };
    pm_store_watch *w = pm_store_watch_open("vlc_portable");
    const bool none = pm_shown_status(&a, Take, NULL) == -1;
    a.hdr = 1;
    int n = pm_shown_status(&a, Take, NULL);
    pm_shown_look(w);
    for (int i = 0; i < 200 && n <= 0; i++) { Sleep(20); n = pm_shown_status(&a, Take, NULL); }
    a.hdr = 0;
    const bool ends = pm_shown_status(&a, Take, NULL) == -1;
    a.hdr = 1;
    pm_shown_status(&a, Take, NULL); pm_shown_over();
    pm_store_watch_close(w);
    printf("HDR alone: nothing before %d, %d parts, gone after %d\n", none, n, ends);
    return none && n > 0 && ends;
}
static int fails;
static void Pieces(const char *what, bool right, int pieces)
{
    const bool ok = right && out == back && (pieces ? out == pieces : out > 0);
    printf("%s %s: %d handed out, %d back%s\n", ok ? "ok  " : "FAIL", what, out, back, right ? "" : ", wrong result");
    fails += !ok;
    out = back = 0;
    fflush(stdout);
}
static void Row(const char *what, bool right) { Pieces(what, right, 1); }
static void StatusText(void)
{
    filter_t f;
    memset(&f, 0, sizeof(f));
    f.owner.sub.buffer_new = NewSub;
    OpenStatus((vlc_object_t *)&f);
    shows_hdr = -1;
    subpicture_t *s = f.pf_sub_source(&f, 1);
    bool right = s && s->i_channel == 7 && s->b_ephemer && s->b_absolute && !s->b_subtitle && !f.pf_sub_source(&f, 2);
    box.n = 2; box.serial[0] = 1; box.serial[1] = 2;
    StatusRate(48); StatusNext(true);
    right = right && Show(s, 3840, 2160, true) && Lies(s, 3840, 2160) && box.asked.picture == PM_STATUS_MADE && box.asked.rate == 48 && !box.asked.hdr && !box.asked.scaler && box.asked.output == PM_STATUS_OUTPUT_ANOTHER;
    shows_hdr = 1; f.pf_sub_source(&f, 2); Show(s, 3840, 2160, false);
    right = right && box.asked.hdr == 1 && box.asked.scaler == PM_STATUS_SCALER_NIS && box.asked.output == PM_STATUS_OUTPUT_OURS;
    blind = true; f.pf_sub_source(&f, 2); Show(s, 3840, 2160, false); right = right && box.asked.output == PM_STATUS_OUTPUT_BLIND; blind = false;
    shows_hdr = 0; f.pf_sub_source(&f, 2);
    const int two = made;
    const bool same = !Show(s, 3840, 2160, false) && made == two && box.asked.picture == PM_STATUS_AGAIN;
    box.serial[1] = 3;
    const picture_t *text = s->p_region ? s->p_region->p_picture : NULL;
    const bool one = Show(s, 3840, 2160, false) && Lies(s, 3840, 2160) && made == two + 1 && s->p_region->p_picture == text;
    box.serial[0] = 4; box.serial[1] = 5;
    const bool film = Show(s, 1920, 1080, true) && Lies(s, 1920, 1080);
    box.n = 0;
    const int made_on = made;
    const bool off = Show(s, 1920, 1080, false) && !s->p_region && !Show(s, 1920, 1080, false) && made == made_on && out == back + 1;   /* the subpicture itself */
    box.n = 2;
    const bool again = Show(s, 1920, 1080, false) && Lies(s, 1920, 1080);
    box.n = -1;
    const bool nobody = Show(s, 1920, 1080, false) && !s->p_region;
    box.n = 2;
    Show(s, 1920, 1080, false);
    subpicture_Delete(s);                       /* a seek empties the channel */
    s = f.pf_sub_source(&f, 3);
    const bool anew = s && Show(s, 1920, 1080, true) && Lies(s, 1920, 1080);
    CloseStatus((vlc_object_t *)&f);            /* VLC closes its sources first, its subpictures after them */
    if (s) subpicture_Delete(s);
    printf("status text: shown size %d, stands %d, one part %d, film's size %d, off %d, on again %d, nobody %d, after a seek %d\n", right, same, one, film, off, again, nobody, anew);
    Pieces("the status text", right && same && one && film && off && again && nobody && anew, 0);
}
int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    heap = HeapCreate(0, 0, 0);
    vlc_object_t o;
    memset(&o, 0, sizeof(o));
    text = "off";
    Row("an option's text", HudLockMode(&o) == PM_HUD_LOCK_OFF);
    text = "";
    Row("an empty text", HudLockMode(&o) == PM_HUD_LOCK_AUTO);

    StatusText();
    if (!Alone()) { fails++; printf("FAIL HDR alone\n"); }

    ID3D11Device *dev = NULL;
    ID3D11DeviceContext *ctx = NULL;
    ID3D11Texture2D *like = NULL;
    D3D11_TEXTURE2D_DESC d = { .Width = 64, .Height = 64, .MipLevels = 1, .ArraySize = 1, .Format = DXGI_FORMAT_NV12, .SampleDesc = { 1, 0 }, .BindFlags = D3D11_BIND_SHADER_RESOURCE };
    if (FAILED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &dev, NULL, &ctx)) || FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &like))) {
        printf("FAIL no WARP device\n");
        return 1;
    }
    video_format_t fmt;
    memset(&fmt, 0, sizeof(fmt));
    pm_ring *r = RingNew(like, ctx, 1);
    picture_t *p = RingGet(r, &fmt);
    if (p) destroy(p);
    Row("a picture of the ring", p != NULL);
    RingRelease(r);
    if (!fails) printf("OK\n");
    return fails != 0;
}
