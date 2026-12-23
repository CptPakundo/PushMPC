// engines/grain/reference.h: grain removal on the processor: it runs a plan (logic/picture/grain_plan.h) step by step, one kernel for each shader of
// grain_shaders.inc, in single precision and in the shaders' order, so it is what every engine's result is judged by (tests/support/grain_scene.h), and it is
// the way to remove grain where no graphics card does. Sizes, levels and tables are the plan's constants, the rest is grain_math.h: no number of its own.
// Luma alone: the caller keeps the colour planes of the centre. Any number of threads gives the same samples.
#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>
#include "../../base/exact_float.h"
#include "../../base/rows.h"
#include "../../logic/picture/grain_math.h"
#include "../../logic/picture/grain_plan.h"

PM_EXACT_FLOAT_BEGIN   // every system gives what the shaders give, bit for bit
namespace pm::grain {

class Reference {
public:
    Reference(uint32_t w, uint32_t h, const Storage& store, int threads = 1) : Reference(MakePlan(w, h, store), store, threads) {}
    Reference(Plan plan, const Storage& store, int threads) : plan_(std::move(plan)), st(store), threads_(threads)
    {
        for (const Resource& r : plan_.res) {
            const size_t texel = r.form == Form::R32F ? sizeof(float) : r.form == Form::RG32F ? sizeof(F2) : r.form == Form::RGBA32F ? sizeof(F4) : r.h;
            std::vector<std::byte>& o = own_.emplace_back(r.form == Form::Luma ? 0 : texel * r.w * (r.form == Form::Data ? 1 : r.h));
            if (!r.init.empty()) std::memcpy(o.data(), r.init.data(), o.size());
        }
        for (auto& c : codes_) c.resize(size_t(plan_.w) * plan_.h);
    }
    // one centre: the raw pictures before, at and after it; what the player gets (Work::Watch leaves it alone)
    void run(const std::array<Raw, kShown>& raw, Shown shown, const MergeConsts& merge, Work work)
    {
        begin(raw, shown, merge); for (const Step& step : StepsOf(plan_, work)) go(step);
    }
    // the same a step at a time, for who looks at what each step leaves
    void begin(const std::array<Raw, kShown>& raw, Shown shown, const MergeConsts& merge)
    {
        raw_ = raw; shown_ = shown; m = merge;
        for (size_t n = 0; n < raw.size(); ++n) Rows(plan_.h, [&](int y) { for (uint32_t x = 0; x < plan_.w; ++x) codes_[n][size_t(y) * plan_.w + x] = Code(n, x, y); });
    }
    void go(const Step& step) { s = &step; Do_(); }
    void clear(uint16_t data, uint32_t words) { std::memset(own_[data].data(), 0, words * sizeof(uint32_t)); }   // the cut words at a seek
    template <class T> const T* at(uint16_t id) const { return reinterpret_cast<const T*>(own_[id].data()); }
    const Plan& plan() const { return plan_; }
    // what the last merged centre's pixels took of their neighbours, for who looks: f(y, x, band, w0, w1); a band without grain, or a centre that stayed as it was: no call
    template <class F> void weights(F f)
    {
        for (const Step& step : plan_.steps) if (step.what == Do::Run && step.shader == Shader::GmV2) s = &step;
        if (!AsItIs()) for (int y = 0; y < int(plan_.h); ++y) Weigh(y, 0, 1, [&](uint32_t x, int band, float w0, float w1) { f(y, int(x), band, w0, w1); });
    }

private:
    struct F2 { float x, y; };   // as in the shaders: a motion's x is how far down, its y how far right
    struct F4 { float x, y, z, w; };
    using Line = std::vector<float>;

