static const uint AT_OVER4 = 12, AT_OVER16 = 20, AT_SUM = 24, AT_MEANS = 28, AT_MOVED = 36;   // byte offsets in counters (4 a counter)
cbuffer Params : register(b0)
{
    uint2 cells;       // cells across, down
    uint cellSize;     // f: pixels per cell side
    uint pad;
};
Texture2D<float> cur : register(t0);
Texture2D<float> prev : register(t1);
Texture2D<float2> curUV : register(t2);         // the current frame's chroma plane (half size)
RWByteAddressBuffer counters : register(u0);   // 0 cells, 1 max, 2..5 over 2/4/8/16 codes, 6 sum, 7 sum of the cell means (1/16 code),
                                               // 8 full 8 x 8 groups, 9 of them moved (P40: local gain / offset fit residual > 4 codes rms)
RWStructuredBuffer<float> grid : register(u1);  // the current frame's cell means (codes), cells.x * cells.y (region tracking)
RWStructuredBuffer<uint> aux : register(u2);    // per cell: bits 0-9 the largest 2x2 sub-cell change x 4 (codes), 10-20 Cb x 8, 21-31 Cr x 8

groupshared uint sQ[64];
groupshared uint sIn[64];
groupshared uint sM[64];
groupshared float sA[64];   // P40: the cell means of this frame and the frame before (codes)
groupshared float sB[64];

[numthreads(8, 8, 1)]
void CS_Held(uint3 id : SV_DispatchThreadID, uint gi : SV_GroupIndex)
{
    uint q = 0, inside = 0, mq = 0;
    float ca0 = 0, cb0 = 0;
    if (id.x < cells.x && id.y < cells.y) {
        const int2 o = int2(id.xy * cellSize);
        float a = 0, b = 0;
        float4 sa = 0, sb = 0, sn = 0;   // the four sub-cells (a thin line that moves inside the cell leaves its mean as it is)
        for (uint y = 0; y < cellSize; ++y)
            for (uint x = 0; x < cellSize; ++x) {
                const float ca = cur.Load(int3(o + int2(x, y), 0)), cb = prev.Load(int3(o + int2(x, y), 0));
                a += ca; b += cb;
                const bool rt = x * 2 >= cellSize, bt = y * 2 >= cellSize;
                const float4 sel = float4(!rt && !bt, rt && !bt, !rt && bt, rt && bt);
                sa += sel * ca; sb += sel * cb; sn += sel;
            }
        ca0 = a * 255.0 / float(cellSize * cellSize); cb0 = b * 255.0 / float(cellSize * cellSize);
        const float codes = abs(a - b) * 255.0 / float(cellSize * cellSize);
        q = uint(codes * 16.0 + 0.5);
        inside = 1;
        grid[id.y * cells.x + id.x] = a * 255.0 / float(cellSize * cellSize);
        mq = uint(a * 255.0 * 16.0 / float(cellSize * cellSize) + 0.5);
        const float subMax = max(max(abs(sa.x - sb.x) / sn.x, abs(sa.y - sb.y) / sn.y), max(abs(sa.z - sb.z) / sn.z, abs(sa.w - sb.w) / sn.w)) * 255.0;
        const uint cs = max(1u, cellSize / 2);
        const int2 oc = o / 2;
        float2 uv = 0;
        for (uint cy = 0; cy < cs; ++cy) for (uint cx = 0; cx < cs; ++cx) uv += curUV.Load(int3(oc + int2(cx, cy), 0));
        uv *= 255.0 / float(cs * cs);
        aux[id.y * cells.x + id.x] = min(uint(subMax * 4.0 + 0.5), 1023u) | (min(uint(uv.x * 8.0 + 0.5), 2047u) << 10) | (min(uint(uv.y * 8.0 + 0.5), 2047u) << 21);
    }
    sQ[gi] = q; sIn[gi] = inside; sM[gi] = mq; sA[gi] = ca0; sB[gi] = cb0;
    GroupMemoryBarrierWithGroupSync();
    if (gi == 0) {
        uint n = 0, mx = 0, sum = 0, o0 = 0, o1 = 0, o2 = 0, o3 = 0, ms = 0;
        for (uint i = 0; i < 64; ++i) {
            if (!sIn[i]) continue;
            const uint v = sQ[i];
            n += 1; mx = max(mx, v); sum += v; ms += sM[i];
            o0 += v > 32 ? 1 : 0; o1 += v > 64 ? 1 : 0; o2 += v > 128 ? 1 : 0; o3 += v > 256 ? 1 : 0;
        }
        // P40: the local fit (full groups only: the offline replica crops to whole 8 x 8 blocks): this frame (sA) from
        // the frame before (sB), residual = var(a) - cov(a, b)^2 / var(b); a flat frame before (var < 1e-4) leaves var(a)
        uint full = 0, moved = 0;
        if (n == 64) {
            float ma = 0, mb = 0;
            for (uint k = 0; k < 64; ++k) { ma += sA[k]; mb += sB[k]; }
            ma /= 64.0; mb /= 64.0;
            float va = 0, vb = 0, cv = 0;
            for (uint k2 = 0; k2 < 64; ++k2) { const float da = sA[k2] - ma, db = sB[k2] - mb; va += da * da; vb += db * db; cv += da * db; }
            va /= 64.0; vb /= 64.0; cv /= 64.0;
            const float ssr = vb > 1e-4 ? va - cv * cv / vb : va;
            full = 1; moved = ssr > 16.0 ? 1 : 0;   // kLocalResidualCodes = 4: 4^2
        }
        uint d;
        counters.InterlockedAdd(0, n, d);
        counters.InterlockedMax(4, mx, d);
        counters.InterlockedAdd(8, o0, d);
        counters.InterlockedAdd(AT_OVER4, o1, d);
        counters.InterlockedAdd(16, o2, d);
        counters.InterlockedAdd(AT_OVER16, o3, d);
        counters.InterlockedAdd(AT_SUM, sum, d);
        counters.InterlockedAdd(AT_MEANS, ms, d);
        if (full) { counters.InterlockedAdd(32, full, d); counters.InterlockedAdd(AT_MOVED, moved, d); }
    }
}
