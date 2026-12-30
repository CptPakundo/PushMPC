// engine_test: interlaced input on mpv's module. Included by mpv_engine_test.cpp (Pic, CHECK_MSG)
#pragma once
#include "../comb_synth.h"   // synthetic woven / progressive luma (interlace)

// interlaced input: the module's meter (content_detect.h CombMeter) on synthetic luma
// (tests/comb_synth.h): woven fields interlaced, the same motion as whole frames progressive, at 8 bits and in P010 words
static void TestComb(logic_test::Counts& lt_counts_, const pmeng_api* api)
{
    CHECK_MSG(api->comb_new, "the module offers the interlace meter");   // all of comb_* or none (pmeng_take_api)
    if (!api->comb_new) return;
    const int w = 320, h = 240;
    for (int woven = 0; woven < 2; ++woven)
        for (int p010 = 0; p010 < 2; ++p010) {
            void* c = api->comb_new();
            std::vector<uint8_t> y8(size_t(w) * h);
            std::vector<uint16_t> y16(size_t(w) * h);
            int v = 0, n = 0;
            for (; n < 60 && v == 0; ++n) {
                if (p010) { pm_comb_synth16(y16.data(), w, w, h, n, woven, 0, 8); v = api->comb_push(c, reinterpret_cast<const uint8_t*>(y16.data()), ptrdiff_t(w) * 2, w, h, 2, 8); }
                else { pm_comb_synth8(y8.data(), w, w, h, n, woven, 0); v = api->comb_push(c, y8.data(), w, w, h, 1, 0); }
            }
            int measured = 0, combed = 0;
            api->comb_counts(c, &measured, &combed);
            {
                int judged = -1, top = -1, bottom = -1;
                api->comb_order(c, &judged, &top, &bottom);
                const int dom = top > bottom ? top : bottom, other = top > bottom ? bottom : top;
                CHECK_MSG(top >= 0 && bottom >= 0 && top + bottom <= judged, "comb order %d/%d of %d", top, bottom, judged);
                if (v == 2) CHECK_MSG(dom * 2 >= judged && other * 3 <= dom, "woven verdict needs a dominant order: %d/%d of %d", top, bottom, judged);
                std::printf("interlace (engine module): field order top first on %d, bottom first on %d of %d judged frames\n", top, bottom, judged);
            }
            api->comb_free(c);
            CHECK_MSG(v == (woven ? 2 : 1), "comb %s %s: verdict %d (%d of %d combed)", woven ? "woven" : "progressive", p010 ? "p010" : "8-bit", v, combed, measured);
            std::printf("interlace (engine module): %s %s -> %s, %d of %d moving frames combed after %d frames\n", woven ? "woven" : "progressive", p010 ? "p010" : "8-bit",
                        v == 2 ? "interlaced" : v == 1 ? "progressive" : "measuring", combed, measured, n);
        }
    // telecine: a 2:3 pulldown of a moving pan (film frames AA BB BC CD DD); the same pan woven as 60i video is
    // no telecine
    for (int video = 0; video < 2; ++video) {
        static const int top[5] = { 0, 1, 1, 2, 3 }, bot[5] = { 0, 1, 2, 3, 3 };
        void* c = api->comb_new();
        std::vector<uint8_t> y(size_t(w) * h);
        int cv = 0, n = 0, cm = 0, cc = 0, ph = 0, tff = -1;
        for (; n < 240 && cv == 0; ++n) {
            const double tt = video ? n : (4 * (n / 5) + top[n % 5]) * 1.25, tb = video ? n + 0.5 : (4 * (n / 5) + bot[n % 5]) * 1.25;
            for (int r = 0; r < h; ++r)
                for (int x = 0; x < w; ++x) y[size_t(r) * w + x] = uint8_t(pm_comb_synth_value(x, r, (r & 1) ? tb : tt));
            api->comb_push(c, y.data(), w, w, h, 1, 0);
            cv = api->comb_cadence(c, &cm, &cc, &ph, &tff);
        }
        api->comb_free(c);
        CHECK_MSG(cv == (video ? 1 : 2) && (video || tff == 1), "cadence %s: verdict %d (%d of %d combed), tff %d", video ? "60i video" : "2:3 pulldown", cv, cc, cm, tff);
        std::printf("telecine (engine module): %s -> %s, %d of %d moving frames combed after %d frames\n", video ? "60i video" : "2:3 pulldown",
                    cv == 2 ? "telecine" : cv == 1 ? "no telecine" : "measuring", cc, cm, n);
    }
    // the frame's flag: a 720x480 top-field-first roll of one line per field (the same pixels as a line-doubled
    // progressive scroll, portable_test's P792 row). comb_flag(+1) on every frame -> interlaced; no comb_flag
    // -> the meter sees -1: still measuring at the give-up, the frames counted by comb_skipped
    // (doubled-ambiguous).
    const int rw = 720, rh = 480;
    std::vector<uint8_t> f(size_t(rw) * rh);
    auto roll = [&](int fr) {
        for (int r = 0; r < rh; ++r) {
            const int k = 2 * fr + (r & 1);
            for (int x = 0; x < rw; ++x) {
                const int yy = r - k;
                const double s = 128 + 50 * std::sin(x * 0.05 + yy * 0.11) * std::cos(yy * 0.3) + 25 * std::sin(yy * 0.9 + x * 0.013);
                f[size_t(r) * rw + x] = uint8_t(s < 16 ? 16 : s > 235 ? 235 : s);
            }
        }
    };
    for (int flagged = 1; flagged >= 0; --flagged) {
        void* c = api->comb_new();
        int v = 0, n = 0;
        for (; n < 240 && v == 0; ++n) {
            roll(n);
            if (flagged) api->comb_flag(c, 1);
            v = api->comb_push(c, f.data(), rw, rw, rh, 1, 0);
        }
        const int skipped = api->comb_skipped(c);
        api->comb_free(c);
        if (flagged) CHECK_MSG(v == 2, "roll, flagged interlaced: verdict %d after %d frames (want 2)", v, n);
        else CHECK_MSG(v == 0 && n == 240 && skipped >= 24, "roll, no flag: verdict %d after %d frames, %d doubled frames unjudged (want 0 at 240, >= 24)", v, n, skipped);
        std::printf("interlace (engine module): 1-line-per-field roll, %s -> %s after %d frames, %d doubled frames unjudged\n", flagged ? "flag +1" : "no flag",
                    v == 2 ? "interlaced" : v == 1 ? "progressive" : "measuring", n, skipped);
    }
}
