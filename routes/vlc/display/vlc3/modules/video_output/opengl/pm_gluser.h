// SPDX-License-Identifier: GPL-3.0-or-later
// pm_gluser: what the user set in PushMPC, for its OpenGL video outputs (pushmpc_gl on Linux, pushmpc_macosx): the stored settings of the route vlc_gl
// (schema/settings.json). It belongs to one open output and has no thread: the output asks with each picture, and it reads every 2 seconds.
#ifndef PM_GLUSER_H
#define PM_GLUSER_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct pm_gluser pm_gluser;
pm_gluser *PM_GlUser(void);
void PM_GlUserEnd(pm_gluser *);
bool PM_GlUserLook(pm_gluser *);              /* true once after each change of a setting of this route */
bool PM_GlUserByHand(const pm_gluser *);      /* Upscaling is on by hand, not by Auto */
bool PM_GlUserEnlarges(const pm_gluser *);    /* false: Upscaling: Off, or PushMPC is off: VLC enlarges by itself, whatever its own option says */

/* what an output knows of the screen its window is on: nobody looked yet; it cannot show float pictures itself; nobody can tell: then Auto leaves the film alone and On is
 * taken at its word (logic/auto/decide.h); it shows no HDR; it does */
enum { PM_SCREEN_NOT_YET = -3, PM_SCREEN_NO_WAY = -2, PM_SCREEN_UNKNOWN = -1, PM_SCREEN_SDR = 0, PM_SCREEN_HDR = 1 };
/* that, of a screen that names how much brighter than white it gets. It is a ratio, not a light, and nobody has measured yet which Macs name one above 1: so such a
 * screen is one that nobody can judge. THE ONE WORD to change once somebody has seen a film in HDR there: PM_SCREEN_HDR, and Auto shows it too */
int PM_GlUserScreen(double times);

#ifdef __cplusplus
}
#include "../../../../../../../logic/hdr/sdr_curve.h"
namespace pm { namespace vision { struct Wish; } }   /* logic/picture/colour_vision.h */
/* Whether an ordinary film is shown in HDR on such a screen (PM_SCREEN_*): one of pm_status.h's PM_STATUS_HDR_*; with _ON c is the curve */
int PM_GlUserCurve(const pm_gluser *, int screen, pm::hdr::SdrCurve *c);
/* Colour vision assist as the user has it; Off while PushMPC is off */
pm::vision::Wish PM_GlUserEyes(const pm_gluser *);
#endif
#endif
