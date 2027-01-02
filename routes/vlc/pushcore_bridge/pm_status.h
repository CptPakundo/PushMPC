/* pm_status.h: the status text (platform/os/status_box.h) for VLC's module, in C. The module says what it knows of the picture it shows,
 * and of what the video output does with it, and gets the box in parts that never overlap: it hands out the memory for a part it does not have yet, and lays every part where it says.
 * pushcore's pictures: pm_pushcore.dll (pm_pc_status); every other engine's: the module itself (shown.h pm_shown_status). One C library's
 * memory never goes to the other: the parts are written into what `put` gives. status_give.h is the one body of both. */
#ifndef PM_STATUS_H
#define PM_STATUS_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { PM_STATUS_PARTS = 2 };                           /* the most parts of one box */
enum { PM_STATUS_AGAIN = -1, PM_STATUS_FILM = 0, PM_STATUS_MADE = 1 };
#define PM_STATUS_HDR "pushmpc-hdr"                     /* a number on the VLC instance, from PushMPC's own video output; not there = another output runs. ON: it shows an ordinary video in HDR.
                                                         * The others: the user switched that on, and it does not run: the Mac's screen shows no HDR, or it failed (logic/status/lack.h) */
enum { PM_STATUS_HDR_OFF = 0, PM_STATUS_HDR_ON = 1, PM_STATUS_HDR_NO_SCREEN = 2, PM_STATUS_HDR_FAILED = 3 };
#define PM_STATUS_SCALER "pushmpc-scaler"               /* ... and what enlarges the film there, the numbers of pm::Upscaler (status_give.h); an engine that enlarges it says so itself */
enum { PM_STATUS_SCALER_NONE = 0, PM_STATUS_SCALER_RTX = 1, PM_STATUS_SCALER_NIS = 3, PM_STATUS_SCALER_INTEL = 5 };
#define PM_STATUS_VISION "pushmpc-vision"               /* ... 1: the user switched Colour vision assist on and this output cannot draw it (OpenGL) */
enum { PM_STATUS_OUTPUT_OURS = 1, PM_STATUS_OUTPUT_ANOTHER = 2, PM_STATUS_OUTPUT_BLIND = 3 };   /* BLIND: ours, without the assist */
typedef struct pm_status_ask {
    uint32_t struct_size;
    int32_t width, height;                              /* the shown size: the box is made for it, pixel for pixel */
    int32_t picture;                                    /* the picture on its way out: PM_STATUS_AGAIN = none, or the one before once more */
    double rate;                                        /* pictures per second that are to come out, 0 = not known */
    int32_t hdr;                                        /* PM_STATUS_HDR; not in a shorter struct_size (an older module) */
    int32_t scaler;                                     /* PM_STATUS_SCALER; the same */
    int32_t output;                                     /* whose output shows the film (PM_STATUS_OUTPUT_*): ours where PM_STATUS_HDR is there, by PM_STATUS_VISION; the same */
} pm_status_ask;
typedef struct pm_status_part { int32_t x, y, w, h; uint64_t serial; } pm_status_part;   /* serial: another one for every painting of one module */
/* memory for part i, rows *stride bytes apart, R G B A with the colours at full strength; NULL: the caller has that serial, or no memory */
typedef uint8_t *(*pm_status_put_fn)(void *user, int i, const pm_status_part *part, ptrdiff_t *stride);
/* for every shown picture, on the player's thread (it only looks: the box is painted on a thread of its own). The number of parts, 0 = nothing
 * to show; -1 = none of this module's engines plays */
typedef int (*pm_status_fn)(const pm_status_ask *ask, pm_status_put_fn put, void *user);

#ifdef __cplusplus
}
#endif
#endif
