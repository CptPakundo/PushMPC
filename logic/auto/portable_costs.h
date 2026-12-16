// SPDX-License-Identifier: GPL-3.0-or-later
// A portable route's measured costs: one pair, one generated frame (portable_k.h PortableFactsFor; the engines' seeds hand them in)
#pragma once
namespace pm {
// a value a route already holds, or (a callable returning one) its calibration
struct PortableCosts { double pairMs = 0, genMs = 0; PortableCosts operator()() const { return *this; } };
}  // namespace pm