    template <class F> void Rows(size_t n, F f) const { OverRows(int(n), threads_, [f](int a, int b) { for (int y = a; y < b; ++y) f(y); }); }
    static int Floor(float v) { const int i = int(v); return i - (float(i) > v); }
    static int Near(float v) { return int(std::nearbyint(v)); }   // half to even, as the shaders' round
    float Code(size_t n, uint32_t x, int y) const
    {
        const std::byte* p = static_cast<const std::byte*>(raw_[n].data) + size_t(y) * raw_[n].pitch; uint16_t v = 0;
        if (SampleBytes(st) == sizeof v) std::memcpy(&v, p + x * sizeof v, sizeof v); else v = uint16_t(p[x]);
        return float(v >> st.shift) * st.toCode;
    }
    void Store(uint32_t x, int y, float code) const
    {
        std::byte* p = static_cast<std::byte*>(shown_.data) + size_t(y) * shown_.pitch;
        const uint16_t v = uint16_t(uint32_t(std::clamp(std::nearbyint(code * st.fromCode), 0.0f, float(st.top))) << st.shift);
        if (SampleBytes(st) == sizeof v) std::memcpy(p + x * sizeof v, &v, sizeof v); else p[x] = std::byte(v);
    }
    void CentreRow(int y) const { std::memcpy(static_cast<std::byte*>(shown_.data) + size_t(y) * shown_.pitch, static_cast<const std::byte*>(raw_[kCentre].data) + size_t(y) * raw_[kCentre].pitch, size_t(plan_.w) * SampleBytes(st)); }

    // ---- what a step binds ----
    uint16_t Id(uint8_t slot, bool texture) const { for (const Use& u : s->uses) if (u.slot == slot && (u.how == How::Texture) == texture) return u.id; return kShown; }
    template <class T = float> const T* In(uint8_t slot) const { const uint16_t id = Id(slot, true); return reinterpret_cast<const T*>(id < kShown ? reinterpret_cast<const std::byte*>(codes_[id].data()) : own_[id].data()); }
    template <class T = float> T* Out(uint8_t slot) { return reinterpret_cast<T*>(own_[Id(slot, false)].data()); }
    template <class C> C Consts() const { C c; std::memcpy(&c, plan_.consts[s->consts].data(), sizeof c); return c; }

    void Do_()
    {
        if (s->what == Do::Clear) { clear(s->uses[0].id, s->groups[0]); return; }
        if (s->what == Do::Copy) { Rows(plan_.h, [&](int y) { CentreRow(y); }); return; }
        switch (s->shader) {
        case Shader::PcMean: PcMean(Consts<SeedConsts>().N); break;
        case Shader::PcPrep: PcPrep(Consts<SeedConsts>().N); break;
        case Shader::PcFft: PcFft(Consts<SeedConsts>()); break;
        case Shader::PcCross: PcCross(Consts<SeedConsts>().N); break;
        case Shader::PcArg: PcArg(int(Consts<SeedConsts>().N)); break;
        case Shader::GmWarp: Warp(In(r5), Out(r2), plan_.w, plan_.h, [flow = In<F2>(r6), w = plan_.w](int y, int x) { return flow[size_t(y) * w + x]; }); break;
        case Shader::GmCut: GmCut(); break;
        case Shader::GmEpoch: GmEpoch(); break;
        case Shader::GmH1: GmH1(); break;
        case Shader::GmV1: Down(In(r3), Out(r0), 4 * plan_.w, plan_.h, m.k1, math::TAPS1, math::REACH1); break;
        case Shader::GmH2: GmH2(); break;
        case Shader::GmV2: GmV2(); break;
        case Shader::GmShare: GmShare(); break;
        default: Align(Consts<AlignConsts>());
        }
    }

    // ---- blurs: the ends of a row or column repeat ----
    static void Across(Line& line, float* out, uint32_t w, const float (*k)[4], int taps, int reach)   // line: w samples from `reach` on, room for as many behind them
    {
        std::fill_n(line.begin(), reach, line[reach]); std::fill_n(line.begin() + reach + w, reach, line[reach + w - 1]); std::fill_n(out, w, 0.0f);
        for (int i = 0; i < taps; ++i) { const float t = k[i][0]; const float* from = line.data() + i; for (uint32_t x = 0; x < w; ++x) out[x] = out[x] + t * from[x]; }
    }
    void Down(const float* in, float* out, size_t w, uint32_t h, const float (*k)[4], int taps, int reach) const
    {
        Rows(h, [=](int y) { DownRow(in, out + size_t(y) * w, w, h, y, k, taps, reach); });
    }
    static void DownRow(const float* in, float* out, size_t w, uint32_t h, int y, const float (*k)[4], int taps, int reach)
    {
        std::fill_n(out, w, 0.0f);
        for (int i = 0; i < taps; ++i) { const float t = k[i][0]; const float* from = in + size_t(std::clamp(y + i - reach, 0, int(h) - 1)) * w; for (size_t x = 0; x < w; ++x) out[x] = out[x] + t * from[x]; }
    }

