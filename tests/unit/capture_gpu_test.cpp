// capture_test, module "gpu": Capture's pictures through the Vulkan engine (routes/capture/src/cap_gpu.h), out into host memory, no window. With grain removal
// on: a clean film shows the same bytes; the picture that waits for its next one is listed, begins no pair and is no restart; one that nothing follows (a pause)
// shows as it came, and stays so; a film with grain comes nearer to the clean one with the levels the engine measured. No Vulkan device: skipped
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>
#include "cap_gpu.h"
#include "../../routes/vapoursynth/src/platform.h"
#include "../contract/logic_test.h"
#ifdef _WIN32
#include "../../platform/store/setting_seed.h"
#include "../../engines/grain/worker.h"
#include "../support/grain_film.h"
#endif

using namespace pmc;

#ifdef _WIN32   // the setting is written into the run's own root, never the user's
namespace {
struct GrainOn {
    bool ok = pm::Root() != pm::names::kRegRoot && !RegSetKeyValueW(HKEY_CURRENT_USER, pm::Root().c_str(), L"GrainRemoval", REG_SZ, L"On", sizeof(L"On"));
    ~GrainOn() { if (ok) RegDeleteKeyValueW(HKEY_CURRENT_USER, pm::Root().c_str(), L"GrainRemoval"); }
};
struct Film {   // grey pictures
    int w, h; std::vector<std::vector<uint8_t>> px;
    Film(int width, int height, int n, double grain) : w(width), h(height)
    {
        std::mt19937 rng(9); std::normal_distribution<double> noise(0, 1);
        for (int i = 0; i < n; ++i) { auto& p = px.emplace_back(size_t(w) * size_t(h) * 4, uint8_t(255));
            for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) { const double v = grain_film::Luma(i, x, y);
                std::fill_n(&p[(size_t(y) * size_t(w) + size_t(x)) * 4], 3, uint8_t(std::clamp(v + grain * noise(rng) + 0.5, 0.0, 255.0))); } }
    }
};
struct Line {   // one pipeline and what it says
    struct Meter { long long looked = 0; size_t tiles = 0; };   // its newest round: the last picture it looked at, counted from 1, and how much of the film it remembers
    std::string said, err, desc; std::mutex m; Meter now; GpuPipeline g; bool ok = false;   // the engine last: at its end it may still say something
    Line(Vk& vk, int w, int h) { GpuRequest r; r.w = w; r.h = h; r.upscaler = "off"; r.hostOut = true; r.log = [this](const std::string& l) { said += l + "; "; }; r.detail = [this](const std::string& l) { Round(l); }; ok = g.Open(vk, r, desc, err); }
    void Round(const std::string& l)   // from the meter's thread (engines/grain/worker.h)
    {
        const size_t look = l.find("its last look at picture "), film = l.find("; the film "), tiles = l.find(", ", film); if (look == l.npos || tiles == l.npos) return;
        std::lock_guard on(m); now = { std::stoll(l.substr(l.find("picture ", look) + 8)), size_t(std::stoull(l.substr(tiles + 2))) };
    }
    Meter meter() { std::lock_guard on(m); return now; }
    bool add(const Film& f, size_t at, uint64_t idx, bool disc) { SourceFrame s; s.width = f.w; s.height = f.h; s.ptr = f.px[at].data(); s.pitch = ptrdiff_t(f.w) * 4; return ok = ok && g.Add(idx, disc, s, err); }
    I420 show(uint64_t a, uint64_t b, float t) { Pick p; p.valid = true; p.a = a; p.b = b; p.t = t; I420 o; ok = ok && g.Show(p, nullptr, &o, err); return o; }
};
bool Same(const I420& a, const I420& b) { return a.y == b.y && a.u == b.u && a.v == b.v; }
double Apart(const I420& a, const I420& b) { double e = 0; for (size_t i = 0; i < a.y.size(); ++i) { const double d = double(a.y[i]) - b.y[i]; e += d * d; } return e / double(std::max<size_t>(a.y.size(), 1)); }
}
#endif

