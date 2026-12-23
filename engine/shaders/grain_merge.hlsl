#include "grain_io.hlsli"
#include "../../logic/picture/grain_math.h"   // the numbers and rules the processor's reference has too
cbuffer GM : register(b0) { float4 K1[8]; float4 K2[16]; float4 SB[8]; uint W, H, p0, p1; float CA, CD; uint CN, CK; STORAGE_ROW; };
Texture2D<uint>   Gt : register(t0);
Texture2D<float>  W0 : register(t1);   // the neighbours laid onto the centre, in codes
Texture2D<float>  W1 : register(t2);
Texture2D<float4> Ti : register(t3);
Texture2D<float4> T2 : register(t4);
RWTexture2D<float4> To : register(u0);
LUMA_FORMAT RWTexture2D<uint> Out : register(u1);
int2 C2(int x, int y) { return int2(clamp(x, 0, (int)W - 1), clamp(y, 0, (int)H - 1)); }
float Cd(Texture2D<uint> t, int2 p) { return CODE(t[p]); }
Texture2D<uint>   Ns : register(t5);   // GmWarp source (a raw picture)
Texture2D<float2> Fl : register(t6);   // GmWarp flow: .x = dy, .y = dx (source position = pixel + flow)
RWTexture2D<float> Wo : register(u2);  // GmWarp out
// P527 (cut safety Step 1 (i)): whole-frame cut statistic. GmCut: one 16x16 group per block of the active picture; block means of Gt, W0, W1
// (codes); active iff any mean > CA (72 = 64 + 8, black bars masked); changed vs Wk iff |mean(Gt) - mean(Wk)| > CD (16); InterlockedAdd into Cc
// (0 active, 1 changed vs W0, 2 changed vs W1; cleared each merge). GmV2 reads it as Cf: CN x changed > CK x active (10, 3) on either side => Out = Gt.
StructuredBuffer<uint>   Cf : register(t7);
RWStructuredBuffer<uint> Cc : register(u3);
groupshared float GsG[256], GsA[256], GsB[256];
[numthreads(16, 16, 1)] void GmCut(uint3 id : SV_DispatchThreadID, uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
    bool inside = id.x < W && id.y < H;
    GsG[gi] = inside ? Cd(Gt, int2(id.xy)) : 0.0f; GsA[gi] = inside ? W0[id.xy] : 0.0f; GsB[gi] = inside ? W1[id.xy] : 0.0f;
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
// +1 where a run of pictures that differ ends (the twin: CutBegins of grain_plan.h); Cc[4] = the run is open, kept like the epoch.
// GmV2 passes the centre through while p1 (enable) and Cf[3] != p0 (the host count its levels belong to).
[numthreads(1, 1, 1)] void GmEpoch(uint3 id : SV_DispatchThreadID)
{
    uint a = Cc[0]; bool run = Cc[4] != 0u || (a > 0u && CN * Cc[1] > CK * a), on = run && a > 0u && CN * Cc[2] > CK * a;
    Cc[4] = on ? 1u : 0u; if (run && !on) Cc[3] = Cc[3] + 1u;
}
[numthreads(8, 8, 1)] void GmWarp(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    float2 f = Fl[id.xy];
    precise float sy = (float)id.y + f.x; precise float sx = (float)id.x + f.y;
    sy = clamp(sy, 0.0f, (float)(H - 1)); sx = clamp(sx, 0.0f, (float)(W - 1));
    float fy = floor(sy), fx = floor(sx); int y0 = (int)fy, x0 = (int)fx; precise float ty = sy - fy; precise float tx = sx - fx;
    float wy[4], wx[4];
    Cubic(ty, tx, wy, wx);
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
        float d0 = W0[p] - g; float d1 = W1[p] - g; float k = K1[i].x;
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
// the centre stays as it is: a cut against either neighbour (P527), or the GPU's cut epoch is ahead of the host count the levels belong to (P529, read-back lag)
bool AsItIs() { uint ca = Cf[0]; return (ca > 0u && (CN * Cf[1] > CK * ca || CN * Cf[2] > CK * ca)) || (p1 != 0u && Cf[3] != p0); }
// the band of a pixel and how much it takes of each neighbour; false: its band has no grain
bool Weights(int2 p, out int band, out float w0, out float w1)
{
    precise float e0 = 0.0f, e1 = 0.0f;
    [unroll] for (int i = 0; i < TAPS2; ++i) { float4 v = Ti[C2(p.x, p.y + i - REACH2)]; float k = K2[i].x; e0 = e0 + (k * v.x); e1 = e1 + (k * v.y); }
    float4 gr = T2[p]; band = BandOf(gr.x); float4 s = SB[band];
    w0 = Weight(e0, gr.y, s.x, s.y, s.z); w1 = Weight(e1, gr.z, s.x, s.y, s.z);
    return s.w != 0.0f;
}
[numthreads(8, 8, 1)] void GmV2(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    int2 p = int2(id.xy); uint gt = Gt[p]; int band; float w0, w1;
    if (!Weights(p, band, w0, w1) || AsItIs()) { Out[p] = gt; return; }
    precise float o = CODE(gt) + (w0 * W0[p]); precise float d = 1.0f + w0;
    o = o + (w1 * W1[p]); d = d + w1;
    precise float q = o / d; Out[p] = STORED(q);
}
// how much of each band's grain that took, for who puts it back (grain_plan.h ShareWords): it reads what GmV2 read and writes its own words only
RWStructuredBuffer<uint> Sh : register(u4);
[numthreads(8, 8, 1)] void GmShare(uint3 id : SV_DispatchThreadID)
{
    int2 p = int2(id.xy) * SHARE_STEP + SHARE_STEP / 2; int band; float w0, w1;
    if (p.x >= (int)W || p.y >= (int)H || !Weights(p, band, w0, w1) || AsItIs()) return;
    uint o; InterlockedAdd(Sh[2 * band], (uint)Taken(w0, w1), o); InterlockedAdd(Sh[2 * band + 1], 1u, o);
}
