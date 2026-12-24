// logic/picture/out_yuv.h - the one place that says which YUV a picture of pushcore is handed out in: its matrix and range, and the numbers they stand for
// (H.273). C++17: the CUDA kernels read it too. A player's own pictures stand between ours and are told as the file is, so ours have the file's matrix and range too; only HDR10 made from an
// ordinary video has its own, and is told so. Pure: no OS, no GPU.
#pragma once

namespace pm {

struct YuvColour {
    static constexpr int kLimited = 1, kFull = 2;                // FFmpeg's and the bridge's range
    static constexpr int kBt709 = 1, kBt601 = 6, kBt2020 = 9;    // H.273's matrices
    int matrix = kBt709, range = kLimited;
    friend constexpr bool operator==(const YuvColour& a, const YuvColour& b) { return a.matrix == b.matrix && a.range == b.range; }
};
// the source's own (a range nobody named is limited), or BT.2020 limited where HDR was made of it
constexpr YuvColour HandedOut(int matrix, int range, bool hdrMade)
{
    return hdrMade ? YuvColour{ YuvColour::kBt2020, YuvColour::kLimited } : YuvColour{ matrix, range == YuvColour::kFull ? YuvColour::kFull : YuvColour::kLimited };
}

struct LumaShare { float r, b; };   // of the luma; green has the rest
constexpr LumaShare LumaShareOf(int matrix)
{
    constexpr LumaShare k709 = { 0.2126f, 0.0722f }, k601 = { 0.299f, 0.114f }, k2020 = { 0.2627f, 0.0593f };
    constexpr int kBt601Pal = 5, kBt2020Cl = 10;
    return matrix == YuvColour::kBt2020 || matrix == kBt2020Cl ? k2020 : matrix == YuvColour::kBt601 || matrix == kBt601Pal ? k601 : k709;
}

// what the chroma (-0.5 .. 0.5) adds to the luma (0 .. 1): R' = Y + rv V, G' = Y + gu U + gv V, B' = Y + bu U
struct ChromaShare { double rv, gu, gv, bu; };
constexpr ChromaShare ChromaShareOf(int matrix)
{
    const double r = LumaShareOf(matrix).r, b = LumaShareOf(matrix).b, g = 1 - r - b, rv = 2 * (1 - r), bu = 2 * (1 - b);
    return { rv, -bu * b / g, -rv * r / g, bu };
}

// a range's codes at 8 bits or more: black, what white is above it, no colour, the chroma's whole swing, the highest code
struct YuvCodes { float black, luma, mid, chroma, most; };
constexpr YuvCodes CodesOf(int range, int bits)
{
    constexpr YuvCodes kStudio = { 16, 219, 128, 224, 255 };
    const float s = float(1 << (bits - 8)), most = float((1 << bits) - 1);
    return range == YuvColour::kFull ? YuvCodes{ 0, most, kStudio.mid * s, most, most } : YuvCodes{ kStudio.black * s, kStudio.luma * s, kStudio.mid * s, kStudio.chroma * s, most };
}

}  // namespace pm

// Fit(p): the core's picture `src` (sw x sh) at pixel p of the w x h handed out: as it is, or the plain (bilinear) resize where a player keeps its size while
// nothing enlarges any more (PushMPC switched off during a film). HLSL for the two places that write the core's RGB as 4:2:0; their constants name the four
#define PM_FIT_HLSL \
    "float3 Fit(int2 p)\n" \
    "{\n" \
    "    const int2 last = int2(sw, sh) - 1;\n" \
    "    if (sw == w && sh == h) return saturate(src.Load(int3(min(p, last), 0)).rgb);\n" \
    "    const float2 at = clamp((p + 0.5) * float2(sw, sh) / float2(w, h) - 0.5, 0, last);\n" \
    "    const int2 a = int2(at), b = min(a + 1, last);\n" \
    "    const float2 f = at - a;\n" \
    "    return saturate(lerp(lerp(src.Load(int3(a, 0)).rgb, src.Load(int3(b.x, a.y, 0)).rgb, f.x), lerp(src.Load(int3(a.x, b.y, 0)).rgb, src.Load(int3(b, 0)).rgb, f.x), f.y));\n" \
    "}\n"