    // ---- the alignment (grain_align.hlsl) ----
    static F2 Between(const F2* f, int nx, int ny, float cy, float cx)   // a field of blocks read between its points, the edges kept
    {
        const int y0 = std::clamp(Floor(cy), 0, ny - 1), y1 = std::min(y0 + 1, ny - 1), x0 = std::clamp(Floor(cx), 0, nx - 1), x1 = std::min(x0 + 1, nx - 1);
        const float a = std::clamp(cy - float(y0), 0.0f, 1.0f), b = std::clamp(cx - float(x0), 0.0f, 1.0f), ma = 1.0f - a, mb = 1.0f - b;
        const F2 &p = f[y0 * nx + x0], &q = f[y1 * nx + x0], &r = f[y0 * nx + x1], &t = f[y1 * nx + x1];
        return {((p.x * (ma * mb) + q.x * (a * mb)) + r.x * (ma * b)) + t.x * (a * b), ((p.y * (ma * mb) + q.y * (a * mb)) + r.y * (ma * b)) + t.y * (a * b)};
    }
    struct Field { const F2* f; int nx, ny; F2 operator()(int y, int x) const { return Between(f, nx, ny, (float(y) - math::TILEC) / 8.0f, (float(x) - math::TILEC) / 8.0f); } };   // the motion of a pixel
    template <class Flow> void Warp(const float* in, float* out, int w, int h, Flow flow) const   // bicubic
    {
        Rows(size_t(h), [=](int y) { for (int x = 0; x < w; ++x) {
            const F2 f = flow(y, x); const float sy = std::clamp(float(y) + f.x, 0.0f, float(h - 1)), sx = std::clamp(float(x) + f.y, 0.0f, float(w - 1));
            const int y0 = int(sy), x0 = int(sx); const float ty = sy - float(y0), tx = sx - float(x0); float wy[4], wx[4], o = 0.0f;
            math::Cubic(ty, tx, wy, wx);
            for (int i = 0; i < 4; ++i) { const float* row = in + size_t(std::clamp(y0 + i - 1, 0, h - 1)) * w; float a = 0.0f;
                for (int j = 0; j < 4; ++j) a = a + wx[j] * row[std::clamp(x0 + j - 1, 0, w - 1)];
                o = o + wy[i] * a; }
            out[size_t(y) * w + x] = o; } });
    }
    static float Middle(std::vector<float>& v, size_t k) { std::nth_element(v.begin(), v.begin() + ptrdiff_t(k), v.end()); return v[k]; }

