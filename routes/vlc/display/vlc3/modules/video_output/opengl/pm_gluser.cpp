// SPDX-License-Identifier: GPL-3.0-or-later
// pm_gluser: the user's settings for PushMPC's OpenGL video outputs; see pm_gluser.h.
#include "pm_gluser.h"
#include "../../../../../../../logic/picture/colour_vision.h"
#include "../../../../../../../logic/settings/to_curve.h"          // CurveFor
#include "../../../../../../../platform/store/settings_watch.h"   // StoredWatch
#include "../../../../../pushcore_bridge/pm_status.h"

struct pm_gluser {
    pm::StoredWatch set{ pm::kRouteVlcGl };
};

pm_gluser *PM_GlUser(void) { return new pm_gluser; }
void PM_GlUserEnd(pm_gluser *u) { delete u; }
bool PM_GlUserLook(pm_gluser *u) { return u->set.Changed(); }
bool PM_GlUserEnlarges(const pm_gluser *u) { const pm::Settings &s = u->set.Last(); return s.enable && s.sharper != pm::kOff; }
bool PM_GlUserByHand(const pm_gluser *u) { return u->set.Last().sharper > pm::kOff; }
pm::vision::Wish PM_GlUserEyes(const pm_gluser *u) { return pm::vision::Asked(u->set.Last()); }
int PM_GlUserScreen(double times) { return times > 1.0 ? PM_SCREEN_UNKNOWN : PM_SCREEN_SDR; }
int PM_GlUserCurve(const pm_gluser *u, int screen, pm::hdr::SdrCurve *c)
{
    const pm::Settings &s = u->set.Last();
    if (!s.enable || screen == PM_SCREEN_NOT_YET) return PM_STATUS_HDR_OFF;
    pm::Display d; d.hdrRead = screen >= PM_SCREEN_SDR; d.hdr = screen == PM_SCREEN_HDR;
    const auto k = pm::CurveFor(s, pm::Source{}, d, 0, 0);   // the screen's light: not known here, but for the user's Peak brightness
    if (!k) return s.sdrToHdr == 1 && d.KnownSdr() ? PM_STATUS_HDR_NO_SCREEN : PM_STATUS_HDR_OFF;
    if (screen == PM_SCREEN_NO_WAY) return PM_STATUS_HDR_FAILED;
    *c = *k;
    return PM_STATUS_HDR_ON;
}
