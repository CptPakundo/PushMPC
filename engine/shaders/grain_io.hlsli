// grain_io.hlsli: how the grain shaders read and store a luma sample: the one place where the targets and the pictures' formats differ.
#ifndef LUMA_FORMAT
#define LUMA_FORMAT   // the store format of a written luma picture: a Vulkan build names it ([[spv::format_r16ui]] or r8ui), Direct3D takes the view's
#endif
// the cbuffer row (grain_plan.h Storage): the code in 10-bit units = (v >> SHIFT) * TOCODE; stored = min(round(code * FROMCODE), TOP) << SHIFT
#define STORAGE_ROW uint SHIFT; float TOCODE, FROMCODE; uint TOP
#define CODE(v) ((float)((v) >> SHIFT) * TOCODE)
#define STORED(code) ((uint)clamp(round((code) * FROMCODE), 0.0f, (float)TOP) << SHIFT)
