#pragma warning(disable : 3556)   // integer divides: the sizes are powers of two or tiny
static const uint RESCALES = 12;   // steps that bring a magnitude into the range of the float square root: x 2^100 (root x 2^-50) below TINY, the reverse above HUGE_
static const double TINY = 1e-30, HUGE_ = 1e30, UP100 = 1.2676506002282294e30, DN50 = 8.8817841970012523e-16, DN100 = 7.8886090522101181e-31, UP50 = 1125899906842624.0;
static const double NONE = -1e300;   // below every correlation value
cbuffer C : register(b0) { uint N; uint INV; uint COL; uint BASE; };
// inputs: the GaQuarterMean R32_FLOAT textures (N x N)
Texture2D<float> Qa : register(t0);
Texture2D<float> Qb : register(t1);
float Q(uint k, uint i) { int3 p = int3(i % N, i / N, 0); return k == 0 ? Qa.Load(p) : Qb.Load(p); }
StructuredBuffer<uint4> Win : register(t2);   // .xy = wy[i], .zw = wx[i]
StructuredBuffer<uint4> Tw  : register(t3);   // twiddles, forward (N-1) then inverse (N-1); .xy re .zw im
RWStructuredBuffer<uint4> B  : register(u0);   // complex doubles: [0, N*N) = F(a), [N*N, 2N*N) = F(b), [2N*N, 3N*N) = X
RWStructuredBuffer<uint2> Mn : register(u1);   // means (2)
RWStructuredBuffer<uint4> Sd : register(u2);   // seed {sy, sx, gap lo, gap hi}
double D(uint2 v) { return asdouble(v.x, v.y); }
uint2 U(double d) { uint lo, hi; asuint(d, lo, hi); return uint2(lo, hi); }
double2 LdC(uint i) { uint4 v = B[i]; return double2(asdouble(v.x, v.y), asdouble(v.z, v.w)); }
void StC(uint i, double2 c) { B[i] = uint4(U(c.x), U(c.y)); }
groupshared double gs[128];
groupshared double gr[128], gi[128];
groupshared double pb1[128], pb2[128]; groupshared uint pbi[128];
// (1) mean: thread t sums row t in order (double), then thread 0 sums the row sums in order. Group id x = input k.
[numthreads(128, 1, 1)] void PcMean(uint3 g : SV_GroupID, uint t : SV_GroupIndex)
{
    precise double s = 0.0; for (uint x = 0; x < N; ++x) s = s + (double)Q(g.x, t * N + x);
    gs[t] = s; GroupMemoryBarrierWithGroupSync();
    if (t == 0) { precise double m = 0.0; for (uint y = 0; y < N; ++y) m = m + gs[y]; m = m / (double)(N * N); Mn[g.x] = U(m); }
}
// (2) minus mean x Hann; dispatch (N*N/64, 2)
[numthreads(64, 1, 1)] void PcPrep(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x, k = id.y, y = i / N, x = i % N; uint4 w = Win[y], w2 = Win[x];
    precise double wv = D(w.xy) * D(w2.zw); precise double v = ((double)Q(k, i) - D(Mn[k])) * wv;
    StC(k * N * N + i, double2(v, 0.0));
}
// (3,4,6) 1D FFT of one line per group (N = 128, 64 threads), as Fft1: bit reverse, stages with the CPU twiddle table, x 1/N if inverse.
uint Rev(uint i) { return reversebits(i) >> (32 - firstbithigh(N)); }
[numthreads(64, 1, 1)] void PcFft(uint3 g : SV_GroupID, uint t : SV_GroupIndex)
{
    uint base = BASE + g.y * N * N, L = g.x;
    for (uint r = 0; r < 2; ++r) { uint p = t + r * 64; uint e = COL ? p * N + L : L * N + p; double2 c = LdC(base + e); uint q = Rev(p); gr[q] = c.x; gi[q] = c.y; }
    GroupMemoryBarrierWithGroupSync();
    for (uint len = 2; len <= N; len <<= 1) {
        uint h = len >> 1, i = (t / h) * len, k = t % h; uint4 w = Tw[INV * (N - 1) + h - 1 + k];
        precise double wr = asdouble(w.x, w.y), wi = asdouble(w.z, w.w);
        precise double ur = gr[i + k], ui = gi[i + k], ar = gr[i + k + h], ai = gi[i + k + h];
        precise double vr = ar * wr - ai * wi; precise double vi = ar * wi + ai * wr;
        GroupMemoryBarrierWithGroupSync();
        gr[i + k] = ur + vr; gi[i + k] = ui + vi; gr[i + k + h] = ur - vr; gi[i + k + h] = ui - vi;
        GroupMemoryBarrierWithGroupSync();
    }
    precise double sc = 1.0 / (double)N;
    for (uint r2 = 0; r2 < 2; ++r2) { uint p = t + r2 * 64; uint e = COL ? p * N + L : L * N + p; precise double xr = gr[p], xi = gi[p];
        if (INV) { xr = xr * sc; xi = xi * sc; } StC(base + e, double2(xr, xi)); }
}
// (5) cross power F(b) conj(F(a)) / (|c| + 1e-9); |c| = float sqrt + 2 Newton steps in double (SM5 has no double sqrt)
[numthreads(64, 1, 1)] void PcCross(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x; double2 a = LdC(i), b = LdC(N * N + i);
    precise double cr = b.x * a.x - b.y * (-a.y); precise double ci = b.x * (-a.y) + b.y * a.x;
    precise double m2 = cr * cr + ci * ci; precise double ms = m2; precise double f = 1.0;
    [loop] for (uint it = 0; it < RESCALES && ms > 0.0 && ms < TINY; ++it) { ms = ms * UP100; f = f * DN50; }   // x 2^100, root x 2^-50
    [loop] for (uint it2 = 0; it2 < RESCALES && ms > HUGE_; ++it2) { ms = ms * DN100; f = f * UP50; }
    precise double s = (double)sqrt((float)ms) * f;   // float start (SM5 has no double sqrt), kept in float range by power-of-2 scaling
    if (m2 > 0.0) { s = 0.5 * (s + m2 / s); s = 0.5 * (s + m2 / s); s = 0.5 * (s + m2 / s); } else s = 0.0;
    precise double dn = s + 1e-9; StC(2 * N * N + i, double2(cr / dn, ci / dn));
}
// (7) argmax (first maximum, top-two gap) over the real part: thread t scans row t in order, thread 0 merges rows in order.
[numthreads(128, 1, 1)] void PcArg(uint t : SV_GroupIndex)
{
    double b1 = NONE, b2 = NONE; uint bi = 0;
    for (uint x = 0; x < N; ++x) { uint i = t * N + x; double v = LdC(2 * N * N + i).x; if (v > b1) { b2 = b1; b1 = v; bi = i; } else if (v > b2) b2 = v; }
    pb1[t] = b1; pb2[t] = b2; pbi[t] = bi; GroupMemoryBarrierWithGroupSync();
    if (t == 0) { double c1 = NONE, c2 = NONE; uint ci = 0;
        for (uint y = 0; y < N; ++y) { if (pb1[y] > c1) { c2 = max(c1, pb2[y]); c1 = pb1[y]; ci = pbi[y]; } else c2 = max(c2, pb1[y]); }
        int iy = (int)(ci / N), ix = (int)(ci % N); int n2 = (int)N / 2; int dy = iy < n2 ? iy : iy - (int)N, dx = ix < n2 ? ix : ix - (int)N;
        precise double gp = c1 - c2; Sd[0] = uint4(asuint(4 * dy), asuint(4 * dx), U(gp)); }
}
// P641g TEST ONLY (CUT=g ring stage): sub-pixel refinement of the PcArg peak: 3-point parabola per axis on the real part of X around the peak (wrapped),
// offset clamped to [-0.5, 0.5] (0 if the peak is not a strict local maximum); Sf = float4(4 (dy + fy), 4 (dx + fx), 0, 0) in full-res px. Sd unchanged.
RWStructuredBuffer<float4> Sf : register(u3);
float PcV(int y, int x) { int n = (int)N; uint i = (uint)(((y % n) + n) % n) * N + (uint)(((x % n) + n) % n); return (float)LdC(2 * N * N + i).x; }
float PcPara(float a, float b, float c) { float d = a - 2.0f * b + c; return d < 0.0f ? clamp(0.5f * (a - c) / d, -0.5f, 0.5f) : 0.0f; }
[numthreads(1, 1, 1)] void PcSub(uint t : SV_GroupIndex)
{
    int dy = asint(Sd[0].x) / 4, dx = asint(Sd[0].y) / 4; float v0 = PcV(dy, dx);
    float fy = PcPara(PcV(dy - 1, dx), v0, PcV(dy + 1, dx)), fx = PcPara(PcV(dy, dx - 1), v0, PcV(dy, dx + 1));
    Sf[0] = float4(4.0f * ((float)dy + fy), 4.0f * ((float)dx + fx), 0.0f, 0.0f);
}
