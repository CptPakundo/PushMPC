// areas_golden.h: what "Areas left alone" does to a made picture, for every engine alike (gpu_test, hud_lock_test, nvl_test): inside a box it is the real
// picture before it to the last code, outside the picture as it was made, on a box's soft edge the mix by logic/picture/areas.h Weight or the logo
// lock's weight, whichever is larger. The expected picture is worked out here from the picture made without either, never taken from an engine
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>
#include "../../logic/picture/areas.h"

namespace areas_golden {

// a corner on two edges of the picture beside a box in it, the box moved, a corner and a box on another edge, and all of it: there the lock's weak pixels are the area's
inline constexpr const char* kLists[] = { "BottomRight;30.5,20,25.3,30.1", "BottomRight;33,24.4,25.3,30.1", "TopRight;0,70,20,25", "0,0,100,100" };

struct Diff {
    size_t inside = 0, outside = 0, edge = 0;        // samples that are not as they should be
    size_t filled = 0, kept = 0, mixed = 0, moved = 0;   // samples compared; moved: filled ones the box changed, so that it had something to do
    // got: with the areas; raw: without them and without the lock; a: the real picture before it; planar 4:2:0, w x h; lock: the logo lock's weights (w x h), null: none
    void Add(const std::vector<uint16_t> (&got)[3], const std::vector<uint16_t> (&raw)[3], const std::vector<uint16_t> (&a)[3], int w, int h, const pm::areas::List& boxes, const float* lock)
    {
        const float feather = pm::areas::Feather(uint32_t(h));
        const auto at = [&](int x, int y) {
            const float k = pm::areas::Weight(float(x) + 0.5f, float(y) + 0.5f, uint32_t(w), uint32_t(h), feather, boxes);
            return lock && x < w && y < h ? std::max(k, lock[size_t(y) * size_t(w) + size_t(x)]) : k; };
        for (int p = 0; p < 3; ++p) {
            const int pw = p ? (w + 1) / 2 : w, ph = p ? (h + 1) / 2 : h;
            for (int y = 0; y < ph; ++y) for (int x = 0; x < pw; ++x) {
                const float k = p ? (at(2 * x, 2 * y) + at(2 * x + 1, 2 * y) + at(2 * x, 2 * y + 1) + at(2 * x + 1, 2 * y + 1)) * 0.25f : at(x, y);
                const size_t i = size_t(y) * size_t(pw) + size_t(x); const float g = raw[p][i], r = a[p][i];
                if (k >= 1) { ++filled; moved += raw[p][i] != a[p][i]; inside += got[p][i] != a[p][i]; }
                else if (k <= 0) { ++kept; outside += got[p][i] != raw[p][i]; }
                else { ++mixed; edge += got[p][i] != uint16_t(std::nearbyint(g + k * (r - g))); }
            }
        }
    }
    bool Good() const { return inside + outside + edge == 0 && filled && moved * 4 > filled; }
    std::string Say() const { return "wrong inside " + std::to_string(inside) + " of " + std::to_string(filled) + " (the box changed " + std::to_string(moved) + "), outside " + std::to_string(outside) + " of " + std::to_string(kept) + ", on the edge " + std::to_string(edge) + " of " + std::to_string(mixed); }
};

}  // namespace areas_golden
