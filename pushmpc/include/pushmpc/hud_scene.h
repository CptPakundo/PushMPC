// PushMPC HUD Lock fidelity: the synthetic scenes (header-only, C++17, no platform calls). The same scenes for every
// engine's fidelity harness (pushmpc/tools/pushcore_gpu_harness.cpp for pushcore, the portable engines' harnesses),
// written in the one dump format tests/hud-lock-score.py scores:
//   mask.raw  uint32 width, height, then one byte per pixel (1 = overlay)
//   dump.raw  uint32 width, height; then per output uint32 source, subframe, kind (0 real, 1 generated) and the RGBA8
//             pixels of the output
// The colour path of a harness: the scene's R'G'B' -> BT.709 limited-range Y'CbCr 4:2:0 (I420 / NV12, as below) ->
// the engine -> back to R'G'B' (Yuv420ToRgba below) for the dump; its ground truth runs the same path with the scene
// at K times the rate and no frame generation.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace pushmpc::hud::scene {

// R'G'B' (0..255) -> BT.709 limited-range Y'CbCr, unrounded: the one home of these numbers (RgbToI420, nv12Over, the harness's NV12)
inline void Ycc(const double rgb[3], double out[3]) {
    const double R = rgb[0], G = rgb[1], B = rgb[2], r = R / 255.0, g = G / 255.0, b = B / 255.0, l = 0.2126 * r + 0.7152 * g + 0.0722 * b;
    out[0] = 16.0 + 219.0 * (0.2126 * R + 0.7152 * G + 0.0722 * B) / 255.0;
    out[1] = 128 + 224 * (b - l) / 1.8556;
    out[2] = 128 + 224 * (r - l) / 1.5748;
}

