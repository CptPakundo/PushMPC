/*
 * lent_test: what vf_pushmpc does with the pictures an engine has while one of its calls has not come back (pmeng.h PMENG_STUCK, lent), counted in the pictures themselves: each is a buffer
 * of this program's own that says when it is freed. The engine is failing_engine.c, whose call comes back after PUSHMPC_TEST_BACK ms.
 *   lent_test <failing engine>     needs the filter in libavfilter: linked against an FFmpeg that has it (routes/mpv/ffmpeg/add-to-ffmpeg.sh)
 */
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include "libavfilter/avfilter.h"
#include "libavfilter/buffersink.h"
#include "libavfilter/buffersrc.h"
#include "libavutil/frame.h"
#include "libavutil/imgutils.h"
#include "libavutil/log.h"
#include "libavutil/mem.h"
#include "libavutil/time.h"

enum { W = 320, H = 180, FILM = 40, FAILS_AT = 20 };
static atomic_int held;
static int fails, checks;
#define CHECK(c, ...) do { ++checks; if (!(c)) { ++fails; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

static void gone(void *opaque, uint8_t *data) { (void)opaque; av_free(data); atomic_fetch_sub(&held, 1); }

typedef struct Film { AVFilterGraph *g; AVFilterContext *in, *out; int64_t at; int shown; } Film;

static int film_open(Film *f, const char *engine)
{
    char args[256], opts[1024];
    AVFilterContext *pm = NULL;
    f->at = f->shown = 0;
    f->g = avfilter_graph_alloc();
    snprintf(args, sizeof(args), "video_size=%dx%d:pix_fmt=%d:time_base=1/25:frame_rate=25/1", W, H, AV_PIX_FMT_YUV420P);
    snprintf(opts, sizeof(opts), "engine='%s'", engine);
    return avfilter_graph_create_filter(&f->in, avfilter_get_by_name("buffer"), "in", args, NULL, f->g) < 0 ||
           avfilter_graph_create_filter(&pm, avfilter_get_by_name("pushmpc"), "pm", opts, NULL, f->g) < 0 ||
           avfilter_graph_create_filter(&f->out, avfilter_get_by_name("buffersink"), "out", NULL, NULL, f->g) < 0 ||
           avfilter_link(f->in, 0, pm, 0) < 0 || avfilter_link(pm, 0, f->out, 0) < 0 || avfilter_graph_config(f->g, NULL) < 0 ? -1 : 0;
}

static void film_show(Film *f)
{
    AVFrame *o = av_frame_alloc();
    while (av_buffersink_get_frame(f->out, o) >= 0) {
        f->shown++;
        av_frame_unref(o);
    }
    av_frame_free(&o);
}

/* so many of the film's pictures, each a buffer of ours */
static void film_play(Film *f, int pictures)
{
    const int size = av_image_get_buffer_size(AV_PIX_FMT_YUV420P, W, H, 1);
    while (pictures-- > 0) {
        AVFrame *p = av_frame_alloc();
        uint8_t *data = av_mallocz(size);
        p->format = AV_PIX_FMT_YUV420P; p->width = W; p->height = H; p->pts = f->at++;
        p->buf[0] = av_buffer_create(data, size, gone, NULL, 0);
        atomic_fetch_add(&held, 1);
        av_image_fill_arrays(p->data, p->linesize, data, AV_PIX_FMT_YUV420P, W, H, 1);
        if (av_buffersrc_add_frame(f->in, p) < 0)
            CHECK(0, "the graph took no picture");
        av_frame_free(&p);
        film_show(f);
    }
}
static void film_end(Film *f)
{
    if (av_buffersrc_add_frame(f->in, NULL) >= 0)
        film_show(f);
    avfilter_graph_free(&f->g);
}
static int until(int want, int ms)   /* a bound for a busy machine, not a judgement */
{
    while (atomic_load(&held) != want && ms > 0) {
        av_usleep(10000);
        ms -= 10;
    }
    return atomic_load(&held);
}
static void set(const char *name, const char *value)
{
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

int main(int argc, char **argv)
{
    enum { BUSY = 20000 };
    static const char *const calls[] = { "stuck", "without" };
    Film a, b;
    int i, during, after;
    if (argc < 2)
        return 2;
    av_log_set_level(AV_LOG_FATAL);
    for (i = 0; i < 2; i++) {
        const char *call = calls[i];
        const int its = i ? 0 : 1;   /* the engine's end has no picture of the film's in host memory */
        char fail[64];
        snprintf(fail, sizeof(fail), "%s %d 1", call, FAILS_AT);
        set("PUSHMPC_TEST_FAIL", fail);

        /* it comes back in the film, which goes on: nothing is held at its end */
        set("PUSHMPC_TEST_BACK", "150");
        CHECK(film_open(&a, argv[1]) == 0, "%s: the graph opens", call);
        film_play(&a, FILM);
        film_end(&a);
        CHECK(a.shown == FILM + FAILS_AT - 2 && until(0, BUSY) == 0, "%s, back in the film: %d pictures shown, %d still held", call, a.shown, atomic_load(&held));

        /* the film is left while it stands (a seek): its picture stays, the next graph opens and plays beside it, then it is given back */
        set("PUSHMPC_TEST_BACK", "1500");
        CHECK(film_open(&a, argv[1]) == 0, "%s: the graph opens", call);
        film_play(&a, FAILS_AT + 2);
        avfilter_graph_free(&a.g);
        during = atomic_load(&held);
        set("PUSHMPC_TEST_FAIL", "never 0 1");
        CHECK(film_open(&b, argv[1]) == 0, "%s: a second graph opens beside it", call);
        film_play(&b, FILM);
        film_end(&b);
        after = until(0, BUSY);
        CHECK(during == its && b.shown == FILM * 2 - 1 && after == 0, "%s, a seek while it stands: %d held behind the filter's end (%d), the next film shows %d, %d held at last", call, during, its, b.shown, after);

        /* it never comes back: its own picture alone stays, of a whole film */
        set("PUSHMPC_TEST_FAIL", fail);
        set("PUSHMPC_TEST_BACK", "0");
        CHECK(film_open(&a, argv[1]) == 0, "%s: the graph opens", call);
        film_play(&a, FILM);
        film_end(&a);
        av_usleep(300000);
        CHECK(atomic_load(&held) == its, "%s, it never comes back: %d pictures held for good (%d)", call, atomic_load(&held), its);
        atomic_store(&held, 0);
    }
    if (fails) printf("lent_test: %d of %d checks FAILED\n", fails, checks); else printf("lent_test: %d checks passed\n", checks);
    return fails != 0;
}
