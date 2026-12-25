/*
 * pushmpc_hook.so: puts vf_pushmpc into an EXISTING mpv (distro mpv, libmpv players) without rebuilding it.
 * An mpv C plugin (cplugins: on by default in mpv's Linux and macOS builds), loaded with `script=<path>` in mpv.conf.
 *
 *  1. Reads the system's avfilter_version() and dlopen()s libpushmpc-avfilter-<maj>.<min>.<micro>.so next to it: the
 *     libavfilter of that FFmpeg branch with only vf_pushmpc and the parse2 glue (CI builds one per branch, 6.0 .. 9.1,
 *     x86_64 and aarch64), RTLD_LOCAL | RTLD_DEEPBIND, so its internal ff_* functions bind to themselves while
 *     libavutil (NEEDED by soname) binds to the copy mpv already loaded. The filter's code then runs on graph / link /
 *     frame structures the system libavfilter allocated: valid because both are the same branch (the version must
 *     match exactly; the system's libavutil must be the same major and at least the minor the copy was built with)
 *     AND the same private link layout: FFmpeg n7.1.6 / n6.1.7 / n5.1.11 moved link fields with no version bump, so
 *     every build of the version (libpushmpc-avfilter-<ver>.so, -<ver>-cfg.so) runs its own structural probe on the
 *     system libavfilter (avfilter_pushmpc_layout_ok, pushmpc_hook_glue.c) and only a build that matches is kept;
 *     none matching = the hook refuses with a log line instead of loading a mismatched build.
 *  2. Rebinds every loaded object's imports (GOT slots: JUMP_SLOT, GLOB_DAT, ABS64) of
 *       avfilter_get_by_name   -> our filter for "pushmpc" (mpv's direct `vf=pushmpc`, filters/f_lavfi.c);
 *       avfilter_graph_parse2  -> for strings naming pushmpc, the system's segment parser with our filter pre-created,
 *                                 then the system's apply (graph strings: `vf=lavfi=[...pushmpc...]`).
 *  3. Appends `@pushmpc:pushmpc` (options from script-opts pushmpc-vf=...; pushmpc-append=no skips it) to the vf
 *     chain before it enters its event loop (mpv starts playback only after every script has done so). It sets the
 *     filter again with the display's rate, for a 10-bit request of the engine, and when pushmpc-native.lua (loaded
 *     next to it by pushmpc-native.sh, pushmpc-owner=hook) has put a fix for interlaced / telecined input in front.
 * Linux x86_64 / aarch64 (ELF). macOS would need the same with Mach-O lazy / non-lazy symbol pointers (fishhook).
 */
#define _GNU_SOURCE 1
#include "../../../base/decimal.h"
#include "../../../base/env.h"   /* the one environment reader */
#include <dirent.h>
#include <dlfcn.h>
#include <elf.h>
#include <link.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#ifndef PUSHMPC_PRELOAD
#include <mpv/client.h>
#endif
#include "pushmpc_ffver.h"

typedef const void *(*get_by_name_fn)(const char *);
typedef unsigned (*version_fn)(void);
typedef int (*parse2_fn)(void *graph, const char *filters, void **inputs, void **outputs);

/* must match pushmpc_hook_glue.c */
typedef struct PushmpcSysApi {
    void *segment_parse, *segment_apply, *segment_free, *alloc_filter, *filter_free;
} PushmpcSysApi;
typedef int (*glue_parse2_fn)(void *graph, const char *filters, void **inputs, void **outputs, const PushmpcSysApi *api,
                              const void *pushmpc);

static get_by_name_fn g_real, g_priv;
static parse2_fn g_real_parse2;
static glue_parse2_fn g_glue_parse2;
static PushmpcSysApi g_api;
static const void *g_filter;
static int (*g_want_depth)(void);   /* the filter's depth request, read in-process (pushmpc_hook_glue.c) */
static void *g_priv_handle, *g_sys_handle;
static int g_patched_name, g_patched_parse;
static char g_log[2048];

static void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logf_(const char *fmt, ...)
{
    va_list ap;
    size_t n = strlen(g_log);
    va_start(ap, fmt);
    vsnprintf(g_log + n, sizeof(g_log) - n, fmt, ap);
    va_end(ap);
}

static const void *hook_get_by_name(const char *name)
{
    if (name && g_filter && !strcmp(name, "pushmpc"))
        return g_filter;
    return g_real ? g_real(name) : NULL;
}

static int hook_parse2(void *graph, const char *filters, void **inputs, void **outputs)
{
    if (filters && g_glue_parse2 && g_filter && strstr(filters, "pushmpc"))
        return g_glue_parse2(graph, filters, inputs, outputs, &g_api, g_filter);
    return g_real_parse2(graph, filters, inputs, outputs);
}

#if defined(__x86_64__)
#define R_JUMP_SLOT R_X86_64_JUMP_SLOT
#define R_GLOB_DAT  R_X86_64_GLOB_DAT
#define R_ABS64     R_X86_64_64
#elif defined(__aarch64__)
#define R_JUMP_SLOT R_AARCH64_JUMP_SLOT
#define R_GLOB_DAT  R_AARCH64_GLOB_DAT
#define R_ABS64     R_AARCH64_ABS64
#else
#error "pushmpc_hook: x86_64 and aarch64 only"
#endif

