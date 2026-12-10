#pragma warning(disable : 3203 3556)   // signed / unsigned compares of small indices; integer divides
static const int TAPS1 = 7, REACH1 = 3;   // sigma-1 gauss: taps, reach
static const float KEYS2 = 1.5f, KEYS3 = 2.5f;   // Keys cubic, a = -0.5: a + 2 and a + 3
static const float TILEC = 7.5f, CELLC = 3.5f;   // centres: a 16 tile, an 8 cell on the 4-pixel grid
static const int WROWS = 80, WSTR = 89;   // GaBlockS window: rows, padded row stride
static const int QLAST = 3;   // four offsets per pass: the last one
static const int MEDN = 9, RADIX_TOP = 24;   // 3x3 median; top byte shift of the radix median
cbuffer GA : register(b0) { float4 KG[8]; uint H, W, NY, NX; int R, CI, DOPARA, pa0; float PEN, BIAS; uint PNY, PNX; float SY, SX; uint pc0, pc1; uint OY, OX, pa1, pa2; };
Texture2D<float>  A  : register(t0);
Texture2D<float>  Bn : register(t1);
Texture2D<float2> Pc : register(t2);
RWTexture2D<float> Ao : register(u0);
#ifdef GA_DOUBLE
RWStructuredBuffer<uint2>  Bq   : register(u1);
RWStructuredBuffer<uint2>  Wd   : register(u7);
double LdW(uint i) { uint2 v = Wd[i]; return asdouble(v.x, v.y); }
double LdB(uint i) { uint2 v = Bq[i]; return asdouble(v.x, v.y); }
#else
RWStructuredBuffer<float>  Bq   : register(u1);
#endif
RWStructuredBuffer<float4> Call : register(u2);
RWStructuredBuffer<float4> Best : register(u3);
RWStructuredBuffer<float2> Fm   : register(u4);
RWTexture2D<float2>        Po   : register(u5);
RWStructuredBuffer<float2> Gm   : register(u6);
[numthreads(8, 8, 1)] void GaGaussH(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    precise float a = 0.0f;
    [unroll] for (int i = 0; i < TAPS1; ++i) a = a + KG[i].x * A[int2(clamp((int)id.x + i - REACH1, 0, (int)W - 1), (int)id.y)];
    Ao[id.xy] = a;
}
[numthreads(8, 8, 1)] void GaGaussV(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    precise float a = 0.0f;
    [unroll] for (int i = 0; i < TAPS1; ++i) a = a + KG[i].x * A[int2((int)id.x, clamp((int)id.y + i - REACH1, 0, (int)H - 1))];
    Ao[id.xy] = a;
}
[numthreads(8, 8, 1)] void GaBmean(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    int2 p = int2(id.xy) * 2;
    precise float s = ((A[p] + A[p + int2(1, 0)]) + A[p + int2(0, 1)]) + A[p + int2(1, 1)];
    Ao[id.xy] = s / 4.0f;
}
float2 PixF(int y, int x)
{
    precise float cy = ((float)y - TILEC) / 8.0f, cx = ((float)x - TILEC) / 8.0f;
    int y0 = clamp((int)floor(cy), 0, (int)NY - 1), y1 = clamp(y0 + 1, 0, (int)NY - 1), x0 = clamp((int)floor(cx), 0, (int)NX - 1), x1 = clamp(x0 + 1, 0, (int)NX - 1);
    precise float a = clamp(cy - (float)y0, 0.0f, 1.0f), b = clamp(cx - (float)x0, 0.0f, 1.0f), ma = 1.0f - a, mb = 1.0f - b;
    precise float2 f = ((Pc[int2(x0, y0)] * ma * mb + Pc[int2(x0, y1)] * a * mb) + Pc[int2(x1, y0)] * ma * b) + Pc[int2(x1, y1)] * a * b;
    return f;
}
[numthreads(8, 8, 1)] void GaWarpBil(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    float2 f = PixF((int)id.y, (int)id.x);
    precise float sy = clamp((float)id.y + f.x, 0.0f, (float)(H - 1)), sx = clamp((float)id.x + f.y, 0.0f, (float)(W - 1));
    int y0 = min((int)floor(sy), (int)H - 2), x0 = min((int)floor(sx), (int)W - 2);
#ifdef GA_DOUBLE
    double one = (double)1.0f; precise double ay = (double)sy - (double)(float)y0; precise double ax = (double)sx - (double)(float)x0;
    precise double my = one - ay; precise double mx = one - ax;
    precise double o = (((double)Bn[int2(x0, y0)] * my) * mx + ((double)Bn[int2(x0, y0 + 1)] * ay) * mx) + ((double)Bn[int2(x0 + 1, y0)] * my) * ax;
    o = o + ((double)Bn[int2(x0 + 1, y0 + 1)] * ay) * ax;
    uint lo, hi; asuint(o, lo, hi); Wd[id.y * W + id.x] = uint2(lo, hi);
#else
    precise float ay = sy - (float)y0, ax = sx - (float)x0;
    precise float o = ((Bn[int2(x0, y0)] * (1.0f - ay) * (1.0f - ax) + Bn[int2(x0, y0 + 1)] * ay * (1.0f - ax)) + Bn[int2(x0 + 1, y0)] * (1.0f - ay) * ax) + Bn[int2(x0 + 1, y0 + 1)] * ay * ax;
    Ao[id.xy] = o;
#endif
}
[numthreads(8, 8, 1)] void GaBlock(uint3 id : SV_DispatchThreadID)
{
    uint BY = H / 8, BX = W / 8; if (id.x >= BX || id.y >= BY) return;
    int n = 2 * R + 1, q = (int)id.z, dy = q / n - R, dx = q % n - R;
#ifdef GA_DOUBLE
    precise double s = (double)0.0f;
    for (int yy = 0; yy < 8; ++yy) { int y = (int)id.y * 8 + yy, ys = clamp(y + dy, 0, (int)H - 1);
        for (int xx = 0; xx < 8; ++xx) { int x = (int)id.x * 8 + xx, xs = clamp(x + dx, 0, (int)W - 1);
            if (pa0 == 0) { precise double d = (double)A[int2(x, y)] - LdW((uint)ys * W + (uint)xs); precise double qd = d * d; s = s + qd; }
            else { precise float d = A[int2(x, y)] - Bn[int2(xs, ys)]; precise float qf = d * d; s = s + (double)qf; } } }
    uint lo, hi; asuint(s, lo, hi); Bq[((uint)q * BY + id.y) * BX + id.x] = uint2(lo, hi);
#else
    precise float s = 0.0f;
    for (int yy = 0; yy < 8; ++yy) { int y = (int)id.y * 8 + yy, ys = clamp(y + dy, 0, (int)H - 1);
        for (int xx = 0; xx < 8; ++xx) { int x = (int)id.x * 8 + xx; precise float d = A[int2(x, y)] - Bn[int2(clamp(x + dx, 0, (int)W - 1), ys)]; s = s + d * d; } }
    Bq[((uint)q * BY + id.y) * BX + id.x] = s;
#endif
}
// P562 B1: GaBlockS = GaBlock's sums (float set only, R <= 8), one 8x8 group per 8x8 blocks: the clamped Bn window (64 + 2R)^2 once in groupshared
// (row stride 89, +1 pad per 8 columns: conflict-free), the thread's 64 A pixels in registers, all offsets q in one dispatch (4 interleaved sums).
// Each sum keeps GaBlock's exact order (y outer, x inner, s = s + d * d, precise): bit-identical Bq. Window (wy, wx) = Bn[clamp(X0 + wx), clamp(Y0 + wy)].
#ifndef GA_DOUBLE
groupshared float GbW[WROWS * WSTR];
[numthreads(8, 8, 1)] void GaBlockS(uint3 id : SV_DispatchThreadID, uint3 gt : SV_GroupThreadID, uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
    uint BY = H / 8, BX = W / 8; int n = 2 * R + 1, nn = n * n, ww = 64 + 2 * R;
    int X0 = (int)gid.x * 64 - R, Y0 = (int)gid.y * 64 - R;
    for (int i = (int)gi; i < ww * ww; i += 64) { int wy = i / ww, wx = i % ww;
        GbW[wy * WSTR + wx + (wx >> 3)] = Bn[int2(clamp(X0 + wx, 0, (int)W - 1), clamp(Y0 + wy, 0, (int)H - 1))]; }
    GroupMemoryBarrierWithGroupSync();
    if (id.x >= BX || id.y >= BY) return;
    float a[64];
    [unroll] for (int ay = 0; ay < 8; ++ay) { [unroll] for (int ax = 0; ax < 8; ++ax) a[ay * 8 + ax] = A[int2((int)id.x * 8 + ax, (int)id.y * 8 + ay)]; }
    int ry = (int)gt.y * 8, rx = (int)gt.x * 8;
    for (int q0 = 0; q0 < nn; q0 += 4) {
        int q1 = min(q0 + 1, nn - 1), q2 = min(q0 + 2, nn - 1), q3 = min(q0 + QLAST, nn - 1);
        int r0 = ry + q0 / n, r1 = ry + q1 / n, r2 = ry + q2 / n, r3 = ry + q3 / n, c0 = rx + q0 % n, c1 = rx + q1 % n, c2 = rx + q2 % n, c3 = rx + q3 % n;
        precise float s0 = 0.0f, s1 = 0.0f, s2 = 0.0f, s3 = 0.0f;
        [unroll] for (int yy = 0; yy < 8; ++yy) { [unroll] for (int xx = 0; xx < 8; ++xx) { float av = a[yy * 8 + xx];
            int e0 = c0 + xx, e1 = c1 + xx, e2 = c2 + xx, e3 = c3 + xx;
            precise float d0 = av - GbW[(r0 + yy) * WSTR + e0 + (e0 >> 3)]; s0 = s0 + d0 * d0;
            precise float d1 = av - GbW[(r1 + yy) * WSTR + e1 + (e1 >> 3)]; s1 = s1 + d1 * d1;
            precise float d2 = av - GbW[(r2 + yy) * WSTR + e2 + (e2 >> 3)]; s2 = s2 + d2 * d2;
            precise float d3 = av - GbW[(r3 + yy) * WSTR + e3 + (e3 >> 3)]; s3 = s3 + d3 * d3; } }
#ifdef GA_BLK_PERTURB
        s0 = asfloat(asuint(s0) + 1u); s1 = asfloat(asuint(s1) + 1u); s2 = asfloat(asuint(s2) + 1u); s3 = asfloat(asuint(s3) + 1u);   // P564 TEST ONLY negative control: +1 ulp
#endif
        Bq[((uint)q0 * BY + id.y) * BX + id.x] = s0;
        if (q0 + 1 < nn) Bq[((uint)(q0 + 1) * BY + id.y) * BX + id.x] = s1;
        if (q0 + 2 < nn) Bq[((uint)(q0 + 2) * BY + id.y) * BX + id.x] = s2;
        if (q0 + QLAST < nn) Bq[((uint)(q0 + QLAST) * BY + id.y) * BX + id.x] = s3;
    }
}
#endif
float Cost(int q, uint tx, uint ty)
{
    uint BY = H / 8, BX = W / 8, o = (uint)q * BY * BX; int n = 2 * R + 1, dy = q / n - R, dx = q % n - R;
#ifdef GA_DOUBLE
    double b00 = LdB(o + ty * BX + tx), b10 = LdB(o + (ty + 1) * BX + tx), b01 = LdB(o + ty * BX + tx + 1), b11 = LdB(o + (ty + 1) * BX + tx + 1);
    precise double pen = asdouble(pc0, pc1) * (double)(float)(dy * dy + dx * dx);
    precise float v;
    if (pa0 == 0) { precise double c = ((b00 + b10) + b01) + b11; precise double cp = c + pen; v = (float)cp; }
    else { precise float c = (((float)b00 + (float)b10) + (float)b01) + (float)b11; precise float cp = c + (float)pen; v = cp; }
#else
    precise float c = ((Bq[o + ty * BX + tx] + Bq[o + (ty + 1) * BX + tx]) + Bq[o + ty * BX + tx + 1]) + Bq[o + (ty + 1) * BX + tx + 1];
    precise float v = c + PEN * (float)(dy * dy + dx * dx);
#endif
    if (q == R * n + R) v = v * BIAS;
    return v;
}
float ParaF(float mm, float pp, float c)
{
    precise float den = (mm - 2.0f * c) + pp;
    if (!(den > 1.0f && c > 0.0f)) return 0.0f;
#ifdef GA_DOUBLE
    precise float num = 0.5f * (mm - pp); precise double qd = (double)num / (double)max(den, 1e-9f); precise float r = (float)qd;
#else
    precise float r = 0.5f * (mm - pp) / max(den, 1e-9f);
#endif
    return clamp(r, -0.5f, 0.5f);
}
[numthreads(8, 8, 1)] void GaPick(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= NX || id.y >= NY) return;
    int n = 2 * R + 1, nn = n * n, k = 0; float bv = Cost(0, id.x, id.y);
    for (int q = 1; q < nn; ++q) { float v = Cost(q, id.x, id.y); if (v < bv) { bv = v; k = q; } }
    float sv = asfloat(0x7f800000u); for (int q2 = 0; q2 < nn; ++q2) if (q2 != k) { float v = Cost(q2, id.x, id.y); if (v < sv) sv = v; }
    int jy = k / n, jx = k % n, n2 = 2 * R, jyc = clamp(jy, 1, n2 - 1), jxc = clamp(jx, 1, n2 - 1);
    float2 p = float2(0.0f, 0.0f);
    if (DOPARA != 0) { float c = Cost(jyc * n + jxc, id.x, id.y);
        if (jy > 0 && jy < n2) p.x = ParaF(Cost((jyc - 1) * n + jxc, id.x, id.y), Cost((jyc + 1) * n + jxc, id.x, id.y), c);
        if (jx > 0 && jx < n2) p.y = ParaF(Cost(jyc * n + jxc - 1, id.x, id.y), Cost(jyc * n + jxc + 1, id.x, id.y), c); }
    precise float2 fc = Pc[int2(id.xy)] + float2((float)(jy - R), (float)(jx - R));
    if (DOPARA != 0) fc = fc + p;
    uint t = id.y * NX + id.x;
    Call[t] = float4((float)k, bv, sv, 0.0f);
    if (CI == 0 || bv < Best[t].x) Best[t] = float4(bv, fc.x, fc.y, 0.0f);
}
// P564 A2: GaPickP = GaPick with GA_PK_L lanes per cell (64 / GA_PK_L cells per 64-thread group; float set only). Each lane scans q = lane, lane + L, ...
// (lane-local first min, strict <), then a group-shared tree reduce with the lowest index on ties = the serial strict-< first min (no NaN costs);
// the second best = min over q != k (order-free: no NaN, no -0); lane 0 then does GaPick's parabola and writes. Cost() unchanged: bit-identical Call/Best.
// Groups: linear index gid.y * 32768 + gid.x.
#ifndef GA_DOUBLE
#ifndef GA_PK_L
#define GA_PK_L 64
#endif
groupshared float GpV[64];
groupshared int GpK[64];
[numthreads(64, 1, 1)] void GaPickP(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
    const uint L = GA_PK_L, cpg = 64 / GA_PK_L, lane = gi % L, base = gi - lane;
    uint cell = (gid.y * 32768u + gid.x) * cpg + gi / L; bool ok = cell < NX * NY;
    uint tx = ok ? cell % NX : 0, ty = ok ? cell / NX : 0;
    int n = 2 * R + 1, nn = n * n, k = 0x7fffffff; float bv = asfloat(0x7f800000u);
    if (ok) { for (int q = (int)lane; q < nn; q += (int)L) { float v = Cost(q, tx, ty); if (k == 0x7fffffff || v < bv) { bv = v; k = q; } } }
    GpV[gi] = bv; GpK[gi] = k;
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint s = L / 2; s > 0; s >>= 1) {
        if (lane < s) { float v2 = GpV[gi + s]; int k2 = GpK[gi + s]; float v1 = GpV[gi]; int k1 = GpK[gi];
            if (v2 < v1 || (v2 == v1 && k2 < k1)) { GpV[gi] = v2; GpK[gi] = k2; } }
        GroupMemoryBarrierWithGroupSync(); }
    bv = GpV[base]; k = GpK[base];
    GroupMemoryBarrierWithGroupSync();
    float sv = asfloat(0x7f800000u);
    if (ok) { for (int q2 = (int)lane; q2 < nn; q2 += (int)L) if (q2 != k) { float v = Cost(q2, tx, ty); if (v < sv) sv = v; } }
    GpV[gi] = sv;
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint s2 = L / 2; s2 > 0; s2 >>= 1) {
        if (lane < s2) { float v2 = GpV[gi + s2]; if (v2 < GpV[gi]) GpV[gi] = v2; }
        GroupMemoryBarrierWithGroupSync(); }
    sv = GpV[base];
    if (!ok || lane != 0) return;
    int jy = k / n, jx = k % n, n2 = 2 * R, jyc = clamp(jy, 1, n2 - 1), jxc = clamp(jx, 1, n2 - 1);
    float2 p = float2(0.0f, 0.0f);
    if (DOPARA != 0) { float c = Cost(jyc * n + jxc, tx, ty);
        if (jy > 0 && jy < n2) p.x = ParaF(Cost((jyc - 1) * n + jxc, tx, ty), Cost((jyc + 1) * n + jxc, tx, ty), c);
        if (jx > 0 && jx < n2) p.y = ParaF(Cost(jyc * n + jxc - 1, tx, ty), Cost(jyc * n + jxc + 1, tx, ty), c); }
    precise float2 fc = Pc[int2(tx, ty)] + float2((float)(jy - R), (float)(jx - R));
    if (DOPARA != 0) fc = fc + p;
    uint t = ty * NX + tx;
    Call[t] = float4((float)k, bv, sv, 0.0f);
    if (CI == 0 || bv < Best[t].x) Best[t] = float4(bv, fc.x, fc.y, 0.0f);
}
#endif
[numthreads(8, 8, 1)] void GaMed3(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= NX || id.y >= NY) return;
    float2 o;
    [unroll] for (int c = 0; c < 2; ++c) { float w[9]; int i = 0;
        for (int a = -1; a <= 1; ++a) for (int b = -1; b <= 1; ++b) { float4 v = Best[(uint)clamp((int)id.y + a, 0, (int)NY - 1) * NX + (uint)clamp((int)id.x + b, 0, (int)NX - 1)]; w[i++] = c == 0 ? v.y : v.z; }
        for (int s = 1; s < MEDN; ++s) { float x = w[s]; int j = s - 1; while (j >= 0 && w[j] > x) { w[j + 1] = w[j]; --j; } w[j + 1] = x; }
        o[c] = w[4]; }
    Fm[id.y * NX + id.x] = o;
}
groupshared float gsv[1024];
#ifdef GA_MED_EXACT
// P588g TEST ONLY (PUSHMPC_TEST_GRAIN_MERGE_MEDIAN=exact with FULL=1): the EXACT median of all PNY*PNX tiles of Fm (any N), one group of 1024:
// radix select on order-preserving float keys (4 passes x 8 bits, group-shared histogram, thread 0 scans the 256 bins), k = n/2 (+ n/2-1 for even n),
// m = medianf (even n: (a+b)/2), Gm[0] = 2 * m. Values equal the reference's std::sort median (only -0 vs +0 order may differ).
groupshared uint gmh[256]; groupshared uint gms[2];
uint GaMedKey(float f) { uint u = asuint(f); return (u & 0x80000000u) ? ~u : (u | 0x80000000u); }
float GaMedVal(uint k) { return asfloat((k & 0x80000000u) ? (k & 0x7fffffffu) : ~k); }
float GaMedSel(uint n, uint kth, int c, uint i)
{
    uint pre = 0, msk = 0, k = kth;
    for (int sh = RADIX_TOP; sh >= 0; sh -= 8) {
        if (i < 256) gmh[i] = 0;
        GroupMemoryBarrierWithGroupSync();
        for (uint t = i; t < n; t += 1024) { uint key = GaMedKey(c == 0 ? Fm[t].x : Fm[t].y); if ((key & msk) == pre) InterlockedAdd(gmh[(key >> (uint)sh) & 255u], 1u); }
        GroupMemoryBarrierWithGroupSync();
        if (i == 0) { uint acc = 0, b = 0; for (; b < 255u; ++b) { uint h = gmh[b]; if (acc + h > k) break; acc += h; } gms[0] = b; gms[1] = k - acc; }
        GroupMemoryBarrierWithGroupSync();
        pre |= gms[0] << (uint)sh; k = gms[1]; msk |= 255u << (uint)sh;
        GroupMemoryBarrierWithGroupSync();
    }
    return GaMedVal(pre);
}
[numthreads(1024, 1, 1)] void GaMedian(uint3 id : SV_GroupThreadID)
{
    uint n = PNY * PNX, i = id.x; float2 md;
    [unroll] for (int c = 0; c < 2; ++c) {
        float hi = GaMedSel(n, n / 2, c, i);
        precise float m = hi;
        if ((n & 1u) == 0u) { float lo = GaMedSel(n, n / 2 - 1, c, i); precise float s = (lo + hi) / 2.0f; m = s; }
        md[c] = 2.0f * m; }
    if (i == 0) Gm[0] = md;
}
#else
[numthreads(1024, 1, 1)] void GaMedian(uint3 id : SV_GroupThreadID)
{
#ifdef GA_MED_STRIDE
    // P560 TEST ONLY stand-in (PUSHMPC_TEST_GRAIN_MERGE_FULL=1): the median of a strided subsample Fm[i * st], st = pa1 (>= 1), n = ceil(N / st) <= 1024
    uint st = max(pa1, 1u), n = (PNY * PNX + st - 1) / st, i = id.x; float2 md;
    [unroll] for (int c = 0; c < 2; ++c) {
        gsv[i] = i < n ? (c == 0 ? Fm[i * st].x : Fm[i * st].y) : asfloat(0x7f800000u);
#else
    uint n = PNY * PNX, i = id.x; float2 md;
    [unroll] for (int c = 0; c < 2; ++c) {
        gsv[i] = i < n ? (c == 0 ? Fm[i].x : Fm[i].y) : asfloat(0x7f800000u);
#endif
        GroupMemoryBarrierWithGroupSync();
        for (uint k = 2; k <= 1024; k <<= 1) for (uint j = k >> 1; j > 0; j >>= 1) {
            uint l = i ^ j;
            if (l > i) { float a = gsv[i], b = gsv[l]; bool up = (i & k) == 0; if (up ? (a > b) : (a < b)) { gsv[i] = b; gsv[l] = a; } }
            GroupMemoryBarrierWithGroupSync(); }
        precise float m = (n & 1u) ? gsv[n / 2] : (gsv[n / 2 - 1] + gsv[n / 2]) / 2.0f;
        md[c] = 2.0f * m;
        GroupMemoryBarrierWithGroupSync(); }
    if (i == 0) Gm[0] = md;
}
#endif
[numthreads(8, 8, 1)] void GaCand(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= NX || id.y >= NY) return;
    float2 o;
    precise float cy = ((float)id.y * 4.0f + CELLC - TILEC) / 8.0f, cx = ((float)id.x * 4.0f + CELLC - TILEC) / 8.0f;
    if (CI == 0) {
        int y0 = clamp((int)floor(cy), 0, (int)PNY - 1), y1 = clamp(y0 + 1, 0, (int)PNY - 1), x0 = clamp((int)floor(cx), 0, (int)PNX - 1), x1 = clamp(x0 + 1, 0, (int)PNX - 1);
        precise float a = clamp(cy - (float)y0, 0.0f, 1.0f), b = clamp(cx - (float)x0, 0.0f, 1.0f), ma = 1.0f - a, mb = 1.0f - b;
        precise float2 f = ((Fm[y0 * PNX + x0] * ma * mb + Fm[y1 * PNX + x0] * a * mb) + Fm[y0 * PNX + x1] * ma * b) + Fm[y1 * PNX + x1] * a * b;
        o = 2.0f * f;
    } else if (CI == 1) {
        int iy = clamp((int)round(cy), 0, (int)PNY - 1), ix = clamp((int)round(cx), 0, (int)PNX - 1);
        o = 2.0f * Fm[iy * PNX + ix];
    } else o = Gm[0];
    Po[id.xy] = o;
}
[numthreads(8, 8, 1)] void GaField(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= NX || id.y >= NY) return;
    uint t = id.y * NX + id.x;
    Po[id.xy] = CI == 0 ? Fm[t] : Best[t].yz;
}
float KeysA(float t)
{
    t = abs(t); precise float t2 = t * t; precise float t3 = t2 * t;
    if (t <= 1.0f) { precise float v = (KEYS2 * t3 - KEYS3 * t2) + 1.0f; return v; }
    if (t < 2.0f) { precise float v = ((-0.5f * t3 + KEYS3 * t2) - 4.0f * t) + 2.0f; return v; }
    return 0.0f;
}
#ifdef GA_DOUBLE
float KeysD(double t)
{
    if (t < (double)0.0f) t = -t; precise double t2 = t * t; precise double t3 = t2 * t;
    if (t <= (double)1.0f) { precise double v = ((double)KEYS2 * t3 - (double)KEYS3 * t2) + (double)1.0f; return (float)v; }
    if (t < (double)2.0f) { precise double v = (((double)(-0.5f) * t3 + (double)KEYS3 * t2) - (double)4.0f * t) + (double)2.0f; return (float)v; }
    return 0.0f;
}
#endif
[numthreads(8, 8, 1)] void GaWarpBic(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    float2 f = PixF((int)id.y, (int)id.x);
    precise float sy = (float)id.y + f.x; precise float sx = (float)id.x + f.y;
    sy = clamp(sy, 0.0f, (float)(H - 1)); sx = clamp(sx, 0.0f, (float)(W - 1));
    float fy = floor(sy), fx = floor(sx); int y0 = (int)fy, x0 = (int)fx; precise float ty = sy - fy; precise float tx = sx - fx;
    float wy[4], wx[4];
#ifdef GA_DOUBLE
    [unroll] for (int k = 0; k < 4; ++k) { wy[k] = KeysD((double)ty - (double)(float)(k - 1)); wx[k] = KeysD((double)tx - (double)(float)(k - 1)); }
#else
    [unroll] for (int k = 0; k < 4; ++k) { wy[k] = KeysA(ty - (float)(k - 1)); wx[k] = KeysA(tx - (float)(k - 1)); }
#endif
    precise float o = 0.0f;
    [unroll] for (int i = 0; i < 4; ++i) { int yy = clamp(y0 + i - 1, 0, (int)H - 1); precise float a = 0.0f;
        [unroll] for (int j = 0; j < 4; ++j) { precise float m = wx[j] * Bn[int2(clamp(x0 + j - 1, 0, (int)W - 1), yy)]; a = a + m; }
        precise float mo = wy[i] * a; o = o + mo; }
    Ao[id.xy] = o;
}
// R7b-5e-2b (P476): GA_SD_SEED: the integer seed comes from the GPU phasecorr Sd buffer at t4 (asint .xy; int -> float exact, |seed| <= 256)
#ifdef GA_SD_SEED
StructuredBuffer<uint4> SdIn : register(t4);
float2 SeedYX() { uint4 v = SdIn[0]; return float2((float)asint(v.x), (float)asint(v.y)); }
#else
float2 SeedYX() { return float2(SY, SX); }
#endif
[numthreads(8, 8, 1)] void GaPix(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    precise float2 f = PixF((int)id.y, (int)id.x) + SeedYX();
    Po[id.xy] = f;
}
// R7b-4 (P449): GaQuarterMean: Ao (H x W = input / 4) = 4x4 block means of A (row-major sum, / 16), the phasecorr input.
[numthreads(8, 8, 1)] void GaQuarterMean(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    precise float s = 0.0f;
    [unroll] for (int a = 0; a < 4; ++a) [unroll] for (int b = 0; b < 4; ++b) s = s + A[int2(4 * (int)id.x + b, 4 * (int)id.y + a)];
    precise float m = s / 16.0f;
    Ao[id.xy] = m;
}
// R7b-5 (P452): GaCodesIn: Ao (H x W, float codes) = Su[clamp(y + SY), clamp(x + SX)] >> 6 (a codes << 6 crop; SY SX = 0 or the integer
// seed: the reference's seeded neighbour N(clamp(y + sy), clamp(x + sx)) with the clamp at the crop's own edge).
Texture2D<uint> Su : register(t3);
[numthreads(8, 8, 1)] void GaCodesIn(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    float2 sd = SeedYX(); int y = clamp((int)id.y + (int)sd.x, 0, (int)H - 1), x = clamp((int)id.x + (int)sd.y, 0, (int)W - 1);
#ifdef GA_NV12
    Ao[id.xy] = (float)(Su[int2(x + (int)OX, y + (int)OY)] << 2);   // P515: 8-bit luma (the meter's CPU conversion: u << 2)
#else
    Ao[id.xy] = (float)(Su[int2(x + (int)OX, y + (int)OY)] >> 6);   // P515: OY OX = the tile's origin in the stacked capture (0 for the =2 crop)
#endif
}