    void Align(const AlignConsts& c)
    {
        const int W = int(c.W), H = int(c.H), NX = int(c.NX), NY = int(c.NY), PNX = int(c.PNX), PNY = int(c.PNY); const size_t w = c.W;
        switch (s->shader) {
        case Shader::GaCodesIn: { const float* in = In(r3); const int32_t* sd = In<int32_t>(r4); float* out = Out(r0); const size_t pw = plan_.w;
            Rows(c.H, [=](int y) { const float* row = in + size_t(std::clamp(y + sd[0], 0, H - 1) + int(c.OY)) * pw + c.OX; for (int x = 0; x < W; ++x) out[y * w + x] = row[std::clamp(x + sd[1], 0, W - 1)]; }); break; }
        case Shader::GaQuarterMean: { const float* in = In(r0); float* out = Out(r0);
            Rows(c.H, [=](int y) { for (int x = 0; x < W; ++x) { float a = 0.0f; for (int i = 0; i < 4; ++i) for (int j = 0; j < 4; ++j) a = a + in[size_t(4 * y + i) * (4 * w) + 4 * x + j]; out[y * w + x] = a / 16.0f; } }); break; }
        case Shader::GaGaussH: { const float* in = In(r0); float* out = Out(r0);
            Rows(c.H, [=](int y) { Line line(w + 2 * math::REACH1); std::copy_n(in + y * w, w, line.begin() + math::REACH1); Across(line, out + y * w, c.W, c.kg, math::TAPS1, math::REACH1); }); break; }
        case Shader::GaGaussV: Down(In(r0), Out(r0), w, c.H, c.kg, math::TAPS1, math::REACH1); break;
        case Shader::GaBmean: { const float* in = In(r0); float* out = Out(r0); const size_t up = plan_.res[Id(r0, true)].w;
            Rows(c.H, [=](int y) { const float *a = in + size_t(2 * y) * up, *b = a + up; for (int x = 0; x < W; ++x) out[y * w + x] = (((a[2 * x] + a[2 * x + 1]) + b[2 * x]) + b[2 * x + 1]) / 4.0f; }); break; }
        case Shader::GaWarpBic: Warp(In(r1), Out(r0), W, H, Field{In<F2>(r2), NX, NY}); break;
        case Shader::GaWarpBil: { const float* in = In(r1); float* out = Out(r0); const Field field{In<F2>(r2), NX, NY};
            Rows(c.H, [=](int y) { for (int x = 0; x < W; ++x) { const F2 f = field(y, x);
                const float sy = std::clamp(float(y) + f.x, 0.0f, float(H - 1)), sx = std::clamp(float(x) + f.y, 0.0f, float(W - 1)); const int y0 = std::min(int(sy), H - 2), x0 = std::min(int(sx), W - 2);
                const float ay = sy - float(y0), ax = sx - float(x0), *p = in + y0 * w + x0, *q = p + w;
                out[y * w + x] = ((p[0] * (1.0f - ay) * (1.0f - ax) + q[0] * ay * (1.0f - ax)) + p[1] * (1.0f - ay) * ax) + q[1] * ay * ax; } }); break; }
        case Shader::GaBlockS: BlockS(c); break;
        case Shader::GaPick: case Shader::GaPickP_PK_L16: case Shader::GaPickP_PK_L64: Pick(c); break;
        case Shader::GaMed3: { const F4* best = Out<F4>(r3); F2* out = Out<F2>(r4);
            Rows(c.NY, [=](int y) { for (int x = 0; x < NX; ++x) { constexpr int kNine = 9; float v[2][kNine]; int i = 0;
                for (int a = -1; a <= 1; ++a) for (int b = -1; b <= 1; ++b, ++i) { const F4& n = best[std::clamp(y + a, 0, NY - 1) * NX + std::clamp(x + b, 0, NX - 1)]; v[0][i] = n.y; v[1][i] = n.z; }
                for (auto& n : v) std::nth_element(n, n + kNine / 2, n + kNine);
                out[y * NX + x] = {v[0][kNine / 2], v[1][kNine / 2]}; } }); break; }
        case Shader::GaMedian: { const F2* in = Out<F2>(r4); const size_t n = size_t(PNX) * PNY; std::vector<float> v(n); float md[2];
            for (int k = 0; k < 2; ++k) { for (size_t i = 0; i < n; ++i) v[i] = k ? in[i].y : in[i].x;
                const float hi = Middle(v, n / 2); md[k] = 2.0f * (n % 2 ? hi : (Middle(v, n / 2 - 1) + hi) / 2.0f); }
            *Out<F2>(r6) = {md[0], md[1]}; break; }
        case Shader::GaCand: { const F2 *in = Out<F2>(r4), middle = *Out<F2>(r6); F2* out = Out<F2>(r5);
            Rows(c.NY, [=](int y) { for (int x = 0; x < NX; ++x) { F2 o = middle;
                if (c.CI < 2) { const float cy = (float(y) * 4.0f + math::CELLC - math::TILEC) / 8.0f, cx = (float(x) * 4.0f + math::CELLC - math::TILEC) / 8.0f;
                    const F2 f = c.CI == 0 ? Between(in, PNX, PNY, cy, cx) : in[std::clamp(Near(cy), 0, PNY - 1) * PNX + std::clamp(Near(cx), 0, PNX - 1)]; o = {2.0f * f.x, 2.0f * f.y}; }
                out[y * NX + x] = o; } }); break; }
        case Shader::GaField: { F2* out = Out<F2>(r5); for (int t = 0; t < NX * NY; ++t) out[t] = c.CI == 0 ? Out<F2>(r4)[t] : F2{Out<F4>(r3)[t].y, Out<F4>(r3)[t].z}; break; }
        case Shader::GaPix: { const Field field{In<F2>(r2), NX, NY}; const int32_t* sd = In<int32_t>(r4); const F2 seed{float(sd[0]), float(sd[1])}; F2* out = Out<F2>(r5);
            Rows(c.H, [=](int y) { for (int x = 0; x < W; ++x) { const F2 f = field(y, x); out[y * w + x] = {f.x + seed.x, f.y + seed.y}; } }); break; }
        default: break;   // the rest is Do_'s
        }
    }
    // the squared differences of every block at every offset; the offsets of a row side by side, each sum in the shader's order
    void BlockS(const AlignConsts& c)
    {
        constexpr int B = int(kBlock); const int R = c.R, n = 2 * R + 1, BX = int(c.W) / B, BY = int(c.H) / B, W = int(c.W), H = int(c.H); const size_t w = c.W, wide = w + 2 * size_t(R);
        const float *a = In(r0), *b = In(r1); float* out = Out(r1);
        Rows(size_t(BY), [=](int by) { Line near_(wide * size_t(B + 2 * R));
            for (int y = 0; y < B + 2 * R; ++y) { const float* row = b + size_t(std::clamp(by * B - R + y, 0, H - 1)) * w; for (int x = 0; x < int(wide); ++x) near_[size_t(y) * wide + x] = row[std::clamp(x - R, 0, W - 1)]; }
            for (int iy = 0; iy < n; ++iy) for (int bx = 0; bx < BX; ++bx) { float sum[2 * kReachCoarse + 1] = {};
                for (int y = 0; y < B; ++y) for (int x = 0; x < B; ++x) { const float v = a[size_t(by * B + y) * w + bx * B + x]; const float* o = near_.data() + size_t(iy + y) * wide + bx * B + x;
                    for (int k = 0; k < n; ++k) { const float d = v - o[k]; sum[k] = sum[k] + d * d; } }
                for (int k = 0; k < n; ++k) out[size_t((iy * n + k) * BY + by) * BX + bx] = sum[k]; } });
    }
    void Pick(const AlignConsts& c)
    {
        const int R = c.R, n = 2 * R + 1, NX = int(c.NX), BX = int(c.W / kBlock), BY = int(c.H / kBlock); const float* sums = Out(r1); const F2* from = In<F2>(r2); F4* best = Out<F4>(r3);
        Rows(c.NY, [=](int ty) { for (int tx = 0; tx < NX; ++tx) {
            auto cost = [=](int q) { const float* p = sums + size_t(q * BY + ty) * BX + tx; const int dy = q / n - R, dx = q % n - R;
                const float v = (((p[0] + p[BX]) + p[1]) + p[BX + 1]) + c.PEN * float(dy * dy + dx * dx); return q == R * n + R ? v * c.BIAS : v; };
            int k = 0; float bv = cost(0); for (int q = 1; q < n * n; ++q) if (const float v = cost(q); v < bv) { bv = v; k = q; }
            const int jy = k / n, jx = k % n, last = 2 * R; F2 p{};
            if (c.para) { const int at = std::clamp(jy, 1, last - 1) * n + std::clamp(jx, 1, last - 1); const float v = cost(at);
                if (jy > 0 && jy < last) p.x = math::ParaF(cost(at - n), cost(at + n), v);
                if (jx > 0 && jx < last) p.y = math::ParaF(cost(at - 1), cost(at + 1), v); }
            const int t = ty * NX + tx; F2 f{from[t].x + float(jy - R), from[t].y + float(jx - R)}; if (c.para) f = {f.x + p.x, f.y + p.y};
            if (c.CI == 0 || bv < best[t].x) best[t] = {bv, f.x, f.y, 0.0f}; } });
    }

