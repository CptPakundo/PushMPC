// tests/support/seen_film.h: a film picture with Colour vision assist against the truth in doubles (seen_apart.h) of the same one without it: for every host's own test, whatever memory its pictures lie in
#pragma once
#include <algorithm>
#include <cmath>
#include "../../logic/picture/vision_film.h"
#include "../../routes/vlc/display/tests/seen_apart.h"

namespace pm::test {

// off: codes of the picture's own depth from the truth, at most; moved: how far the step moved any at all, asked: how far the truth moves any, of the picture where that is least; share: how much of it was made, at least;
// least: what a picture has to ask for so that the test tells anything: 8 codes at the whole strength, as much less as the strength is; greys: blocks without colour that are not what they were
struct SeenOff {
    double off = 0, moved = 0, asked = 0, share = 1, least = 0; int greys = 0;
    void Add(const SeenOff& o) { const bool first = !pictures++; moved = first ? o.moved : std::min(moved, o.moved); asked = first ? o.asked : std::min(asked, o.asked); share = std::min(share, o.share); least = std::max(least, o.least); off = std::max(off, o.off); greys += o.greys; }   // over a film: of the picture with the least
    int pictures = 0;
    bool Right(bool runs = true) const { constexpr double kCode = 1, kShare = 0.85; return off <= kCode && !greys && (runs ? least > 0 && asked >= least && share >= kShare : moved == 0); }
};
// was, is: the sample of plane (0 luma, 1 and 2 the colours) at x, y, in codes of its depth; w, h: of the luma
template <class Was, class Is> SeenOff Against(int w, int h, int bits, const vision::Film& f, Was was, Is is)
{
    constexpr double kWhole = 8; const YuvCodes c = CodesOf(f.codes.range, bits); SeenOff a; a.least = f.On() ? kWhole * f.wish.percent / vision::kMost : 0; const int cw = (w + 1) / 2, ch = (h + 1) / 2;
    for (int y = 0; y < ch; ++y) for (int x = 0; x < cw; ++x) {
        Block b{ {}, 0, double(was(1, x, y)), double(was(2, x, y)) }; double got[4]; for (int i = 0; i < 4; ++i) if (const int px = 2 * x + (i & 1), py = 2 * y + (i >> 1); px < w && py < h) { got[b.n] = double(is(0, px, py)); b.y[b.n++] = double(was(0, px, py)); }
        const Block want = f.On() ? SeenApart(b, c, f.codes.matrix, f.wish, f.light) : b; const double u = double(is(1, x, y)), v = double(is(2, x, y)); double moved = std::max(std::fabs(u - b.u), std::fabs(v - b.v));
        a.off = std::max({ a.off, std::fabs(u - want.u), std::fabs(v - want.v) }); a.asked = std::max({ a.asked, std::fabs(want.u - b.u), std::fabs(want.v - b.v) });
        for (int i = 0; i < b.n; ++i) { a.off = std::max(a.off, std::fabs(got[i] - want.y[i])); a.asked = std::max(a.asked, std::fabs(want.y[i] - b.y[i])); moved = std::max(moved, std::fabs(got[i] - b.y[i])); }
        if (b.u == c.mid && b.v == c.mid) a.greys += moved > 0; else a.moved = std::max(a.moved, moved);
    }
    if (a.asked > 0) a.share = a.moved / a.asked;
    return a;
}

}  // namespace pm::test
