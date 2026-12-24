/*
 * held_frames.c: held frames (animation drawn on twos, threes, fours).
 *
 * Licence: GPL-3.0-or-later.
 */
#include "adapter.h"

void HeldSet(struct filter_sys_t *sys, bool on) { sys->held.dedup = on; }
bool HeldOn(const struct filter_sys_t *sys) { return sys->held.dedup; }
bool HeldReset(struct filter_sys_t *sys) { return Eng(sys) && sys->held.dedup_set && pm_engine_held_reset(Eng(sys)); }
void HeldRestart(struct filter_sys_t *sys, mtime_t date) { HeldReset(sys); sys->held.held_last = date; }

/* ---- held frames (animation drawn on twos, threes, fours; portable engines). A frame that repeats the last distinct
 * one (the engine's duplicate test) is dropped: it shows the same picture, so nothing changes on screen. The span and
 * the still are the one rule's (pm_engine_held_step: logic/picture Retimer): repeats wait for the next distinct frame,
 * whose pair then makes the whole held span: the last distinct frame, then k x span - 1 generated pictures dated evenly
 * up to the new frame (t = j / (k x span)). A run longer than the lookahead is a still: the last distinct frame goes out
 * at once, and from then on at the output rate (StillFill: k clones per source interval shown, as a moving picture
 * would have, so the frame rate stays constant and a still at the end of a file is shown for its whole length); when
 * the still ends only its last interval moves (the base becomes a clone dated at the last repeat). */
/* n clones of src dated evenly over [from, to) (the first at from), as one list; *count += n made */
static picture_t *StillFill(picture_t *src, mtime_t from, mtime_t to, int n, uint64_t *count)
{
    picture_t *head = NULL, *tail = NULL;
    if (!src || n < 1 || to <= from) n = src ? 1 : 0;
    for (int i = 0; i < n; i++) {
        picture_t *c = picture_Clone(src);
        if (!c) break;
        picture_CopyProperties(c, src);
        c->date = from + (to > from ? (to - from) * i / n : 0);
        c->b_force = false;
        c->p_next = NULL;
        if (tail) tail->p_next = c; else head = c;
        tail = c;
        (*count)++;
    }
    return head;
}
/* true: cur was a repeat and is consumed (*out: what to return, NULL or the still's picture). Else *span: the source
 * intervals from the waiting frame to cur, *contig: cur follows the last frame received (-1: dedup off, the caller decides) */
bool HeldStep(struct filter_sys_t *sys, picture_t *cur, picture_t *work, int *span, int *contig, picture_t **out)
{
    *span = 1; *contig = -1; *out = NULL;
    if (!sys->held.dedup || !Eng(sys) || PaceK(sys) < 2) return false;   /* no added pictures: a repeat is shown as it came */
    if (!sys->held.dedup_set) { pm_engine_set_dedup(Eng(sys), 1); sys->held.dedup_set = true; }
    picture_t *prev = PrevWaiting(sys);
    const mtime_t last = sys->held.held_last, dt = prev ? cur->date - last : 0;
    const bool contiguous = prev && PaceFollows(sys, dt);
    const int dup = EngineCheck(sys, work, contiguous);
    sys->held.held_last = cur->date;
    *contig = contiguous;
    int shown = 0;
    const int step = pm_engine_held_step(Eng(sys), dup && contiguous, !contiguous, span, &shown);
    if (step == PM_HELD_REPEAT || step == PM_HELD_STILL_START) {
        sys->held.repeats++;
        if (step == PM_HELD_STILL_START) sys->held.stills++;   /* the held span so far from the last drawing, then each repeat's interval */
        if (shown) *out = StillFill(prev, step == PM_HELD_STILL_START ? prev->date : last, cur->date, PaceK(sys) * shown, &sys->held.still_out);
        if (work != cur) picture_Release(work);
        picture_Release(cur);
        return true;
    }
    if (step == PM_HELD_STILL_END) {   /* only the still's last interval moves: the base is its last repeat */
        picture_t *c = picture_Clone(prev);
        if (c) { picture_CopyProperties(c, prev); c->date = last; c->p_next = NULL; picture_Release(PrevSwap(sys, c)); }
    }
    return false;
}

void HeldOpen(struct filter_sys_t *sys)
{
    if (!Eng(sys) || !sys->held.dedup) return;
    pm_engine_set_dedup(Eng(sys), 1); sys->held.dedup_set = true;
}

void HeldCloseRepeats(filter_t *f, struct filter_sys_t *sys)
{
    if (Eng(sys) && sys->held.dedup_set)
        msg_Info(f, "PushMPC: held frames: %" PRIu64 " repeats waited for the next drawing, %" PRIu64 " stills (%" PRIu64 " pictures at the output rate)", sys->held.repeats, sys->held.stills, sys->held.still_out);
}
