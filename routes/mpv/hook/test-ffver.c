/* test-ffver.c: unit test of pushmpc_ffver.h (the FFmpeg release in av_version_info() text). build-hook-c.sh compiles and
 * runs it; any miss fails the build. */
#include <stdio.h>
#include "pushmpc_ffver.h"

static const struct { const char *s; int kind, maj, min, mic; } cases[] = {
    { "7.1.6",                    PM_FFVER_RELEASE, 7, 1, 6 },
    { "n7.1.6",                   PM_FFVER_RELEASE, 7, 1, 6 },
    { "7.1.6-0+deb13u1",          PM_FFVER_RELEASE, 7, 1, 6 },   /* Debian 13; the -0 is a package revision, not a git count */
    { "5.1.8-0+deb12u1",          PM_FFVER_RELEASE, 5, 1, 8 },   /* Debian 12 */
    { "6.1.1-3ubuntu5",           PM_FFVER_RELEASE, 6, 1, 1 },   /* Ubuntu 24.04 */
    { "4.4.2-0ubuntu0.22.04.1",   PM_FFVER_RELEASE, 4, 4, 2 },
    { "n7.1.1",                   PM_FFVER_RELEASE, 7, 1, 1 },   /* Arch */
    { "7.1.2-static",             PM_FFVER_RELEASE, 7, 1, 2 },
    { "n8.0.4-12-gabc1234",       PM_FFVER_AFTER,   8, 0, 4 },   /* git describe: 12 commits after n8.0.4 */
    { "n8.0.4-12-gabc1234-dirty", PM_FFVER_AFTER,   8, 0, 4 },
    { "n9.1-0-g74e4393595",       PM_FFVER_RELEASE, 9, 1, 0 },   /* git describe exactly on the tag */
    { "7.1-1-gdeadbeef",          PM_FFVER_AFTER,   7, 1, 0 },
    { "N-123-gdeadbeef",          PM_FFVER_UNKNOWN, 0, 0, 0 },   /* master snapshot: no release */
    { "git-2024-01-01-abcdef",    PM_FFVER_UNKNOWN, 0, 0, 0 },
    { "7.1",                      PM_FFVER_RELEASE, 7, 1, 0 },
    { "7.1.60",                   PM_FFVER_RELEASE, 7, 1, 60 },  /* never read as 7.1.6 */
    { "7",                        PM_FFVER_UNKNOWN, 0, 0, 0 },
    { "7.",                       PM_FFVER_UNKNOWN, 0, 0, 0 },
    { "7.1.",                     PM_FFVER_UNKNOWN, 0, 0, 0 },
    { "nightly",                  PM_FFVER_UNKNOWN, 0, 0, 0 },
    { "99999999999.1.1",          PM_FFVER_UNKNOWN, 0, 0, 0 },   /* no overflow */
    { "",                         PM_FFVER_UNKNOWN, 0, 0, 0 },
    { NULL,                       PM_FFVER_UNKNOWN, 0, 0, 0 },
};

int main(void)
{
    size_t i, bad = 0, n = sizeof(cases) / sizeof(cases[0]);
    for (i = 0; i < n; i++) {
        int a, b, c, k = pm_ffver_parse(cases[i].s, &a, &b, &c);
        if (k != cases[i].kind || a != cases[i].maj || b != cases[i].min || c != cases[i].mic) {
            printf("FAIL \"%s\": got kind %d %d.%d.%d, want kind %d %d.%d.%d\n", cases[i].s ? cases[i].s : "(null)", k, a, b, c,
                   cases[i].kind, cases[i].maj, cases[i].min, cases[i].mic);
            bad++;
        }
    }
    printf("test-ffver: %zu of %zu cases pass\n", n - bad, n);
    return bad ? 1 : 0;
}
