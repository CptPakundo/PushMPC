// SPDX-License-Identifier: GPL-3.0-or-later
// pushmpc.Enhance, portable GPU engine: what every output frame shows, with duplicate removal (Dedup). The placement by
// output index is the one held-frame module's (logic/picture/HeldPlacement.h, on the span / still rule Retimer::Next).
#pragma once
#include <map>
#include "../../logic/picture/HeldPlacement.h"

namespace pmvs::gpu {
using Shot = pushmpc::held::Shot;
using Settled = pushmpc::held::Settled;
using Cadence = pushmpc::held::Placement;

// The slots of repeats whose grain was taken out: Dedup makes no pair of them, but while the film stands still each is shown as itself, and then
// without its grain as the pictures around it. Every route keeps them until no output can show them
class Repeats {
public:
    void Keep(int64_t s, int slot) { m_of[s] = slot; }
    int At(int64_t s) const { const auto it = m_of.find(s); return it == m_of.end() ? -1 : it->second; }
    template <class Release> void Drop(int64_t before, Release release) { while (!m_of.empty() && m_of.begin()->first < before) { release(m_of.begin()->second); m_of.erase(m_of.begin()); } }
private:
    std::map<int64_t, int> m_of;
};
} // namespace pmvs::gpu
