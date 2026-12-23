// status_give.h: the body of both pm_status_fn (pm_status.h): a status box's newest picture into the caller's memory.
#pragma once
#include <iterator>
#include "../../../platform/os/status_box.h"
#include "pm_status.h"

namespace pm {

inline int GiveStatus(StatusBox& box, const pm_status_ask& ask, pm_status_put_fn put, void* user)
{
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