LOGIC_MODULE(gpu)
{
#ifndef _WIN32
    logic_test::Skip(lt_counts_, "the setting is written into a test's own registry root (Windows)");
#else
    Vk vk; std::string err;
    if (!vk.CreateInstance({}, err) || !vk.CreateDevice(VK_NULL_HANDLE, "", true, err)) { logic_test::Skip(lt_counts_, "no Vulkan device: " + err); return; }
    constexpr int kW = grain_film::kW, kH = grain_film::kH; const Film clean(kW, kH, grain_film::kDrawn, 0), grainy(kW, kH, grain_film::kDrawn, 1.5);   // of RGB, so 1.3 of luma
    Line off(vk, kW, kH), noisy(vk, kW, kH), raw(vk, kW, kH); CHECK_MSG(off.ok && noisy.ok && off.g.Later() == 0 && off.desc.find("grain removal: off") != std::string::npos, "off: %s %s", off.desc.c_str(), off.err.c_str());
    const GrainOn set; CHECK(set.ok); Line on(vk, kW, kH), film(vk, kW, kH); CHECK_MSG(on.ok && film.ok && on.g.Later() == 1 && on.desc.find("grain removal: on, strength 0.50") != std::string::npos, "on: %s %s", on.desc.c_str(), on.err.c_str());
    if (!off.ok || !on.ok || !noisy.ok || !film.ok) return;
    int other = 0, lists = 0; constexpr uint64_t kCut = 7;   // a restart in the middle
    for (uint64_t i = 0; i < 12; ++i) {
        off.add(clean, i, i, i == 0 || i == kCut); on.add(clean, i, i, i == 0 || i == kCut);
        std::vector<uint64_t> want, starts = on.g.Discontinuities(); for (const uint64_t f : on.g.Frames()) if (f == 0 || f == kCut || f == on.g.Frames().front()) want.push_back(f);
        lists += on.g.Frames().back() != i || (starts != want && i < 4);   // the waiting picture is there, and is no restart
        if (i < 2 || i - 1 == kCut) continue;
        other += !Same(off.show(i - 1, i - 1, 0), on.show(i - 1, i - 1, 0));
        if (i != kCut) { const I420 a = off.show(i - 2, i - 1, 0.5f), b = on.show(i - 2, i - 1, 0.5f); other += Apart(a, b) > 0.05; }   // made by the same motion, whose start may lie elsewhere
    }
    CHECK_MSG(other == 0 && lists == 0 && on.ok && off.ok, "a clean film: %d pictures differ, %d lists wrong; %s%s", other, lists, on.err.c_str(), off.err.c_str());
    int cleaned = 0, nearer = 0; uint64_t n = 0; double was = 0, is = 0; Line truth(vk, kW, kH); uint64_t t = 0;
    const auto at = [](uint64_t i) { return grain_film::At(int64_t(i)); };
    for (; n < 600 && cleaned < 20 && film.ok && noisy.ok; ++n) {
        film.add(grainy, at(n), n, n == 0); noisy.add(grainy, at(n), n, n == 0); truth.add(clean, at(n), n, n == 0); if (n < 3) continue;
        const I420 a = film.show(n - 1, n - 1, 0), b = noisy.show(n - 1, n - 1, 0); std::this_thread::sleep_for(std::chrono::milliseconds(grain_film::Pause(int64_t(n), cleaned > 0)));
        if (Same(a, b)) continue;
        const I420 c = truth.show(n - 1, n - 1, 0); const double e = Apart(a, c), e0 = Apart(b, c); is += e; was += e0; nearer += e < e0; ++cleaned; }
    std::printf("  a film with grain: %d of %llu pictures without it, error %.3f was %.3f\n", cleaned, (unsigned long long)n, cleaned ? is / cleaned : 0, cleaned ? was / cleaned : 0);
    CHECK_MSG(cleaned == 20 && nearer == cleaned, "a film with grain: %d cleaned, %d nearer; %s%s", cleaned, nearer, film.said.c_str(), film.err.c_str());
    {   // grain put back over the pictures of the engine: as strong as it came, a made one's too
        CHECK(pm::test::SeedSetting(pm::settings::kRow_grainRestore, L"On")); Line back(vk, kW, kH); pm::test::SeedSetting(pm::settings::kRow_grainRestore, L"Off"); CHECK_MSG(back.ok && back.desc.find(", as much grain put back") != std::string::npos, "%s %s", back.desc.c_str(), back.err.c_str());
        Line pure(vk, kW, kH); int laid = 0; double came = 0, shown = 0, mid = 0;
        for (uint64_t i = 0; i < 600 && laid < 10 && back.ok; ++i) { for (Line* l : { &back, &raw }) l->add(grainy, at(i), i, i == 0); pure.add(clean, at(i), i, i == 0); if (i < 3) continue;
            const I420 a = back.show(i - 1, i - 1, 0), b = raw.show(i - 1, i - 1, 0); std::this_thread::sleep_for(std::chrono::milliseconds(grain_film::Pause(int64_t(i), laid > 0))); if (Same(a, b)) continue;
            const I420 c = pure.show(i - 1, i - 1, 0); shown += Apart(a, c); came += Apart(b, c); mid += Apart(back.show(i - 2, i - 1, 0.5f), pure.show(i - 2, i - 1, 0.5f)); ++laid; }
        std::printf("  grain put back: %d pictures, error %.3f of %.3f, over made ones %.3f\n", laid, shown / std::max(laid, 1), came / std::max(laid, 1), mid / std::max(laid, 1));
        CHECK_MSG(laid == 10 && shown > 0.72 * came && shown < 1.32 * came && mid > 0.6 * came && mid < 1.5 * came, "put back: %d pictures, error %.3f of %.3f, over made ones %.3f; %s", laid, shown, came, mid, back.err.c_str());
    }
    // a pause: the newest picture is shown, as it came; the one after it changes nothing of it
    t = n - 1; const I420 last = noisy.show(t, t, 0); const bool came = Same(film.show(t, t, 0), last), made = !film.show(t - 1, t, 0.5f).y.empty(); film.add(grainy, at(n), n, false); noisy.add(grainy, at(n), n, false);
    CHECK_MSG(came && made && Same(film.show(t, t, 0), last) && film.ok, "a pause: the last picture as it came %d; %s", came, film.err.c_str());
    {   // nobody tells Capture where another film begins: behind each gap the meter looks at once, though it had come to rest over the one before (engines/grain/wish.h anyFilm)
        using pushmpc::grainmeter::Worker; constexpr long long kAtRest = Worker::kRest / 3; uint64_t gap = 0;   // so many pictures without a look: it rests
        const auto on1 = [&](const Film& f, bool anew) { ++n; if (anew) gap = n; film.add(f, at(n), n, anew); if (n > gap + 1) film.show(n - 1, n - 1, 0); std::this_thread::sleep_for(std::chrono::milliseconds(grain_film::Pause(int64_t(n), false))); };
        Line::Meter was; const auto rests = [&] { was = film.meter(); return was.tiles >= pushmpc::grainmeter::Film::kRemembers && (long long)(n) - was.looked >= kAtRest; };
        for (int k = 0; k < 1200 && film.ok && !rests(); ++k) on1(grainy, false);
        const bool rested = rests(); on1(clean, true); for (int k = 0; k < 600 && film.ok && film.meter().looked <= (long long)(gap); ++k) on1(clean, false);
        const auto next = film.meter(); std::printf("  another film behind a gap at picture %llu: looked at %lld before it, at %lld behind it\n", (unsigned long long)gap, was.looked, next.looked);
        CHECK_MSG(rested && next.looked > (long long)(gap) && next.looked < was.looked + Worker::kRest, "behind a gap at picture %llu the meter looks at %lld, before it at %lld (%zu tiles); %s", (unsigned long long)gap, next.looked, was.looked, was.tiles, film.err.c_str());
    }
#endif
}

