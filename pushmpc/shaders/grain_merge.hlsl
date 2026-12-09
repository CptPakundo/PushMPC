static const int TAPS1 = 7, REACH1 = 3;   // sigma-1 gauss: taps, reach; sigma 2 below
static const int TAPS2 = 13, REACH2 = 6;
static const float KEYS2 = 1.5f, KEYS3 = 2.5f;   // Keys cubic, a = -0.5: a + 2 and a + 3
static const float EDGE1 = 192.0f, EDGE2 = 320.0f, EDGE3 = 448.0f, EDGE4 = 576.0f, EDGE5 = 704.0f;   // lower edges of the luma bands 1..5 (10-bit codes)
static const int BAND3 = 3, BAND5 = 5;
static const float TO8 = 0.25f;   // 10-bit units -> 8-bit code
cbuffer GM : register(b0) { float4 K1[8]; float4 K2[16]; float4 SB[8]; uint W, H, p0, p1; float CA, CD; uint CN, CK; };
Texture2D<uint>   Gt : register(t0);
#ifdef GM_WSF
Texture2D<float>  W0 : register(t1);
Texture2D<float>  W1 : register(t2);
#define CW(t, p) (t[p])
#else
Texture2D<uint>   W0 : register(t1);
Texture2D<uint>   W1 : register(t2);
#define CW(t, p) Cd(t, p)
#endif
Texture2D<float4> Ti : register(t3);
Texture2D<float4> T2 : register(t4);
RWTexture2D<float4> To : register(u0);
RWTexture2D<uint>   Out : register(u1);
int2 C2(int x, int y) { return int2(clamp(x, 0, (int)W - 1), clamp(y, 0, (int)H - 1)); }
#ifdef GM_NV12
float Cd(Texture2D<uint> t, int2 p) { return (float)(t[p] << 2); }   // P566 (N6): 8-bit NV12 luma (R8_UINT) in 10-bit code units (x4, exact)
#else
float Cd(Texture2D<uint> t, int2 p) { return (float)(t[p] >> 6); }
#endif
Texture2D<uint>   Ns : register(t5);   // GmWarp source (codes << 6)
Texture2D<float2> Fl : register(t6);   // GmWarp flow: .x = dy, .y = dx (source position = pixel + flow)
RWTexture2D<float> Wo : register(u2);  // GmWarp out
// P527 (cut safety Step 1 (i)): whole-frame cut statistic. GmCut: one 16x16 group per block of the active picture; block means of Gt, W0, W1
// (codes); active iff any mean > CA (72 = 64 + 8, black bars masked); changed vs Wk iff |mean(Gt) - mean(Wk)| > CD (16); InterlockedAdd into Cc
// (0 active, 1 changed vs W0, 2 changed vs W1; cleared each merge). GmV2 reads it as Cf: CN x changed > CK x active (10, 3) on either side => Out = Gt.
Buffer<uint>   Cf : register(t7);
RWBuffer<uint> Cc : register(u3);
groupshared float GsG[256], GsA[256], GsB[256];
#ifdef GM_SHIFT
StructuredBuffer<float4> S0 : register(t8);   // P641g: the sub-pixel GPU phasecorr seed {sy, sx} (PcSub) of W0 (t-1) / W1 (t+1)
StructuredBuffer<float4> S1 : register(t9);
#ifdef GM_WSF
float Bl0(float x, float y) { float fx = floor(x), fy = floor(y), ax = x - fx, ay = y - fy; int ix = (int)fx, iy = (int)fy;
    return lerp(lerp(CW(W0, C2(ix, iy)), CW(W0, C2(ix + 1, iy)), ax), lerp(CW(W0, C2(ix, iy + 1)), CW(W0, C2(ix + 1, iy + 1)), ax), ay); }
float Bl1(float x, float y) { float fx = floor(x), fy = floor(y), ax = x - fx, ay = y - fy; int ix = (int)fx, iy = (int)fy;
    return lerp(lerp(CW(W1, C2(ix, iy)), CW(W1, C2(ix + 1, iy)), ax), lerp(CW(W1, C2(ix, iy + 1)), CW(W1, C2(ix + 1, iy + 1)), ax), ay); }
