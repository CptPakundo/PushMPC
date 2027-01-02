// tests/e2e/mpv_engine_test_nvl.h - part of mpv_engine_test.cpp: mpv's two hosts of NVIDIA's engine, on a stand-in for that engine (tests/support/nvl_stand.cpp)
#ifdef PME_NVL_STAND
LOGIC_MODULE(nvl_hosts)
{
    pmeng_api api{}; char why[256] = {};
#ifdef _WIN32
    const HMODULE lib = LoadLibraryA(PME_NVL_STAND); void* const get = lib ? reinterpret_cast<void*>(GetProcAddress(lib, "pmeng_get_api")) : nullptr;
#else
    void* const lib = dlopen(PME_NVL_STAND, RTLD_NOW | RTLD_LOCAL); if (!lib) std::snprintf(why, sizeof(why), "%s", dlerror()); void* const get = lib ? dlsym(lib, "pmeng_get_api") : nullptr;
#endif
    CHECK_MSG(get && pmeng_take_api(&api, reinterpret_cast<decltype(&pmeng_get_api)>(get)(PMENG_NOW), PMENG_NOW, PMENG_OLDEST, why, sizeof(why)), "the hosts' module: %s", why);
    if (!api.open) return;
    constexpr int W = 320, H = 180;
    const auto open = [&](const char* host, uint32_t fmt, int transfer, const char* more, pmeng_output& out) {
        const pmeng_device dev = pmSized<pmeng_device>(); pmeng_stream st = pmSized<pmeng_stream>(); st.width = W; st.height = H; st.fmt = fmt; st.fps_num = 24; st.fps_den = 1; st.transfer = transfer; st.matrix = transfer ? 9 : 1;
        out = pmSized<pmeng_output>(); char err[512] = {};
        void* const h = api.open(&dev, &st, (std::string("stand=") + host + "\nwatched=0\ngrain_removal=off\n" + more).c_str(), &out, err, sizeof(err));
        CHECK_MSG(h, "%s, %s: open: %s", host, more, err); return h;
    };
    for (const char* host : { "linux", "arm" }) {
        // two filters of one shape in one process: the engine is the newer one's, the older one is told and takes none of its pictures
        pmeng_output out{}; Pic src(W, H, PMENG_FMT_YUV420P), dst(W, H, PMENG_FMT_YUV420P); src.FillChroma(128); int n = 0;
        const auto put = [&](void* h) { const pmeng_image im = src.Img(); return api.submit(h, &im, int64_t(n++) * 41667, 0); };
        pmeng_out_info oi = pmSized<pmeng_out_info>(); pmeng_image di = dst.Img();
        void* const a = open(host, PMENG_FMT_YUV420P, 0, "smoother=2\nsharper=off\n", out); if (!a) continue;
        CHECK_MSG(out.width == uint32_t(W), "%s: not enlarged: %u", host, out.width); if (out.width != uint32_t(W)) { api.close(a); continue; }
        CHECK_MSG(put(a) == PMENG_OK && put(a) == PMENG_OK && api.peek(a, &oi, 0) == 1, "%s: the first filter plays: %s", host, api.last_error(a));
        void* const b = open(host, PMENG_FMT_YUV420P, 0, "smoother=2\nsharper=off\n", out); if (!b) { api.close(a); continue; }
        CHECK_MSG(put(b) == PMENG_OK && api.peek(b, &oi, 0) == 1, "%s: the second one plays: %s", host, api.last_error(b));
        const int took = api.write(a, &di), sent = put(a), flushed = api.flush(a);
        CHECK_MSG(took == PMENG_ERROR && sent == PMENG_ERROR && flushed == PMENG_ERROR && std::strstr(api.last_error(a), "took over"), "%s: the older filter writes %d, submits %d, flushes %d: %s", host, took, sent, flushed, api.last_error(a));
        CHECK_MSG(api.peek(b, &oi, 0) == 1 && api.write(b, &di) == PMENG_OK && put(b) == PMENG_OK, "%s: and the newer one goes on: %s", host, api.last_error(b));
        api.close(a);
        CHECK_MSG(api.peek(b, &oi, 0) == 1 && api.write(b, &di) == PMENG_OK && put(b) == PMENG_OK, "%s: also when the older one has closed: %s", host, api.last_error(b));
        api.close(b);
        // an HDR film's own data of each picture say how light it is: they stay with it, as large as it came and enlarged. Its transfer is its own too, PQ or HLG (0: the picture's)
        for (const int transfer : { 16, 18 }) for (const bool larger : { false, true }) {
            void* const h = open(host, PMENG_FMT_YUV420P10, transfer, larger ? "smoother=2\n" : "smoother=2\nsharper=off\n", out); if (!h) continue;
            CHECK_MSG((out.width > uint32_t(W)) == larger && out.keep_dynamic_hdr == 1, "%s, an HDR film, enlarged %d (%ux%u): its pictures' own light data stay: %u", host, int(larger), out.width, out.height, out.keep_dynamic_hdr);
            CHECK_MSG(out.transfer == transfer || !out.transfer, "%s, an HDR film of transfer %d, enlarged %d: its pictures go out as %d", host, transfer, int(larger), out.transfer);
            api.close(h);
        }
        // Colour vision assist, laid by NVIDIA's engine (the stand-in's pictures get one code lighter): in the real and the made pictures, from the open on, or gone with the next one that opens over the same engine.
        // Dolby Vision's own colours, which the first picture tells of: without it
        {
            constexpr int kGrey = 100; Pic film(W, H, PMENG_FMT_YUV420P), got(W, H, PMENG_FMT_YUV420P); film.FillChroma(128); for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) film.SetY(x, y, kGrey);
            const struct { const char* set; bool dolby; int is; } rows[] = { { "colour_vision=greenweak\n", false, kGrey + 1 }, { "colour_vision=off\n", false, kGrey }, { "colour_vision=blueweak\ncolour_vision_strength=40\n", false, kGrey + 1 }, { "colour_vision=greenweak\n", true, kGrey }, { "colour_vision=greenweak\nunwatched=1\n", false, kGrey } };
            for (const auto& r : rows) {
                void* const h = open(host, PMENG_FMT_YUV420P, 0, (std::string("smoother=2\nsharper=off\n") + r.set).c_str(), out); if (!h) continue;
                int shown = 0, made = 0, off = 0; pmeng_image gi = got.Img();
                for (int i = 0; i < 3; ++i) {
                    pmeng_image im = film.Img(); if (r.dolby) { im.dovi = 1; im.dovi_rpu_profile = 0; im.dovi_bl_full_range = 1; }
                    CHECK_MSG(api.submit(h, &im, int64_t(i) * 41667, 0) == PMENG_OK, "%s, %s: submit: %s", host, r.set, api.last_error(h));
                    while (api.peek(h, &oi, 0) == 1) { if (api.write(h, &gi) != PMENG_OK) { ++off; break; } ++shown; made += oi.generated != 0; off += got.Y(W / 2, H / 2) != r.is || got.Y(1, 1) != r.is; }
                }
                CHECK_MSG(shown == 5 && made == 2 && !off, "%s, %s (Dolby Vision's own colours %d): %d of %d pictures, %d of them made, are not %d: %d", host, r.set, int(r.dolby), off, shown, made, r.is, got.Y(1, 1));
                api.close(h);
            }
            // what a screen is told of each picture of an HDR film does not fit colours that were moved; how the engine hands its pictures out stays said
            for (const bool seen : { false, true }) {
                void* const h = open(host, PMENG_FMT_YUV420P10, 16, seen ? "smoother=2\nsharper=off\ncolour_vision=redweak\n" : "smoother=2\nsharper=off\n", out); if (!h) continue;
                CHECK_MSG(out.keep_dynamic_hdr == (seen ? 0u : 1u), "%s, an HDR film, the assist %d: its pictures' own light data: %u", host, int(seen), out.keep_dynamic_hdr);
                CHECK_MSG(out.range == 1 && out.matrix == 9 && out.hdr_output == 1, "%s, an HDR film, the assist %d: range %u, HDR %u", host, int(seen), out.range, out.hdr_output);
                api.close(h);
            }
        }
    }
}
#endif