/* the page's protection now (/proc/self/maps), so a patched page gets back exactly what it had: forcing it read-only
 * would make a writable page (a non-RELRO .got.plt still taking lazy bindings, .data next to an ABS64 slot) fault on
 * the program's next write there */
/* the filter's options as mpv's filter parser reads them: "key=value:key=value". A value that holds '=' or ','
 * (extra=a=b: the engine's own key=value) is quoted, else mpv splits it there: [a=b] (mpv's bracket quoting), or
 * %<length>%value when it holds ']' itself. Values already quoted ([...] or %n%...) and plain ones are kept as written.
 * in / len: the options (no "@pushmpc:pushmpc=" prefix); out: the quoted options, cut at n - 1 bytes. */
static void quote_opts(char *out, size_t n, const char *in, size_t len)
{
    size_t k = 0, i = 0;
    if (!n)
        return;
    out[0] = 0;
    while (i < len) {
        size_t j = i, eq = (size_t)-1;
        int depth = 0;
        for (; j < len; ++j) {   /* one item: up to the next ':' outside brackets */
            const char c = in[j];
            if (c == '[')
                ++depth;
            else if (c == ']' && depth)
                --depth;
            else if (c == ':' && !depth)
                break;
            else if (c == '=' && !depth && eq == (size_t)-1)
                eq = j;
        }
        int w;
        const char *sep = i ? ":" : "";
        if (eq != (size_t)-1) {
            const char *v = in + eq + 1;
            const size_t vl = j - eq - 1;
            const int needs = vl && v[0] != '[' && v[0] != '%' && (memchr(v, '=', vl) || memchr(v, ',', vl));
            if (needs && memchr(v, ']', vl))
                w = snprintf(out + k, n - k, "%s%.*s%%%zu%%%.*s", sep, (int)(eq + 1 - i), in + i, vl, (int)vl, v);
            else if (needs)
                w = snprintf(out + k, n - k, "%s%.*s[%.*s]", sep, (int)(eq + 1 - i), in + i, (int)vl, v);
            else
                w = snprintf(out + k, n - k, "%s%.*s", sep, (int)(j - i), in + i);
        } else {
            w = snprintf(out + k, n - k, "%s%.*s", sep, (int)(j - i), in + i);
        }
        if (w < 0 || (size_t)w >= n - k)
            return;   /* cut: what fits stays */
        k += (size_t)w;
        i = j + 1;
    }
}

/* a hex number at *p, advancing it; no libc number parsing: with _GNU_SOURCE and glibc 2.38+ headers sscanf / strtol
   bind to __isoc23_* (GLIBC_2.38), which Snap's core22 (2.35) and Debian 12 (2.36) do not have (players run 45951788669) */
static unsigned long parse_hex(const char **p)
{
    unsigned long v = 0;
    for (;; ++*p) {
        const char c = **p;
        const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0)
            return v;
        v = v * 16 + (unsigned long)d;
    }
}

static int page_prot(uintptr_t addr)
{
    FILE *f = fopen("/proc/self/maps", "r");
    char line[512];
    int prot = -1;
    if (!f)
        return -1;
    while (fgets(line, sizeof(line), f)) {
        /* "lo-hi perms ..." */
        const char *p = line, *s = line;
        const unsigned long lo = parse_hex(&p);
        if (p == s || *p != '-')
            continue;
        s = ++p;
        const unsigned long hi = parse_hex(&p);
        if (p == s || *p != ' ' || !p[1] || !p[2] || !p[3])
            continue;
        const char *perm = p + 1;
        if (addr >= lo && addr < hi) {
            prot = (perm[0] == 'r' ? PROT_READ : 0) | (perm[1] == 'w' ? PROT_WRITE : 0) | (perm[2] == 'x' ? PROT_EXEC : 0);
            break;
        }
    }
    fclose(f);
    return prot;
}

static int patch_slot(void **slot, void *to)
{
    const long page = sysconf(_SC_PAGESIZE);
    uintptr_t start = (uintptr_t)slot & ~(uintptr_t)(page - 1);
    int prot;
    if (*slot == to)
        return 0;
    prot = page_prot(start);
    if (prot < 0)
        prot = PROT_READ;   /* no maps (cannot happen on Linux): RELRO pages are read-only */
    if (!(prot & PROT_WRITE) && mprotect((void *)start, (size_t)page, prot | PROT_READ | PROT_WRITE) != 0) {
        logf_("mprotect failed; ");
        return 0;
    }
    *slot = to;
    if (!(prot & PROT_WRITE))
        mprotect((void *)start, (size_t)page, prot);   /* as it was */
    return 1;
}

static void scan_relocs(ElfW(Addr) base, const ElfW(Rela) *rel, size_t size, const ElfW(Sym) *symtab, const char *strtab)
{
    size_t i;
    for (i = 0; rel && i < size / sizeof(ElfW(Rela)); i++) {
        const unsigned type = (unsigned)ELF64_R_TYPE(rel[i].r_info);
        const unsigned si = (unsigned)ELF64_R_SYM(rel[i].r_info);
        const char *sym;
        if (!si || (type != R_JUMP_SLOT && type != R_GLOB_DAT && type != R_ABS64))
            continue;
        sym = strtab + symtab[si].st_name;
        if (!strcmp(sym, "avfilter_get_by_name"))
            g_patched_name += patch_slot((void **)(base + rel[i].r_offset), (void *)hook_get_by_name);
        else if (g_glue_parse2 && !strcmp(sym, "avfilter_graph_parse2"))
            g_patched_parse += patch_slot((void **)(base + rel[i].r_offset), (void *)hook_parse2);
    }
}