// one engine makes its pictures while others open and close on a thread of their own, on the same device: the same bytes as on a quiet one
LOGIC_MODULE(gpu_beside)
{
    Vk vk; std::string err, desc;
    if (!vk.CreateInstance({}, err) || !vk.CreateDevice(VK_NULL_HANDLE, "", true, err)) { logic_test::Skip(lt_counts_, "no Vulkan device: " + err); return; }
    constexpr int kW = 320, kH = 180, kFilm = 40; std::vector<I420> quiet; int other = 0, opened = 0; std::string said;
    for (const bool beside : { false, true }) {
        GpuRequest r; r.w = kW; r.h = kH; r.upscaler = "off"; r.hostOut = true; GpuPipeline g; if (!g.Open(vk, r, desc, err)) { CHECK_MSG(false, "%s", err.c_str()); return; }
        std::atomic<bool> stop{ false }; std::thread opens;
        if (beside) opens = std::thread([&] { do { GpuPipeline n; std::string d, e; if (n.Open(vk, r, d, e)) ++opened; else said = e; } while (!stop); });
        std::vector<uint8_t> px(size_t(kW) * kH * 4);
        for (int i = 0; i < kFilm && err.empty(); ++i) {
            for (int y = 0; y < kH; ++y) for (int x = 0; x < kW; ++x) { const uint8_t v = uint8_t(60 + ((x - 3 * i) / 16 + y / 16) % 2 * 90 + (x * 7 + y * 5) % 23); std::fill_n(&px[(size_t(y) * kW + size_t(x)) * 4], 4, v); }
            SourceFrame f; f.width = kW; f.height = kH; f.ptr = px.data(); f.pitch = kW * 4; Pick p; p.valid = true; p.a = uint64_t(std::max(0, i - 1)); p.b = uint64_t(i); p.t = i ? 0.5f : 0; I420 o;
            if (!g.Add(uint64_t(i), i == 0, f, err) || !g.Show(p, nullptr, &o, err)) break;
            if (!beside) quiet.push_back(std::move(o)); else other += o.y != quiet[size_t(i)].y || o.u != quiet[size_t(i)].u || o.v != quiet[size_t(i)].v;
        }
        stop = true; if (opens.joinable()) opens.join();
    }
    CHECK_MSG(err.empty() && said.empty() && quiet.size() == size_t(kFilm) && !other && opened > 0, "%d engines opened and closed beside it: %d of %d pictures differ; %s%s", opened, other, kFilm, err.c_str(), said.c_str());
}

