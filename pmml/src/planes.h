// SPDX-License-Identifier: GPL-3.0-or-later
// planes.h - the one way between a player's planes (16-bit codes, rows with a stride: pmml.h Frame, OutFrame) and the tensors of our graphs: packed rows, the codes as 32-bit
// floats (exact: whole numbers below 2^24) or, in graphs written before those, as they are. Floats, because TensorRT-RTX, WebGPU and CoreML take no 16-bit whole numbers,
// not even as a graph's input: whatever reads or writes them runs on the processor there. No ONNX Runtime here. Test: pmml_unit, planes
#pragma once
#include "pmml/pmml.h"

#include <algorithm>
#include <cstring>

namespace pmml::detail {

struct PlaneSize { int w = 0, h = 0; size_t count() const { return size_t(w) * size_t(h); } };
inline PlaneSize planeSize(bool yuv, int plane, int w, int h) { return yuv && plane ? PlaneSize{w / 2, h / 2} : PlaneSize{w, h}; }

inline size_t codeBytes(bool floats) { return floats ? sizeof(float) : sizeof(uint16_t); }

// a plane into packed codes at `to` (count x codeBytes)
inline void planeToCodes(const uint16_t* from, ptrdiff_t stride, PlaneSize size, bool floats, void* to) {
    for (int y = 0; y < size.h; ++y) {
        const uint16_t* s = from + ptrdiff_t(y) * stride;
        if (!floats) { std::memcpy(static_cast<uint16_t*>(to) + size_t(y) * size.w, s, size_t(size.w) * sizeof(uint16_t)); continue; }
        float* d = static_cast<float*>(to) + size_t(y) * size.w;
        for (int x = 0; x < size.w; ++x) d[x] = float(s[x]);
    }
}

// packed codes into a plane; floats: the nearest code, a half up (a graph may leave the rounding to us: VFG-EMA's), 0 to 65535
inline void codesToPlane(const void* from, bool floats, PlaneSize size, uint16_t* to, ptrdiff_t stride) {
    for (int y = 0; y < size.h; ++y) {
        uint16_t* __restrict d = to + ptrdiff_t(y) * stride;   // two memories: said, or the loop below goes one sample at a time
        if (!floats) { std::memcpy(d, static_cast<const uint16_t*>(from) + size_t(y) * size.w, size_t(size.w) * sizeof(uint16_t)); continue; }
        const float* __restrict s = static_cast<const float*>(from) + size_t(y) * size.w;
        for (int x = 0; x < size.w; ++x) {
            const float least = s[x] > 0.f ? s[x] : 0.f, code = least < 65535.f ? least : 65535.f;
            const int whole = int(code);
            d[x] = uint16_t(whole + int((code - float(whole)) * 2.f));   // one more from a half on: exact, where adding 0.5 first would round the sum
        }
    }
}

// One picture's three planes as host tensors: the memory a graph reads or writes. 16-bit planes without padding are bound where they lie, anything else goes through `own_`
class PlaneTensors {
public:
    void* in(const Frame& f, int plane, PlaneSize size, bool floats) {
        if (!floats && f.stride[plane] == size.w) return const_cast<uint16_t*>(f.plane[plane]);
        void* to = room(plane, size, floats);
        planeToCodes(f.plane[plane], f.stride[plane], size, floats, to);
        return to;
    }
    void* out(const OutFrame& f, int plane, PlaneSize size, bool floats) { return !floats && f.stride[plane] == size.w ? f.plane[plane] : room(plane, size, floats); }
    // after the run: what the graph wrote (out's memory) into the caller's plane
    void give(const OutFrame& f, int plane, PlaneSize size, bool floats) const {
        if (floats || f.stride[plane] != size.w) codesToPlane(own_[plane].data(), floats, size, f.plane[plane], f.stride[plane]);
    }

private:
    void* room(int plane, PlaneSize size, bool floats) {
        own_[plane].resize(size.count() * codeBytes(floats));
        return own_[plane].data();
    }
    std::vector<unsigned char> own_[3];
};

}  // namespace pmml::detail
