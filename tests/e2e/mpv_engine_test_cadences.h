// engine_test: files that switch between 24p and 30p (eo::Cadences, engine_output.h) on mpv's engines: the rows' judge and the rows on a portable engine.
// Included by mpv_engine_test.cpp (Pic, Box, CHECK_MSG)
#pragma once
#include <chrono>
#include <functional>
#include <thread>
#include "../../base/clock.h"

// How many pictures a timed feed takes follows the clock: a refused submit or write is kept here, and each phase checks once that none was
struct Refused {
    int n = 0; std::string first;
    void Take(bool ok, const char* call, long long at, int rc, const char* why) { if (!ok && !n++) first = std::string(call) + " " + std::to_string(at) + " -> " + std::to_string(rc) + " " + why; }
};
// the rows' judge: an output as vf_pushmpc.c dates it
struct CadenceRun {
    const eo::Cadence& c; std::vector<double> at; eo::Steps steps; Refused refused; int reals = 0;
    explicit CadenceRun(const eo::Cadence& row) : c(row), at(eo::Times(row)), steps{ row.from } {}
    void Out(const pmeng_out_info& oi)
    {
        const double p1 = at[size_t(oi.source)], p0 = oi.source ? at[size_t(oi.source) - 1] : p1;
        steps.Out(oi.subframe ? p0 + (p1 - p0) * oi.subframe / oi.multiplier : p1, oi.source, oi.multiplier);
        reals += !oi.subframe;
    }
    void Verdict(logic_test::Counts& lt_counts_, const char* engine, uint32_t told, const char* why) const
    {
        std::printf("cadences, %s, %s: %zu source pictures, x%u told, %d steps judged, the farthest %.2f ms off 1/120 s (source picture %llu, x%u)\n", engine, c.name, at.size(), told, steps.steps, steps.worst,
                    (unsigned long long)steps.at, steps.k);
        CHECK_MSG(told == uint32_t(c.k), "cadences, %s, %s: the open says x%u, want x%d (%s)", engine, c.name, told, c.k, why);
        CHECK_MSG(steps.Right(), "cadences, %s, %s: a step %.2f ms off the one on-screen rate at source picture %llu (x%u)", engine, c.name, steps.worst, (unsigned long long)steps.at, steps.k);
        CHECK_MSG(reals == int(at.size()), "cadences, %s, %s: %d of %zu source pictures came out", engine, c.name, reals, at.size());
        CHECK_MSG(refused.n == 0, "cadences, %s, %s: %d calls refused, the first: %s", engine, c.name, refused.n, refused.first.c_str());
    }
};
// The same rows on a portable engine. The hash (every output's bytes and place) is for comparing two builds: a file with one cadence must come out the
// same. They are fed as fast as it goes, and played so slowly (speed) that even a full PC is not late with them. Door: the player's side, frames in host memory unless given (mpv_engine_test_vkzc.h: Vulkan frames)
struct Door {
    pmeng_device dev = pmSized<pmeng_device>(); uint32_t fmt = PMENG_FMT_YUV420P;
    Door() { dev.mem = PMENG_MEM_CPU; }
    std::function<pmeng_image(Pic&)> in = [](Pic& p) { return p.Img(); }, out = in;   // the image of a source picture; of the next output
    std::function<void()> sent = [] {};                                               // after the engine took a source picture
    std::function<void(Pic&)> got = [](Pic&) {};                                      // after the engine wrote an output
};
static void TestCadences(logic_test::Counts& lt_counts_, const pmeng_api* api, const char* backend, bool allowCpu = false, const Door& d = {})
{
    const int W = 160, H = 90;
    for (const auto& row : eo::Cadences()) {
        pmeng_stream st = pmSized<pmeng_stream>(); st.width = W; st.height = H; st.fmt = d.fmt; st.fps_num = row.tag; st.fps_den = 1;
        pmeng_output out = pmSized<pmeng_output>(); char err[512] = {};
        const std::string opts = std::string("display_fps=120\nspeed=0.0001\nportable_threads=2\ntest_pair_ms=") + std::to_string(eo::kRateCost.pairMs) + "\ntest_picture_ms=" + std::to_string(eo::kRateCost.genMs) + "\nbackend=" + backend + "\nfile=" + row.file + (allowCpu ? "\nvulkan_allow_cpu=1\n" : "\n");
        void* h = api->open(&d.dev, &st, opts.c_str(), &out, err, sizeof(err));
        if (!h || std::strcmp(out.engine, backend)) { logic_test::Skip(lt_counts_, std::string("cadences, ") + backend + ": " + (h ? out.engine : err)); if (h) api->close(h); return; }
        CadenceRun run(row);
        uint64_t hash = 14695981039346656037ull;
        const auto mix = [&](const void* p, size_t n) { for (size_t i = 0; i < n; ++i) hash = (hash ^ static_cast<const uint8_t*>(p)[i]) * 1099511628211ull; };
        const auto take = [&] {
            pmeng_out_info oi = pmSized<pmeng_out_info>();
            while (api->peek(h, &oi, 0) == 1) {
                Pic dst(W, H, d.fmt); pmeng_image di = d.out(dst);
                const int wrote = api->write(h, &di);
                run.refused.Take(wrote == PMENG_OK, "write", (long long)oi.source, wrote, api->last_error(h));
                if (wrote != PMENG_OK) return;
                d.got(dst); run.Out(oi);
                for (const auto& p : dst.p) mix(p.data(), p.size());
                mix(&oi.source, sizeof(oi.source)); mix(&oi.subframe, sizeof(oi.subframe)); mix(&oi.multiplier, sizeof(oi.multiplier)); mix(&oi.generated, sizeof(oi.generated));
            }
        };
        for (int s = 0; s < int(run.at.size()); ++s) {
            Pic src(W, H, d.fmt); Box(src, 2 * (s % 60));
            pmeng_image im = d.in(src);
            const int r = api->submit(h, &im, int64_t(run.at[size_t(s)]) * 1000, 0);
            run.refused.Take(r == PMENG_OK, "submit", s, r, api->last_error(h));
            d.sent(); take();
        }
        if (api->finish) api->finish(h);
        take();
        api->close(h);
        const std::string engine = std::string(backend) + (d.fmt == PMENG_FMT_NV12 ? "-zc" : "");
        std::printf("cadences, %s, %s: outputs %016llx\n", engine.c_str(), row.name, (unsigned long long)hash);
        run.Verdict(lt_counts_, engine.c_str(), out.multiplier, out.description);
    }
}

