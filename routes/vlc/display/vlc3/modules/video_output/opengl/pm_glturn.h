// SPDX-License-Identifier: GPL-3.0-or-later
// pm_glturn: the thread that draws a film and the one that moves its window take an OpenGL context in turns (pushmpc_macosx). The context's own lock is not fair: a drawing thread that has no pause between two
// drawings, as on a Mac whose OpenGL runs on the processor, takes it again before the window's thread has woken up, and the window stands still. So the drawing thread asks here first.
// A window that moves takes the context several times for a step, and one step comes behind the other; where it had to wait for a drawing the context is left to it between them, and our steps that take long
// are left out until it has come to rest (PM_GlTurnMoves). Where drawings are short nothing changes.
#ifndef PM_GLTURN_H
#define PM_GLTURN_H

#include <vlc_common.h>

#ifdef __cplusplus
extern "C" {
#endif

/* a window that had to wait for a drawing has its turn for so long after it gave the context back: two steps of VLC's window, which makes 30 a second (its Windows.m). One that stays away longer gives it up */
#define PM_GL_TURN_STEP (CLOCK_FREQ / 15)

typedef struct pm_glturn pm_glturn;
pm_glturn *PM_GlTurn(void);
void PM_GlTurnEnd(pm_glturn *);
/* the window's thread: before it takes the context, when it has it (how long it waited), and when it has given it back. It never waits in here. NULL: a view that is just being made */
void PM_GlTurnAsk(pm_glturn *);
mtime_t PM_GlTurnTook(pm_glturn *);
void PM_GlTurnGave(pm_glturn *);
/* the drawing thread, before it takes the context and with no other lock: lets the window go first, for a quarter of a second at most, and no second time for one that does not come */
void PM_GlTurnLet(pm_glturn *);
/* the window moves, and has had to wait for a drawing since it began: whether or not its size is another one already */
bool PM_GlTurnMoves(pm_glturn *);

#ifdef __cplusplus
}
#endif
#endif
