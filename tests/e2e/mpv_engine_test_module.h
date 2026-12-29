// tests/e2e/mpv_engine_test_module.h - part of mpv_engine_test.cpp: what the engine module does around its engines (modules forwarded, without)
#include "../../routes/mpv/engine/bounded_backend.h"
#ifdef __linux__
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif
// an output names its source picture by its number since the open (pmeng.h pmeng_out_info), over a flush too: who keeps something of the pictures (grain_backend.h) finds it by that
static void TestNumbers(logic_test::Counts& lt_counts_, const pmeng_api* api, const char* backend)
{
    constexpr int W = 128, H = 96, kFlush = 3, kFilm = 6; const pmeng_device dev = pmSized<pmeng_device>(); pmeng_stream st = pmSized<pmeng_stream>(); st.width = W; st.height = H; st.fmt = PMENG_FMT_YUV420P; st.fps_num = 24; st.fps_den = 1;
    pmeng_output out = pmSized<pmeng_output>(); char err[512] = {}; void* h = api->open(&dev, &st, ("smoother=2\ndedup=0\nbackend=" + std::string(backend) + "\n").c_str(), &out, err, sizeof(err));
    if (!h || std::strcmp(out.engine, backend)) { logic_test::Skip(lt_counts_, std::string("numbers over a flush, ") + backend + ": " + (h ? out.engine : err)); if (h) api->close(h); return; }
    std::string real; Pic src(W, H, st.fmt), dst(W, H, st.fmt); src.FillChroma(100);
    for (int f = 0; f < kFilm; ++f) {
        if (f == kFlush) CHECK(api->flush(h) == PMENG_OK);
        const pmeng_image im = src.Img(); CHECK_MSG(api->submit(h, &im, int64_t(f) * 41667, f ? 0u : PMENG_SUBMIT_DISCONTINUITY) == PMENG_OK, "%s", api->last_error(h));
        for (pmeng_out_info oi = pmSized<pmeng_out_info>(); api->peek(h, &oi, 0) == 1;) { if (!oi.subframe) real += std::to_string(oi.source) + " "; pmeng_image di = dst.Img(); if (api->write(h, &di) != PMENG_OK) break; }
    }
    api->close(h); CHECK_MSG(real == "0 1 2 3 4 5 ", "%s, a flush before picture 3: the real pictures are numbered %s", backend, real.c_str());
}
// a film that opens on a still picture, a title card: what the engine holds there are copies of the film's own, which count as made ones and cost it nothing. The first picture of a pair that moves is
// what it starts with
static void TestStill(logic_test::Counts& lt_counts_, const pmeng_api* api, const char* backend)
{
    constexpr int W = 128, H = 96, kStill = 12, kMoves = 4, kUs = 41667; constexpr uint32_t kWaitMs = 2000; const pmeng_device dev = pmSized<pmeng_device>(); pmeng_stream st = pmSized<pmeng_stream>(); st.width = W; st.height = H; st.fmt = PMENG_FMT_YUV420P; st.fps_num = 24; st.fps_den = 1;
    pmeng_output out = pmSized<pmeng_output>(); char err[512] = {}; void* h = api->open(&dev, &st, ("smoother=2\ndedup=1\ndisplay_fs=0\nbackend=" + std::string(backend) + "\n").c_str(), &out, err, sizeof(err));
    const bool own = !std::strcmp(backend, "portable-cpu"); CHECK_MSG(!own || (h && !std::strcmp(out.engine, backend)), "a still opening, %s: open: %s", backend, h ? out.engine : err);   // the processor's engine always runs, another one where its runtime is
    if (!h || std::strcmp(out.engine, backend)) { if (!own) logic_test::Skip(lt_counts_, std::string("a still opening, ") + backend + ": " + (h ? out.engine : err)); if (h) api->close(h); return; }
    const auto bare = [](auto t) { t.structSize = 0; return t; };
    pme::ForwardBackend side(api, h); Pic src(W, H, st.fmt), dst(W, H, st.fmt); src.FillChroma(100); int copies = 0, r = PMENG_OK, n = 0;
    const auto put = [&] { r = side.Submit(bare(src.Img()), int64_t(n) * kUs, n ? 0u : PMENG_SUBMIT_DISCONTINUITY); ++n; int made = 0; for (pmeng_out_info info{}; r >= 0 && (r = side.Peek(info, side.Pending() ? kWaitMs : 0)) == 1; info = {}) made += info.generated != 0, r = side.Write(bare(dst.Img())); return made; };
    for (int i = 0; i < kStill && r >= 0; ++i) copies += put();
    const uint32_t still = api->patience(h); const bool starts = side.Starting(); int made = 0; for (int i = 0; i < kMoves && r >= 0; ++i) { for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) src.SetY(x, y, 60 + 6 * std::abs((x + 2 * i) % 32 - 16)); made += put(); }   // soft stripes, two pixels on in each picture: no cut to any engine
    const uint32_t moves = api->patience(h); std::printf("a still opening, %s: %d copies, then %u ms; %d made, then %u\n", backend, copies, still, made, moves);
    const int least = own ? kStill : kStill - 1;   // the processor's engine hands a repeat's own picture out as a copy too
    CHECK_MSG(r >= 0 && copies >= least && !still && starts && made && moves >= 4000 && moves < 10000, "a still opening, %s: %d copies, then it may be busy %u ms (it starts: %d); %d made pictures, then %u: '%s'", backend, copies, still, int(starts), made, moves, side.err.c_str());
}
#ifdef __linux__
// a socket whose other end is named as a compositor's (vrr_active.h WindowSign), with nobody behind it
static int Compositor()
{
    sockaddr_un a{}; a.sun_family = AF_UNIX; std::snprintf(a.sun_path, sizeof(a.sun_path), "/tmp/wayland-pmtest-%d", int(getpid()));
    unlink(a.sun_path); const int ear = socket(AF_UNIX, SOCK_STREAM, 0), line = socket(AF_UNIX, SOCK_STREAM, 0);
    const bool ok = bind(ear, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0 && listen(ear, 1) == 0 && connect(line, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0;
    close(ear); unlink(a.sun_path);
    return ok ? line : -1;
}
#endif
// a side engine as the engine module drives it (forward_backend.h; NVIDIA and PushFlow on Linux, VideoToolbox on the Mac): the structs come from inside the module,
// where they state no size, and the engine behind it refuses one that does not
LOGIC_MODULE(forwarded)
{
    const pmeng_api* api = Api(lt_counts_);
    if (!api) return;
    TestNumbers(lt_counts_, api, "portable-cpu"); TestStill(lt_counts_, api, "portable-cpu");
#ifndef _WIN32
    if (std::getenv("PMML_RUNTIME")) TestStill(lt_counts_, api, "ml");   // here a sidecar with a queue of its own (ml_backend.cpp); Windows': module ml
#endif
    constexpr int W = 64, H = 48, kFilm = 3, kUs = 41667; constexpr uint32_t kWaitMs = 2000;
    const auto bare = [](auto t) { t.structSize = 0; return t; };
    const pmeng_device dev = pmSized<pmeng_device>(); pmeng_stream st = pmSized<pmeng_stream>(); st.width = W; st.height = H; st.fmt = PMENG_FMT_YUV420P; st.fps_num = 24; st.fps_den = 1;
    pmeng_output out = pmSized<pmeng_output>(); char err[256] = {};
    for (const char* film : { "display_fs=0", "written=1", "nobody=1" }) {   // in a player (its word: here is no window); written to a file; not said
        void* h = api->open(&dev, &st, (std::string("smoother=2\nbackend=portable-cpu\ndedup=0\n") + film).c_str(), &out, err, sizeof(err));
        CHECK_MSG(h, "forwarded: open: %s", err);
        if (!h) return;
        pme::ForwardBackend side(api, h);
        Pic src(W, H, st.fmt), dst(W, H, st.fmt); src.FillChroma(100);
        int real = 0, made = 0, r = PMENG_OK; const uint32_t first = api->patience(h); uint32_t own = 1; const bool starts = side.Starting();
        for (int f = 0; f < kFilm && r >= 0; ++f) {
            r = side.Submit(bare(src.Img()), int64_t(f) * kUs, f ? 0u : PMENG_SUBMIT_DISCONTINUITY);
            for (pmeng_out_info info{}; r >= 0 && (r = side.Peek(info, side.Pending() ? kWaitMs : 0)) == 1; info = {}) {
                if (++(info.generated ? made : real); !made) own = api->patience(h);
                r = side.Write(bare(dst.Img()));
            }
        }
        CHECK_MSG(r >= 0 && real == kFilm && made == kFilm - 1, "forwarded: %d real and %d made pictures of %d and %d: '%s'", real, made, kFilm, kFilm - 1, side.err.c_str());
        // the film's own first picture costs an engine nothing: the first made one is what it builds its shaders and sessions for, 5 s and more where the processor stands in for a card
        const uint32_t then = api->patience(h); const bool runs = !side.Starting(), written = std::strstr(film, "written=1") != nullptr;
        CHECK_MSG(!first && starts && !own && runs && (written ? then == 60000 : (then >= 4000 && then < 10000) || (then == 60000 && std::strstr(film, "nobody"))), "forwarded (%s): how long it may be busy: %u ms before its first picture, %u behind the film's own, then %u", film, first, own, then);
#ifdef __linux__
        if (std::strstr(film, "nobody")) {   // the player says nothing: a line to a compositor counts as a window, but one that is gone at the next look was none of the player's
            const int line = Compositor(); const auto look = [&] { std::this_thread::sleep_for(std::chrono::milliseconds(1100)); return api->patience(h); };
            const uint32_t there = look(); close(line); const uint32_t gone = look();
            CHECK_MSG(line >= 0 && there >= 4000 && there < 10000 && gone == 60000, "forwarded: a window seen once: %u ms, and gone again: %u", there, gone);
        }
#endif
        pmeng_output now{};
        CHECK_MSG(side.Describe(now) >= 0 && side.Finish() == PMENG_OK && side.Flush() == PMENG_OK && !side.Stats().empty(), "forwarded: the calls beside the pictures: '%s'", side.err.c_str());
        CHECK_MSG(!api->patience(h) && side.Starting(), "forwarded: behind a flush it starts again: %u ms", api->patience(h));
    }
}

// the film goes on without the engine (pmeng.h without; vf_pushmpc.c go_on_without): what is shown, and which engine the next open in the film takes. Every call bounded, as the filter asks for
LOGIC_MODULE(without)
{
    const pmeng_api* api = Api(lt_counts_);
    if (!api) return;
    constexpr int W = 64, H = 48;
    const pmeng_device dev = pmSized<pmeng_device>(); pmeng_stream st = pmSized<pmeng_stream>(); st.width = W; st.height = H; st.fmt = PMENG_FMT_YUV420P; st.fps_num = 24; st.fps_den = 1;
    char err[512] = {};
    const auto open = [&](const char* film) { pmeng_output out = pmSized<pmeng_output>(); err[0] = 0; return api->open(&dev, &st, ("smoother=2\nbackend=portable-cpu\nwait_ms=10000\n" + std::string(film)).c_str(), &out, err, sizeof(err)); };
    // the engine's own failure: it refuses a picture in another format, once it has room for one
    const auto fails = [&](void* h) { pmeng_out_info oi = pmSized<pmeng_out_info>(); while (api->peek(h, &oi, 0) == 1) api->skip(h); Pic src(W, H, st.fmt); src.FillChroma(100); pmeng_image im = src.Img(); im.fmt = PMENG_FMT_NV12; const int r = api->submit(h, &im, 41667, 0); CHECK_MSG(r < 0, "without: a picture in another format: %d", r); };
    for (int again = 0; again < 4; ++again) {   // the host could not hand a picture over or take one (no memory, a download): the engine has done nothing wrong and stays, however often
        void* h = open("file=900\n"); CHECK_MSG(h, "without: the engine has not failed, open %d in the film: %s", again, err); if (!h) break;
        Pic src(W, H, st.fmt); src.FillChroma(100); const pmeng_image im = src.Img(); CHECK(api->submit(h, &im, 0, PMENG_SUBMIT_DISCONTINUITY) == PMENG_OK); api->without(h, "planted: the host's"); api->close(h);
    }
    for (const char* film : { "file=901\n", "" }) {
        void* h = open(film);
        CHECK_MSG(h, "without (%s): open: %s", film, err);
        if (!h) return;
        Pic src(W, H, st.fmt); src.FillChroma(100); const pmeng_image im = src.Img();
        CHECK(api->submit(h, &im, 0, PMENG_SUBMIT_DISCONTINUITY) == PMENG_OK); fails(h);
        for (int picture = 0; picture < 3; ++picture) {
            CHECK(api->without(h, "planted: no memory") == PMENG_OK);
            const std::string seen = LiveSeen();
            CHECK_MSG(seen.rfind("the engine stopped (planted: no memory)", 0) == 0, "without: the app sees '%s'", seen.c_str());
        }
        CHECK(std::string(api->last_error(h)) == "planted: no memory");
        api->close(h);
        CHECK_MSG(LiveSeen().empty(), "without: still shown after the end: %s", LiveSeen().c_str());
        h = open(film);   // a seek in it: once more, the PC may only have been full for a moment. Failed again: not this engine in this film; without the player's number it is another film
        CHECK_MSG(h, "without (%s): the second try in the film: %s", film, err);
        if (h) { fails(h); api->without(h, "planted: again"); api->close(h); }
        h = open(film);
        CHECK_MSG(!h == (*film != 0) && (h || std::strstr(err, "it failed twice in this film (planted: again)")), "without (%s): the third open in the film: %s", film, h ? "opened" : err);
        if (h) api->close(h);
        if (!*film) continue;
        h = open("file=901\nhud_lock=on\n");   // the user's change of a setting, whatever engine ran in between: this one again
        CHECK_MSG(h, "without: the user changed a setting, and the engine stays away: %s", err);
        if (h) api->close(h);
    }
    // a film that is written to a file has no seek: after ten seconds of it the host is asked to open an engine again. Once: the second failure is the last. This program has no window, as a
    // converter has none; a display's rate alone is no sign of one, the word of our mpv script is. Not where the engine had no part in it
    const auto asked = [&](const char* film, bool own) { void* h = open(film); int at = 0; if (!h) return -1; if (own) fails(h); for (int i = 1; i <= 24 * 30 && !at; ++i) if (api->without(h, "planted: nobody seeks") == 2) at = i; api->close(h); return at; };
    const int first = asked("file=903\n", true), again = asked("file=903\n", true), named = asked("file=904\ndisplay_fps=60\n", true), host = asked("file=905\n", false);
    const int plays = asked("file=906\ndisplay_fs=0\n", true), writes = asked("file=907\ndisplay_fs=0\nwritten=1\n", true);
    CHECK_MSG(first >= 240 && first <= 241 && !again && named == first && !host && !plays && writes == first, "without: opened again after %d pictures, the second time %d, with a rate named %d, the host's own %d, played %d, mpv's encode %d", first, again, named, host, plays, writes);
    void* h = open("file=902\n");
    CHECK_MSG(h, "without: another film: %s", err);
    if (!h) return;
    // the playing speed is the film's: an engine that has to be opened again for another screen takes it all the same
    CHECK(api->set(h, "speed=2\nsay=1\n") == 1); CHECK(api->set(h, "speed=2\ndisplay_fps=50\nsay=2\n") == 0); CHECK(api->set(h, "speed=1\nsay=3\n") == 1);
    api->close(h);
}

// an engine whose call does not come back (bounded_backend.h): the caller has the thread again when the engine's time is up, hears so from then on at once, and the engine with all it holds
// goes only when that call is back
namespace {
struct Standing : pme::EngineBackend {
    struct Of { std::mutex lock; std::condition_variable on; bool holds = false, gone = false, none = false; int calls = 0; std::weak_ptr<void> lent; bool lentAtEnd = false; };
    Of& of; explicit Standing(Of& o) : of(o) {}
    ~Standing() override { std::unique_lock<std::mutex> lk(of.lock); of.on.wait(lk, [&] { return !of.holds; }); of.lentAtEnd = !of.lent.expired(); of.gone = true; of.on.notify_all(); }
    void Hold() { std::unique_lock<std::mutex> lk(of.lock); ++of.calls; of.on.wait(lk, [&] { return !of.holds; }); }
    int Submit(const pmeng_image&, int64_t pts, uint32_t) override { Hold(); if (pts < 0) throw std::runtime_error("planted"); if (pts == 1) { err = "planted: refused"; return PMENG_ERROR; } return pts == 2 ? PMENG_BUSY : PMENG_OK; }
    int Peek(pmeng_out_info& i, uint32_t ms) override { { std::unique_lock<std::mutex> lk(of.lock); of.on.wait(lk, [&] { return !of.holds; }); } std::this_thread::sleep_for(std::chrono::milliseconds(ms)); i.source = 7; return !of.none; }
    int Write(const pmeng_image&) override { Hold(); return PMENG_OK; }
    int Skip() override { return PMENG_OK; }
    uint32_t Pending() override { return uint32_t(of.calls); }
    int Flush() override { return PMENG_OK; }
    std::string Stats() override { return "standing"; }
    std::optional<pm::grain::ShownAs> InFront() const override { return pm::grain::ShownAs::Films(); }
    pme::Watched Film() override { return {}; }
};
}  // namespace
LOGIC_MODULE(bounded)
{
    constexpr double kMost = 1500; const pmeng_image im = pmSized<pmeng_image>(); double took = -1; int left = 0; std::atomic<int> back{ 0 };
    const auto make = [&](Standing::Of& of, const char* name) { auto lent = std::make_shared<int>(1); of.lent = lent; return std::make_unique<pme::BoundedBackend>(std::make_unique<Standing>(of), pme::BoundedBackend::Host{ { name }, [] { return kMost; }, [&](double ms) { took = ms; }, [&](const std::string&, bool) { ++left; }, [&] { back += of.gone ? 1 : 100; }, lent }); };   // back: the engine is gone by then
    {   // one that answers: every answer as it is, a throw too, and a wait it is asked for is none of its own time
        Standing::Of of; auto b = make(of, "sound"); pmeng_out_info i{}; std::string threw;
        const int ok = b->Submit(im, 0, 0), refused = b->Submit(im, 1, 0); const std::string why = b->err; const int busy = b->Submit(im, 2, 0); try { (void)b->Submit(im, -1, 0); } catch (const std::exception& e) { threw = e.what(); }
        const int there = b->Peek(i, uint32_t(kMost * 1.5)); const double peek = took;
        CHECK_MSG(ok == PMENG_OK && refused == PMENG_ERROR && why == "planted: refused" && busy == PMENG_BUSY && threw == "planted" && there == 1 && i.source == 7 && peek < kMost && b->Pending() == 4 && b->Stats() == "standing" && !pme::EnginesAway::Is("sound"),
                  "a sound engine: %d %d '%s' %d '%s' %d, %.0f ms of its own, %u calls", ok, refused, why.c_str(), busy, threw.c_str(), there, peek, b->Pending());
        of.none = true; const double from = pm::MonoMs(); const int none = b->Peek(i, uint32_t(kMost * 1.5)); const double waited = pm::MonoMs() - from; CHECK_MSG(none == 0 && waited >= kMost * 1.5 - 20 && took < kMost, "nothing comes: %d after %.0f ms, asked for %.0f", none, waited, kMost * 1.5);
        b.reset(); CHECK(of.gone && of.lent.expired() && !back);
    }
    for (const char* call : { "submit", "write", "peek", "close" }) {
        Standing::Of of; auto b = make(of, call); { const std::lock_guard<std::mutex> lk(of.lock); of.holds = true; }
        const double from = pm::MonoMs(); int r = PMENG_STUCK, then = PMENG_STUCK; left = 0; back = 0; pmeng_out_info i{};
        if (*call != 'c') { r = *call == 's' ? b->Submit(im, 0, 0) : *call == 'p' ? b->Peek(i, uint32_t(20 * kMost)) : b->Write(im); then = b->Submit(im, 0, 0); CHECK_MSG(b->err.rfind(std::string(call) + " has not come back for ", 0) == 0, "stuck in %s: '%s'", call, b->err.c_str()); }
        b.reset(); const double held = pm::MonoMs() - from; const bool away = pme::EnginesAway::Is(call);
        { std::unique_lock<std::mutex> lk(of.lock);
          CHECK_MSG(left == 1 && !back, "stuck in %s: the host heard so %d times, and %d times that it is back", call, left, int(back));
          CHECK_MSG(r == PMENG_STUCK && then == PMENG_STUCK && held >= kMost - 60 && held < 10 * kMost && away && !of.gone && of.calls == (*call != 'c' && *call != 'p'), "stuck in %s: %d, then %d, the film held for %.0f ms, the engine away %d, gone %d, called %d times", call, r, then, held, away, of.gone, of.calls);
          of.holds = false; of.on.notify_all(); of.on.wait_for(lk, std::chrono::seconds(20), [&] { return of.gone; }); }
        for (int n = 0; n < 2000 && (pme::EnginesAway::Is(call) || !of.lent.expired()); ++n) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        CHECK_MSG(of.gone && of.lentAtEnd && of.lent.expired() && !pme::EnginesAway::Is(call), "back from %s: the engine gone %d, what it was lent there till then %d", call, of.gone, of.lentAtEnd);
        CHECK_MSG(back == 1, "back from %s: the host heard so %d times (100: before the engine was gone)", call, int(back));
    }
    // the module itself: the same pictures with a bound as without one
    const pmeng_api* api = Api(lt_counts_);
    if (!api) return;
    constexpr int W = 128, H = 96, kFilm = 6; const pmeng_device dev = pmSized<pmeng_device>(); pmeng_stream st = pmSized<pmeng_stream>(); st.width = W; st.height = H; st.fmt = PMENG_FMT_YUV420P; st.fps_num = 24; st.fps_den = 1;
    const auto film = [&](const char* more) {
        pmeng_output out = pmSized<pmeng_output>(); char err[512] = {}; std::string all; void* h = api->open(&dev, &st, ("smoother=2\ndedup=0\nbackend=portable-cpu\n" + std::string(more)).c_str(), &out, err, sizeof(err)); if (!h) return std::string(err);
        for (int f = 0; f < kFilm; ++f) {
            Pic src(W, H, st.fmt), dst(W, H, st.fmt); src.FillChroma(100); const pmeng_image at = src.Img();
            for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) at.data[0][y * at.linesize[0] + x] = uint8_t((x + 3 * f) * 2 + y);
            all += std::to_string(api->submit(h, &at, int64_t(f) * 41667, f ? 0u : PMENG_SUBMIT_DISCONTINUITY));
            for (pmeng_out_info oi = pmSized<pmeng_out_info>(); api->peek(h, &oi, 0) == 1;) { pmeng_image di = dst.Img(); if (api->write(h, &di) != PMENG_OK) break; for (int y = 0; y < H; ++y) all.append(reinterpret_cast<const char*>(di.data[0] + y * di.linesize[0]), W); all += std::to_string(oi.subframe); }
        }
        api->close(h); return all;
    };
    const std::string free = film(""), bound = film("wait_ms=10000\n"); CHECK_MSG(free.size() > size_t(W * H * kFilm) && free == bound, "the same film with a bound on every call: %zu bytes against %zu, equal %d", bound.size(), free.size(), free == bound);
}
