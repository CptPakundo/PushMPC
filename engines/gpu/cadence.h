// SPDX-License-Identifier: GPL-3.0-or-later
// pushmpc.Enhance, portable GPU engine: what every output frame shows, with duplicate removal (Dedup). The placement by
// output index is the one held-frame module's (logic/picture/HeldPlacement.h, on the span / still rule Retimer::Next).
#pragma once
#include "../../logic/picture/HeldPlacement.h"

namespace pmvs::gpu {
using Shot = pushmpc::held::Shot;
using Settled = pushmpc::held::Settled;
using Cadence = pushmpc::held::Placement;
} // namespace pmvs::gpu