// Drawings on twos at x2, one new drawing at half the distance: its pair gets no added picture (the on-screen rate stays), but the repeat before it does, and that one lies in the
// same pair. It is made all the same (gpu_pairs.h), and no call fails
static void TestTwosAtOne(logic_test::Counts& lt_counts_, const pmeng_api* api, const char* backend, bool allowCpu = false, const Door& d = {})
{
    constexpr int W = 160, H = 90, N = 20, kNear = 8; constexpr int64_t kStep = 41667;
    pmeng_stream st = pmSized<pmeng_stream>(); st.width = W; st.height = H; st.fmt = d.fmt; st.fps_num = 24; st.fps_den = 1; pmeng_output out = pmSized<pmeng_output>(); char err[512] = {};
    const std::string opts = std::string("display_fps=48\nspeed=0.0001\ntest_pair_ms=0.01\ntest_picture_ms=0.01\nbackend=") + backend + "\n" + (allowCpu ? "vulkan_allow_cpu=1\n" : ""), row = std::string("on twos, one pair without a picture, ") + backend + (d.dev.mem == PMENG_MEM_CPU ? "" : ", zero copy");
    void* h = api->open(&d.dev, &st, opts.c_str(), &out, err, sizeof(err)); if (!h || std::strcmp(out.engine, backend)) { logic_test::Skip(lt_counts_, row + ": " + (h ? out.engine : err)); if (h) api->close(h); return; }
    Refused refused; int real = 0, made = 0, atNear = 0;
    const auto take = [&] { for (pmeng_out_info oi = pmSized<pmeng_out_info>(); api->peek(h, &oi, 0) == 1;) { Pic dst(W, H, d.fmt); pmeng_image di = d.out(dst); const int wrote = api->write(h, &di); refused.Take(wrote == PMENG_OK, "write", (long long)oi.source, wrote, api->last_error(h)); if (wrote != PMENG_OK) return;
        d.got(dst); (oi.subframe ? made : real)++; atNear += oi.source == kNear; } };
    for (int s = 0; s < N; ++s) { Pic src(W, H, d.fmt); Box(src, 8 + 6 * (s / 2)); pmeng_image im = d.in(src); const int r = api->submit(h, &im, s * kStep - (s >= kNear ? kStep / 2 : 0), 0); refused.Take(r == PMENG_OK, "submit", s, r, api->last_error(h)); d.sent(); take(); }
    if (api->finish) refused.Take(api->finish(h) == PMENG_OK, "finish", N, 0, api->last_error(h));
    take(); api->close(h); std::printf("%s: x%u, %d of the film's pictures, %d made\n", row.c_str(), out.multiplier, real, made);
    CHECK_MSG(out.multiplier == 2 && refused.n == 0 && real == N && made == N - 2 && atNear == 1, "%s: x%u, %d calls refused (%s), %d of %d pictures out, %d made, %d at the near one", row.c_str(), out.multiplier, refused.n, refused.first.c_str(), real, N, made, atNear);
}

