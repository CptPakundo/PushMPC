// tests/e2e/mpv_engine_test_module.h - part of mpv_engine_test.cpp: what the engine module does around its engines (modules forwarded, without)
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
// a side engine as the engine module drives it (forward_backend.h; NVIDIA and PushFlow on Linux, VideoToolbox on the Mac): the structs come from inside the module,
// where they state no size, and the engine behind it refuses one that does not
LOGIC_MODULE(forwarded)
{
    const pmeng_api* api = Api(lt_counts_);
    if (!api) return;
    TestNumbers(lt_counts_, api, "portable-cpu");
    constexpr int W = 64, H = 48, kFilm = 3, kUs = 41667; constexpr uint32_t kWaitMs = 2000;
    const auto bare = [](auto t) { t.structSize = 0; return t; };
    const pmeng_device dev = pmSized<pmeng_device>(); pmeng_stream st = pmSized<pmeng_stream>(); st.width = W; st.height = H; st.fmt = PMENG_FMT_YUV420P; st.fps_num = 24; st.fps_den = 1;
    pmeng_output out = pmSized<pmeng_output>(); char err[256] = {};
    void* h = api->open(&dev, &st, "smoother=2\nbackend=portable-cpu\ndedup=0\n", &out, err, sizeof(err));
    CHECK_MSG(h, "forwarded: open: %s", err);
    if (!h) return;
    pme::ForwardBackend side(api, h);
    Pic src(W, H, st.fmt), dst(W, H, st.fmt); src.FillChroma(100);
    int real = 0, made = 0, r = PMENG_OK; const uint32_t first = api->patience(h); const bool starts = side.Starting();
    for (int f = 0; f < kFilm && r >= 0; ++f) {
        r = side.Submit(bare(src.Img()), int64_t(f) * kUs, f ? 0u : PMENG_SUBMIT_DISCONTINUITY);
        for (pmeng_out_info info{}; r >= 0 && (r = side.Peek(info, side.Pending() ? kWaitMs : 0)) == 1; info = {}) {
            ++(info.generated ? made : real);
            r = side.Write(bare(dst.Img()));
        }
    }
    CHECK_MSG(r >= 0 && real == kFilm && made == kFilm - 1, "forwarded: %d real and %d made pictures of %d and %d: '%s'", real, made, kFilm, kFilm - 1, side.err.c_str());
    CHECK_MSG(!first && starts && api->patience(h) >= 4000 && !side.Starting(), "forwarded: how long it may be busy: %u ms before its first picture, then %u", first, api->patience(h));
    pmeng_output now{};
    CHECK_MSG(side.Describe(now) >= 0 && side.Finish() == PMENG_OK && side.Flush() == PMENG_OK && !side.Stats().empty(), "forwarded: the calls beside the pictures: '%s'", side.err.c_str());
    CHECK_MSG(!api->patience(h) && side.Starting(), "forwarded: behind a flush it starts again: %u ms", api->patience(h));
}

// the film goes on without the engine (pmeng.h without; vf_pushmpc.c go_on_without): what is shown, and which engine the next open in the film takes
LOGIC_MODULE(without)
{
    const pmeng_api* api = Api(lt_counts_);
    if (!api) return;
    constexpr int W = 64, H = 48;
    const pmeng_device dev = pmSized<pmeng_device>(); pmeng_stream st = pmSized<pmeng_stream>(); st.width = W; st.height = H; st.fmt = PMENG_FMT_YUV420P; st.fps_num = 24; st.fps_den = 1;
    char err[512] = {};
    const auto open = [&](const char* film) { pmeng_output out = pmSized<pmeng_output>(); err[0] = 0; return api->open(&dev, &st, ("smoother=2\nbackend=portable-cpu\n" + std::string(film)).c_str(), &out, err, sizeof(err)); };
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
    // a film no screen shows (it is written to a file) has no seek: after ten seconds of it the host is asked to open an engine again. Once: the second failure is the last. Not where
    // somebody watches, nor where the engine had no part in it
    const auto asked = [&](const char* film, bool own) { void* h = open(film); int at = 0; if (!h) return -1; if (own) fails(h); for (int i = 1; i <= 24 * 30 && !at; ++i) if (api->without(h, "planted: nobody seeks") == 2) at = i; api->close(h); return at; };
    const int first = asked("file=903\n", true), again = asked("file=903\n", true), watched = asked("file=904\ndisplay_fps=60\n", true), host = asked("file=905\n", false);
    CHECK_MSG(first >= 240 && first <= 241 && !again && !watched && !host, "without: opened again after %d pictures, the second time %d, on a screen %d, the host's own %d", first, again, watched, host);
    void* h = open("file=902\n");
    CHECK_MSG(h, "without: another film: %s", err);
    if (!h) return;
    // the playing speed is the film's: an engine that has to be opened again for another screen takes it all the same
    CHECK(api->set(h, "speed=2\nsay=1\n") == 1); CHECK(api->set(h, "speed=2\ndisplay_fps=50\nsay=2\n") == 0); CHECK(api->set(h, "speed=1\nsay=3\n") == 1);
    api->close(h);
}
