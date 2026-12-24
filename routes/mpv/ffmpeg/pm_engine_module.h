/*
 * Where vf_pushmpc finds its engine module (pmeng.h) and how it takes it: read by vf_pushmpc.c alone, once a process.
 * Part of FFmpeg as patched by PushMPC, under the same licence as vf_pushmpc.c.
 */
#ifndef PM_ENGINE_MODULE_H
#define PM_ENGINE_MODULE_H

#include "../../../base/env.h"   /* the one environment reader */
#include <stdio.h>
#include <string.h>

#include "libavutil/avstring.h"
#include "libavutil/log.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include "pmeng.h"
#include "pm_names_c.h"   /* the names table (PM_DATA_FOLDER_A) */

static const pmeng_api *g_api;     /* process-wide: the module holds warm engine state and is never unloaded */
static pmeng_api g_table;          /* its table as this filter knows it: what the module lacks is NULL (pmeng.h) */
static char g_api_from[1024];

#ifdef _WIN32
static void *pm_dlopen(const char *path)
{
    wchar_t w[1024];
    if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, w, 1024))
        return NULL;
    return LoadLibraryExW(w, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
}
static void *pm_dlsym(void *h, const char *name) { return (void *)GetProcAddress((HMODULE)h, name); }
#define PM_ENGINE_FILE "pushmpc_engine.dll"
#define PM_ENGINE_SUBDIR "\\mpv\\"   /* under the data root (the Setup's mpv folder) */
#else
static void *pm_dlopen(const char *path) { return dlopen(path, RTLD_NOW | RTLD_LOCAL); }
static void *pm_dlsym(void *h, const char *name) { return dlsym(h, name); }
#define PM_ENGINE_SUBDIR "/lib/"   /* under the data root */
#ifdef __APPLE__
#define PM_ENGINE_FILE "libpushmpc_engine.dylib"
#else
#define PM_ENGINE_FILE "libpushmpc_engine.so"
#endif
#endif

static const pmeng_api *try_module(void *log, const char *path)
{
    void *h;
    pmeng_get_api_fn get;
    char why[256];
    if (!path || !*path)
        return NULL;
    h = pm_dlopen(path);
    if (!h) {
        av_log(log, AV_LOG_DEBUG, "engine module not at %s\n", path);
        return NULL;
    }
    get = (pmeng_get_api_fn)pm_dlsym(h, "pmeng_get_api");
    if (!pmeng_take_api(&g_table, get ? get(PMENG_NOW) : NULL, PMENG_NOW, PMENG_OLDEST, why, sizeof(why))) {
        av_log(log, AV_LOG_WARNING, "engine module %s not used: %s\n", path, why);
        return NULL;   /* left loaded: unloading foreign code is riskier than keeping it */
    }
    av_strlcpy(g_api_from, path, sizeof(g_api_from));
    return &g_table;
}

/* the folder of this code's own binary (libavfilter / avfilter-N.dll / the hook), with a trailing separator */
static void own_dir(char *buf, size_t size)
{
    buf[0] = 0;
#ifdef _WIN32
    {
        HMODULE m = NULL;
        wchar_t w[1024];
        DWORD n;
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)(void *)own_dir, &m) &&
            (n = GetModuleFileNameW(m, w, 1024)) > 0 && n < 1024) {
            while (n > 0 && w[n - 1] != L'\\' && w[n - 1] != L'/')
                w[--n] = 0;
            WideCharToMultiByte(CP_UTF8, 0, w, -1, buf, (int)size, NULL, NULL);
        }
    }
#else
    {
        Dl_info di;
        if (dladdr((void *)own_dir, &di) && di.dli_fname) {
            const char *slash = strrchr(di.dli_fname, '/');
            if (slash && (size_t)(slash - di.dli_fname + 2) <= size) {
                memcpy(buf, di.dli_fname, slash - di.dli_fname + 1);
                buf[slash - di.dli_fname + 1] = 0;
            }
        }
    }
#endif
}

static const pmeng_api *load_module(void *log, const char *opt_path)
{
    char p[1024];
    const char *env;
    if (g_api)
        return g_api;
    /* 1. the option (when given, nothing else is tried), 2. PUSHMPC_ENGINE, 3. next to this binary, 4. the per-user
     *    install, 5. the loader's search path */
    if (opt_path && *opt_path)
        return g_api = try_module(log, opt_path);
    env = pm_env("PUSHMPC_ENGINE");
    if ((g_api = try_module(log, env)))
        return g_api;
    own_dir(p, sizeof(p));
    if (p[0]) {
        av_strlcat(p, PM_ENGINE_FILE, sizeof(p));
        if ((g_api = try_module(log, p)))
            return g_api;
    }
    {   /* the per-user install under each data root (pm_data_roots: the names table's one order) */
        char roots[3][PM_ROOT_CAP];
        int i, n = pm_data_roots(roots);
        for (i = 0; i < n; i++) {
            snprintf(p, sizeof(p), "%s" PM_ENGINE_SUBDIR PM_ENGINE_FILE, roots[i]);
            if ((g_api = try_module(log, p)))
                return g_api;
        }
    }
    return g_api = try_module(log, PM_ENGINE_FILE);
}

#endif