static int each_object(struct dl_phdr_info *info, size_t size, void *data)
{
    const char *n = info->dlpi_name ? info->dlpi_name : "";
    const ElfW(Dyn) *dyn = NULL;
    const ElfW(Rela) *jmprel = NULL, *rela = NULL;
    size_t jmpsz = 0, relasz = 0;
    const ElfW(Sym) *symtab = NULL;
    const char *strtab = NULL;
    int i;
    (void)size; (void)data;
    /* never inside libavfilter itself (system or ours) or the hook */
    if (strstr(n, "libavfilter.so") || strstr(n, "libpushmpc-avfilter") || strstr(n, "pushmpc_hook"))
        return 0;
    for (i = 0; i < info->dlpi_phnum; i++)
        if (info->dlpi_phdr[i].p_type == PT_DYNAMIC)
            dyn = (const ElfW(Dyn) *)(info->dlpi_addr + info->dlpi_phdr[i].p_vaddr);
    if (!dyn)
        return 0;
    for (; dyn->d_tag != DT_NULL; dyn++) {
        switch (dyn->d_tag) {
        case DT_JMPREL:   jmprel = (const ElfW(Rela) *)dyn->d_un.d_ptr; break;
        case DT_PLTRELSZ: jmpsz = dyn->d_un.d_val; break;
        case DT_RELA:     rela = (const ElfW(Rela) *)dyn->d_un.d_ptr; break;
        case DT_RELASZ:   relasz = dyn->d_un.d_val; break;
        case DT_SYMTAB:   symtab = (const ElfW(Sym) *)dyn->d_un.d_ptr; break;
        case DT_STRTAB:   strtab = (const char *)dyn->d_un.d_ptr; break;
        }
    }
    if (!symtab || !strtab)
        return 0;
    /* glibc relocates these d_ptr entries in place for most objects; the vDSO is the exception (no imports anyway) */
    scan_relocs(info->dlpi_addr, jmprel, jmpsz, symtab, strtab);
    scan_relocs(info->dlpi_addr, rela, relasz, symtab, strtab);
    return 0;
}

/* the shipped builds next to the hook, for the log when none matches */
static void list_builds(const char *dir)
{
    DIR *d = opendir(dir[0] ? dir : ".");
    struct dirent *e;
    int n = 0;
    if (!d)
        return;
    logf_("shipped builds:");
    while ((e = readdir(d)))
        if (!strncmp(e->d_name, "libpushmpc-avfilter-", 20)) {
            logf_(" %s", e->d_name + 20);
            n++;
        }
    closedir(d);
    logf_(n ? "; " : " none; ");
}

/* a loaded library by its file-name stem ("libavfilter.so"), also when it sits in a private (RTLD_LOCAL) namespace:
 * python-mpv in the shims and Emby Theater's plugin dlopen libmpv locally, so dlsym(RTLD_DEFAULT) cannot see it */
struct pm_find { const char *stem; char path[1024]; };
static int find_one(struct dl_phdr_info *info, size_t size, void *data)
{
    struct pm_find *f = data;
    const char *n = info->dlpi_name ? info->dlpi_name : "";
    (void)size;
    if (!f->path[0] && strstr(n, f->stem) && !strstr(n, "libpushmpc-avfilter"))
        snprintf(f->path, sizeof(f->path), "%s", n);
    return 0;
}
static void *loaded_lib(const char *stem, const char *sym)
{
    struct pm_find f = { stem, "" };
    Dl_info di;
    void *s = dlsym(RTLD_DEFAULT, sym);
    if (s && dladdr(s, &di) && di.dli_fname && strstr(di.dli_fname, stem))
        return dlopen(di.dli_fname, RTLD_NOW | RTLD_NOLOAD);
    dl_iterate_phdr(find_one, &f);
    return f.path[0] ? dlopen(f.path, RTLD_NOW | RTLD_NOLOAD) : NULL;
}

/* must match pushmpc_hook_glue.c: the system libavfilter's public functions, for the build's layout probe */
typedef struct PushmpcProbeApi {
    void *get_by_name, *graph_alloc, *create_filter, *link, *graph_config, *graph_free;
} PushmpcProbeApi;
typedef int (*layout_ok_fn)(const PushmpcProbeApi *api);

/* one candidate build: 1 = kept (g_priv_handle, g_priv), 0 = not usable here (closed again; the log says why).
 * *opened counts the files that exist and load. The build's own probe decides (avfilter_pushmpc_layout_ok): the
 * libavfilter version alone cannot, FFmpeg n7.1.6 / n6.1.7 / n5.1.11 moved private link fields without a bump. */