// Live HUD Lock's synthetic scenes (--scene): RGB at continuous time t (in source frames at 30 fps), so the ground truth at
// any in-between time is exact. The background is smooth value noise at two scales (continuous, so a sub-pixel pan is a
// true pan), panning by (vx, vy) per frame from t0 on; the overlays never move:
//   logo        an opaque channel logo (top right), a scoreboard (top left) and a ticker box with static text (bottom)
//   ticker      the ticker box only, its text scrolling 2 px a frame (the box stands still, the text inside moves)
//   translucent a logo of strokes at 50 % over the picture (the picture shows through: expected not to lock)
//   noise       as logo, with light noise on every pixel of every frame (sigma about 1.5 code values)
//   null        no overlay (nothing for the lock to do)
//   slowpan     no overlay, a very slow pan (0.15 px a frame): pixels that barely change, the false-lock risk
//   startmove   no overlay, a still picture until frame 60, then the pan (everything locked, then released)
//   subtitle    two lines of still white text with a dark outline, centred from 0.80 of the height (inside Subtitle Hold's band)
struct HudScene {
    std::string name;
    uint32_t W = 0, H = 0;
    double vx = 3.0, vy = 0.75, t0 = 0;
    bool logo = false, ticker = false, scroll = false, translucent = false, grain = false, subtitle = false;
    bool set(const std::string& n) {
        name = n;
        if (n == "logo") logo = true;
        else if (n == "ticker") { ticker = true; scroll = true; }
        else if (n == "translucent") translucent = true;
        else if (n == "noise") { logo = true; grain = true; }
        else if (n == "null") {}
        else if (n == "slowpan") { vx = 0.15; vy = 0; }
        else if (n == "startmove") t0 = 60;
        else if (n == "subtitle") subtitle = true;
        else return false;
        return true;
    }
    static uint32_t hash(uint32_t a, uint32_t b, uint32_t c) {
        uint32_t h = a * 374761393u + b * 668265263u + c * 2246822519u + 0x9E3779B9u;
        h = (h ^ (h >> 13)) * 1274126177u;
        return h ^ (h >> 16);
    }
    static double noise(double u, double v, double cell, uint32_t c) {
        const double fu = u / cell, fv = v / cell, iu = std::floor(fu), iv = std::floor(fv);
        const double a = fu - iu, b = fv - iv, sa = a * a * (3 - 2 * a), sb = b * b * (3 - 2 * b);
        const int32_t x = int32_t(iu), y = int32_t(iv);
        auto at = [&](int32_t dx, int32_t dy) { return double(hash(uint32_t(x + dx), uint32_t(y + dy), c) & 0xFFFF) / 65535.0; };
        return (at(0, 0) * (1 - sa) + at(1, 0) * sa) * (1 - sb) + (at(0, 1) * (1 - sa) + at(1, 1) * sa) * sb;
    }
    // text-like strokes: cells of 8 x 12 px, each a 3 x 5 grid of 2 px dots chosen by a hash (seed = the line)
    static bool glyph(int x, int y, uint32_t seed) {
        const int cx = int(std::floor(x / 8.0)), cy = int(std::floor(y / 12.0));
        const int gx = (x - cx * 8 - 1), gy = (y - cy * 12 - 1);
        if (gx < 0 || gy < 0 || gx >= 6 || gy >= 10) return false;
        const uint32_t bits = hash(uint32_t(cx), uint32_t(cy), seed) | 0x2492u;   // never an empty cell
        return (bits >> ((gy / 2) * 3 + gx / 2)) & 1u;
    }
    // the subtitle scene's two lines: 25 glyph cells each at x(H / 240) (720p: x3, 24 x 36 px cells, 6 px dots), 2 dots apart, from
    // 0.80 of the height: the text keeps its share of the picture at any height
    static constexpr int kSubCells = 25, kSubEdge = 2;
    static constexpr uint32_t kSubSeed = 41;
    static constexpr double kSubTop = 0.8, kSubInk = 235, kSubDark = 16;
    // the overlay at (x, y), frame time t: alpha 0..1 and its colour
    double overlay(uint32_t x, uint32_t y, double t, double rgb[3]) const {
        auto put = [&](double r, double g, double b) { rgb[0] = r; rgb[1] = g; rgb[2] = b; };
        const int X = int(x), Y = int(y);
        if (logo || translucent) {   // the channel logo, top right: 80 x 32
            const int x0 = int(W) - 96, y0 = 12;
            if (X >= x0 && X < x0 + 80 && Y >= y0 && Y < y0 + 32) {
                const bool on = glyph(X - x0 - 4, Y - y0 - 4, 11u) && X - x0 >= 4 && X - x0 < 76 && Y - y0 >= 4 && Y - y0 < 28;
                if (translucent) { if (!on) return 0; put(240, 240, 240); return 0.5; }
                if (on) put(235, 235, 235); else put(20, 30, 90);
                return 1;
            }
        }
        if (logo) {   // the scoreboard, top left: 136 x 28, a red block for the score
            if (X >= 16 && X < 152 && Y >= 12 && Y < 40) {
                if (X >= 96 && X < 112) { if (glyph(X - 96, Y - 14, 23u) && Y >= 14 && Y < 38) put(250, 250, 250); else put(200, 30, 30); return 1; }
                if (glyph(X - 18, Y - 14, 17u) && Y >= 14 && Y < 38 && X >= 18) put(240, 240, 240); else put(15, 15, 15);
                return 1;
            }
        }
        if (logo || ticker) {   // the ticker box, bottom: 24 px high
            const int y0 = int(H) - 40;
            if (X >= 16 && X < int(W) - 16 && Y >= y0 && Y < y0 + 24) {
                const int tx = scroll ? X + int(std::lround(2.0 * t)) : X;
                if (Y >= y0 + 6 && Y < y0 + 18 && glyph(tx - 16, Y - y0 - 6, 31u)) put(240, 220, 60); else put(10, 10, 40);
                return 1;
            }
        }
        if (subtitle) {   // white text, a dark outline kSubEdge px wide (the outline: a text pixel that far in any of 8 directions)
            const int s = std::max(1, int(H) / 240), gap = 2 * s, sw = 8 * s * kSubCells, pitch = 12 * s + gap, sh = 2 * pitch - gap;
            const int x0 = int(W) / 2 - sw / 2, y0 = int(std::lround(H * kSubTop));
            auto on = [&](int gx, int gy) { return gx >= 0 && gy >= 0 && gx < sw && gy < sh && gy % pitch < pitch - gap &&
                                                   glyph(gx / s, gy % pitch / s, kSubSeed + uint32_t(gy / pitch)); };
            if (on(X - x0, Y - y0)) { put(kSubInk, kSubInk, kSubInk); return 1; }
            for (int dy = -kSubEdge; dy <= kSubEdge; dy += kSubEdge) for (int dx = -kSubEdge; dx <= kSubEdge; dx += kSubEdge)
                if (on(X - x0 + dx, Y - y0 + dy)) { put(kSubDark, kSubDark, kSubDark); return 1; }
        }
        return 0;
    }
    // the one compose: the overlay at (x, y), time t, over the picture's p (R'G'B', or Y'CbCr with `ycc`); returns its alpha
    double over(uint32_t x, uint32_t y, double t, double p[3], bool ycc = false) const {
        double o[3]{};
        const double a = overlay(x, y, t, o);
        if (ycc) Ycc(o, o);
        for (int c = 0; c < 3; ++c) p[c] = p[c] * (1 - a) + o[c] * a;
        return a;
    }
    // the overlay at time t onto a decoded 8-bit NV12 picture of W x H (luma `y`, interleaved chroma `uv`, one pitch): luma per
    // pixel, chroma per 2 x 2 block with the block's mean alpha; pixels and blocks the overlay misses are left as they are
    void nv12Over(uint8_t* y, uint8_t* uv, size_t pitch, double t) const {
        for (uint32_t by = 0; by < H / 2; ++by) for (uint32_t bx = 0; bx < W / 2; ++bx) {
            double sa = 0, s[2]{};
            for (uint32_t k = 0; k < 4; ++k) {
                const uint32_t x = 2 * bx + (k & 1), yy = 2 * by + (k >> 1);
                uint8_t& l = y[size_t(yy) * pitch + x];
                double p[3]{ double(l), 0, 0 };
                const double a = over(x, yy, t, p, true);
                if (a <= 0) continue;
                l = uint8_t(std::clamp(std::lround(p[0]), 0L, 255L)); sa += a; s[0] += p[1]; s[1] += p[2];
            }
            if (sa <= 0) continue;
            uint8_t* c = &uv[size_t(by) * pitch + 2 * bx];
            for (int i = 0; i < 2; ++i) c[i] = uint8_t(std::clamp(std::lround(c[i] * (1 - sa / 4) + s[i] / 4), 0L, 255L));
        }
    }
    void rgb(double t, std::vector<uint8_t>& img) const {
        img.assign(size_t(W) * H * 3, 0);
        const double m = std::max(0.0, t - t0), ox = vx * m, oy = vy * m;
        const uint32_t key = uint32_t(std::llround(t * 64.0));
        for (uint32_t y = 0; y < H; ++y) for (uint32_t x = 0; x < W; ++x) {
            const double u = x + 0.5 + ox, v = y + 0.5 + oy;
            double p[3];
            for (uint32_t c = 0; c < 3; ++c) p[c] = 50 + 110 * noise(u, v, 16, c) + 70 * noise(u, v, 5, c + 7);
            over(x, y, t, p);
            if (grain) for (uint32_t c = 0; c < 3; ++c) {
                double n = 0;
                for (uint32_t k = 0; k < 3; ++k) n += double(hash(x * 3 + c, y, key * 3 + k) & 0xFFFF) / 65535.0;
                p[c] += (n - 1.5) * 3.0;
            }
            uint8_t* q = &img[(size_t(y) * W + x) * 3];
            for (int c = 0; c < 3; ++c) q[c] = uint8_t(std::clamp(std::lround(p[c]), 0L, 255L));
        }
    }
    std::vector<uint8_t> mask() const {
        std::vector<uint8_t> m(size_t(W) * H, 0);
        double o[3]{};
        for (uint32_t y = 0; y < H; ++y) for (uint32_t x = 0; x < W; ++x) m[size_t(y) * W + x] = overlay(x, y, 0, o) > 0 || (ticker && overlay(x, y, 1, o) > 0) ? 1 : 0;
        return m;
    }
};

