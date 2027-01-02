// status_give.h: the body of both pm_status_fn (pm_status.h): what the video output does goes into what plays, a status box's newest picture into the caller's
// memory.
#pragma once
#include <cstddef>
#include <iterator>
#include "../../../platform/os/live_show.h"
#include "pm_status.h"

namespace pm {

inline constexpr size_t kLeastAsk = offsetof(pm_status_ask, hdr);   // pm_status_ask as first shipped
inline void TellOutput(live::Showing& live, const pm_status_ask& ask)   // what the video output does with the film
{
    static_assert(PM_STATUS_SCALER_NONE == int(Upscaler::Auto) && PM_STATUS_SCALER_RTX == int(Upscaler::Rtx) && PM_STATUS_SCALER_NIS == int(Upscaler::Nis) && PM_STATUS_SCALER_INTEL == int(Upscaler::IntelVsr));
    const auto has = [&](size_t field) { return ask.struct_size >= field + sizeof(int32_t); };
    const int hdr = has(offsetof(pm_status_ask, hdr)) ? ask.hdr : PM_STATUS_HDR_OFF;
    const int output = has(offsetof(pm_status_ask, output)) ? ask.output : PM_STATUS_OUTPUT_OURS;
    live.Output(hdr == PM_STATUS_HDR_ON, has(offsetof(pm_status_ask, scaler)) ? Upscaler(ask.scaler) : Upscaler::Auto,
                { settings::kTable[settings::kRow_sdrToHdr].key, hdr == PM_STATUS_HDR_NO_SCREEN ? "macScreen" : hdr == PM_STATUS_HDR_FAILED ? "failed" : "" }, output == PM_STATUS_OUTPUT_ANOTHER ? "output" : output == PM_STATUS_OUTPUT_BLIND ? "failed" : "");
}
inline int GiveStatus(live::Showing& live, const pm_status_ask& ask, pm_status_put_fn put, void* user)
{
    StatusBox& box = live.box;
    TellOutput(live, ask);
    if (ask.picture != PM_STATUS_AGAIN) box.Fed(Mono100ns(), ask.rate > 0 ? 1000.0 / ask.rate : 0.0, ask.picture == PM_STATUS_MADE);
    const StatusBox::Picture now = box.Get(unsigned(std::max(ask.width, 0)), unsigned(std::max(ask.height, 0)), OsdInk::Srgb);
    if (!now) return 0;
    const std::shared_ptr<const StatusPart> parts[] = { now->text, now->graphs };
    static_assert(std::size(parts) == PM_STATUS_PARTS);
    int n = 0;
    for (const auto& p : parts) {
        if (!p || p->canvas.w <= 0 || p->canvas.h <= 0) continue;
        const pm_status_part part{ p->canvas.x, p->canvas.y, p->canvas.w, p->canvas.h, p->serial };
        ptrdiff_t stride = 0;
        if (uint8_t* const to = put(user, n, &part, &stride)) OsdStraight(p->canvas, to, stride);
        ++n;
    }
    return n;
}

}  // namespace pm
