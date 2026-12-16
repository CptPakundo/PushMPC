// engine_output.h: the one engine output contract, run by every route's engine test on its own engine (mpv's engine_test
// today; c07: the other routes' engine tests join as routes, each with a small adapter). One scene, one judge, one row per
// route and backend: a failing route prints "FAIL <route> <row>: ...", so a fault in one route's output turns that row red.
//   Scene: background 40, a 32 x 32 box of 200 from x0 moving `step` px a source frame (rows 64..95); from cutAt to discAt another
//   scene (background 230); a discontinuity at discAt (discAt = n: none, for a route that pulls by output index).
//   Judge: outputs in pushcore order (per source the generated frames 1..k-1, then the real one; only the real frame of the
//   first source and of the discontinuity), every real frame byte-identical to its source, the box of a generated frame
//   within `tol` px of the linear motion, no blend across the cut (background exactly 40 or 230), no generated frame at the
//   discontinuity, the count 1 + (n - 1) k (- (k - 1) with a discontinuity), nothing pending at the end; `immediate`: every output names the
//   source submitted last (an engine without lookahead).
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace eo {

// cutTol: the background a generated frame of the cut pair may differ from 40 / 230 (0; a route that converts on the GPU: 3)
// x0 + step (n - 1) + 32 <= w keeps the box inside at every source (sources that equal each other are held, not generated)
struct Scene { int w = 320, h = 180, n = 48, k = 4, cutAt = 30, discAt = 40, x0 = 0, step = 4, tol = 2, cutTol = 0; };

// the source picture's luma at (x, y), 8-bit terms
inline int Luma(const Scene& c, int s, int x, int y)
{
    const int bx = c.x0 + c.step * s;
    if (x >= bx && x < bx + 32 && y >= 64 && y < 96) return 200;
    return s >= c.cutAt && s < c.discAt ? 230 : 40;
}

struct Judge {
    const char* route; const char* row; Scene c; bool immediate;
    int outputs = 0, gens = 0, order = 0, real = 0, cut = 0, motion = 0, disc = 0, cutFlag = 0;
    uint64_t wantSrc = 0, submitted = 0; uint32_t wantSub = 0;
    Judge(const char* r, const char* w, Scene s, bool imm) : route(r), row(w), c(s), immediate(imm) {}
    void Submitted(uint64_t s) { submitted = s; }
    // a door that reports the cut (Kodi's pm_engine_pair_is_cut / PairIsCut): its flag on the pair ending at source s, set exactly at cutAt
    void CutFlag(uint64_t s, bool flagged) { cutFlag += flagged != (int64_t(s) == c.cutAt); }
    // one output: the source it names, its subframe (0 = real), whether it equals its source byte for byte, its luma
    template <class LumaAt> void Out(uint64_t src, uint32_t sub, bool sameAsSource, LumaAt y)
    {
        ++outputs;
        if (src != wantSrc || sub != wantSub || (immediate && src != submitted)) ++order;
        const uint64_t next = src + 1;
        if (sub == 0) { wantSrc = next; wantSub = int64_t(next) == c.discAt ? 0 : (c.k > 1 ? 1 : 0); }
        else { wantSrc = src; wantSub = sub + 1 < uint32_t(c.k) ? sub + 1 : 0; }
        if (sub == 0) { real += sameAsSource ? 0 : 1; return; }
        ++gens;
        const int s = int(src);
        if (s == c.discAt) ++disc;
        if (s == c.cutAt) { const int bg = y(2, 2); cut += std::abs(bg - 40) <= c.cutTol || std::abs(bg - 230) <= c.cutTol ? 0 : 1; }
        else if (s < c.cutAt) {
            int bx = -1;
            for (int x = 0; x < c.w && bx < 0; ++x) if (y(x, 80) > 120) bx = x;
            const int want = c.x0 + c.step * (s - 1) + int(sub) * c.step / c.k;
            if (bx < 0 || std::abs(bx - want) > c.tol) { if (motion++ < 6) std::printf("%s %s: pair %d phase %u: box at %d, expected %d\n", route, row, s, sub, bx, want); }
        }
    }
    // the verdict rows; returns the number that failed
    int Verdict(unsigned pending) const
    {
        const int expect = 1 + (c.n - 1) * c.k - (c.discAt < c.n ? c.k - 1 : 0);
        const struct { const char* what; int got, want; } rows[] = {
            { "outputs", outputs, expect }, { "outputs out of pushcore order", order, 0 }, { "real frames differ from their source", real, 0 },
            { "generated frames blended across the cut", cut, 0 }, { "generated frames with the box in the wrong place", motion, 0 },
            { "generated frames at the discontinuity", disc, 0 }, { "pending at the end", int(pending), 0 }, { "pairs whose cut flag is wrong", cutFlag, 0 } };
        int fails = 0;
        for (const auto& r : rows) if (r.got != r.want) { ++fails; std::printf("FAIL %s %s: %s: %d, want %d\n", route, row, r.what, r.got, r.want); }
        std::printf("%s %s: %d outputs, %d generated, %d of %zu rows failed\n", route, row, outputs, gens, fails, sizeof(rows) / sizeof(rows[0]));
        return fails;
    }
};

// grey chroma around the scene's luma, for an engine door that takes three planes ({data}, {stride}): In / Out its types
template <class In, class Out> struct Planes {
    Scene c;
    std::vector<uint8_t> uv = std::vector<uint8_t>(size_t(c.w / 2) * size_t(c.h / 2), 128), ou = uv, ov = uv;
    In in(const uint8_t* y) const { return In{{y, uv.data(), uv.data()}, {c.w, c.w / 2, c.w / 2}}; }
    Out out(uint8_t* y) { return Out{{y, ou.data(), ov.data()}, {c.w, c.w / 2, c.w / 2}}; }
};

// a door that only generates (push a source, generate at t; its route hands the real frame through itself, so the real-frame
// row holds by construction): push(luma, contiguous) -> the engine has a pair; gen(t, out luma) -> it made a frame;
// cut() -> the engine's cut flag, set on the cut pair and on no other (the Judge's cut-flag row). Returns the rows that failed.
template <class Push, class Gen, class Cut> int Pull(const char* route, const char* row, Push push, Gen gen, Cut cut)
{
    const Scene c;
    Judge j(route, row, c, false);
    std::vector<uint8_t> y(size_t(c.w) * c.h), oy(y.size());
    for (int s = 0; s < c.n; ++s) {
        for (int r = 0; r < c.h; ++r) for (int x = 0; x < c.w; ++x) y[size_t(r) * c.w + x] = uint8_t(Luma(c, s, x, r));
        const bool pair = push(y.data(), s > 0 && s != c.discAt);
        if (pair) j.CutFlag(uint64_t(s), bool(cut()));
        for (int k = 1; pair && k < c.k; ++k)
            if (gen(float(k) / float(c.k), oy.data())) j.Out(uint64_t(s), uint32_t(k), false, [&](int x, int r) { return int(oy[size_t(r) * c.w + x]); });
        j.Out(uint64_t(s), 0, true, [&](int x, int r) { return int(y[size_t(r) * c.w + x]); });
    }
    return j.Verdict(0);
}

}  // namespace eo