    // ---- the seed (grain_seed.hlsl): n x n means, three spectra in one field: centre, neighbour, their product ----
    void PcMean(uint32_t n)
    {
        for (uint8_t k : {r0, r1}) { const float* q = In(k); float all = 0.0f;
            for (uint32_t y = 0; y < n; ++y) { float row = 0.0f; for (uint32_t x = 0; x < n; ++x) row = row + q[y * n + x]; all = all + row; }
            Out(r1)[k] = all / float(n * n); }
    }
    void PcPrep(uint32_t n)
    {
        const float *window = In(r2), *mean = Out(r1); F2* field = Out<F2>(r0);
        for (uint8_t k : {r0, r1}) { const float* q = In(k); for (uint32_t i = 0; i < n * n; ++i) field[k * n * n + i] = {(q[i] - mean[k]) * (window[i / n] * window[i % n]), 0.0f}; }
    }
    void PcFft(const SeedConsts& c)
    {
        const uint32_t n = c.N; const F2* table = In<F2>(r3) + c.inverse * (n - 1); F2* all = Out<F2>(r0);
        for (uint32_t g = 0; g < s->groups[1]; ++g) Rows(n, [=, field = all + c.base + g * n * n](int line) {
            std::vector<F2> z(n); auto at = [=](uint32_t p) -> F2& { return field[c.columns ? p * n + line : line * n + p]; };
            for (uint32_t p = 0, r = 0; p < n; ++p) { z[r] = at(p); uint32_t bit = n / 2; for (; bit && (r & bit); bit /= 2) r ^= bit; r |= bit; }   // r = p with its bits reversed
            for (uint32_t len = 2; len <= n; len *= 2) { const uint32_t h = len / 2; for (uint32_t i = 0; i < n; i += len) for (uint32_t k = 0; k < h; ++k) {
                const F2 w = table[h - 1 + k], u = z[i + k], a = z[i + k + h], v{a.x * w.x - a.y * w.y, a.x * w.y + a.y * w.x};
                z[i + k] = {u.x + v.x, u.y + v.y}; z[i + k + h] = {u.x - v.x, u.y - v.y}; } }
            const float share = c.inverse ? float(n) : 1.0f; for (uint32_t p = 0; p < n; ++p) at(p) = {z[p].x / share, z[p].y / share}; });
    }
    void PcCross(uint32_t n)
    {
        F2* f = Out<F2>(r0);
        for (uint32_t i = 0; i < n * n; ++i) { const F2 a = f[i], b = f[n * n + i], c{b.x * a.x + b.y * a.y, b.y * a.x - b.x * a.y}; const float l = std::sqrt(c.x * c.x + c.y * c.y) + math::FLOOR; f[2 * n * n + i] = {c.x / l, c.y / l}; }
    }
    void PcArg(int n)
    {
        const F2* f = Out<F2>(r0) + 2 * n * n; float first = math::NONE, second = math::NONE; int at = 0;
        for (int i = 0; i < n * n; ++i) { if (f[i].x > first) { second = first; first = f[i].x; at = i; } else second = std::max(second, f[i].x); }
        auto shift = [n](int i) { return 4 * (i < n / 2 ? i : i - n); };
        const std::array<int32_t, 4> seed{shift(at / n), shift(at % n), std::bit_cast<int32_t>(first - second), 0}; std::memcpy(Out<std::byte>(r2), seed.data(), sizeof seed);
    }

