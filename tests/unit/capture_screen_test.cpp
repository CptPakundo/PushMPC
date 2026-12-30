// SPDX-License-Identifier: GPL-3.0-or-later
// capture_test's module "screen": the last step of capture mode's picture (cap_vk.h Screen, shaders/present.comp) on a Vulkan device, without a window:
// each window format gets its own order of red and blue, the status text stands over the picture at window pixels and nowhere else, white at 203 nits in HDR, and Off is the picture without it, bit for bit.
#include <array>
#include <cmath>
#include "../../logic/status/live.h"
#include "../../logic/status/osd_letters_table.h"
#include "cap_vk.h"
#include "../contract/logic_test.h"

using namespace pmc;

namespace {
constexpr int kW = 640, kH = 400;
I420 Film(int w, int h, int bits, bool pq, bool black)
{
    I420 p; p.Resize(w, h, bits); p.pq = pq;
    const auto put = [&](std::vector<uint8_t>& v, size_t i, int c) { if (bits > 8) { v[i * 2] = uint8_t((c << (bits - 8)) & 255); v[i * 2 + 1] = uint8_t(c >> (16 - bits)); } else v[i] = uint8_t(c); };
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) put(p.y, size_t(y) * size_t(w) + size_t(x), black ? 16 : 16 + (x * 7 + y * 13) % 220);
    for (int y = 0; y < p.ch(); ++y) for (int x = 0; x < p.cw(); ++x) { const size_t i = size_t(y) * size_t(p.cw()) + size_t(x); put(p.u, i, black ? 128 : 60 + x % 130); put(p.v, i, black ? 128 : 60 + y % 130); }
    return p;
}
struct Window { const char* name; VkFormat format; bool hdr, redLow; };   // the texels a window takes, one per place of red
constexpr Window kWindows[] = { { "SDR", VK_FORMAT_B8G8R8A8_UNORM, false, false }, { "SDR, red low", VK_FORMAT_R8G8B8A8_UNORM, false, true },
    { "HDR", VK_FORMAT_A2B10G10R10_UNORM_PACK32, true, true }, { "HDR, red high", VK_FORMAT_A2R10G10B10_UNORM_PACK32, true, false } };
std::array<int, 3> Rgb(uint32_t t, const Window& w)
{
    const int bits = w.hdr ? 10 : 8, most = (1 << bits) - 1, low = int(t) & most, mid = int(t >> bits) & most, high = int(t >> (2 * bits)) & most;
    return w.redLow ? std::array<int, 3>{ low, mid, high } : std::array<int, 3>{ high, mid, low };
}
pm::StatusPicture Box(const pm::StatusAsk& ask)
{
    pm::live::StatusNow now; now.Take(pm::live::EngineFacts("portable-vulkan", 320, 240, 640, 400, 25, 2), pm::OsdWhy::None, {}, 0);
    pm::StatusPainter painter; const pm::OsdLook look{ true, true };
    return painter.Paint(now.Lines(pm::OsdDetail::Detailed, 0), look, ask, pm::OsdLettersFrom(pm::kOsdLetterTable), nullptr, 0, 1.0f);
}
}

LOGIC_MODULE(screen)
{
    Vk vk; std::string err;
    if (!vk.CreateInstance({}, err) || !vk.CreateDevice(VK_NULL_HANDLE, "", true, err)) { logic_test::Skip(lt_counts_, "no Vulkan device: " + err); return; }
    std::printf("  screen: %s\n", vk.name.c_str());
    std::vector<std::array<int, 3>> colours;   // of the window before, which has the same signal in another order
    for (const int bits : { 8, 10 }) for (const Window& w : kWindows) {
        const bool hdr = w.hdr;
        const std::string name = std::string(w.name) + " out, " + std::to_string(bits) + " bit" + (bits > 8 ? " PQ" : "");
        Screen s;
        if (!s.Init(&vk, VK_NULL_HANDLE, kW, kH, hdr, err, w.format)) { CHECK_MSG(false, "%s: %s", name.c_str(), err.c_str()); continue; }
        { const auto lent = std::make_shared<int>(0); int waits = 0; for (int i = 0; i < 2; ++i) { if (s.Begin(err) == 0) s.SetWait([lent, &waits] { ++waits; }); (void)s.Present(err); } s.Rest(); s.Rest(); CHECK_MSG(lent.use_count() == 1 && waits == 2, "%s: a screen that shows nothing gives back what its pictures held: %ld holders, %d waits", name.c_str(), lent.use_count(), waits); }
        const auto shown = [&](const I420& film) { std::vector<uint32_t> px; if (s.Begin(err) != 0 || !s.ShowHost(film, err) || !s.Read(px, err) || s.Present(err) != 0) px.clear(); return px; };
        const I420 film = Film(320, 240, bits, bits > 8, false);
        const auto box = std::make_shared<const pm::StatusPicture>(Box({ kW, kH, hdr ? pm::OsdInk::Pq : pm::OsdInk::Srgb }));
        const std::vector<uint32_t> off = shown(film); s.Lay(box); const std::vector<uint32_t> on = shown(film), black = shown(Film(320, 240, bits, bits > 8, true)); s.Lay({}); const std::vector<uint32_t> again = shown(film);
        uint64_t h = 14695981039346656037ull; for (const uint32_t t : off) h = (h ^ t) * 1099511628211ull;
        std::printf("  %s: Off %016llx\n", name.c_str(), static_cast<unsigned long long>(h));
        if (off.empty() || on.empty() || black.empty() || again.empty() || !box->text) { CHECK_MSG(false, "%s: no picture: %s", name.c_str(), err.c_str()); continue; }
        std::vector<std::array<int, 3>> own; for (const uint32_t t : on) own.push_back(Rgb(t, w));
        if (&w != kWindows && (&w)[-1].hdr == hdr) CHECK_MSG(own == colours, "%s: every colour is the one of the other order", name.c_str());
        colours = std::move(own);
        const pm::OsdCanvas& c = box->text->canvas; const double top = hdr ? 1023 : 255;
        long outside = 0, inside = 0, wrong = 0; int white = 0;
        for (int y = 0; y < kH; ++y) for (int x = 0; x < kW; ++x) {
            const size_t i = size_t(y) * kW + size_t(x);
            if (x < c.x || y < c.y || x >= c.x + c.w || y >= c.y + c.h) { outside += on[i] != off[i]; continue; }
            const uint8_t* const o = &c.bgra[(size_t(y - c.y) * size_t(c.w) + size_t(x - c.x)) * 4];
            const auto was = Rgb(off[i], w), now = Rgb(on[i], w), dark = Rgb(black[i], w); ++inside;
            for (int k = 0; k < 3; ++k) { wrong += std::abs(now[size_t(k)] - (o[2 - k] / 255.0 * top + (1 - o[3] / 255.0) * was[size_t(k)])) > 1.01; white = std::max(white, dark[size_t(k)]); }
        }
        CHECK_MSG(outside == 0 && inside > 1000 && wrong == 0, "%s: the text stands at its place alone: %ld pixels outside, %ld of %ld values inside are wrong", name.c_str(), outside, wrong, inside * 3);
        CHECK_MSG(!hdr || std::abs(white - 594) <= 4, "%s: white is 203 nits (594 of 1023): %d", name.c_str(), white);
        CHECK_MSG(off == again, "%s: Off again is the picture without it", name.c_str());
    }
}
