/*
 * avfilter-8.dll (proxy): puts vf_pushmpc into a program whose libmpv loads FFmpeg's libavfilter as a separate DLL
 * (Plex HTPC, Plex for Windows: libmpv-2.dll imports avfilter-8.dll, FFmpeg 5.x), without replacing its libmpv.
 *   - every export forwards to the program's own libavfilter, renamed avfilter-8-plex.dll (avfilter_proxy.def);
 *   - avfilter_get_by_name is ours: "pushmpc" comes from pushmpc-avfilter-<maj>.<min>.<micro>.dll, a libavfilter of
 *     the same release with only vf_pushmpc (it imports avutil-57.dll by name, so it binds to the program's own), picked
 *     by the original's avfilter_version() AND the link layout: pushmpc-avfilter-<v>.dll first, then -<v>-cfg.dll
 *     (n5.1.11's cfg fields, no version bump); a build is kept only when its probe (avfilter_pushmpc_layout_ok, the
 *     hook's glue) run on the original's public functions says the layout matches; every other name goes to the original.
 * libmpv resolves `vf=pushmpc` through avfilter_get_by_name (its direct lavfi bridge), so the name works in that
 * program. Without a matching build the proxy is a pure pass-through. PUSHMPC_PROXY_LOG=<file> logs what it did.
 */
#define WIN32_LEAN_AND_MEAN
#include "../../../base/env.h"   /* the one environment reader */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

typedef const void *(*get_by_name_fn)(const char *);
typedef unsigned (*version_fn)(void);

static INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;
static get_by_name_fn g_real;
static const void *g_filter;
static char g_status[512] = "not loaded";

static void plog(const char *msg)
{
    char path[MAX_PATH];
    snprintf(g_status, sizeof(g_status), "%s", msg);
    if (pm_env_a("PUSHMPC_PROXY_LOG", path, MAX_PATH)) {
        FILE *f = fopen(path, "ab");
        if (f) { fprintf(f, "pushmpc proxy: %s\n", msg); fclose(f); }
    }
    OutputDebugStringA(msg);
}

/* must match ../hook/pushmpc_hook_glue.c: the ORIGINAL's public functions, for the build's layout probe */
typedef struct PushmpcProbeApi {
    void *get_by_name, *graph_alloc, *create_filter, *link, *graph_config, *graph_free;
} PushmpcProbeApi;
typedef int (*layout_ok_fn)(const PushmpcProbeApi *api);

/* one candidate build (pushmpc-avfilter-<v><suffix>.dll): its module when kept, else NULL (freed again; *why gets the
 * reason, a missing file leaves it alone). The build's own probe decides: n5.1.11 moved private link fields with no
 * libavfilter version bump, so the version alone cannot pick the build. */
static HMODULE try_build(const wchar_t *dir, unsigned v, const char *suffix, const PushmpcProbeApi *api, int *opened,
                         char *why, size_t whylen)
{
    wchar_t path[MAX_PATH + 64];
    HMODULE h;
    version_fn pver;
    layout_ok_fn ok;
    int r;
    swprintf(path, MAX_PATH + 64, L"%lspushmpc-avfilter-%u.%u.%u%ls.dll", dir, v >> 16, (v >> 8) & 255, v & 255,
             suffix[0] ? L"-cfg" : L"");   /* the only layout suffix so far (build-plex-libs.sh) */
    if (!(h = LoadLibraryExW(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH)))
        return NULL;
    (*opened)++;
    pver = (version_fn)(void *)GetProcAddress(h, "avfilter_version");
    ok = (layout_ok_fn)(void *)GetProcAddress(h, "avfilter_pushmpc_layout_ok");
    if (!pver || pver() != v)
        snprintf(why, whylen, "pushmpc-avfilter-%u.%u.%u%s.dll: version mismatch", v >> 16, (v >> 8) & 255, v & 255, suffix);
    else if (!ok)   /* a build from before the probe: its layout cannot be checked, so it is never used */
        snprintf(why, whylen, "pushmpc-avfilter-%u.%u.%u%s.dll has no layout probe", v >> 16, (v >> 8) & 255, v & 255, suffix);
    else if ((r = ok(api)) != 1)
        snprintf(why, whylen, "pushmpc-avfilter-%u.%u.%u%s.dll: %s", v >> 16, (v >> 8) & 255, v & 255, suffix,
                 r == 0 ? "its link layout is not this FFmpeg's" : "the layout probe could not run");
    else
        return h;
    FreeLibrary(h);
    return NULL;
}