// A film that does not keep up (logic/auto/step/playing.h), on an engine that leaves it to the module: the engine's work takes longer than a picture's time, and the film falls behind the
// clock. Declared at 500 a second a small picture is work enough on any PC. The count goes down, and the filter of a seek has it back; one in time, one whose disk is slow, the user's own
// count, one that nobody watches (no screen: the bare FFmpeg filter) and one the player plays so slowly that the same work fits keep theirs
static void TestLateFilm(logic_test::Counts& lt_counts_, const pmeng_api* api, const char* backend, bool allowCpu = false)
{
    pmeng_device dev = pmSized<pmeng_device>(); dev.mem = PMENG_MEM_CPU;
    const struct { const char* id; int fps, sleepMs; const char* more; bool late; } rows[] = {
        { "late", 500, 0, "display_fps=2000\n", true }, { "in time", 24, 41, "display_fps=96\n", false }, { "a slow disk", 24, 62, "display_fps=96\n", false }, { "the user's own count", 500, 0, "display_fps=2000\nsmoother=4\n", false },
        { "nobody watches", 500, 0, "", false }, { "slowed down, in time", 500, 0, "display_fps=2000\nspeed=0.01\n", false },
    };
    int file = 7100;
    for (const auto& w : rows) {
        const int W = w.sleepMs ? 160 : 640, H = w.sleepMs ? 90 : 360;   // one in time has to be so on a full PC too
        pmeng_stream st = pmSized<pmeng_stream>(); st.width = W; st.height = H; st.fmt = PMENG_FMT_YUV420P; st.fps_num = uint32_t(w.fps); st.fps_den = 1; char err[512] = {};
        const std::string opts = std::string("speed=1\nportable_threads=2\ntest_pair_ms=0.01\ntest_picture_ms=0.01\nbackend=") + backend + "\nfile=" + std::to_string(++file) + "\n" + w.more + (allowCpu ? "vulkan_allow_cpu=1\n" : "");
        int last = 0, first = 0, back = 0, fed = 0; double longest = 0; uint32_t told = 0; const int64_t step = 1000000 / w.fps;
        const auto play = [&](double seconds, bool untilLess, int& end) {
            pmeng_output out = pmSized<pmeng_output>(); void* h = api->open(&dev, &st, opts.c_str(), &out, err, sizeof(err));
            if (!h || std::strcmp(out.engine, backend)) { if (h) api->close(h); return false; }
            told = out.multiplier; int s = 0; first = 0; Refused refused;
            for (const double t0 = pm::MonoS(); pm::MonoS() - t0 < seconds && !(untilLess && first && end < first); ++s) {
                Pic src(W, H, PMENG_FMT_YUV420P); Box(src, 2 * (s % 60)); pmeng_image im = src.Img(); const double at = pm::MonoMs(); const int r = api->submit(h, &im, s * step, 0); longest = std::max(longest, pm::MonoMs() - at); ++fed; refused.Take(r == PMENG_OK, "submit", s, r, api->last_error(h));
                for (pmeng_out_info oi = pmSized<pmeng_out_info>(); api->peek(h, &oi, 0) == 1;) { Pic dst(W, H, PMENG_FMT_YUV420P); pmeng_image di = dst.Img(); const double from = pm::MonoMs(); const int got = api->write(h, &di); longest = std::max(longest, pm::MonoMs() - from); refused.Take(got == PMENG_OK, "write", s, got, api->last_error(h)); if (got != PMENG_OK) break; if (oi.source && !oi.subframe) { end = int(oi.multiplier); if (!first) first = end; } }
                std::this_thread::sleep_for(std::chrono::milliseconds(w.sleepMs));
            }
            api->close(h); CHECK_MSG(!refused.n, "%s, %s: %d calls refused, the first: %s", backend, w.id, refused.n, refused.first.c_str()); return true;
        };
        if (!play(w.late ? 60 : 9, w.late, last)) { logic_test::Skip(lt_counts_, std::string("a late film, ") + backend + ": " + err); return; }
        const int k = first; if (w.late) play(1, false, back);
        std::printf("a film, %s, %s: x%u told, x%d, then x%d, the next filter x%d; %d source pictures, the longest call %.0f ms\n", backend, w.id, told, k, last, back, fed, longest);
        CHECK_MSG(k == int(told) && (w.late ? k == 4 && last < k && back == k : last == k), "a film, %s, %s: x%d became x%d, the next filter x%d; %d source pictures, the longest call %.0f ms", backend, w.id, k, last, back, fed, longest);
    }
}