static int try_build(const char *path, unsigned v, version_fn sys_avutil, const PushmpcProbeApi *probe, int *opened)
{
    const char *base = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
    void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL | RTLD_DEEPBIND);
    version_fn pv, pav;
    layout_ok_fn ok;
    int r;
    if (!h) {   /* a file found in the folder that does not load: say why (a missing file needs no line) */
        if (base != path)
            logf_("%s does not load (%s); ", base, dlerror());
        return 0;
    }
    (*opened)++;
    pv = (version_fn)dlsym(h, "avfilter_version");
    pav = (version_fn)dlsym(h, "avfilter_pushmpc_avutil_built");
    ok = (layout_ok_fn)dlsym(h, "avfilter_pushmpc_layout_ok");
    if (!pv || !dlsym(h, "avfilter_get_by_name")) {
        logf_("%s lacks libavfilter symbols; ", base);
        goto no;
    }
    if (pv() != v) {
        logf_("%s is libavfilter %u.%u.%u; ", base, pv() >> 16, (pv() >> 8) & 255, pv() & 255);
        goto no;
    }
    if (sys_avutil && pav) {
        const unsigned s = sys_avutil(), b = pav();
        if ((s >> 16) != (b >> 16) || ((s >> 8) & 255) < ((b >> 8) & 255)) {
            logf_("%s: libavutil %u.%u is older than the %u.%u it expects; ", base, s >> 16, (s >> 8) & 255, b >> 16,
                  (b >> 8) & 255);
            goto no;
        }
    }
    if (!ok) {   /* builds from before the probe: their layout cannot be checked, so they are never loaded */
        logf_("%s has no layout probe (an older build); ", base);
        goto no;
    }
    r = ok(probe);
    if (r != 1) {
        logf_(r == 0 ? "%s: its link layout is not this FFmpeg's; " : "%s: the layout probe could not run; ", base);
        goto no;
    }
    g_priv_handle = h;
    g_priv = (get_by_name_fn)dlsym(h, "avfilter_get_by_name");
    logf_("%s: link layout matches; ", base);
    return 1;
no:
    dlclose(h);
    return 0;
}