static BOOL CALLBACK init(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    static const char *const layouts[] = { "", "-cfg" };   /* the plain name first, then the layout variants */
    HMODULE self = NULL, orig, priv = NULL;
    wchar_t dir[MAX_PATH], path[MAX_PATH + 64];
    DWORD n;
    version_fn ver;
    unsigned v;
    char msg[512], why[2][160] = { "", "" };
    PushmpcProbeApi api;
    int opened = 0, i, used = -1;
    (void)once; (void)param; (void)ctx;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)(void *)init, &self) ||
        !(n = GetModuleFileNameW(self, dir, MAX_PATH)) || n >= MAX_PATH) { plog("cannot find its own folder"); return TRUE; }
    while (n > 0 && dir[n - 1] != L'\\' &&dir[n - 1] != L'/') dir[--n] = 0;
    swprintf(path, MAX_PATH + 64, L"%lsavfilter-8-plex.dll", dir);
    orig = LoadLibraryExW(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!orig) { plog("avfilter-8-plex.dll (the original) is missing"); return TRUE; }
    g_real = (get_by_name_fn)(void *)GetProcAddress(orig, "avfilter_get_by_name");
    ver = (version_fn)(void *)GetProcAddress(orig, "avfilter_version");
    if (!g_real || !ver) { plog("the original lacks avfilter_get_by_name / avfilter_version"); return TRUE; }
    v = ver();
    /* the original's own functions (never this proxy's exports, which would re-enter the init) */
    api.get_by_name = (void *)g_real;
    api.graph_alloc = (void *)GetProcAddress(orig, "avfilter_graph_alloc");
    api.create_filter = (void *)GetProcAddress(orig, "avfilter_graph_create_filter");
    api.link = (void *)GetProcAddress(orig, "avfilter_link");
    api.graph_config = (void *)GetProcAddress(orig, "avfilter_graph_config");
    api.graph_free = (void *)GetProcAddress(orig, "avfilter_graph_free");
    for (i = 0; i < 2 && !priv; i++)
        if ((priv = try_build(dir, v, layouts[i], &api, &opened, why[i], sizeof(why[i]))))
            used = i;
    if (!priv) {
        if (!opened)
            snprintf(msg, sizeof(msg), "no build for libavfilter %u.%u.%u (pushmpc-avfilter-%u.%u.%u[-cfg].dll): pass-through",
                     v >> 16, (v >> 8) & 255, v & 255, v >> 16, (v >> 8) & 255, v & 255);
        else   /* never a mismatched build: its filter would read the link at the wrong offsets */
            snprintf(msg, sizeof(msg), "none of the %d build(s) for libavfilter %u.%u.%u matches this FFmpeg's link layout "
                     "(%s%s%s): pass-through", opened, v >> 16, (v >> 8) & 255, v & 255, why[0], why[0][0] && why[1][0] ? "; " : "",
                     why[1]);
        plog(msg);
        return TRUE;
    }
    {
        get_by_name_fn pg = (get_by_name_fn)(void *)GetProcAddress(priv, "avfilter_get_by_name");
        g_filter = pg ? pg("pushmpc") : NULL;
    }
    snprintf(msg, sizeof(msg), "libavfilter %u.%u.%u, pushmpc %s (pushmpc-avfilter-%u.%u.%u%s.dll: link layout matches)",
             v >> 16, (v >> 8) & 255, v & 255, g_filter ? "active" : "missing from the build", v >> 16, (v >> 8) & 255,
             v & 255, layouts[used]);
    plog(msg);
    return TRUE;
}

__declspec(dllexport) const void *avfilter_get_by_name(const char *name)
{
    InitOnceExecuteOnce(&g_once, init, NULL, NULL);
    if (name && g_filter && !strcmp(name, "pushmpc"))
        return g_filter;
    return g_real ? g_real(name) : NULL;
}

/* for the installer's self-test and Setup: what the proxy found */
__declspec(dllexport) const char *pushmpc_proxy_status(void)
{
    InitOnceExecuteOnce(&g_once, init, NULL, NULL);
    return g_status;
}
