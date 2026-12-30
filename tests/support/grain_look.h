// grain_look.h: the harness's --scene grain:N: the drawn truth set of grain removal (tests/support/grain_scene.h) into the core and what it shows back to the
// judge, as luma codes. A chart of every code goes first (picture 0): what the core shows for it says which code a shown value is.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <format>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include "grain_scene.h"

struct GrainLook {
    static constexpr uint32_t kHdrPixels = 24, kSdrPixels = 28;   // DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM
    double grain = -1; grain_scene::Taps taps; bool back = false, ten = false; uint32_t w = 0, h = 0;   // grain: its codes, under 0 without this scene; back: it is put back, so another judge
    explicit operator bool() const { return grain >= 0; }
    void make(uint32_t W, uint32_t H, bool hdr)
    {
        w = W; h = H; ten = hdr; scene = std::make_unique<grain_scene::Scene>(int(w), int(h), ten ? pm::grain::kP010 : pm::grain::kNv12, grain, taps, back ? grain_scene::kOther : grain_scene::Own{}); judge = std::make_unique<grain_scene::Judge>(*scene, 4); again = std::make_unique<grain_scene::BackJudge>(*scene);
    }
    static unsigned pictures() { return 1 + unsigned(grain_scene::Scene::pictures()); }
    void picture(uint64_t index, uint8_t* dst, uint32_t pitch) const   // the chart, then the scene's luma as it is stored, no colour
    {
        for (uint32_t y = 0; y < h; ++y) { uint8_t* row = dst + size_t(y) * pitch;
            if (index) std::memcpy(row, static_cast<const uint8_t*>(scene->drawn(int(index) - 1)) + y * scene->pitch(), scene->pitch());
            else for (uint32_t x = 0; x < w; ++x) if (ten) reinterpret_cast<uint16_t*>(row)[x] = uint16_t(chart(x, y) << 6); else row[x] = uint8_t(chart(x, y)); }
        for (uint32_t y = h; y < h * 3 / 2; ++y) if (ten) std::fill_n(reinterpret_cast<uint16_t*>(dst + size_t(y) * pitch), w, uint16_t(0x8000)); else std::fill_n(dst + size_t(y) * pitch, w, uint8_t(0x80));
    }
    bool reads(uint32_t width, uint32_t height, uint32_t format) const { return width == w && height == h && format == (ten ? kHdrPixels : kSdrPixels); }
    void shown(uint64_t index, const void* data, uint32_t pitch)   // a grey picture's green tells its luma code
    {
        std::vector<uint8_t> codes(scene->pitch() * h); std::vector<float> light(index && back ? size_t(w) * h : 0);
        for (uint32_t y = 0; y < h; ++y) { const uint8_t* row = static_cast<const uint8_t*>(data) + size_t(y) * pitch; uint8_t* to = &codes[y * scene->pitch()];
            for (uint32_t x = 0; x < w; ++x) { uint32_t v = row[x * 4 + 1]; if (ten) { std::memcpy(&v, row + x * 4, 4); v = v >> 10 & 1023; }
                if (!light.empty()) { light[size_t(y) * w + x] = float(grain_scene::kLow + (grain_scene::kHigh - grain_scene::kLow) * v / (ten ? 1023 : 255)); continue; }
                if (!index) { const uint32_t c = chart(x, y); oneToOne = oneToOne && codeOf.emplace(v, c).first->second == c && valueOf.emplace(c, v).first->second == v; continue; }
                const auto c = codeOf.find(v); const uint32_t code = c == codeOf.end() ? 0 : c->second; if (ten) reinterpret_cast<uint16_t*>(to)[x] = uint16_t(code << 6); else to[x] = uint8_t(code); } }
        if (!light.empty()) again->take(int(index) - 1, light.data(), (grain_scene::kHigh - grain_scene::kLow) / (ten ? 1023 : 255)); else if (index) judge->take(int(index) - 1, codes.data(), scene->pitch());
    }
    std::string text() const { return (back ? again->text() : judge->text()) + std::format("  chart: {} codes, {}\n", valueOf.size(), oneToOne ? "one value each" : "NOT ONE TO ONE"); }
    bool ok() const { return oneToOne && (back ? again->ok() : judge->ok()); }

private:
    uint32_t chart(uint32_t x, uint32_t y) const { const uint32_t low = ten ? 64 : 16, high = ten ? 940 : 235; return low + (y * w + x) % (high - low + 1); }
    std::unique_ptr<grain_scene::Scene> scene; std::unique_ptr<grain_scene::Judge> judge; std::unique_ptr<grain_scene::BackJudge> again; std::map<uint32_t, uint32_t> codeOf, valueOf; bool oneToOne = true;   // a shown value's code, a code's value
};