static int install(void)
{
    char dir[1024] = "", path[1200];
    Dl_info di;
    version_fn sys_ver, sys_avutil;
    const char *(*ff_text)(void);
    const char *env = pm_env("PUSHMPC_AVFILTER");
    PushmpcProbeApi probe;
    int found = 0, opened = 0;
    unsigned v;

#ifndef PUSHMPC_PRELOAD
    {   /* Plex: pushmpc_preload.so (LD_PRELOAD) already put the filter in; the hook only adds what it learns at play time */
        const char *pre = pm_env("LD_PRELOAD");
        if (pre && strstr(pre, "pushmpc_preload.so")) {
            logf_("the filter comes from pushmpc_preload.so (LD_PRELOAD); ");
            return 0;
        }
    }
#endif
    g_sys_handle = dlopen("libavfilter.so", RTLD_NOW | RTLD_NOLOAD);
    if (!g_sys_handle)
        g_sys_handle = loaded_lib("libavfilter.so", "avfilter_version");
    if (!g_sys_handle) { logf_("this mpv has no libavfilter loaded; "); return -1; }
    g_real = (get_by_name_fn)dlsym(g_sys_handle, "avfilter_get_by_name");
    g_real_parse2 = (parse2_fn)dlsym(g_sys_handle, "avfilter_graph_parse2");
    sys_ver = (version_fn)dlsym(g_sys_handle, "avfilter_version");
    {
        void *u = loaded_lib("libavutil.so", "avutil_version");
        sys_avutil = (version_fn)(u ? dlsym(u, "avutil_version") : dlsym(RTLD_DEFAULT, "avutil_version"));
        ff_text = (const char *(*)(void))(u ? dlsym(u, "av_version_info") : dlsym(RTLD_DEFAULT, "av_version_info"));
    }
    if (!g_real || !sys_ver) { logf_("missing libavfilter symbols; "); return -1; }
    v = sys_ver();

    if (dladdr((void *)install, &di) && di.dli_fname) {
        const char *slash = strrchr(di.dli_fname, '/');
        if (slash)
            snprintf(dir, sizeof(dir), "%.*s", (int)(slash - di.dli_fname + 1), di.dli_fname);
    }
    {   /* FFmpeg's release text, for the log only (pushmpc_ffver.h: distros keep the old text over cherry-picked fixes) */
        const char *t = ff_text ? ff_text() : NULL;
        int a, b, c;
        switch (pm_ffver_parse(t, &a, &b, &c)) {
        case PM_FFVER_RELEASE: logf_("FFmpeg %d.%d.%d (\"%.40s\"); ", a, b, c, t); break;
        case PM_FFVER_AFTER:   logf_("FFmpeg after %d.%d.%d (\"%.40s\"); ", a, b, c, t); break;
        default:               logf_("FFmpeg release unknown (\"%.40s\"); ", t ? t : "");
        }
    }
    probe.get_by_name = (void *)g_real;
    probe.graph_alloc = dlsym(g_sys_handle, "avfilter_graph_alloc");
    probe.create_filter = dlsym(g_sys_handle, "avfilter_graph_create_filter");
    probe.link = dlsym(g_sys_handle, "avfilter_link");
    probe.graph_config = dlsym(g_sys_handle, "avfilter_graph_config");
    probe.graph_free = dlsym(g_sys_handle, "avfilter_graph_free");
    if (env && *env) {
        snprintf(path, sizeof(path), "%s", env);
        found = try_build(path, v, sys_avutil, &probe, &opened);
    } else {
        /* every build of this libavfilter version, one per link layout: libpushmpc-avfilter-<v>.so, -<v>-<layout>.so */
        char want[64];
        const size_t wl = (size_t)snprintf(want, sizeof(want), "libpushmpc-avfilter-%u.%u.%u", v >> 16, (v >> 8) & 255, v & 255);
        DIR *d = dir[0] ? opendir(dir) : NULL;
        int pass;
        for (pass = 0; pass < 2 && !found; pass++) {   /* the plain name first, then the layout variants */
            struct dirent *e;
            if (!d) {   /* no folder known: the loader's search path, the names build-hook.sh gives */
                snprintf(path, sizeof(path), pass ? "%s-cfg.so" : "%s.so", want);
                found = try_build(path, v, sys_avutil, &probe, &opened);
                continue;
            }
            rewinddir(d);
            while (!found && (e = readdir(d))) {
                const size_t nl = strlen(e->d_name);
                if (strncmp(e->d_name, want, wl) || nl < wl + 3 || strcmp(e->d_name + nl - 3, ".so"))
                    continue;
                if (pass ? e->d_name[wl] != '-' : strcmp(e->d_name + wl, ".so"))
                    continue;
                snprintf(path, sizeof(path), "%s%s", dir, e->d_name);
                found = try_build(path, v, sys_avutil, &probe, &opened);
            }
        }
        if (d)
            closedir(d);
    }
    if (!found) {
        if (!opened)   /* the phrase pushmpc-apps-linux.sh looks for */
            logf_("no build for this mpv's libavfilter %u.%u.%u; ", v >> 16, (v >> 8) & 255, v & 255);
        else
            logf_("none of the %d build(s) for libavfilter %u.%u.%u matches this FFmpeg's link layout: not loading a "
                  "mismatched build; ", opened, v >> 16, (v >> 8) & 255, v & 255);
        list_builds(dir);
        return -1;
    }
    g_filter = g_priv("pushmpc");
    if (!g_filter) { logf_("%s has no pushmpc filter; ", path); return -1; }
    /* graph strings: the system's public segment API, driven by the glue */
    g_glue_parse2 = (glue_parse2_fn)dlsym(g_priv_handle, "avfilter_pushmpc_parse2");
    g_want_depth = (int (*)(void))dlsym(g_priv_handle, "avfilter_pushmpc_want_depth");   /* older builds: none */
    g_api.segment_parse = dlsym(g_sys_handle, "avfilter_graph_segment_parse");
    g_api.segment_apply = dlsym(g_sys_handle, "avfilter_graph_segment_apply");
    g_api.segment_free = dlsym(g_sys_handle, "avfilter_graph_segment_free");
    g_api.alloc_filter = dlsym(g_sys_handle, "avfilter_graph_alloc_filter");
    g_api.filter_free = dlsym(g_sys_handle, "avfilter_free");
    if ((v >> 16) < 9)   /* FFmpeg 5.x: no segment API, graph strings stay unhooked */
        g_glue_parse2 = NULL;
    if (!g_real_parse2 || !g_api.segment_parse || !g_api.segment_apply || !g_api.segment_free || !g_api.alloc_filter ||
        !g_api.filter_free)
        g_glue_parse2 = NULL;
#ifdef PUSHMPC_PRELOAD
    g_glue_parse2 = NULL;   /* the preload interposes avfilter_get_by_name only */
    logf_("libavfilter %u.%u.%u, %s; avfilter_get_by_name interposed (LD_PRELOAD); ", v >> 16, (v >> 8) & 255, v & 255,
          strrchr(path, '/') ? strrchr(path, '/') + 1 : path);
    return 0;
#else
    dl_iterate_phdr(each_object, NULL);
    logf_("libavfilter %u.%u.%u, %s; rebound avfilter_get_by_name x%d, avfilter_graph_parse2 x%d%s; ", v >> 16,
          (v >> 8) & 255, v & 255, strrchr(path, '/') ? strrchr(path, '/') + 1 : path, g_patched_name, g_patched_parse,
          g_glue_parse2 ? "" : " (graph strings: unavailable)");
    return g_patched_name > 0 ? 0 : -1;
#endif
}

#ifdef PUSHMPC_PRELOAD
#include <pthread.h>
static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static void preload_init(void)
{
    if (install() == 0) fprintf(stderr, "[pushmpc_preload] %s\n", g_log);
    else fprintf(stderr, "[pushmpc_preload] not active: %s\n", g_log);
    if (!g_real) g_real = (get_by_name_fn)dlsym(RTLD_NEXT, "avfilter_get_by_name");   /* never break the program */
}
/* LD_PRELOAD: this definition comes before libavfilter's in the global scope, so libmpv's calls land here */
__attribute__((visibility("default"))) const void *avfilter_get_by_name(const char *name)
{
    pthread_once(&g_once, preload_init);
    return hook_get_by_name(name);
}

