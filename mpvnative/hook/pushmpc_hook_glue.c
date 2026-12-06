/*
 * pushmpc_hook_glue.c: compiled into the hook's private libavfilter (one per FFmpeg branch, so the public struct
 * layouts below are the system's own). Exported under the avfilter_ prefix, which libavfilter's version script keeps.
 *   avfilter_pushmpc_parse2   avfilter_graph_parse2 for graph strings that name pushmpc ("lavfi=[...]"): the system's
 *                             segment parser, our filter pre-created for the "pushmpc" entries (create_filters skips
 *                             entries whose filter is set), then the system's apply. Only the system's public API runs
 *                             on the system's graph, through the function table the hook passes in.
 *   avfilter_pushmpc_avutil_built  the libavutil version this copy was compiled against (the hook checks the system's)
 *   avfilter_pushmpc_want_depth    the bit depth the newest stream's engine asked for (0: none; vf_pushmpc.c sets it)
 *   avfilter_pushmpc_layout_ok     the structural probe the hook selects a build with: FFmpeg changes private link fields
 *                             inside one libavfilter version (n7.1.6, n6.1.7 and n5.1.11 insert cfg_format / cfg_w / cfg_h
 *                             after the frame queue with no version bump), so the version alone cannot pick the build.
 *                             It builds buffer -> buffersink with the SYSTEM's public API, configures it and reads the
 *                             link through THIS build's struct definitions: 1 = the fields sit where this build expects
 *                             them, 0 = another layout, < 0 = the probe could not run. build-hook.sh sets PM_LINK_CFG
 *                             when this tree has the cfg fields (and names the file ...-cfg.so).
 */
#include <stdio.h>
#include <string.h>
#include "libavutil/error.h"
#include "libavutil/mem.h"
#include "libavutil/version.h"
#include "libavfilter/version.h"
#if LIBAVFILTER_VERSION_MAJOR >= 10   /* FFmpeg 7.0+: the link's private fields in FilterLinkInternal */
#include "avfilter_internal.h"
#define PM_LI(l) ff_link_internal(l)
#else                                 /* FFmpeg 5.x / 6.x: in AVFilterLink, behind FF_INTERNAL_FIELDS (as avfilter.c) */
#define FF_INTERNAL_FIELDS 1
#include "framequeue.h"
#define PM_LI(l) (l)
#endif
#include "avfilter.h"

#if LIBAVFILTER_VERSION_MAJOR >= 9
typedef struct PushmpcSysApi {
    int (*segment_parse)(AVFilterGraph *graph, const char *graph_str, int flags, AVFilterGraphSegment **seg);
    int (*segment_apply)(AVFilterGraphSegment *seg, int flags, AVFilterInOut **inputs, AVFilterInOut **outputs);
    void (*segment_free)(AVFilterGraphSegment **seg);
    AVFilterContext *(*alloc_filter)(AVFilterGraph *graph, const AVFilter *filter, const char *name);
    void (*filter_free)(AVFilterContext *filter);
} PushmpcSysApi;
#else
typedef struct PushmpcSysApi PushmpcSysApi;   /* graph strings are not hooked below FFmpeg 6.0 */
#endif

extern volatile int ff_pushmpc_want_depth;   /* vf_pushmpc.c */
int avfilter_pushmpc_want_depth(void);
int avfilter_pushmpc_want_depth(void) { return ff_pushmpc_want_depth; }

unsigned avfilter_pushmpc_avutil_built(void);
unsigned avfilter_pushmpc_avutil_built(void) { return LIBAVUTIL_VERSION_INT; }

/* must match pushmpc_hook.c: the system libavfilter's public functions (never this build's own) */
typedef struct PushmpcProbeApi {
    const AVFilter *(*get_by_name)(const char *name);
    AVFilterGraph *(*graph_alloc)(void);
    int (*create_filter)(AVFilterContext **ctx, const AVFilter *filt, const char *name, const char *args, void *opaque,
                         AVFilterGraph *graph);
    int (*link)(AVFilterContext *src, unsigned srcpad, AVFilterContext *dst, unsigned dstpad);
    int (*graph_config)(AVFilterGraph *graph, void *log_ctx);
    void (*graph_free)(AVFilterGraph **graph);
} PushmpcProbeApi;