    // ---- the cut and the merge (grain_merge.hlsl) ----
    void GmCut()
    {
        const uint32_t w = plan_.w, h = plan_.h; constexpr size_t kThree = 3; const float* in[kThree] = {In(r0), In(r1), In(r2)}; std::vector<std::array<uint32_t, kCutNew>> rows(s->groups[1]);   // a row of blocks: active, changed against either side
        Rows(rows.size(), [&, w, h](int by) { for (uint32_t bx = 0; bx < s->groups[0]; ++bx) { float mean[kThree];
            const uint32_t x0 = bx * kCutBlock, y0 = uint32_t(by) * kCutBlock, nx = std::min(kCutBlock, w - x0), ny = std::min(kCutBlock, h - y0);
            for (size_t p = 0; p < kThree; ++p) { float v[kCutBlock * kCutBlock] = {}; for (uint32_t y = 0; y < ny; ++y) std::copy_n(in[p] + size_t(y0 + y) * w + x0, nx, v + y * kCutBlock);
                for (uint32_t k = kCutBlock * kCutBlock / 2; k > 0; k /= 2) for (uint32_t i = 0; i < k; ++i) v[i] = v[i] + v[i + k];   // the shader's order
                mean[p] = v[0] / float(nx * ny); }
            if (!(mean[0] > m.cutAct || mean[1] > m.cutAct || mean[2] > m.cutAct)) continue;
            ++rows[by][0]; for (size_t p = 1; p < kThree; ++p) rows[by][p] += std::abs(mean[0] - mean[p]) > m.cutDiff; } });
        uint32_t* cut = Out<uint32_t>(r3); for (const auto& r : rows) for (size_t k = 0; k < r.size(); ++k) cut[k] += r[k];
    }
    void GmEpoch()
    {
        CutWords* c = Out<CutWords>(r3); bool open = c->open != 0; if (CutBegins(c->active, c->before, c->after, open)) ++c->starts;
        c->open = open;
    }
    void GmH1()
    {
        const size_t w = plan_.w; const float *g = In(r0), *from[] = {g, In(r1), In(r2)}; F4* out = Out<F4>(r0); const MergeConsts& c = m;
        Rows(plan_.h, [=, &c](int y) { const size_t at = y * w; Line line(w + 2 * math::REACH1), blurred(w);
            for (size_t k = 0; k < std::size(from); ++k) {
                for (size_t x = 0; x < w; ++x) line[x + math::REACH1] = k ? from[k][at + x] - g[at + x] : g[at + x];
                Across(line, blurred.data(), uint32_t(w), c.k1, math::TAPS1, math::REACH1);
                for (size_t x = 0; x < w; ++x) (k == 0 ? out[at + x].x : k == 1 ? out[at + x].y : out[at + x].z) = blurred[x]; } });
    }
    void GmH2()
    {
        const size_t w = plan_.w; const F4* in = In<F4>(r3); F4* out = Out<F4>(r0); const MergeConsts& c = m;
        Rows(plan_.h, [=, &c](int y) { const size_t at = y * w; Line line(w + 2 * math::REACH2), blurred(w);
            for (int k = 0; k < 2; ++k) {
                for (size_t x = 0; x < w; ++x) { const float r = k ? in[at + x].z : in[at + x].y; line[x + math::REACH2] = r * r; }
                Across(line, blurred.data(), uint32_t(w), c.k2, math::TAPS2, math::REACH2);
                for (size_t x = 0; x < w; ++x) out[at + x] = k ? F4{out[at + x].x, blurred[x], 0.0f, 0.0f} : F4{blurred[x], 0.0f, 0.0f, 0.0f}; } });
    }
    bool AsItIs() const { const CutWords cut = *In<CutWords>(r7); return CutTrip(cut.active, cut.before) || CutTrip(cut.active, cut.after) || (m.epOn && cut.starts != m.epHost); }   // the centre
    // the shaders' Weights for a row, every `step`-th pixel from `first` on: f(x, band, w0, w1) where the band has grain
    template <class F> void Weigh(int y, uint32_t first, uint32_t step, F f) const
    {
        const size_t w = plan_.w; const F4* r = In<F4>(r4) + y * w; std::vector<F4> e(w); DownRow(In(r3), &e[0].x, 4 * w, plan_.h, y, m.k2, math::TAPS2, math::REACH2);
        for (uint32_t x = first; x < w; x += step) { const int band = math::BandOf(r[x].x); const float* b = m.s2[band]; if (b[3] == 0.0f) continue;
            f(x, band, math::Weight(e[x].x, r[x].y, b[0], b[1], b[2]), math::Weight(e[x].y, r[x].z, b[0], b[1], b[2])); }
    }
    void GmV2()
    {
        const size_t w = plan_.w; const float *g = In(r0), *before = In(r1), *after = In(r2); const bool as = AsItIs();
        Rows(plan_.h, [=, this](int y) { CentreRow(y); if (as) return;
            Weigh(y, 0, 1, [=, this](uint32_t x, int, float w0, float w1) { const size_t at = y * w + x; Store(x, y, ((g[at] + w0 * before[at]) + w1 * after[at]) / ((1.0f + w0) + w1)); }); });
    }
    void GmShare()
    {
        if (AsItIs()) return;
        ShareWords& sum = *Out<ShareWords>(r4); constexpr int step = math::SHARE_STEP;
        for (int y = step / 2; y < int(plan_.h); y += step) Weigh(y, step / 2, step, [&](uint32_t, int band, float w0, float w1) { sum.band[band].taken += uint32_t(math::Taken(w0, w1)); ++sum.band[band].seen; });
    }

    Plan plan_; Storage st; int threads_; MergeConsts m{}; const Step* s = nullptr;
    std::array<Raw, kShown> raw_{}; Shown shown_{}; std::array<std::vector<float>, kShown> codes_;   // the raw pictures and their luma in codes
    std::vector<std::vector<std::byte>> own_;
};

}  // namespace pm::grain
PM_EXACT_FLOAT_END
