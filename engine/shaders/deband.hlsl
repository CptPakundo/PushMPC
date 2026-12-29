static const float TAU = 6.2831853;
static const float CHANGED_MEAN = 0.75, CHANGED_PEAK = 6.0;   // a block changed: mean |change| / any pixel above this many 8-bit codes
cbuffer Params : register(b0)
{
    uint2 size;        // plane size in texels
    float threshold;   // normalised code difference below which the average replaces the pixel (iteration 1)
    float radius;      // texels, iteration 1 (iteration i reaches i x radius)
    float grain;       // normalised triangular grain amplitude where a pixel was replaced
    uint iterations;
    uint seed;         // the frame's stream position (pts hash)
    uint plane;        // 0 luma, 1 chroma (a chroma pixel's block is id / 8); CS_Seed: 1 = every block takes the seed
};
Texture2D<float4> src : register(t0);
Texture2D<uint> blockSeed : register(t1);
Texture2D<float> prevY : register(t2);
SamplerState linearClamp : register(s0);
RWTexture2D<unorm float> outY : register(u0);
RWTexture2D<unorm float2> outUV : register(u1);
RWTexture2D<uint> seedOut : register(u2);

uint pcg(uint v)
{
    const uint state = v * 747796405u + 2891336453u;
    const uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}
float rnd(inout uint s) { s = pcg(s); return float(s >> 8) * (1.0 / 16777216.0); }

float4 at(float2 p) { return src.SampleLevel(linearClamp, p / float2(size), 0); }

float4 deband(uint2 id, out bool replaced)
{
    const float2 p = float2(id) + 0.5;
    const float4 original = src.Load(int3(id, 0));
    float4 res = original;
    uint s = pcg(id.x + pcg(id.y + pcg(blockSeed.Load(int3(id / (plane != 0 ? 8u : 16u), 0)) * 2u + plane)));
    [loop] for (uint i = 1; i <= iterations; ++i) {
        const float d = rnd(s) * float(i) * radius;
        float sn, cs;
        sincos(rnd(s) * TAU, sn, cs);
        const float2 o = d * float2(cs, sn);
        const float4 avg = 0.25 * (at(p + o) + at(p - o) + at(p + float2(-o.y, o.x)) + at(p + float2(o.y, -o.x)));
        const float4 diff = abs(res - avg);
        const float limit = threshold / float(i);
        res = float4(diff.x > limit ? res.x : avg.x, diff.y > limit ? res.y : avg.y,
                     diff.z > limit ? res.z : avg.z, diff.w > limit ? res.w : avg.w);
    }
    replaced = any(abs(res - original) > 1e-6);
    if (replaced && grain > 0) {
        const float4 g = float4(rnd(s) + rnd(s) - 1.0, rnd(s) + rnd(s) - 1.0, 0, 0);
        res += g * grain;
    }
    return res;
}

// one thread per 16 x 16 luma block (size = blocks): the block's seed advances to this frame where the source changed
[numthreads(8, 8, 1)] void CS_Seed(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= size.x || id.y >= size.y) return;
    float sum = 0, peak = 0;
    [loop] for (uint y = 0; y < 16; ++y)
        [loop] for (uint x = 0; x < 16; ++x) {
            const int3 p = int3(id.xy * 16u + uint2(x, y), 0);
            const float d = abs(src.Load(p).x - prevY.Load(p));
            sum += d; peak = max(peak, d);
        }
    if (plane != 0 || sum / 256.0 > CHANGED_MEAN / 255.0 || peak > CHANGED_PEAK / 255.0) seedOut[id.xy] = seed;
}
[numthreads(8, 8, 1)] void CS_DebandY(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= size.x || id.y >= size.y) return;
    bool replaced;
    const float4 v = deband(id.xy, replaced);
    outY[id.xy] = replaced ? saturate(v.x) : src.Load(int3(id.xy, 0)).x;
}
[numthreads(8, 8, 1)] void CS_DebandUV(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= size.x || id.y >= size.y) return;
    bool replaced;
    const float4 v = deband(id.xy, replaced);
    outUV[id.xy] = replaced ? saturate(v.xy) : src.Load(int3(id.xy, 0)).xy;
}
