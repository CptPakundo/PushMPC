#pragma warning(disable : 3556)   // integer divides: the sizes are powers of two or tiny
// The seed: one whole shift for the picture (a multiple of 4), by phase correlation of two 512 tiles' 4 x 4 means, in single precision. It is the place of the
// highest peak, so it equals the reference in doubles (grain_meter.h phasecorr); egress_contract_test's module grain_seed holds the two against each other.
#include "../../logic/picture/grain_math.h"   // NONE, FLOOR
cbuffer C : register(b0) { uint N; uint INV; uint COL; uint BASE; };
// inputs: the GaQuarterMean R32_FLOAT textures (N x N)
Texture2D<float> Qa : register(t0);
Texture2D<float> Qb : register(t1);
float Q(uint k, uint i) { int3 p = int3(i % N, i / N, 0); return k == 0 ? Qa.Load(p) : Qb.Load(p); }
StructuredBuffer<float>  Win : register(t2);   // the Hann window (N)
StructuredBuffer<float2> Tw  : register(t3);   // twiddles (re, im), forward (N-1) then inverse (N-1)
RWStructuredBuffer<float2> B  : register(u0);   // complex: [0, N*N) = F(a), [N*N, 2N*N) = F(b), [2N*N, 3N*N) = X
RWStructuredBuffer<float>  Mn : register(u1);   // means (2)
RWStructuredBuffer<uint4>  Sd : register(u2);   // seed {sy, sx, gap as float bits, 0}
groupshared float gs[128];
groupshared float2 gz[128];
groupshared float pb1[128], pb2[128]; groupshared uint pbi[128];
// (1) mean: thread t sums row t in order, then thread 0 sums the row sums in order. Group id x = input k.
[numthreads(128, 1, 1)] void PcMean(uint3 g : SV_GroupID, uint t : SV_GroupIndex)
{
    precise float s = 0.0f; for (uint x = 0; x < N; ++x) s = s + Q(g.x, t * N + x);
    gs[t] = s; GroupMemoryBarrierWithGroupSync();
    if (t == 0) { precise float m = 0.0f; for (uint y = 0; y < N; ++y) m = m + gs[y]; m = m / (float)(N * N); Mn[g.x] = m; }
}
// (2) minus mean x Hann; dispatch (N*N/64, 2)
[numthreads(64, 1, 1)] void PcPrep(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x, k = id.y; precise float wv = Win[i / N] * Win[i % N]; precise float v = (Q(k, i) - Mn[k]) * wv;
    B[k * N * N + i] = float2(v, 0.0f);
}
// (3,4,6) 1D FFT of one line per group (N = 128, 64 threads): bit reverse, stages with the CPU twiddle table, x 1/N if inverse.
uint Rev(uint i) { return reversebits(i) >> (32 - firstbithigh(N)); }
[numthreads(64, 1, 1)] void PcFft(uint3 g : SV_GroupID, uint t : SV_GroupIndex)
{
    uint base = BASE + g.y * N * N, L = g.x;
    for (uint r = 0; r < 2; ++r) { uint p = t + r * 64; gz[Rev(p)] = B[base + (COL ? p * N + L : L * N + p)]; }
    GroupMemoryBarrierWithGroupSync();
    for (uint len = 2; len <= N; len <<= 1) {
        uint h = len >> 1, i = (t / h) * len, k = t % h; float2 w = Tw[INV * (N - 1) + h - 1 + k];
        float2 u = gz[i + k], a = gz[i + k + h];
        precise float2 v = float2(a.x * w.x - a.y * w.y, a.x * w.y + a.y * w.x);
        GroupMemoryBarrierWithGroupSync();
        precise float2 s = u + v; precise float2 d = u - v; gz[i + k] = s; gz[i + k + h] = d;
        GroupMemoryBarrierWithGroupSync();
    }
    for (uint r2 = 0; r2 < 2; ++r2) { uint p = t + r2 * 64; B[base + (COL ? p * N + L : L * N + p)] = INV ? gz[p] / (float)N : gz[p]; }
}
// (5) cross power F(b) conj(F(a)) / (its magnitude + FLOOR)
[numthreads(64, 1, 1)] void PcCross(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x; float2 a = B[i], b = B[N * N + i];
    precise float2 c = float2(b.x * a.x + b.y * a.y, b.y * a.x - b.x * a.y);
    B[2 * N * N + i] = c / (length(c) + FLOOR);
}
// (7) argmax (first maximum, top-two gap) over the real part: thread t scans row t in order, thread 0 merges rows in order.
[numthreads(128, 1, 1)] void PcArg(uint t : SV_GroupIndex)
{
    float b1 = NONE, b2 = NONE; uint bi = 0;
    for (uint x = 0; x < N; ++x) { uint i = t * N + x; float v = B[2 * N * N + i].x; if (v > b1) { b2 = b1; b1 = v; bi = i; } else if (v > b2) b2 = v; }
    pb1[t] = b1; pb2[t] = b2; pbi[t] = bi; GroupMemoryBarrierWithGroupSync();
    if (t == 0) { float c1 = NONE, c2 = NONE; uint ci = 0;
        for (uint y = 0; y < N; ++y) { if (pb1[y] > c1) { c2 = max(c1, pb2[y]); c1 = pb1[y]; ci = pbi[y]; } else c2 = max(c2, pb1[y]); }
        int iy = (int)(ci / N), ix = (int)(ci % N), n2 = (int)N / 2, dy = iy < n2 ? iy : iy - (int)N, dx = ix < n2 ? ix : ix - (int)N;
        Sd[0] = uint4(asuint(4 * dy), asuint(4 * dx), asuint(c1 - c2), 0u); }
}
