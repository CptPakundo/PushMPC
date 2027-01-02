// SPDX-License-Identifier: GPL-3.0-or-later
// pm_vision_d3d11: Colour vision assist in PushMPC's Direct3D 11 output for VLC; see pm_vision_d3d11.h.
#include "../../../../../../../logic/number.h"   // before VLC's headers, as every standard one: under MinGW they make snprintf a macro that <string> does not take
#include "../../../../../../../logic/picture/colour_vision.h"
#include "../../../../../../../logic/picture/out_yuv.h"
#include "../../../../../../../logic/settings/settings.h"
#include <string>
#include "pm_vision_d3d11.h"
#include "pm_hdr_d3d11.h"
#include "pm_sdr_curve_hlsli.h"       // generated from engine/shaders, as they are
#include "pm_light_hlsli.h"
#include "pm_colour_vision_hlsli.h"

struct pm_vision { pm::vision::Wish wish; std::string text; };

static pm::vision::Wish WishOf(const pm_watch *w) { return w ? pm::vision::Asked(PM_WatchSettings(w)) : pm::vision::Wish{}; }

const char *PM_VisionShader(pm_vision **kept, const pm_watch *w, video_transfer_func_t transfer, bool full_range)
{
    if (!*kept) *kept = new pm_vision;
    pm_vision &v = **kept;
    v.wish = WishOf(w);
    if (!v.wish.On()) return nullptr;
    const pm::Light how = transfer == TRANSFER_FUNC_SMPTE_ST2084 ? pm::Light::Pq : transfer == TRANSFER_FUNC_LINEAR ? pm::Light::Linear : pm::Light::Sdr;
    const pm::vision::Numbers n = pm::vision::NumbersOf(v.wish, how);
    const pm::YuvCodes codes = pm::CodesOf(full_range ? pm::YuvColour::kFull : pm::YuvColour::kLimited, 8);   // as shares of the whole: the same at every depth to a tenth of a step
    v.text = std::string(k_pm_light_hlsli) + k_pm_colour_vision_hlsli + "static const float4 kPmSeen[3] = { ";
    for (const auto &r : n.row) v.text += pm::Printed("float4(%.9g, %.9g, %.9g, %.9g)%s", r[0], r[1], r[2], r[3], &r == &n.row[2] ? " };\n" : ", ");
    v.text += pm::Printed("float3 PmVision(float3 c) { return SeenApart((c - %.9g) / %.9g, kPmSeen[0], kPmSeen[1], kPmSeen[2]) * %.9g + %.9g; }\n",
                          codes.black / codes.most, codes.luma / codes.most, codes.luma / codes.most, codes.black / codes.most);
    return v.text.c_str();
}
const char *PM_VisionLight(void) { return k_pm_sdr_curve_hlsli; }
bool PM_VisionNew(const pm_vision *v, const pm_watch *w) { return v && !(v->wish == WishOf(w)); }
void PM_VisionEnd(pm_vision *v) { delete v; }
