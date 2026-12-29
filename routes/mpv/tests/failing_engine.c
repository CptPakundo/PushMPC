/*
 * failing_engine: an engine module (pmeng.h) that fails in the middle of a film, for the checks of what vf_pushmpc then does. YUV 4:2:0, 8 bits, frames in
 * host memory; twice the pictures, a made one being the picture before it; it holds each source picture back until the next one is there, as engines do.
 *   PUSHMPC_TEST_FAIL = "<submit|peek|write|hang|stuck|without|never> <number of the source picture> <size, times the film's>"; hang: from there on it is busy and gives nothing, without an
 *   error, and says that it is never busy for more than 300 ms (before its first picture: that it is starting); stuck: that submit is one that never came back (pmeng.h PMENG_STUCK): it
 *   looks for a while whether the picture it was lent stays as it is, and says on stderr when it does not; then it comes back (pmeng.h lent). without: that submit fails, and the engine's
 *   end is what hangs, and comes back
 *   PUSHMPC_TEST_BACK=<ms>: so long the call of stuck and without stays away (100; 0: for good)
 *   PUSHMPC_TEST_AGAIN=1: nobody watches the film, and after ten of its pictures without the engine one may be opened again (pmeng.h without)
 *   PUSHMPC_TEST_TEN=1: its film leaves in HDR, so the filter makes the output for 10 bits (pmeng.h ask, out_depth); PUSHMPC_TEST_OLD=1: a module from before that question opens an engine at it
 * Every open and every close says so on stderr, so a check can count them.
 *   cc -shared -fPIC -Iroutes/mpv/include failing_engine.c -o libfailing_engine.so      PUSHMPC_ENGINE (or the filter's engine option) names it
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#include <unistd.h>
#endif
#include "../include/pmeng.h"

typedef struct Engine {
    char at[16], err[64];
    int n, scale, w, h, without, ten;
    void (*back)(void *its); void *its;   /* who hears that a call came back (lent) */
    uint8_t *kept[4];      /* the last source pictures, by number */
    uint64_t in, out;      /* source pictures taken; outputs given: 0 is the first picture, then a made and a real one of each */
} Engine;

static const char *version(void) { return "failing engine (tests)"; }
static size_t bytes(const Engine *e) { return (size_t)e->w * e->h * 3 / 2; }
static uint64_t source(const Engine *e) { return (e->out + 1) / 2; }
static int fails(Engine *e, const char *call, uint64_t picture)
{
    if (strcmp(e->at, call) || picture < (uint64_t)e->n)
        return 0;
    snprintf(e->err, sizeof(e->err), "planted: %s fails at picture %d", call, e->n);
    return 1;
}

