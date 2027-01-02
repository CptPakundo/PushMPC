// SPDX-License-Identifier: GPL-3.0-or-later
// capture_test's module "screen": the last step of capture mode's picture (cap_vk.h Screen, shaders/present.comp) on a Vulkan device, without a window:
// each window format gets its own order of red and blue, the status text stands over the picture at window pixels and nowhere else, white at 203 nits in HDR, and Off is the picture without it, bit for bit.
// Colour vision assist: each colour the truth's (seen_apart.h) in the window's own signal, under the text and not over it, greys as they were.
#include <array>
#include <cmath>
#include "../../logic/status/live.h"
#include "../../logic/status/osd_letters_table.h"
#include "../../routes/vlc/display/tests/seen_apart.h"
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
// fields of one colour each: greys, then colours, Y U V of 8 bits
constexpr int kFieldsX = 8, kFieldsY = 6;
std::array<int, 3> Field(int n) { return n < kFieldsX ? std::array<int, 3>{ 16 + n * 219 / (kFieldsX - 1), 128, 128 } : std::array<int, 3>{ 60 + (n * 37) % 130, 90 + (n * 53) % 80, 90 + (n * 29) % 80 }; }
I420 Fields(int w, int h, int bits, bool pq)
{
    I420 p = Film(w, h, bits, pq, true); const auto put = [&](std::vector<uint8_t>& v, size_t i, int c) { if (bits > 8) v[i * 2 + 1] = uint8_t(c >> (16 - bits)), v[i * 2] = uint8_t((c << (bits - 8)) & 255); else v[i] = uint8_t(c); };
    const auto of = [&](int x, int y, int pw, int ph) { return Field(y * kFieldsY / ph * kFieldsX + x * kFieldsX / pw); };
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) put(p.y, size_t(y) * size_t(w) + size_t(x), of(x, y, w, h)[0]);
    for (int y = 0; y < p.ch(); ++y) for (int x = 0; x < p.cw(); ++x) for (const int c : { 1, 2 }) put(c == 1 ? p.u : p.v, size_t(y) * size_t(p.cw()) + size_t(x), of(x, y, p.cw(), p.ch())[size_t(c)]);
    return p;
}
// present.comp in doubles: what the window gets of a field, 0 to 1
pm::test::Rgb Shown(const std::array<int, 3>& yuv, bool pq, bool hdr)
{
    const double y = (yuv[0] - 16) / 219.0, u = (yuv[1] - 128) / 224.0, v = (yuv[2] - 128) / 224.0, kr = pq ? 0.2627 : 0.2126, kb = pq ? 0.0593 : 0.0722, r = y + 2 * (1 - kr) * v, b = y + 2 * (1 - kb) * u; constexpr double kGamma = 2.4;
    pm::test::Rgb c{ r, (y - kr * r - kb * b) / (1 - kr - kb), b }; for (double& x : c) x = std::clamp(x, 0.0, 1.0);
    if (pq == hdr) return c;
    if (hdr) { for (double& x : c) x = std::pow(x, kGamma) * Screen::kSdrWhite; c = pm::test::Times(pm::vision::kTo2020, c); for (double& x : c) x = pm::hdr::PqOfNits(x); return c; }
    constexpr pm::vision::Matrix to709{ { { 1.6605, -0.5876, -0.0728 }, { -0.1246, 1.1329, -0.0083 }, { -0.0182, -0.1006, 1.1187 } } }; for (double& x : c) x = pm::test::LightOf(x, pm::Light::Pq) / Screen::kSdrWhite;
    c = pm::test::Times(to709, c); for (double& x : c) { x = std::max(x, 0.0); x = std::pow(std::clamp(x / (1 + std::max(x - 0.8, 0.0)), 0.0, 1.0), 1 / kGamma); }
    return c;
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
        // Colour vision assist: chosen, changed and given up between two pictures
        using pm::vision::Kind; const pm::vision::Wish none{}; const I420 fields = Fields(320, 240, bits, bits > 8); const pm::Light how = hdr ? pm::Light::Pq : pm::Light::Sdr; const int vw = kH * 4 / 3, vx = (kW - vw) / 2;
        const auto middle = [&](int n) { return size_t((n / kFieldsX * 2 + 1) * kH / kFieldsY / 2) * kW + size_t(vx + (n % kFieldsX * 2 + 1) * vw / kFieldsX / 2); };
        CHECK_MSG(s.See(none, err), "%s: none asked: %s", name.c_str(), err.c_str()); const std::vector<uint32_t> plain = shown(fields); double model = 0, worst = 0, moved = 0; int greys = 0;
        for (const pm::vision::Wish by : { pm::vision::Wish{ Kind::Red, 100 }, { Kind::Green, 100 }, { Kind::Green, 50 }, { Kind::Blue, 100 } }) {
            const bool made = s.See(by, err); const std::vector<uint32_t> seen = shown(fields); if (!made || plain.empty() || seen.empty()) { CHECK_MSG(false, "%s: the assist: %s", name.c_str(), err.c_str()); break; }
            for (int n = 0; n < kFieldsX * kFieldsY; ++n) {
                const pm::test::Rgb v = Shown(Field(n), bits > 8, hdr), want = pm::test::SeenApart(v, by, how); const auto was = Rgb(plain[middle(n)], w), now = Rgb(seen[middle(n)], w);
                for (size_t k = 0; k < 3; ++k) { model = std::max(model, std::fabs(was[k] / top - v[k]) * top); worst = std::max(worst, pm::test::CodesOff(now[k] / top, want[k], v, how) * top); moved = std::max(moved, std::abs(now[k] - was[k]) * 1.0); greys += n < kFieldsX && now[k] != was[k]; }
            }
        }
        s.Lay(box); const std::vector<uint32_t> over = shown(film); s.Lay({}); const std::vector<uint32_t> under = shown(film); long text = 0; if (over.empty() || under.empty()) text = -1;
        else for (int y = c.y; y < c.y + c.h; ++y) for (int x = c.x; x < c.x + c.w; ++x) { const uint8_t* const o = &c.bgra[(size_t(y - c.y) * size_t(c.w) + size_t(x - c.x)) * 4]; const size_t i = size_t(y) * kW + size_t(x); const auto was = Rgb(under[i], w), now = Rgb(over[i], w); for (int k = 0; k < 3; ++k) text += std::abs(now[size_t(k)] - (o[2 - k] / 255.0 * top + (1 - o[3] / 255.0) * was[size_t(k)])) > 1.01; }
        const bool gone = s.See(none, err); const std::vector<uint32_t> after = shown(film);
        std::printf("  %s: the assist at most %.2f codes off, moved up to %.0f; the picture without it %.2f\n", name.c_str(), worst, moved, model);
        CHECK_MSG(model <= 1 && worst <= 1 && moved > top / 20 && !greys, "%s: the assist: %.2f codes off (without it %.2f), moved up to %.0f, %d values of greys are others", name.c_str(), worst, model, moved, greys);
        CHECK_MSG(!text && under != off && gone && after == off, "%s: the text over it: %ld values are wrong; the picture under it is another one %d; off again as ever %d", name.c_str(), text, under != off, after == off);
    }
}