#ifdef _WIN32
// A film with grain and nothing else to do (x1): the engine opens for it alone, measures the grain, and what comes out is nearer to the clean film; every picture
// once, in its place, the first of the film and the one after a seek as they came
static void TestGrainFilm(logic_test::Counts& lt_counts_, const pmeng_api* api, bool allowCpu = false, const Door& d = {}, const char* backend = "portable-vulkan", const std::string& how = "smoother=off\nupscaler=off\n", bool back = false)   // back: as much goes back over every picture, a made one too
{
    const GrainSet::Back asked(back);
    constexpr int W = grain_film::kW, H = grain_film::kH, kSeek = 30, kWant = 20, kFilm = 600;
    std::mt19937 rng(3); std::normal_distribution<double> noise(0, grain_film::kGrain); std::vector<Pic> clean, grainy;
    for (int i = 0; i < grain_film::kDrawn; ++i) { clean.emplace_back(W, H, d.fmt); Pic& c = clean.back(); c.FillChroma(128); grainy.push_back(c); Pic& g = grainy.back();
        for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) { const double v = grain_film::Luma(i, x, y); c.SetY(x, y, int(v + 0.5)); g.SetY(x, y, int(v + noise(rng) + 0.5)); } }
    const auto at = [](int i) { return grain_film::At(i); };
    pmeng_stream st = pmSized<pmeng_stream>(); st.width = W; st.height = H; st.fmt = d.fmt; st.fps_num = std::strcmp(backend, "portable-cpu") ? 24 : 1; st.fps_den = 1;   // on the processor: a film any machine has the time for
    pmeng_output out = pmSized<pmeng_output>(); char err[512] = {}; const std::string opts = how + "backend=" + backend + "\n" + (allowCpu ? "vulkan_allow_cpu=1\n" : "");
    void* h = api->open(&d.dev, &st, opts.c_str(), &out, err, sizeof(err)); const std::string named = std::string("a film with grain, ") + backend + (d.dev.mem == PMENG_MEM_CPU ? "" : ", zero copy"); const char* const row = named.c_str();
    if (!h || std::strcmp(out.engine, backend)) { logic_test::Skip(lt_counts_, named + ": " + (h ? out.engine : err)); if (h) api->close(h); return; }
    CHECK_MSG((std::strstr(out.description, ", as much grain put back") != nullptr) == back, "%s: %s", row, out.description);
    CHECK_GRAIN(row, out.description); CHECK_MSG((std::strstr(out.description, "on the processor") != nullptr) == !std::strcmp(backend, "portable-cpu"), "%s: %s", row, out.description); const uint32_t k = out.multiplier; CHECK_MSG((k == 1) == (how.find("smoother=off") != how.npos), "%s: x%u", row, k);
    Refused refused; int next = 0, misplaced = 0, changedEdge = 0, cleaned = 0, nearer = 0, made = 0; double was = 0, is = 0, between = 0;
    const auto apart = [&](const Pic& a, const Pic& b) { double e = 0; for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) { const double v = a.Y(x, y) - b.Y(x, y); e += v * v; } return e / (double(W) * H); };
    const auto take = [&] {
        for (pmeng_out_info oi = pmSized<pmeng_out_info>(); api->peek(h, &oi, 0) == 1;) {
            Pic dst(W, H, d.fmt); pmeng_image di = d.out(dst); const int wrote = api->write(h, &di); refused.Take(wrote == PMENG_OK, "write", (long long)oi.source, wrote, api->last_error(h)); if (wrote != PMENG_OK) return;
            d.got(dst); if (oi.subframe) { misplaced += int(oi.source) != next;
                if (const int b = at(int(oi.source)), a = at(int(oi.source) - 1); cleaned > 1 && a != b) { double e = 0; for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) { const double v = dst.Y(x, y) - grain_film::Luma((a + b) / 2.0, x, y); e += v * v; } between += e / (double(W) * H); ++made; }
                continue; }
            misplaced += int(oi.source) != next++; const Pic& raw = grainy[at(int(oi.source))];
            if (dst.p[0] == raw.p[0]) continue;
            changedEdge += oi.source == 0 || oi.source == kSeek - 1 || oi.source == kSeek; ++cleaned; const double a = apart(raw, clean[at(int(oi.source))]), b = apart(dst, clean[at(int(oi.source))]); was += a; is += b; nearer += b < a; } };
    int s = 0;
    for (; s < kFilm && cleaned < kWant; ++s) {
        Pic src = grainy[at(s)]; pmeng_image im = d.in(src); const int r = api->submit(h, &im, int64_t(s) * 41667, s == kSeek ? PMENG_SUBMIT_DISCONTINUITY : 0u);
        refused.Take(r == PMENG_OK, "submit", s, r, api->last_error(h)); d.sent(); take(); Sleep(DWORD(grain_film::Pause(s - kSeek, cleaned > 0)));
    }
    if (api->finish) refused.Take(api->finish(h) == PMENG_OK, "finish", s, 0, api->last_error(h));
    take(); char said[640]; api->stats(h, said, sizeof(said)); api->close(h);
    std::printf("%s: %d pictures, %d without their grain, error %.3f was %.3f; %s\n", row, s, cleaned, cleaned ? is / cleaned : 0, cleaned ? was / cleaned : 0, said);
    if (back) {   // as strong as what came, over real and made pictures (their error is the grain's square, so within 0.72 and 1.32 of it, and what is left of the motion's over the made ones)
        std::printf("%s, put back: error %.3f of %.3f, over %d made ones %.3f\n", row, is / std::max(cleaned, 1), was / std::max(cleaned, 1), made, between / std::max(made, 1));
        CHECK_MSG(cleaned >= kWant && is > 0.72 * was && is < 1.32 * was && made >= kWant / 2 && between / made > 0.72 * was / cleaned && between / made < 1.5 * was / cleaned, "%s, put back: %d pictures, error %.3f of %.3f, over %d made ones %.3f", row, cleaned, is / std::max(cleaned, 1), was / std::max(cleaned, 1), made, between / std::max(made, 1));
    } else CHECK_MSG(cleaned >= kWant && nearer == cleaned, "%s: %d pictures cleaned, %d nearer to the clean film", row, cleaned, nearer);
    CHECK_MSG(next == s && misplaced == 0 && changedEdge == 0 && refused.n == 0, "%s: %d of %d pictures out, %d out of place, %d changed at the start or the seek, %d calls refused (%s)", row, next, s, misplaced, changedEdge, refused.n, refused.first.c_str());
}
#endif