/* PUSHMPC_PRELOAD_VF=auto|<vf_pushmpc options>: for libmpv programs that read no mpv.conf (Stremio, Jellyfin Desktop
 * Flatpaks): mpv_initialize is interposed too; after the real one the filter is appended ("vf append"), and a client of
 * the program's own mpv core puts it back whenever the program replaces the vf list (Stremio does on display changes).
 * Programs that dlopen libmpv privately and call it through dlsym on that handle bypass this (they use mpv.conf). */
typedef struct { int event_id; int error; uint64_t reply_userdata; void *data; } pm_event;
typedef int (*pm_init_fn)(void *);
typedef int (*pm_cmd_fn)(void *, const char **);
typedef void *(*pm_client_fn)(void *, const char *);
typedef int (*pm_observe_fn)(void *, uint64_t, const char *, int);
typedef pm_event *(*pm_wait_fn)(void *, double);
typedef char *(*pm_getstr_fn)(void *, const char *);
typedef void (*pm_free_fn)(void *);
static pm_cmd_fn pm_cmd;
static pm_getstr_fn pm_getstr;
static pm_free_fn pm_free, pm_destroy;
static pm_wait_fn pm_wait;
static char g_vfarg[1024];

static int vf_has_ours(void *h)
{
    char *v = pm_getstr(h, "vf");
    const int has = v && strstr(v, "@pushmpc") != NULL;
    if (v) pm_free(v);
    return has;
}
static void vf_add(void *h, const char *why)
{
    const char *args[] = { "vf", "append", g_vfarg, NULL };
    const int r = pm_cmd(h, args);
    fprintf(stderr, "[pushmpc_preload] vf append %s (%s) -> %d\n", g_vfarg, why, r);
}
static void *vf_watch(void *client)
{
    int again = 0;
    for (;;) {
        pm_event *ev = pm_wait(client, -1);
        if (ev->event_id == 1)   /* MPV_EVENT_SHUTDOWN */
            break;
        if (ev->event_id == 22 && !vf_has_ours(client) && again++ < 200)   /* MPV_EVENT_PROPERTY_CHANGE "vf" */
            vf_add(client, "the program replaced the filter list");
    }
    pm_destroy(client);
    return NULL;
}
__attribute__((visibility("default"))) int mpv_initialize(void *h)
{
    static pm_init_fn real;
    const char *opt = pm_env("PUSHMPC_PRELOAD_VF");
    int r;
    if (!real)
        real = (pm_init_fn)dlsym(RTLD_NEXT, "mpv_initialize");
    if (!real)
        return -1;
    r = real(h);
    if (r < 0 || !opt || !*opt || !strcmp(opt, "no"))
        return r;
    pthread_once(&g_once, preload_init);
    pm_cmd = (pm_cmd_fn)dlsym(RTLD_NEXT, "mpv_command");
    pm_getstr = (pm_getstr_fn)dlsym(RTLD_NEXT, "mpv_get_property_string");
    pm_free = (pm_free_fn)dlsym(RTLD_NEXT, "mpv_free");
    pm_destroy = (pm_free_fn)dlsym(RTLD_NEXT, "mpv_destroy");
    pm_wait = (pm_wait_fn)dlsym(RTLD_NEXT, "mpv_wait_event");
    if (!g_filter || !pm_cmd || !pm_getstr || !pm_free || !pm_destroy || !pm_wait)
        return r;
    if (!strcmp(opt, "auto") || !strcmp(opt, "yes"))
        snprintf(g_vfarg, sizeof(g_vfarg), "@pushmpc:pushmpc");
    else {
        char q[sizeof(g_vfarg)];
        quote_opts(q, sizeof(q), opt, strlen(opt));
        snprintf(g_vfarg, sizeof(g_vfarg), "@pushmpc:pushmpc=%s", q);
    }
    if (!vf_has_ours(h))
        vf_add(h, "after mpv_initialize");
    {
        pm_client_fn mk = (pm_client_fn)dlsym(RTLD_NEXT, "mpv_create_client");
        pm_observe_fn obs = (pm_observe_fn)dlsym(RTLD_NEXT, "mpv_observe_property");
        void *c = mk ? mk(h, "pushmpc") : NULL;
        pthread_t t;
        if (c && obs && obs(c, 1, "vf", 0) >= 0 && pthread_create(&t, NULL, vf_watch, c) == 0)
            pthread_detach(t);
        else if (c)
            pm_destroy(c);
    }
    return r;
}
#else
/* The hook calls libmpv only through these pointers and references no mpv_* symbol, so it also loads where libmpv sits
 * in a private namespace (python-mpv in the shims, Emby Theater's plugin: dlopen RTLD_LOCAL). mpv 0.36+ fills them
 * right after loading a C plugin (the MPV_CPLUGIN_DYNAMIC_SYM protocol: it writes &mpv_xxx into pfn_mpv_xxx); older
 * mpv: the global namespace. */