#ifdef _WIN32
// Colour vision assist is the screen's own last step (capture_screen_test.cpp): with the setting stored the engine hands out the bytes it hands out without it, so nothing is changed twice
LOGIC_MODULE(gpu_once)
{
    Vk vk; std::string err, desc; if (!vk.CreateInstance({}, err) || !vk.CreateDevice(VK_NULL_HANDLE, "", true, err)) { logic_test::Skip(lt_counts_, "no Vulkan device: " + err); return; }
    constexpr int kW = 320, kH = 180; std::vector<uint8_t> px(size_t(kW) * kH * 4); for (int y = 0; y < kH; ++y) for (int x = 0; x < kW; ++x) { uint8_t* const p = &px[(size_t(y) * kW + size_t(x)) * 4]; p[0] = uint8_t(x / 2); p[1] = uint8_t(y); p[2] = uint8_t(200 - x / 2); p[3] = 255; }
    I420 of[2]; bool stored = pm::Root() != pm::names::kRegRoot;
    for (const bool on : { false, true }) {
        stored = stored && pm::test::SeedSetting(pm::settings::kRow_colourVision, on ? L"GreenWeak" : L"Off") && pm::store::StoredSettings(pm::kRouteCapture).colourVision == (on ? 2 : 0);
        GpuRequest r; r.w = kW; r.h = kH; r.upscaler = "off"; r.hostOut = true; GpuPipeline g; SourceFrame f; f.width = kW; f.height = kH; f.ptr = px.data(); f.pitch = kW * 4; Pick p; p.valid = true;
        if (!g.Open(vk, r, desc, err) || !g.Add(0, true, f, err) || !g.Show(p, nullptr, &of[on], err)) break;
    }
    pm::test::SeedSetting(pm::settings::kRow_colourVision, L"Off"); CHECK_MSG(stored && err.empty() && !of[0].y.empty() && of[0].y == of[1].y && of[0].u == of[1].u && of[0].v == of[1].v, "the engine's picture with the assist stored is another one (stored %d): %s", stored, err.c_str());
}
#endif

// Auto's enlarging is judged for a usual film until the rate of the one that plays is seen: only a film for which it would go, or come back, needs another engine. 20 ms a picture, of 35 at 24, 14 at 60
LOGIC_MODULE(gpu_rate)
{
    Vk vk; std::string err, desc; if (!vk.CreateInstance({}, err) || !vk.CreateDevice(VK_NULL_HANDLE, "", true, err)) { logic_test::Skip(lt_counts_, "no Vulkan device: " + err); return; }
    GpuRequest r; r.w = 320; r.h = 180; r.outW = 640; r.outH = 360; r.hz = 24; r.hostOut = true; const auto ctx = vk.EngineContext(err); if (!ctx) { CHECK_MSG(false, "%s", err.c_str()); return; }
    pmvs::gpu::Config c; c.width = r.w; c.height = r.h; c.outWidth = r.outW; c.outHeight = r.outH; c.upscaler = pmvs::gpu::Upscaler::Nis; pmvs::gpu::EnlargeCosts().Give(pmvs::gpu::EnlargeKeyOf(ctx->Info(), c), { 20 });
    for (const bool seen : { false, true }) {
        r.fps = seen ? 60 : 0; GpuPipeline g; const bool open = g.Open(vk, r, desc, err);
        CHECK_MSG(open && g.OutW() == (seen ? r.w : r.outW) && g.OtherAt(60) == !seen && g.OtherAt(24) == seen && g.OtherAt(25) == seen && (desc.find(", upscaled ") == desc.npos) == seen && (desc.find("enlarging left out: ") != desc.npos) == seen,
                  "%s: %dx%d; %s%s", seen ? "a film of 60" : "no rate yet", g.OutW(), g.OutH(), desc.c_str(), err.c_str());
    }
}
