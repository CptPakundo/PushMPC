// How much of the pixel with its centre at (x, y) belongs to a box of "Areas left alone", 0..1: one text for C++ (areas.h), the
// Direct3D shader (hold.hlsl), the Vulkan one (hudcompose.comp) and CUDA (nvl_hudlock.h).
// The box's sides come in thousandths of the picture. The edge is soft on its inside over `feather` pixels, as the engine's rule has it
// (shaders/NrProtection.hlsli ProtectionRegionWeight), but a side on the picture's own edge is hard: nothing lies beyond it to blend into.
#ifndef PM_AREA_WEIGHT
#define PM_AREA_WEIGHT
#ifndef PM_AREA_FN   // a compiler with other words for them (CUDA, GLSL) names both first
#ifdef __cplusplus
#define PM_AREA_FN constexpr
#define PM_AREA_STATIC constexpr
#else
#define PM_AREA_FN
#define PM_AREA_STATIC static
#endif
#endif
PM_AREA_STATIC const float kAreaUnit = 1000.0f;   // the sides' unit: thousandths of the picture
// the distance of p from the nearer of two sides, at most `most`
PM_AREA_FN float AreaEdge(float p, float lo, float hi, float size, float most)
{
    float a = lo <= 0.0f ? most : p - lo * (size / kAreaUnit);
    float b = hi >= kAreaUnit ? most : hi * (size / kAreaUnit) - p;
    float nearer = a < b ? a : b;
    return nearer < most ? nearer : most;
}
PM_AREA_FN float AreaWeight(float x, float y, float width, float height, float feather, float left, float top, float right, float bottom)
{
    if (right <= left || bottom <= top) return 0.0f;
    float across = AreaEdge(x, left, right, width, feather), down = AreaEdge(y, top, bottom, height, feather);
    float edge = across < down ? across : down;
    if (edge < 0.0f) return 0.0f;
    float s = feather > 0.0f ? edge / feather : 1.0f;
    const float soft = s * s * (3.0f - 2.0f * s);   // on its own line: a shader compiler's `precise` holds for it
    return soft;
}
#endif