#define PM_SYM(ret, name, args) __attribute__((visibility("default"))) ret (*pfn_##name) args = NULL;
PM_SYM(char *, mpv_get_property_string, (mpv_handle *, const char *))
PM_SYM(void, mpv_free, (void *))
PM_SYM(int, mpv_command, (mpv_handle *, const char **))
PM_SYM(const char *, mpv_error_string, (int))
PM_SYM(mpv_event *, mpv_wait_event, (mpv_handle *, double))
PM_SYM(int, mpv_observe_property, (mpv_handle *, uint64_t, const char *, mpv_format))
#define PM_RESOLVE(name) do { if (!pfn_##name) pfn_##name = (__typeof__(pfn_##name))dlsym(RTLD_DEFAULT, #name); } while (0)

/* the filter's options with what the hook learned at play time: the display's refresh rate (Auto aims at its multiple;
 * without it the engines take x2), source_depth=8 when the stream is converted to 10 bits for the engine, and
 * extra=[deinterlaced=1] when mpv's double-rate deinterlacer runs in front (pushmpc-native.lua: a fixed Smoother keeps
 * the output rate it asks for; not when the user's options set extra= themselves, as the script's own rule) */
static void with_extras(char *out, size_t n, const char *base, double fps, int depth8, int deint)
{
    const char *eq = strchr(base, '=');   /* "@pushmpc:pushmpc" or "@pushmpc:pushmpc=opts" */
    char hz[32];
    int k = snprintf(out, n, "%s", base);
    pm_decimal_text(hz, sizeof(hz), 3, fps);
    if (fps > 0 && k > 0 && (size_t)k < n)
        k += snprintf(out + k, n - (size_t)k, "%sdisplay_fps=%s", eq ? ":" : "=", hz), eq = "=";
    if (depth8 && k > 0 && (size_t)k < n)
        k += snprintf(out + k, n - (size_t)k, "%ssource_depth=8", eq ? ":" : "="), eq = "=";
    if (deint && !strstr(base, "extra=") && k > 0 && (size_t)k < n)
        snprintf(out + k, n - (size_t)k, "%sextra=[deinterlaced=1]", eq ? ":" : "=");
}

/* the engine's request for a deeper stream: read in-process from the hook's own copy of the filter (the private
 * libavfilter we dlopen()ed; vf_pushmpc sets it when it opens an engine). Not through mpv's vf-metadata property:
 * reading that from this thread crashed mpv 0.37 (Ubuntu 24.04) with SIGSEGV inside mpv_get_property_string, also
 * after playback had restarted (release run 45948184492). A private build without the getter: no request. */
static int wanted_depth(void)
{
    return g_want_depth ? g_want_depth() : 0;
}