static void *open_(const pmeng_device *dev, const pmeng_stream *st, const char *options, pmeng_output *out, char *err, uint32_t size)
{
    const char *want = getenv("PUSHMPC_TEST_FAIL");
    Engine *e;
    int i;
    if (dev->mem != PMENG_MEM_CPU || st->fmt != PMENG_FMT_YUV420P) {
        snprintf(err, size, "the failing engine takes 8-bit YUV 4:2:0 in host memory");
        return NULL;
    }
    if (strstr(options, "ask=") && !getenv("PUSHMPC_TEST_OLD")) {
        snprintf(err, size, "%s", getenv("PUSHMPC_TEST_TEN") ? "leaves as HDR10" : "stays as it is");
        return NULL;
    }
    e = calloc(1, sizeof(*e));
    e->w = (int)st->width; e->h = (int)st->height; e->scale = 1;
    if (!want || sscanf(want, "%15s %d %d", e->at, &e->n, &e->scale) < 2)
        strcpy(e->at, "never");
    for (i = 0; i < 4; i++)
        e->kept[i] = malloc(bytes(e));
    e->ten = strstr(options, "out_depth=10") != NULL;
    out->mem = PMENG_MEM_CPU; out->fmt = e->ten ? PMENG_FMT_YUV420P10 : st->fmt; out->multiplier = 2;
    out->width = st->width * (uint32_t)e->scale; out->height = st->height * (uint32_t)e->scale;
    snprintf(out->engine, sizeof(out->engine), "failing");
    snprintf(out->description, sizeof(out->description), "%s fails at picture %d", e->at, e->n);
    fprintf(stderr, "failing engine: opened\n"); fflush(stderr);
    return e;
}
#ifdef _WIN32
static void nap(uint32_t ms) { Sleep(ms); }
#else
static void nap(uint32_t ms) { usleep(ms * 1000); }
#endif
/* the call that was left: it still reads what it was lent (at NULL: nothing, it is the engine's end), and then it comes back */
typedef struct Lent { const uint8_t *at; uint8_t *was; size_t size; void (*back)(void *its); void *its; } Lent;
#ifdef _WIN32
static DWORD WINAPI still_reads(void *p)
#else
static void *still_reads(void *p)
#endif
{
    Lent *l = p;
    enum { every = 5, reads = 200 };   /* ms: a call that is away for good reads on for a while */
    const char *ms = getenv("PUSHMPC_TEST_BACK");
    const int away = ms ? atoi(ms) : 100, looks = (away ? away : reads) / every;
    int i;
    for (i = 0; i < looks && (!l->at || !memcmp(l->at, l->was, l->size)); i++)
        nap(every);
    if (i < looks) {
        fprintf(stderr, "failing engine: the picture it was lent was changed\n"); fflush(stderr);
    }
    if (l->back && away)
        l->back(l->its);
    free(l->was); free(l);
    return 0;
}
static int reads_on(const Engine *e, const pmeng_image *im)
{
    Lent *l = calloc(1, sizeof(*l));
    l->back = e->back; l->its = e->its;
    if (im) {
        l->at = im->data[0]; l->size = (size_t)im->linesize[0] * (e->h - 1) + e->w;
        memcpy(l->was = malloc(l->size), l->at, l->size);
    }
#ifdef _WIN32
    CloseHandle(CreateThread(NULL, 0, still_reads, l, 0, NULL));
#else
    { pthread_t t; if (!pthread_create(&t, NULL, still_reads, l)) pthread_detach(t); }
#endif
    return PMENG_STUCK;
}
static int hangs(const Engine *e) { return !strcmp(e->at, "hang") && e->in >= (uint64_t)e->n; }
static uint32_t patience(void *h) { return ((Engine *)h)->out ? 300 : 0; }
static int submit(void *h, const pmeng_image *im, int64_t pts, uint32_t flags)
{
    Engine *e = h;
    uint8_t *to;
    int p, y;
    (void)pts; (void)flags;
    if (hangs(e))
        return PMENG_BUSY;
    if (fails(e, "stuck", e->in))
        return reads_on(e, im);
    if (fails(e, "without", e->in))
        return PMENG_ERROR;
    if (fails(e, "submit", e->in))
        return PMENG_ERROR;
    to = e->kept[e->in % 4];
    for (p = 0; p < 3; p++)
        for (y = 0; y < (p ? e->h / 2 : e->h); y++, to += p ? e->w / 2 : e->w)
            memcpy(to, im->data[p] + y * im->linesize[p], (size_t)(p ? e->w / 2 : e->w));
    e->in++;
    return PMENG_OK;
}
static uint32_t pending(void *h) { Engine *e = h; return e->in ? (uint32_t)(e->in * 2 - 1 - e->out) : 0; }
static int peek_until(Engine *e, pmeng_out_info *oi, uint64_t ready)   /* outputs of the source pictures before number `ready` */
{
    if (source(e) >= ready || hangs(e))
        return 0;
    if (fails(e, "peek", source(e)))
        return PMENG_ERROR;
    oi->source = source(e); oi->subframe = e->out & 1; oi->multiplier = 2; oi->generated = oi->subframe;
    return 1;
}
static int peek(void *h, pmeng_out_info *oi, uint32_t wait) { Engine *e = h; if (hangs(e)) nap(wait); return peek_until(e, oi, wait ? e->in : e->in ? e->in - 1 : 0); }   /* a wait: the film's end */
static int write_(void *h, const pmeng_image *im)
{
    Engine *e = h;
    const uint8_t *from = e->kept[(source(e) - (e->out & 1)) % 4];
    int p, x, y;
    if (fails(e, "write", source(e)))
        return PMENG_ERROR;
    for (p = 0; p < 3; from += p ? e->w / 2 * (e->h / 2) : e->w * e->h, p++)
        for (y = 0; y < (int)im->height >> !!p; y++)
            for (x = 0; x < (int)im->width >> !!p; x++)
            {
                const uint8_t is = from[y / e->scale * (p ? e->w / 2 : e->w) + x / e->scale];
                uint8_t *line = im->data[p] + y * im->linesize[p];
                if (e->ten)
                    ((uint16_t *)line)[x] = (uint16_t)(is << 2);
                else
                    line[x] = is;
            }
    e->out++;
    return PMENG_OK;
}
static int skip(void *h) { ((Engine *)h)->out++; return PMENG_OK; }
static int flush(void *h) { Engine *e = h; e->out = e->in * 2; return PMENG_OK; }
static void close_(void *h)
{
    Engine *e = h;
    int i;
    for (i = 0; i < 4; i++)
        free(e->kept[i]);
    free(e);
    fprintf(stderr, "failing engine: closed\n"); fflush(stderr);
}
static const char *last_error(void *h) { return ((Engine *)h)->err; }
static int stats(void *h, char *to, uint32_t size) { Engine *e = h; snprintf(to, size, "%u source pictures; %d on without it", (unsigned)e->in, e->without); return PMENG_OK; }
static int without(void *h, const char *why) {
    Engine *e = h;
    (void)why;
    if (!e->without && !strcmp(e->at, "without")) {
        e->without = 1;
        return reads_on(e, NULL);
    }
    if (!strcmp(e->at, "without") || !strcmp(e->at, "stuck"))
        nap(40);   /* the film goes on for so long that the call comes back in it */
    return ++e->without > 10 && getenv("PUSHMPC_TEST_AGAIN") ? 2 : PMENG_OK;
}
static void lent(void *h, void (*back)(void *its), void *its) { ((Engine *)h)->back = back; ((Engine *)h)->its = its; }

static const pmeng_api kApi = { .structSize = sizeof(pmeng_api), .now = PMENG_NOW, .oldest = PMENG_OLDEST, .version = version, .open = open_, .submit = submit,
    .peek = peek, .write = write_, .skip = skip, .pending = pending, .flush = flush, .close = close_, .last_error = last_error, .stats = stats, .without = without, .patience = patience, .lent = lent };
PMENG_EXPORT const pmeng_api *pmeng_get_api(uint32_t caller) { (void)caller; return &kApi; }
