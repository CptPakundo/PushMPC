/*
 * pace.c: how many pictures per source frame, and the rates that was decided for.
 *
 * Licence: GPL-3.0-or-later.
 */
#include "adapter.h"

#define UNKNOWN_FPS 24           /* a stream that names no rate */
#define STEP_MAX 250000          /* us: a longer step between two pictures is a gap, not the rate */
#define RATE_TOLERANCE 0.05      /* a measured rate this close to the declared one changes nothing */

void PaceOpen(struct filter_sys_t *sys, int k, int k_open, int smoother, double fps, double hz, int fullscreen)
{
    sys->pace.k = k;
    sys->pace.k_open = k_open;
    sys->pace.fs = fullscreen;
    sys->pace.fs_smoother = smoother; sys->pace.fs_fps = fps; sys->pace.fs_hz = hz;
    sys->pace.nominal_dt = fps > 0 ? (mtime_t)(CLOCK_FREQ / fps) : CLOCK_FREQ / UNKNOWN_FPS;
}
int PaceK(const struct filter_sys_t *sys) { return sys->pace.k; }
bool PaceMakes(const struct filter_sys_t *sys) { return Eng(sys) ? sys->pace.k_open > 1 : sys->pace.k > 1; }
double PaceFps(const struct filter_sys_t *sys) { return sys->pace.fs_fps; }
bool PaceFixed(const struct filter_sys_t *sys) { return sys->pace.fs_smoother >= 2; }
mtime_t PaceInterval(const struct filter_sys_t *sys) { return sys->pace.nominal_dt; }
int64_t PaceTolerance(const struct filter_sys_t *sys)
{
    return (int64_t)sys->pace.nominal_dt * 10 / (2 * (sys->pace.k > 0 ? sys->pace.k : 1));
}
bool PaceFollows(const struct filter_sys_t *sys, mtime_t dt)
{
    return dt > 0 && dt <= 4 * sys->pace.nominal_dt && dt <= CLOCK_FREQ / 4;
}
int PaceDecide(struct filter_sys_t *sys, double fps, char *why, size_t n)
{
    WorkerIdle(sys, false);   /* it tells the film what came of its pictures, and may be in the engine that is decided on */
    return pm_engine_decide(Eng(sys), sys->pace.fs_smoother, fps, sys->pace.fs_hz, why, n);
}
int PaceClamp(const struct filter_sys_t *sys, int k)
{
    if (sys->pace.k_open < 2) return 1;   /* opened for grain removal alone */
    return k < 2 ? 2 : k > sys->pace.k_open ? sys->pace.k_open : k;
}
void PaceSet(struct filter_sys_t *sys, int k, double fps)
{
    sys->pace.k = k;
    sys->pace.fs_fps = fps;
    sys->pace.nominal_dt = (mtime_t)(CLOCK_FREQ / fps);
}
void PacePair(struct filter_sys_t *sys, int k) { sys->pace.k = k; }
void PaceNext(filter_t *f, struct filter_sys_t *sys, const picture_t *cur)
{
    if (!Eng(sys)) return;
    char why[256] = "";
    const int k = pm_engine_pair(Eng(sys), (int64_t)cur->date, !PrevWaiting(sys), var_InheritFloat(f, "rate"), why, sizeof(why));
    if (k > 0) sys->pace.k = k > 1 ? PaceClamp(sys, k) : 1;   /* 1: a late film that takes no added pictures */
    if (why[0]) msg_Info(f, "PushMPC: multiplier: %s", why);
}
/* the measured source rate (16 date steps, the median) */
void PaceMeasure(filter_t *f, struct filter_sys_t *sys, mtime_t date)
{
    if (sys->pace.rate_done || !Eng(sys)) return;
    if (sys->pace.rate_last > 0 && date > sys->pace.rate_last && date - sys->pace.rate_last < STEP_MAX) sys->pace.rate_steps[sys->pace.rate_n++] = date - sys->pace.rate_last;
    sys->pace.rate_last = date;
    if (sys->pace.rate_n == 16) {
        mtime_t v[16]; memcpy(v, sys->pace.rate_steps, sizeof(v));
        for (int a = 1; a < 16; a++) { mtime_t x = v[a]; int b = a - 1; while (b >= 0 && v[b] > x) { v[b + 1] = v[b]; b--; } v[b + 1] = x; }
        const double fps = 1e6 / (double)v[8];
        sys->pace.rate_done = 1; sys->pace.rate_fps = fps;
        if (sys->pace.fs_fps <= 0 || fabs(fps - sys->pace.fs_fps) / fps > RATE_TOLERANCE) {
            char why[256] = "";
            const int k = PaceClamp(sys, PaceDecide(sys, fps, why, sizeof(why)));
            msg_Info(f, "PushMPC: source rate measured from the picture dates %.3f fps (the format says %.3f): x%d (%s)", fps, sys->pace.fs_fps, k, why);
            sys->pace.fs_fps = fps; sys->pace.k = k;
        }
    }
}
void PaceAgain(filter_t *f, struct filter_sys_t *sys, const char *what)
{
    char why[256] = "";
    sys->pace.k = PaceClamp(sys, PaceDecide(sys, sys->pace.fs_fps, why, sizeof(why)));
    msg_Info(f, "PushMPC: %s: x%d (%s)", what, sys->pace.k, why);
}
/* a fullscreen toggle mid-file: var_Inherit reads the vout's live variable */
void PaceFullscreen(filter_t *f, struct filter_sys_t *sys)
{
    const int fs = var_InheritBool(f, "fullscreen") ? 1 : 0;
    if (fs != sys->pace.fs) {
        sys->pace.fs = fs;
        if (Eng(sys)) {
            pm_engine_set_fullscreen(Eng(sys), fs);
            PaceAgain(f, sys, fs ? "full screen" : "windowed");
        } else msg_Info(f, "PushMPC: %s; pushcore keeps x%d until the next file", fs ? "full screen" : "windowed", sys->pace.k);
    }
}
