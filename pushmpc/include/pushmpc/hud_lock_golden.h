// PushMPC HUD Lock: one fixed sequence of real frames through the plain C++ rule (hud_lock.h), hashed. The same
// sequence runs through PushFPS's D3D12 passes on WARP (the patched tests/integration/PushGpuTests.cpp, "hud ref"),
// which checks the passes and this rule against each other frame by frame and prints this hash; every port's unit
// test checks the hash on its own compiler and CPU, so one chain covers all of them (a compiler that contracts the
// rule's arithmetic differently shows here). Test-only; header-only C++17.
#pragma once
#include "hud_lock.h"   // beside this header: no include path needed

#include <cstdint>
#include <cstring>
#include <vector>

namespace pushmpc::hud::golden {

constexpr int kW = 256, kH = 144;
// the HUD: high-contrast stripes that never move (PushGpuTests' testHudLock)
inline bool HudAt(int x, int y) { return x >= 20 && x < 100 && y >= 10 && y < 40; }
// RGBA8 picture: hashed noise shifted by `shift` (5 px a frame is a pan), raised by `drift` code values (a slow change
// below the stillness threshold), with or without the HUD
inline void Picture(int shift, bool hud, int drift, std::vector<uint8_t>& px) {
    px.assign(size_t(kW) * kH * 4, 0);
    for (int y = 0; y < kH; ++y)
        for (int x = 0; x < kW; ++x) {
            int v;
            if (hud && HudAt(x, y)) v = ((x / 3) % 2) ? 230 : 25;
            else {
                uint32_t h = uint32_t(x + shift) * 374761393u + uint32_t(y + shift / 3) * 668265263u;
                h = (h ^ (h >> 13)) * 1274126177u;
                v = 40 + int(h >> 25) + drift;
            }
            uint8_t* p = px.data() + (size_t(y) * kW + x) * 4;
            p[0] = uint8_t(std::min(255, v)); p[1] = uint8_t(std::min(255, v * 7 / 8)); p[2] = uint8_t(std::min(255, 255 - v / 2)); p[3] = 255;
        }
}
struct Step { int shift; bool hud; int drift; bool reset; };
// still, pan, still with a HUD, pan with it, a freeze, a slow drift, a reset, the HUD alone over a pan
inline std::vector<Step> Script() {
    std::vector<Step> s;
    for (int j = 0; j < 61; ++j) s.push_back({0, false, 0, j == 0});
    for (int j = 1; j <= 40; ++j) s.push_back({5 * j, false, 0, false});
    for (int j = 0; j < 61; ++j) s.push_back({1000, true, 0, false});
    for (int j = 1; j <= 40; ++j) s.push_back({1000 + 5 * j, true, 0, false});
    for (int j = 0; j < 30; ++j) s.push_back({1200, true, 0, false});
    for (int j = 1; j <= 20; ++j) s.push_back({1200 + 5 * j, true, 0, false});
    for (int j = 0; j < 60; ++j) s.push_back({1300, false, j / 2, false});
    for (int j = 0; j < 70; ++j) s.push_back({2000 + 5 * j, true, 0, j == 0});
    return s;
}
// the generated frame the compose step starts from, per real frame k: a pattern, so every rounding of the lerp shows
inline void Generated(int k, std::vector<uint8_t>& px) {
    px.assign(size_t(kW) * kH * 4, 0);
    for (size_t i = 0; i < px.size(); ++i) { uint32_t h = uint32_t(i) * 2654435761u + uint32_t(k) * 40503u; px[i] = uint8_t((h ^ (h >> 15)) >> 7); }
}

inline void Fnv(uint64_t& h, const void* d, size_t n) {
    const uint8_t* p = static_cast<const uint8_t*>(d);
    for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 1099511628211ull; }
}
// runs the script; per real frame the state, the count, the proof and the composed frame go into the hash. onFrame (if
// given) sees each step after the update: (k, lock, composed frame, held real frame)
template <class F>
uint64_t Run(F&& onFrame) {
    Lock lock(0);
    std::vector<uint8_t> cur, prev, gen;
    uint64_t h = 1469598103934665603ull;
    const auto script = Script();
    for (int k = 0; k < int(script.size()); ++k) {
        const Step& st = script[size_t(k)];
        Picture(st.shift, st.hud, st.drift, cur);
        if (prev.empty()) prev = cur;
        const Rgba8View c{cur.data(), size_t(kW) * 4}, p{prev.data(), size_t(kW) * 4};
        lock.Update(c, p, kW, kH, st.reset);
        for (int y = 0; y < kH; ++y)
            for (int x = 0; x < kW; ++x) { const State& s = lock.StateAt(x, y); Fnv(h, &s.x, 4); Fnv(h, &s.y, 4); Fnv(h, &s.w, 4); }
        const uint32_t counts[3] = {lock.LockedPixels(), lock.MovingPixels(), lock.ProofMode()};
        Fnv(h, counts, sizeof counts);
        Generated(k, gen);
        lock.ComposeRgba8(gen.data(), size_t(kW) * 4, prev.data(), size_t(kW) * 4);   // held = A, the older real frame
        Fnv(h, gen.data(), gen.size());
        onFrame(k, lock, gen, prev);
        prev = cur;
    }
    return h;
}
inline uint64_t Hash() { return Run([](int, const Lock&, const std::vector<uint8_t>&, const std::vector<uint8_t>&) {}); }

}  // namespace pushmpc::hud::golden