#else
float Bl0(float x, float y) { float fx = floor(x), fy = floor(y), ax = x - fx, ay = y - fy; int ix = (int)fx, iy = (int)fy;
    return lerp(lerp(Cd(W0, C2(ix, iy)), Cd(W0, C2(ix + 1, iy)), ax), lerp(Cd(W0, C2(ix, iy + 1)), Cd(W0, C2(ix + 1, iy + 1)), ax), ay); }
float Bl1(float x, float y) { float fx = floor(x), fy = floor(y), ax = x - fx, ay = y - fy; int ix = (int)fx, iy = (int)fy;
    return lerp(lerp(Cd(W1, C2(ix, iy)), Cd(W1, C2(ix + 1, iy)), ax), lerp(Cd(W1, C2(ix, iy + 1)), Cd(W1, C2(ix + 1, iy + 1)), ax), ay); }
#endif
#endif
[numthreads(16, 16, 1)] void GmCut(uint3 id : SV_DispatchThreadID, uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
    bool inside = id.x < W && id.y < H;
#ifdef GM_SHIFT
    float4 sd = float4(S0[0].x, S0[0].y, S1[0].x, S1[0].y);   // P641g: neighbour k bilinear at pixel + its sub-pixel phasecorr seed (sy, sx), taps clamped
    GsG[gi] = inside ? Cd(Gt, int2(id.xy)) : 0.0f; GsA[gi] = inside ? Bl0((float)id.x + sd.y, (float)id.y + sd.x) : 0.0f; GsB[gi] = inside ? Bl1((float)id.x + sd.w, (float)id.y + sd.z) : 0.0f;
#else
    GsG[gi] = inside ? Cd(Gt, int2(id.xy)) : 0.0f; GsA[gi] = inside ? CW(W0, int2(id.xy)) : 0.0f; GsB[gi] = inside ? CW(W1, int2(id.xy)) : 0.0f;
#endif
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint k = 128; k > 0; k >>= 1) { if (gi < k) { GsG[gi] += GsG[gi + k]; GsA[gi] += GsA[gi + k]; GsB[gi] += GsB[gi + k]; } GroupMemoryBarrierWithGroupSync(); }
    if (gi != 0) return;
    float n = (float)(min(16u, W - gid.x * 16u) * min(16u, H - gid.y * 16u));
    float mg = GsG[0] / n, ma = GsA[0] / n, mb = GsB[0] / n;
    if (!(mg > CA || ma > CA || mb > CA)) return;
    uint o; InterlockedAdd(Cc[0], 1u, o);
    if (abs(mg - ma) > CD) InterlockedAdd(Cc[1], 1u, o);
    if (abs(mg - mb) > CD) InterlockedAdd(Cc[2], 1u, o);
}
// P529: GmEpoch (1 thread, after GmCut): Cc[3] = the persistent cut epoch (never cleared per merge; cleared with the host count on a discontinuity);
// +1 on a trip vs W0 (the host CutTrip rule). GmV2 passes the centre through while p1 (enable) and Cf[3] != p0 (the host count its levels belong to).
[numthreads(1, 1, 1)] void GmEpoch(uint3 id : SV_DispatchThreadID) { uint a = Cc[0]; if (a > 0u && CN * Cc[1] > CK * a) Cc[3] = Cc[3] + 1u; }
float Keys(float t)
{
    t = abs(t); precise float t2 = t * t; precise float t3 = t2 * t;
    if (t <= 1.0f) { precise float v = (KEYS2 * t3 - KEYS3 * t2) + 1.0f; return v; }
    if (t < 2.0f) { precise float v = ((-0.5f * t3 + KEYS3 * t2) - 4.0f * t) + 2.0f; return v; }
    return 0.0f;
}
[numthreads(8, 8, 1)] void GmWarp(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    float2 f = Fl[id.xy];
    precise float sy = (float)id.y + f.x; precise float sx = (float)id.x + f.y;
    sy = clamp(sy, 0.0f, (float)(H - 1)); sx = clamp(sx, 0.0f, (float)(W - 1));
    float fy = floor(sy), fx = floor(sx); int y0 = (int)fy, x0 = (int)fx; precise float ty = sy - fy; precise float tx = sx - fx;
    float wy[4], wx[4];
    [unroll] for (int k = 0; k < 4; ++k) { wy[k] = Keys(ty - (float)(k - 1)); wx[k] = Keys(tx - (float)(k - 1)); }
    precise float o = 0.0f;
    [unroll] for (int i = 0; i < 4; ++i) { int yy = clamp(y0 + i - 1, 0, (int)H - 1); precise float a = 0.0f;
        [unroll] for (int j = 0; j < 4; ++j) { precise float m = wx[j] * Cd(Ns, int2(clamp(x0 + j - 1, 0, (int)W - 1), yy)); a = a + m; }
        precise float mo = wy[i] * a; o = o + mo; }
    Wo[id.xy] = o;
}
[numthreads(8, 8, 1)] void GmH1(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    precise float a = 0.0f, b = 0.0f, c = 0.0f;
    [unroll] for (int i = 0; i < TAPS1; ++i) { int2 p = C2((int)id.x + i - REACH1, (int)id.y); float g = Cd(Gt, p);
        float d0 = CW(W0, p) - g; float d1 = CW(W1, p) - g; float k = K1[i].x;
        a = a + (k * g); b = b + (k * d0); c = c + (k * d1); }
    To[id.xy] = float4(a, b, c, 0.0f);
}
[numthreads(8, 8, 1)] void GmV1(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    precise float4 a = 0.0f;
    [unroll] for (int i = 0; i < TAPS1; ++i) { float4 v = Ti[C2((int)id.x, (int)id.y + i - REACH1)]; a = a + (K1[i].x * v); }
    To[id.xy] = float4(a.xyz, 0.0f);
}
[numthreads(8, 8, 1)] void GmH2(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    precise float a = 0.0f, b = 0.0f;
    [unroll] for (int i = 0; i < TAPS2; ++i) { float4 v = Ti[C2((int)id.x + i - REACH2, (int)id.y)]; float k = K2[i].x;
        precise float q0 = v.y * v.y; precise float q1 = v.z * v.z; a = a + (k * q0); b = b + (k * q1); }
    To[id.xy] = float4(a, b, 0.0f, 0.0f);
}
[numthreads(8, 8, 1)] void GmV2(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    precise float e0 = 0.0f, e1 = 0.0f;
    [unroll] for (int i = 0; i < TAPS2; ++i) { float4 v = Ti[C2((int)id.x, (int)id.y + i - REACH2)]; float k = K2[i].x; e0 = e0 + (k * v.x); e1 = e1 + (k * v.y); }
    float4 gr = T2[id.xy]; int2 p = int2(id.xy); uint gt = Gt[p];
    { uint ca = Cf[0]; if (ca > 0u && (CN * Cf[1] > CK * ca || CN * Cf[2] > CK * ca)) { Out[p] = gt; return; } }   // P527: cut => passthrough
    if (p1 != 0u && Cf[3] != p0) { Out[p] = gt; return; }   // P529: GPU cut epoch ahead of the host count the levels belong to (read-back lag) => passthrough
    float g = gr.x; int b = 0;
    if (g >= EDGE1) b = 1; if (g >= EDGE2) b = 2; if (g >= EDGE3) b = BAND3; if (g >= EDGE4) b = 4; if (g >= EDGE5) b = BAND5;
    float4 s = SB[b];
    if (s.w == 0.0f) { Out[p] = gt; return; }
    precise float w0 = s.y / (s.y + max(0.0f, e0 - s.x)); if (!(abs(gr.y) <= s.z)) w0 = 0.0f;
    precise float w1 = s.y / (s.y + max(0.0f, e1 - s.x)); if (!(abs(gr.z) <= s.z)) w1 = 0.0f;
#ifdef GM_NV12
    float G = (float)(gt << 2);
    precise float o = G + (w0 * CW(W0, p)); precise float d = 1.0f + w0;
    o = o + (w1 * CW(W1, p)); d = d + w1;
    precise float q = o / d; precise float q4 = q * TO8;   // P566 (N6): 8-bit output = round(q / 4) (x 0.25 exact), the only new quantisation
    float r = clamp(round(q4), 0.0f, 255.0f);
    Out[p] = (uint)r;
#else
    float G = (float)(gt >> 6);
    precise float o = G + (w0 * CW(W0, p)); precise float d = 1.0f + w0;
    o = o + (w1 * CW(W1, p)); d = d + w1;
    float r = clamp(round(o / d), 0.0f, 1023.0f);
    Out[p] = ((uint)r) << 6;
#endif
}
