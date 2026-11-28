// SPDX-License-Identifier: GPL-3.0-or-later
// PushMPC portable GPU engine: HUD Lock's helpers (hudupdate.comp, hudweight.comp, hudcompose.comp). The rule is
// pushmpc/include/pushmpc/hud_lock.h, translated operation for operation (every result `precise`: no fused or
// reordered arithmetic). The per-pixel state (x stillness, y held contrast, w proof) is kept as half-precision bit
// patterns in an R16G16B16A16_UINT image: RoundHalf below is hud_lock.h's, done in the shader, so no driver's
// float-to-half conversion (its rounding mode and denormal handling are the implementation's) is involved. Constants
// and scales come from the host (computed by hud_lock.h's own code), never folded by the shader compiler.

// hud_lock.h RoundHalf: float -> half -> float, round to nearest even
float pmHudRoundHalf(float f)
{
    const uint b = floatBitsToUint(f);
    const uint sgn = b & 0x80000000u, a = b & 0x7FFFFFFFu;
    if (a >= 0x7F800000u) return f;                                  // inf / NaN
    uint r;
    if (a >= 0x477FF000u) r = 0x7F800000u;                           // rounds past 65504: inf
    else if (a < 0x38800000u) {                                      // below 2^-14: a half subnormal (steps of 2^-24)
        const float m = uintBitsToFloat(a);
        precise float q = roundEven(m * 16777216.0) * (1.0 / 16777216.0);   // both scalings exact (powers of two)
        r = floatBitsToUint(q);
    } else {
        const uint lsb = (a >> 13) & 1u;
        r = (a + 0xFFFu + lsb) & ~0x1FFFu;                           // keep 10 mantissa bits, ties to even
    }
    return uintBitsToFloat(r | sgn);
}
// a value that is exactly a half -> its 16 bits, and back (exact both ways)
uint pmHudBits(float f)
{
    const uint b = floatBitsToUint(f);
    const uint s = (b >> 16) & 0x8000u, a = b & 0x7FFFFFFFu;
    if (a >= 0x47800000u) return s | 0x7C00u | (a > 0x7F800000u ? 0x200u : 0u);
    if (a < 0x38800000u) return s | uint(uintBitsToFloat(a) * 16777216.0);
    return s | ((((a >> 23) - 112u) << 10) | ((a >> 13) & 0x3FFu));
}
float pmHudValue(uint h)
{
    const uint s = (h & 0x8000u) << 16, e = (h >> 10) & 0x1Fu, m = h & 0x3FFu;
    if (e == 0u) { const float v = float(m) * (1.0 / 16777216.0); return s != 0u ? -v : v; }
    if (e == 31u) return uintBitsToFloat(s | 0x7F800000u | (m << 13));
    return uintBitsToFloat(s | ((e + 112u) << 23) | (m << 13));
}
// a plane's sample as the integer code value it holds (the slot images are UNORM: kRaw 255 or 65535)
float pmHudCode(sampler2D s, ivec2 p, float kRaw) { return roundEven(texelFetch(s, p, 0).r * kRaw); }
