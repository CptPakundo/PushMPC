/* pm_comb.h: interlaced input for the VLC plugin, measured in the picture with the meter every PushMPC route uses
 * (pushmpc/content_detect.h CombMeter: field combing on moving areas of the native luma, 24 moving frames, half or more
 * combed = interlaced). C interface over the C++ meter (pm_comb.cpp). Licence: GPL-3.0-or-later. */
#ifndef PM_COMB_H
#define PM_COMB_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define PM_COMB_MEASURING 0
#define PM_COMB_PROGRESSIVE 1
#define PM_COMB_INTERLACED 2
#define PM_COMB_GIVE_UP 240   /* CombMeter::kGiveUp: frames without a verdict (a still, or doubled-ambiguous frames) count as progressive */
void *pm_comb_new(void);
/* one frame's luma (bps 1 or 2 bytes per sample; shift: what takes a sample to 8 bits); returns the verdict so far */
int pm_comb_push(void *c, const void *luma, ptrdiff_t stride_bytes, int width, int height, int bps, int shift);
void pm_comb_counts(void *c, int *measured, int *combed);
/* the field order judged so far: judged frames, of them top field first, bottom field first */
void pm_comb_order(void *c, int *judged, int *top, int *bottom);
/* line-doubled frames left unjudged for want of a flag (CombMeter::skippedDoubled; pm_comb_push gives the meter no flag:
 * VLC's b_progressive is false by default, picture_Reset; its avcodec decoder sets it from the frame's flag, other decoder
 * modules were not checked, so it cannot be told from a default here); PM_COMB_NEED or more at the give-up =
 * doubled-ambiguous, not a still */
#define PM_COMB_NEED 24   /* CombMeter::kNeed */
int pm_comb_skipped(void *c);
/* telecine (2:3 pulldown, pushmpc/cadence_detect.h), measured on the same frames: PM_CADENCE_*; phase: the first of the two
 * combed positions of the cycle of five (frame index % 5, counted from the first frame pushed); tff: the field order
 * measured; frames: the frames pushed so far (the next one has position frames % 5) */
#define PM_CADENCE_MEASURING 0
#define PM_CADENCE_NONE 1
#define PM_CADENCE_TELECINE 2
int pm_comb_cadence(void *c, int *measured, int *combed, int *phase, int *tff, int *frames);
void pm_comb_free(void *c);
/* after a seek a telecine verdict waits for its cycle's position again (pushmpc_vlc.c Flush). A measurement with no
 * evidence against telecine does not overturn it: the cadence's NONE at the give-up is forced even with 0 moving frames,
 * a share-rule NONE stops counting at its verdict (moving frames from 40, under 120), and telecine combs under half the
 * frames (comb PROGRESSIVE). Only a comb INTERLACED verdict, a new TELECINE verdict or 120 cadence moving frames without
 * the pattern decide at once; the prior is measured again at most PM_IL_PRIOR_REARMS times, then the give-up's verdict is
 * taken. prior: a telecine verdict is pending; rearms: measurements started again for it; v: the comb verdict; cad /
 * cad_measured: pm_comb_cadence's verdict and moving frames. Returns 1: keep the prior and measure again, 0: decide */
#define PM_IL_PRIOR_NEED 120
#define PM_IL_PRIOR_REARMS 3
static inline int pm_il_keep_prior(int prior, int rearms, int v, int cad, int cad_measured)
{
    return prior && rearms < PM_IL_PRIOR_REARMS && cad != PM_CADENCE_TELECINE && v != PM_COMB_INTERLACED && cad_measured < PM_IL_PRIOR_NEED;
}
#ifdef __cplusplus
}
#endif
#endif