// R'G'B' (3 bytes a pixel) -> BT.709 limited-range 4:2:0, 8-bit: luma rows of `yp` bytes, chroma rows of `cp` bytes with a
// sample every `step` bytes (planar I420: u, v, step 1; NV12: uv, uv + 1, step 2); chroma = the 2 x 2 block's mean colour
inline void RgbTo420(const uint8_t* rgb, uint32_t W, uint32_t H, uint8_t* y, size_t yp, uint8_t* u, uint8_t* v, size_t cp, size_t step) {
    for (uint32_t yy = 0; yy < H; ++yy) for (uint32_t x = 0; x < W; ++x) {
        const uint8_t* p = &rgb[(size_t(yy) * W + x) * 3]; const double c[3]{ double(p[0]), double(p[1]), double(p[2]) }; double o[3];
        Ycc(c, o); y[size_t(yy) * yp + x] = uint8_t(std::lround(o[0]));
    }
    for (uint32_t yy = 0; yy < H / 2; ++yy) for (uint32_t x = 0; x < W / 2; ++x) {
        double c[3]{}, o[3];
        for (int dy = 0; dy < 2; ++dy) for (int dx = 0; dx < 2; ++dx) { const uint8_t* p = &rgb[(size_t(2 * yy + dy) * W + 2 * x + dx) * 3]; for (int i = 0; i < 3; ++i) c[i] += p[i]; }
        for (double& e : c) e /= 4;
        Ycc(c, o);
        u[size_t(yy) * cp + x * step] = uint8_t(std::clamp(std::lround(o[1]), 0L, 255L));
        v[size_t(yy) * cp + x * step] = uint8_t(std::clamp(std::lround(o[2]), 0L, 255L));
    }
}
inline void RgbToI420(const std::vector<uint8_t>& rgb, uint32_t W, uint32_t H, std::vector<uint8_t>& y, std::vector<uint8_t>& u, std::vector<uint8_t>& v) {
    y.resize(size_t(W) * H); u.resize(size_t(W / 2) * (H / 2)); v.resize(size_t(W / 2) * (H / 2));
    RgbTo420(rgb.data(), W, H, y.data(), W, u.data(), v.data(), W / 2, 1);
}
// BT.709 limited-range 4:2:0 (samples of `bits` bits in T; chroma nearest, the same for every engine) -> RGBA8
template <class T>
inline void Yuv420ToRgba(const T* y, size_t ys, const T* u, const T* v, size_t cs, uint32_t W, uint32_t H, unsigned bits, std::vector<uint8_t>& out) {
    out.resize(size_t(W) * H * 4);
    const double m = double(1u << (bits - 8));
    for (uint32_t yy = 0; yy < H; ++yy) for (uint32_t x = 0; x < W; ++x) {
        const double L = (double(y[size_t(yy) * ys + x]) / m - 16.0) / 219.0;
        const double cb = (double(u[size_t(yy / 2) * cs + x / 2]) / m - 128.0) / 224.0, cr = (double(v[size_t(yy / 2) * cs + x / 2]) / m - 128.0) / 224.0;
        const double r = L + 1.5748 * cr, b = L + 1.8556 * cb, g = (L - 0.2126 * r - 0.0722 * b) / 0.7152;
        uint8_t* p = &out[(size_t(yy) * W + x) * 4];
        p[0] = uint8_t(std::clamp(std::lround(r * 255.0), 0L, 255L)); p[1] = uint8_t(std::clamp(std::lround(g * 255.0), 0L, 255L));
        p[2] = uint8_t(std::clamp(std::lround(b * 255.0), 0L, 255L)); p[3] = 255;
    }
}
inline bool WriteMask(const std::string& path, const HudScene& s) {
    const auto m = s.mask();
    FILE* fp = std::fopen(path.c_str(), "wb");
    if (!fp) return false;
    const uint32_t dims[2] = {s.W, s.H};
    std::fwrite(dims, 4, 2, fp); std::fwrite(m.data(), 1, m.size(), fp);
    return std::fclose(fp) == 0;
}
struct DumpWriter {
    FILE* fp = nullptr;
    bool Open(const std::string& path, uint32_t W, uint32_t H) {
        fp = std::fopen(path.c_str(), "wb");
        if (!fp) return false;
        const uint32_t dims[2] = {W, H};
        return std::fwrite(dims, 4, 2, fp) == 2;
    }
    void Put(uint32_t source, uint32_t subframe, bool generated, const std::vector<uint8_t>& rgba) {
        if (!fp) return;
        const uint32_t head[3] = {source, subframe, generated ? 1u : 0u};
        std::fwrite(head, 4, 3, fp); std::fwrite(rgba.data(), 1, rgba.size(), fp);
    }
    ~DumpWriter() { if (fp) std::fclose(fp); }
};

}  // namespace pushmpc::hud::scene
