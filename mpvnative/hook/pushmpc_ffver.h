/*
 * pushmpc_ffver.h: the FFmpeg release in libavutil's av_version_info() text, for the hook's log line (and a cross-check
 * against the build the layout probe picked). Never the decider: distros cherry-pick fixes under the old version text,
 * and git builds carry no release at all; the structural probe in pushmpc_hook_glue.c decides.
 *   "7.1.6", "n7.1.6"                 release 7.1.6                          -> PM_FFVER_RELEASE
 *   "7.1.6-0+deb13u1", "6.1.1-3ubuntu5" distro package of that release        -> PM_FFVER_RELEASE
 *   "n8.0.4-12-gabc1234"              git describe: commits after 8.0.4     -> PM_FFVER_AFTER
 *   "N-123-gdeadbeef", "", NULL, "git-..." no release                       -> PM_FFVER_UNKNOWN
 *   "7.1" -> 7.1.0. Header-only, no libc calls beyond <stddef.h>, so the unit test (test-ffver.c) needs nothing else.
 */
#ifndef PUSHMPC_FFVER_H
#define PUSHMPC_FFVER_H
#include <stddef.h>

enum { PM_FFVER_UNKNOWN = 0, PM_FFVER_RELEASE = 1, PM_FFVER_AFTER = 2 };

static inline int pm_ffver_digits(const char **p, int *v)
{
    int n = 0, d = 0;
    while (**p >= '0' && **p <= '9') {
        if (n > 99999)
            return 0;
        n = n * 10 + (**p - '0');
        (*p)++;
        d++;
    }
    *v = n;
    return d > 0;
}

/* parses s; sets *maj, *min, *mic (0 when unknown) and returns PM_FFVER_* */
static inline int pm_ffver_parse(const char *s, int *maj, int *min, int *mic)
{
    const char *p = s, *q;
    int a = 0, b = 0, c = 0, n = 0;
    *maj = *min = *mic = 0;
    if (!p)
        return PM_FFVER_UNKNOWN;
    if (*p == 'n')   /* git tag form: n7.1.6 (master's "N-..." has a capital N and no release) */
        p++;
    if (!pm_ffver_digits(&p, &a) || *p != '.')
        return PM_FFVER_UNKNOWN;
    p++;
    if (!pm_ffver_digits(&p, &b))
        return PM_FFVER_UNKNOWN;
    if (*p == '.') {
        p++;
        if (!pm_ffver_digits(&p, &c))
            return PM_FFVER_UNKNOWN;
    }
    if (*p >= '0' && *p <= '9')
        return PM_FFVER_UNKNOWN;
    *maj = a; *min = b; *mic = c;
    /* git describe: -<count>-g<hex> right after the release, and nothing after the hash (a distro revision such as
     * "-0+deb13u1" or "-3ubuntu5" never has "-g" + hex only) */
    if (*p == '-') {
        q = p + 1;
        if (pm_ffver_digits(&q, &n) && q[0] == '-' && q[1] == 'g') {
            const char *h = q + 2;
            int hex = 0;
            while ((*h >= '0' && *h <= '9') || (*h >= 'a' && *h <= 'f')) {
                h++;
                hex++;
            }
            if (hex >= 4 && (*h == '\0' || *h == '-'))   /* "-dirty" may follow */
                return n > 0 ? PM_FFVER_AFTER : PM_FFVER_RELEASE;
        }
    }
    return PM_FFVER_RELEASE;
}
#endif