int avfilter_pushmpc_layout_ok(const PushmpcProbeApi *api);
int avfilter_pushmpc_layout_ok(const PushmpcProbeApi *api)
{
    /* GRAY8 (a non-zero format: a cfg build reading an old layout sees frame_blocked_in = 0 there) and an odd size */
    enum { PW = 322, PH = 178 };
    const AVFilter *fsrc, *fsink;
    AVFilterGraph *g;
    AVFilterContext *src = NULL, *sink = NULL;
    AVFilterLink *l;
    int ret = -1;
    if (!api || !api->get_by_name || !api->graph_alloc || !api->create_filter || !api->link || !api->graph_config ||
        !api->graph_free)
        return -1;
    fsrc = api->get_by_name("buffer");
    fsink = api->get_by_name("buffersink");
    if (!fsrc || !fsink || !(g = api->graph_alloc()))
        return -1;
    g->nb_threads = 1;   /* public field; no worker threads for a throwaway graph */
    if (api->create_filter(&src, fsrc, "pushmpc_probe_in", "video_size=322x178:pix_fmt=gray:time_base=1/25:pixel_aspect=1/1",
                           NULL, g) < 0 ||
        api->create_filter(&sink, fsink, "pushmpc_probe_out", NULL, NULL, g) < 0 ||
        api->link(src, 0, sink, 0) < 0 || api->graph_config(g, NULL) < 0)
        goto end;
    ret = 0;
    /* the public part (never differs within one libavfilter major) */
    if (src->nb_outputs != 1 || !(l = src->outputs[0]) || l->src != src || l->dst != sink || l->w != PW || l->h != PH ||
        l->format <= 0)
        goto end;
#ifdef PM_LINK_CFG
    /* first, so nothing past a smaller (old-layout) struct is read when these do not match */
    if (PM_LI(l)->cfg_format != l->format || PM_LI(l)->cfg_w != PW || PM_LI(l)->cfg_h != PH)
        goto end;
#endif
    /* a configured link that never carried a frame */
    if (PM_LI(l)->frame_blocked_in || PM_LI(l)->status_in || PM_LI(l)->status_out)
        goto end;
#if LIBAVFILTER_VERSION_MAJOR >= 10   /* on 5.x / 6.x init_state sits before the frame queue (it does not move) */
    if (PM_LI(l)->init_state != AVLINK_INIT)
        goto end;
#endif
    ret = 1;
end:
    api->graph_free(&g);
    return ret;
}

int avfilter_pushmpc_parse2(AVFilterGraph *graph, const char *filters, AVFilterInOut **inputs, AVFilterInOut **outputs,
                            const PushmpcSysApi *api, const AVFilter *pushmpc);
int avfilter_pushmpc_parse2(AVFilterGraph *graph, const char *filters, AVFilterInOut **inputs, AVFilterInOut **outputs,
                            const PushmpcSysApi *api, const AVFilter *pushmpc)
{
#if LIBAVFILTER_VERSION_MAJOR < 9   /* no segment API before FFmpeg 6.0: graph strings are not hooked there */
    (void)graph; (void)filters; (void)inputs; (void)outputs; (void)api; (void)pushmpc;
    return AVERROR(ENOSYS);
#else
    AVFilterGraphSegment *seg = NULL;
    int ret = api->segment_parse(graph, filters, 0, &seg);
    size_t c, f, n = 0;
    if (ret < 0)
        return ret;
    for (c = 0; c < seg->nb_chains; c++)
        for (f = 0; f < seg->chains[c]->nb_filters; f++) {
            AVFilterParams *p = seg->chains[c]->filters[f];
            char name[64];
            if (p->filter || !p->filter_name || strcmp(p->filter_name, "pushmpc"))
                continue;
            snprintf(name, sizeof(name), "Parsed_pushmpc_%zu", n++);
            p->filter = api->alloc_filter(graph, pushmpc, p->instance_name ? p->instance_name : name);
            av_freep(&p->filter_name);
            if (!p->filter) {
                ret = AVERROR(ENOMEM);
                goto fail;
            }
        }
    ret = api->segment_apply(seg, 0, inputs, outputs);
fail:
    api->segment_free(&seg);
    if (ret < 0) {   /* as upstream avfilter_graph_parse2 */
        while (graph->nb_filters)
            api->filter_free(graph->filters[0]);
        av_freep(&graph->filters);
    }
    return ret;
#endif
}
