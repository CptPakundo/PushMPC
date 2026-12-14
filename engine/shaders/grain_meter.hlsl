static const float KEYS2 = 1.5f, KEYS3 = 2.5f;   // Keys cubic, a = -0.5: a + 2 and a + 3
static const uint SIDE = 20u, PER_TILE = 400u, BLOCKS = 6400u;   // 16-pixel blocks: per side and per tile, all 16 tiles
static const int EDGE = 96;   // pixels left out at a tile edge
static const uint REC = 11u, R_GY2 = 3u, R_SE = 5u, R_SL = 6u, R_F0Y = 7u, R_F1Y = 9u;   // the record (PushCoreGrain.h): doubles, and where a field sits
cbuffer MC : register(b0) { float4 KT[16]; uint W, H, NT, R; uint TH0, TH1, mp0, mp1; uint4 TO[16]; };
Texture2D<uint>   Gt : register(t0);
#ifdef GM_NV12
float Cd(int2 p) { return (float)(Gt[p] << 2); }
#else
float Cd(int2 p) { return (float)(Gt[p] >> 6); }
#endif
Texture2D<float>  I1 : register(t1);
Texture2D<float>  I2 : register(t2);
Texture2D<float2> FA : register(t3);
Texture2D<float2> FB : register(t4);
Texture2D<float>  I5 : register(t5);
Texture2D<float>  I6 : register(t6);
RWTexture2D<float> O0 : register(u0);
RWTexture2D<float> O1 : register(u1);
RWTexture2D<float> O2 : register(u2);
RWStructuredBuffer<uint2> Rec : register(u3);
// Avg (u0), D0 = W0 - G (u1), D1 = W1 - G (u2); I1 = W0, I2 = W1
[numthreads(8, 8, 1)] void McAvg(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    float g = Cd(int2(id.xy)); float w0 = I1[id.xy]; float w1 = I2[id.xy];
    precise float s0 = g + w0; precise float s = s0 + w1;
    precise double q = (double)s * asdouble(TH0, TH1);
    O0[id.xy] = (float)q;
    precise float d0 = w0 - g; precise float d1 = w1 - g; O1[id.xy] = d0; O2[id.xy] = d1;
}
// gauss2 halves: I5 in, u0 out; NT taps, radius R
[numthreads(8, 8, 1)] void McGH(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    precise float o = 0.0f;
    for (uint i = 0; i < NT; ++i) { int x = clamp((int)id.x + (int)i - (int)R, 0, (int)W - 1); precise float m = KT[i].x * I5[int2(x, id.y)]; o = o + m; }
    O0[id.xy] = o;
}
[numthreads(8, 8, 1)] void McGV(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    precise float o = 0.0f;
    for (uint i = 0; i < NT; ++i) { int y = clamp((int)id.y + (int)i - (int)R, 0, (int)H - 1); precise float m = KT[i].x * I5[int2(id.x, y)]; o = o + m; }
    O0[id.xy] = o;
}
// hpf: u0 = I5 - I6 (D - gauss2(D, 2))
[numthreads(8, 8, 1)] void McHp(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    precise float p = I5[id.xy] - I6[id.xy]; O0[id.xy] = p;
}
// one thread per block: I1 = P0, I2 = P1, FA / FB = flows (.x dy, .y dx), I5 = gauss2(Avg, 1.5), I6 = gauss2(Avg, 2)
[numthreads(64, 1, 1)] void McBlock(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= BLOCKS) return;
    uint j = id.x / PER_TILE, b = id.x % PER_TILE; int y0 = (int)TO[j].y + EDGE + 16 * (int)(b / SIDE), x0 = (int)TO[j].x + EDGE + 16 * (int)(b % SIDE);
    double b1 = -1.0, b2 = -1.0, gx1 = 0.0, gy1 = 0.0, gx2 = 0.0, gy2 = 0.0;
    precise double sp = 0.0, se = 0.0, sl = 0.0, m0 = 0.0, m1 = 0.0, m2 = 0.0, m3 = 0.0;
    for (int y = y0; y < y0 + 16; ++y) for (int x = x0; x < x0 + 16; ++x) {
        precise double dy = (double)I5[int2(x, y + 1)] - (double)I5[int2(x, y - 1)]; precise double gy = dy * 0.5;
        precise double dx = (double)I5[int2(x + 1, y)] - (double)I5[int2(x - 1, y)]; precise double gx = dx * 0.5;
        precise double qx = gx * gx; precise double qy = gy * gy; precise double m = qx + qy;
        if (m > b1) { b2 = b1; gx2 = gx1; gy2 = gy1; b1 = m; gx1 = gx; gy1 = gy; } else if (m > b2) { b2 = m; gx2 = gx; gy2 = gy; }
        precise float ey = I6[int2(x, y + 1)] - I6[int2(x, y - 1)]; precise float ty = ey * 0.5f;
        precise float ex = I6[int2(x + 1, y)] - I6[int2(x - 1, y)]; precise float tx = ex * 0.5f;
        precise float py = ty * ty; precise float px = tx * tx; precise float e2 = py + px;
        precise double pp = (double)I1[int2(x, y)] * (double)I2[int2(x, y)];
        sp = sp + pp; se = se + (double)e2; sl = sl + (double)Cd(int2(x, y));
        float2 a = FA[int2(x, y)], c = FB[int2(x, y)];
        m0 = m0 + (double)a.x; m1 = m1 + (double)a.y; m2 = m2 + (double)c.x; m3 = m3 + (double)c.y;
    }
    uint o = id.x * REC; uint lo, hi;
    asuint(gx1, lo, hi); Rec[o + 0] = uint2(lo, hi); asuint(gy1, lo, hi); Rec[o + 1] = uint2(lo, hi);
    asuint(gx2, lo, hi); Rec[o + 2] = uint2(lo, hi); asuint(gy2, lo, hi); Rec[o + R_GY2] = uint2(lo, hi);
    asuint(sp, lo, hi); Rec[o + 4] = uint2(lo, hi); asuint(se, lo, hi); Rec[o + R_SE] = uint2(lo, hi); asuint(sl, lo, hi); Rec[o + R_SL] = uint2(lo, hi);
    asuint(m0, lo, hi); Rec[o + R_F0Y] = uint2(lo, hi); asuint(m1, lo, hi); Rec[o + 8] = uint2(lo, hi);
    asuint(m2, lo, hi); Rec[o + R_F1Y] = uint2(lo, hi); asuint(m3, lo, hi); Rec[o + 10] = uint2(lo, hi);
}
// P790g TEST ONLY (PUSHMPC_TEST_GRAIN_METER_C_TILES=1): the per-tile path on a 2048x2048 atlas of 16 cells of 512 (cell = tile, the capture
// stage's own layout). Gt = the stacked capture stage (3 slots of 2048 rows); mp0 = the source slot's first row.
// McGcT: Gu = the centre slot as codes (uint copy; P010 -> uint has no CopySubresourceRegion). McWarpT: GmWarp's math (Keys a = -0.5,
// coordinate clamp then tap clamp) with both clamps at the 512 cell edge (each tile on its own, as meter (a)'s frontUnit); FA = the flows atlas.
RWTexture2D<uint> Gu : register(u4);
[numthreads(8, 8, 1)] void McGcT(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    Gu[id.xy] = Gt[int2(id.x, id.y + mp0)];
}
float KeysT(float t)
{
    t = abs(t); precise float t2 = t * t; precise float t3 = t2 * t;
    if (t <= 1.0f) { precise float v = (KEYS2 * t3 - KEYS3 * t2) + 1.0f; return v; }
    if (t < 2.0f) { precise float v = ((-0.5f * t3 + KEYS3 * t2) - 4.0f * t) + 2.0f; return v; }
    return 0.0f;
}
[numthreads(8, 8, 1)] void McWarpT(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= W || id.y >= H) return;
    int cx = (int)(id.x & ~511u), cy = (int)(id.y & ~511u); int ly = (int)id.y - cy, lx = (int)id.x - cx;
    float2 f = FA[id.xy];
    precise float sy = (float)ly + f.x; precise float sx = (float)lx + f.y;
    sy = clamp(sy, 0.0f, 511.0f); sx = clamp(sx, 0.0f, 511.0f);
    float fy = floor(sy), fx = floor(sx); int y0 = (int)fy, x0 = (int)fx; precise float ty = sy - fy; precise float tx = sx - fx;
    float wy[4], wx[4];
    [unroll] for (int k = 0; k < 4; ++k) { wy[k] = KeysT(ty - (float)(k - 1)); wx[k] = KeysT(tx - (float)(k - 1)); }
    precise float o = 0.0f;
    [unroll] for (int i = 0; i < 4; ++i) { int yy = (int)mp0 + cy + clamp(y0 + i - 1, 0, 511); precise float a = 0.0f;
        [unroll] for (int j = 0; j < 4; ++j) { precise float m = wx[j] * Cd(int2(cx + clamp(x0 + j - 1, 0, 511), yy)); a = a + m; }
        precise float mo = wy[i] * a; o = o + mo; }
    O0[id.xy] = o;
}