int mpv_open_cplugin(mpv_handle *h)
{
    char *opts;
    char cmd[2048] = "@pushmpc:pushmpc", cur[2200];
    int append = 1, own_fps = 0, own_depth = 0, depth8 = 0, checks = 0, deint = 0, say = 0;
    double applied = 0, speed = 1, said = 0;   /* said: the playing speed the filter was told */
    int ok;
    PM_RESOLVE(mpv_get_property_string); PM_RESOLVE(mpv_free); PM_RESOLVE(mpv_command); PM_RESOLVE(mpv_error_string);
    PM_RESOLVE(mpv_wait_event); PM_RESOLVE(mpv_observe_property);
    if (!pfn_mpv_get_property_string || !pfn_mpv_free || !pfn_mpv_command || !pfn_mpv_error_string || !pfn_mpv_wait_event || !pfn_mpv_observe_property) {
        fprintf(stderr, "[pushmpc_hook] not active: this libmpv gives C plugins no client API (mpv older than 0.36 in a private namespace)\n");
        return -1;
    }
    opts = pfn_mpv_get_property_string(h, "script-opts");
    ok = install() == 0;
    if (opts) {   /* script-opts=pushmpc-vf=smoother=4:display_fps=144 -> the filter's options */
        const char *p = strstr(opts, "pushmpc-vf=");
        if (p) {
            const char *e = strchr(p, ',');
            char q[sizeof(cmd)];
            p += strlen("pushmpc-vf=");
            quote_opts(q, sizeof(q), p, e ? (size_t)(e - p) : strlen(p));   /* extra=a=b -> extra=[a=b] */
            snprintf(cmd, sizeof(cmd), "@pushmpc:pushmpc=%s", q);
        }
        if (strstr(opts, "pushmpc-append=no"))
            append = 0;
        if (strstr(opts, "pushmpc-display=no"))
            own_fps = 1;
        if (strstr(opts, "pushmpc-depth=no"))
            own_depth = 1;
        pfn_mpv_free(opts);
    }
    if (strstr(cmd, "display_fps="))
        own_fps = 1;
    if (strstr(cmd, "source_depth="))
        own_depth = 1;
    if (ok && append) {   /* another copy of the hook (a second mpv.conf block) may have added it already */
        char *vf = pfn_mpv_get_property_string(h, "vf");
        if (vf && strstr(vf, "@pushmpc"))
            append = 0;
        if (vf)
            pfn_mpv_free(vf);
    }
    if (ok && append) {
        const char *args[] = { "vf", "append", cmd, NULL };
        const int r = pfn_mpv_command(h, args);
        fprintf(stderr, "[pushmpc_hook] %svf append %s -> %s\n", g_log, cmd, pfn_mpv_error_string(r));
        /* the display's rate is known once the video output runs: then the filter is set again with it (one rebuild) */
        if (!own_fps)
            pfn_mpv_observe_property(h, 1, "display-fps", MPV_FORMAT_DOUBLE);
        pfn_mpv_observe_property(h, 2, "speed", MPV_FORMAT_DOUBLE);
    } else if (ok) {
        fprintf(stderr, "[pushmpc_hook] %s(no vf append)\n", g_log);
    } else {
        fprintf(stderr, "[pushmpc_hook] not active: %s\n", g_log);
    }
    for (;;) {
        /* while a request of the engine may be on its way (after a start or a seek), look every half second */
        mpv_event *ev = pfn_mpv_wait_event(h, checks > 0 ? 0.5 : -1);
        double fps = applied;
        int want = depth8, wdeint = deint, change = 0;
        const char *why = "";
        if (ev->event_id == MPV_EVENT_SHUTDOWN)
            break;
        if (!ok || !append)
            continue;
        if (ev->event_id == MPV_EVENT_PROPERTY_CHANGE && ev->reply_userdata == 1) {
            const mpv_event_property *pr = ev->data;
            const double f = pr && pr->format == MPV_FORMAT_DOUBLE && pr->data ? *(const double *)pr->data : 0;
            if (f > 1 && (applied <= 0 || f - applied > 0.5 || applied - f > 0.5)) {
                fps = f;
                change = 1;
            }
        }
        if (ev->event_id == MPV_EVENT_PROPERTY_CHANGE && ev->reply_userdata == 2) {
            const mpv_event_property *pr = ev->data;
            if (pr && pr->format == MPV_FORMAT_DOUBLE && pr->data)
                speed = *(const double *)pr->data;
        }
        /* how fast the film plays: the running filter takes it (its command "set"), and a filter mpv makes again at a seek finds it there (say, pmeng.h).
         * Refused while no picture has gone through it yet: said again when playback has started */
        if (speed != said && (ev->event_id == MPV_EVENT_PLAYBACK_RESTART || (said > 0 && ev->event_id == MPV_EVENT_PROPERTY_CHANGE))) {
            char words[80], num[32];
            const char *set[] = { "vf-command", "pushmpc", "set", words, "pushmpc", NULL };
            pm_decimal_text(num, sizeof(num), 4, speed);
            snprintf(words, sizeof(words), "speed=%s|say=%d", num, say + 1);
            if (pfn_mpv_command(h, set) >= 0) {
                said = speed;
                say++;
            }
        }
        /* pushmpc-native.lua put the fix for interlaced / telecined input in front of the filter (script-message
         * pushmpc-fixed deinterlaced|ivtc): the filter added again behind it, so a new instance measures whole frames;
         * deinterlaced: mpv's double-rate deinterlacer, extra=[deinterlaced=1] on every rebuild of this file */
        if (ev->event_id == MPV_EVENT_CLIENT_MESSAGE) {
            const mpv_event_client_message *m = ev->data;
            if (m && m->num_args >= 2 && !strcmp(m->args[0], "pushmpc-fixed")) {
                wdeint = !strcmp(m->args[1], "deinterlaced");
                change = 1;
                why = wdeint ? "; behind mpv's deinterlacer (the fix in front)" : "; behind field matching and decimation (the fix in front)";
            }
        }
        if (ev->event_id == MPV_EVENT_START_FILE && deint) {   /* a new file: measured again, no fix in front yet */
            wdeint = 0;
            change = 1;
        }
        if (!own_depth) {
            if (ev->event_id == MPV_EVENT_START_FILE && depth8) {
                want = 0;   /* a new file: its own depth; the engine asks again when it needs it */
                change = 1;
            }
            /* only once frames have gone through the filter (playback restarted): the new stream's engine is open */
            if (ev->event_id == MPV_EVENT_PLAYBACK_RESTART)
                checks = 12;
            else if (ev->event_id == MPV_EVENT_NONE && checks > 0)
                checks--;
            if (checks > 0 && !depth8 && wanted_depth() == 10) {
                want = 1;
                change = 1;
                checks = 0;
            }
        }
        if (change) {
            /* RTX Video HDR on an 8-bit stream in host memory: the stream converted to 10 bits ahead of the filter
               (the filter itself cannot change the CPU format it negotiated) */
            const char *rm[] = { "vf", "remove", "@pushmpc", NULL };
            const char *rmfmt[] = { "vf", "remove", "@pushmpcdepth", NULL };
            const char *addfmt[] = { "vf", "append", "@pushmpcdepth:lavfi=[format=yuv420p10le]", NULL };
            const char *add[] = { "vf", "append", cur, NULL };
            int r;
            with_extras(cur, sizeof(cur), cmd, fps > 1 ? fps : 0, want, wdeint);
            pfn_mpv_command(h, rm);
            if (want != depth8) {
                if (want)
                    pfn_mpv_command(h, addfmt);
                else
                    pfn_mpv_command(h, rmfmt);
            }
            r = pfn_mpv_command(h, add);
            applied = fps;
            depth8 = want;
            deint = wdeint;
            fprintf(stderr, "[pushmpc_hook] set up again (display %.3f Hz%s%s): vf append %s -> %s\n", applied,
                    depth8 ? "; 10-bit stream for the engine" : "", why, cur, pfn_mpv_error_string(r));
        }
    }
    return 0;
}
#endif
