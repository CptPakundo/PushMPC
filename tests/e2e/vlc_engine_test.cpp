/* pm_engine_test: the VLC module's engine interface on synthetic frames (no VLC): the engine output contract
 * (engine_output.h, row "vlc pm_engine"), held frames (repeats, the pair at once, a probe that sets them aside), and a call that does not come back. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "../../engines/bounded_engine.h"
#include "../../engines/portable/pm_engine.h"
#include "../../engines/portable/portable_engine.h"   /* the CPU engine's seed store */
#include "../../logic/settings/core_wire.h"   /* CpuLevel */
#include "../../routes/vlc/src/pm_comb.h"
#include "../../routes/vlc/src/pm_deint.h"
#include "../../routes/vlc/src/shown.h"
#include "../comb_synth.h"
#include "engine_output.h"
#include "../row_table.h"
#include "../support/live_seen.h"

#include "box_scene.h"

/* the vlc rows of tests/data/route_output.txt (grammar in its head): rule + input -> the output text */
static std::string VlcRow(rows::Row &r)
{
    std::string out;
    auto put = [&out](const std::string &x) { out += (out.empty() ? "" : " ") + x; };
    if (r.rule == "hudlock") {   /* the typed HUD Lock word through the wire (D-R1) */
        for (std::string w; r.in.Next(w);) {
            char note[96] = "";
            const std::string word = w == "empty" ? "" : w;
            const int m = pm_hud_lock_word(word.c_str(), note, sizeof(note));
            put(std::string(m == PM_HUD_LOCK_OFF ? "off" : m == PM_HUD_LOCK_ON ? "on" : m == PM_HUD_LOCK_AUTO ? "auto" : "?") +
                (!note[0] ? "" : !word.empty() && strstr(note, word.c_str()) ? "+named" : "+note"));
        }
        return out;
    }
    if (r.rule != "comb") return "no rule '" + r.rule + "'";
    /* the module's meter wrapper (pm_comb.h) in the word form a picture reaches it with: 8-bit (I420), 10-bit low-bit words (a
     * CPU picture, interlace.c IlPushPlanar: shift WorkBits - 8), P010 (the D3D11 crop: shift 8); tests/comb_synth.h scenes */
    static uint8_t y8[240 * 320];
    static uint16_t y16[240 * 320];
    std::string form, scene;
    r.in >> form >> scene;
    if (form != "8-bit" && form != "10-bit-lsb" && form != "p010") return "no form '" + form + "'";
    const int shift = form == "10-bit-lsb" ? 2 : form == "p010" ? 8 : 0, woven = scene == "woven";
    void *c = pm_comb_new();
    int v = PM_COMB_MEASURING, measured = 0, combed = 0;
    for (int n = 0; n < 60 && v == PM_COMB_MEASURING; n++) {
        if (form != "8-bit") { pm_comb_synth16(y16, 320, 320, 240, n, woven, 0, shift); v = pm_comb_push(c, y16, 640, 320, 240, 2, shift); }
        else { pm_comb_synth8(y8, 320, 320, 240, n, woven, 0); v = pm_comb_push(c, y8, 320, 320, 240, 1, 0); }
    }
    pm_comb_counts(c, &measured, &combed);
    pm_comb_free(c);
    put(v == PM_COMB_INTERLACED ? "interlaced" : v == PM_COMB_PROGRESSIVE ? "progressive" : "measuring");
    put(measured > 0 ? "moving" : "still");
    if (woven) put(combed > 0 ? "combed" : "clean");
    return out;
}

/* after a seek the module keeps an earlier telecine verdict while the pictures give no evidence against it
 * (pm_il_keep_prior): the meters' state at the give-up or at their verdicts, fed to the helper. Kept: a still (the cadence's
 * NONE there is forced, 0 moving frames); 30 moving progressive frames then a still (comb PROGRESSIVE, under
 * PM_IL_PRIOR_NEED cadence moving frames). Decided: 60i (comb INTERLACED), 2:3 pulldown woven from the synth's film
 * frames AA BB BC CD DD (TELECINE), the re-arm cap, no prior. */
static int TestTelecinePrior(void)
{
    static uint8_t y8[240 * 320], bot[240 * 320];
    static const int top5[5] = { 0, 1, 1, 2, 3 }, bot5[5] = { 0, 1, 2, 3, 3 };   /* film frame of each field in the cycle */
    static const char *const name[4] = { "still", "30 moving frames then a still", "60i", "2:3 pulldown" };
    int fails = 0;
    for (int arm = 0; arm < 4; arm++) {
        void *c = pm_comb_new();
        const int frames = arm >= 2 ? 60 : PM_COMB_GIVE_UP;
        int v = PM_COMB_MEASURING;
        for (int n = 0; n < frames; n++) {
            if (arm == 3) {
                const int cyc = n / 5, p = n % 5;
                pm_comb_synth8(y8, 320, 320, 240, 4 * cyc + top5[p], 0, 0);
                pm_comb_synth8(bot, 320, 320, 240, 4 * cyc + bot5[p], 0, 0);
                for (int y = 1; y < 240; y += 2) memcpy(y8 + y * 320, bot + y * 320, 320);
            } else
                pm_comb_synth8(y8, 320, 320, 240, arm == 1 && n > 29 ? 29 : n, arm == 2, arm == 0);
            v = pm_comb_push(c, y8, 320, 320, 240, 1, 0);
        }
        int cm = 0, cc = 0, ph = 0, tff = 1, fr = 0;
        const int cad = pm_comb_cadence(c, &cm, &cc, &ph, &tff, &fr);
        pm_comb_free(c);
        const int keep = pm_il_keep_prior(1, 0, v, cad, cm);
        printf("telecine prior after a seek: %s, %d pictures -> comb %d, cadence %d (%d moving frames): %s\n", name[arm], frames, v, cad, cm,
               keep ? "kept, measured again" : "decided");
        static const int wantV[4] = { PM_COMB_MEASURING, PM_COMB_PROGRESSIVE, PM_COMB_INTERLACED, -1 };
        static const int wantCad[4] = { PM_CADENCE_NONE, PM_CADENCE_NONE, -1, PM_CADENCE_TELECINE };
        const int pre =(wantV[arm] < 0 || v == wantV[arm]) && (wantCad[arm] < 0 || cad == wantCad[arm]) && (arm != 0 || cm == 0)
                         && (arm != 1 || (cm > 0 && cm < PM_IL_PRIOR_NEED));
        if (!pre) { printf("FAIL telecine prior: %s: the meters' state is not the one this row checks\n", name[arm]); fails++; }
        if (keep != (arm < 2)) { printf("FAIL telecine prior: %s: %s, want %s\n", name[arm], keep ? "kept" : "decided", arm < 2 ? "kept" : "decided"); fails++; }
        if (arm == 0 && (pm_il_keep_prior(1, PM_IL_PRIOR_REARMS, v, cad, cm) || pm_il_keep_prior(0, 0, v, cad, cm))) {
            printf("FAIL telecine prior: still: kept past the re-arm cap or with no prior\n");
            fails++;
        }
    }
    return fails;
}

/* the module's deinterlacer (pm_deint.h) on a pan woven from a 60p master (tests/comb_synth.h at t = n / 2): each
 * output field against the master frame of its moment, luma PSNR; and no combing left for the meter */
static int TestDeint(void)
{
    enum { W = 320, H = 240 };
    static uint8_t woven[W * H * 3 / 2], master[W * H], out[W * H * 3 / 2];
    int fails = 0, n = 0;
    double se = 0;
    pm_deint *d = pm_deint_new(W, H, 8);
    void *c = pm_comb_new();
    int v = PM_COMB_MEASURING;
    if (!d || !c) return 1;
    const uint8_t *pl[3] = { woven, woven + W * H, woven + W * H + W * H / 4 };
    uint8_t *ol[3] = { out, out + W * H, out + W * H + W * H / 4 };
    const ptrdiff_t st[3] = { W, W / 2, W / 2 };
    memset(woven + W * H, 128, W * H / 2);
    for (int f = 0; f < 40; f++) {
        /* woven frame f: top lines at master time 2f, bottom lines at 2f + 1 (60p master, 2 px per field) */
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) woven[y * W + x] = (uint8_t)pm_comb_synth_value(x, y, (2 * f + (y & 1)) * 0.5);
        if (pm_deint_push(d, pl, st, 1) != 2) continue;
        for (int k = 0; k < 2; k++) {   /* the fields of frame f - 1: master moments 2 (f - 1) + k */
            pm_deint_get(d, k, ol, st);
            for (int y = 0; y < H; y++)
                for (int x = 0; x < W; x++) {
                    master[y * W + x] = (uint8_t)pm_comb_synth_value(x, y, (2 * (f - 1) + k) * 0.5);
                    const double e = (double)out[y * W + x] - master[y * W + x];
                    se += e * e;
                }
            n++;
            v = pm_comb_push(c, out, W, W, H, 1, 0);
        }
    }
    const double mse = se / ((double)n * W * H), psnr = mse > 0 ? 10.0 * log10(255.0 * 255.0 / mse) : 99.0;
    printf("deinterlace (VLC): %d fields of a woven pan, %.2f dB against the 60p master; the meter on them: %s\n", n, psnr,
           v == PM_COMB_PROGRESSIVE ? "progressive" : v == PM_COMB_INTERLACED ? "interlaced" : "measuring");
    if (n != 2 * 39 || psnr < 30.0 || v != PM_COMB_PROGRESSIVE) { printf("FAIL deinterlace: %d fields, %.2f dB, meter %d\n", n, psnr, v); fails++; }
    pm_comb_free(c);
    pm_deint_free(d);
    return fails;
}

int main(void)
{
    int fails = 0;
    char err[256] = "";
    fails += rows::Check(rows::Table("route_output.txt"), "vlc/", VlcRow);
    /* the engine output contract (engine_output.h) through the module's engine interface */
    eo::Planes<pm_yuv, pm_yuv_out> pl;
    pm_engine_cfg c = { pl.c.w, pl.c.h, 8, 0, 1 };
    pm_engine *e = pm_engine_open(&c, err, sizeof(err));
    if (!e) { printf("FAIL open: %s\n", err); return 1; }
    fails += eo::Pull("vlc", "pm_engine (real frames: the module's own)",
                      [&](const uint8_t *y, bool contig) { const pm_yuv in = pl.in(y); return pm_engine_push(e, &in, contig, err, sizeof(err)) == 0 && contig && pm_engine_have_pair(e); },
                      [&](float t, uint8_t *y) { const pm_yuv_out o = pl.out(y); pm_engine_generate(e, t, &o); return true; },
                      [&] { return pm_engine_pair_is_cut(e) != 0; });
    pm_yuv_out out = { { OY, OU, OV }, { W, W / 2, W / 2 } };
    {   /* what the app sees of it, from the decision to the close */
        c.engine = PM_ENGINE_CPU;   /* its one cost store is given the rows' cost: nothing measured moves it */
        pmvs::portable::Costs().Give(pmvs::portable::KeyOf(c.width, c.height, c.bits, c.threads, pm::wire::CpuLevel(c.quality)), { eo::kRateCost.pairMs, eo::kRateCost.genMs });
        fails += eo::OneRate("vlc", [&](int tag, std::string& why) { pm_engine_close(e); e = pm_engine_open(&c, err, sizeof(err)); const int k = pm_engine_decide(e, PM_SMOOTHER_AUTO, tag, 120, err, sizeof(err)); why = err; pm_engine_most(e); return k; },
                             [&](int64_t us, bool first) { return pm_engine_pair(e, us, first, 1.0, err, sizeof(err)); });
        const int k = pm_engine_decide(e, 2, 24, 48, err, sizeof(err));
        const std::string seen = LiveSeen();
        pm_engine_close(e);
        const bool ok = k == 2 && seen.rfind("2x ", 0) == 0 && seen.find(" 48 fps / ") != seen.npos && LiveSeen().empty();
        printf("%s live: the app sees '%s' at x%d, then '%s'\n", ok ? "ok" : "FAIL", seen.c_str(), k, LiveSeen().c_str());
        fails += !ok;
    }

    for (const bool hdr : { false, true }) {   /* no engine plays: what the video output does, from the first word on, and no change of it */
        const pm_status_ask a = { .struct_size = sizeof(a), .width = 1920, .height = 1080, .picture = PM_STATUS_FILM, .rate = 24, .hdr = hdr, .scaler = hdr ? PM_STATUS_SCALER_NONE : PM_STATUS_SCALER_NIS };
        pm_shown_status(&a, [](void *, int, const pm_status_part *, ptrdiff_t *) -> uint8_t * { return nullptr; }, nullptr);
        const std::string seen = LiveSeen(); pm_shown_over();
        const bool ok = seen.ends_with(" / ") && (seen.find("HDR") != seen.npos) == hdr && (seen.find("Image Scaling") != seen.npos || seen.find("NIS") != seen.npos) == !hdr && LiveSeen().empty();
        printf("%s no engine, the output %s: the app sees '%s'\n", ok ? "ok" : "FAIL", hdr ? "shows HDR" : "enlarges", seen.c_str());
        fails += !ok;
    }
    {   /* it failed in the film (pm_engine_failed): no added pictures and nothing to push until a seek, then once more, then not again; the app says why */
        pm_engine *f = pm_engine_open(&c, err, sizeof(err)); static int lines; lines = 0; pm_engine_tell(f, [](void *, const char *) { lines++; }, nullptr);
        pm_engine_decide(f, 2, 24, 48, err, sizeof(err)); const auto pair = [&](int first) { static int64_t at; return pm_engine_pair(f, at += 41667, first, 1.0, err, sizeof(err)); };
        const int first = pair(1); pm_engine_failed(f, "planted"); const std::string seen = LiveSeen(); const int after = pair(0), rests = pm_engine_rests(f); const int sought = pair(1), goes = !pm_engine_rests(f); const std::string again = LiveSeen(); pm_engine_failed(f, "planted"); const int twice = pair(1);
        const bool ok = first == 2 && after == 1 && rests && sought == 2 && goes && twice == 1 && pm_engine_rests(f) && lines == 2 && seen.rfind("the engine stopped (planted)", 0) == 0 && again.rfind("2x ", 0) == 0;
        printf("%s an engine that failed: x%d, then x%d, after a seek x%d, failed again x%d; %d lines; the app sees '%s', then '%s'\n", ok ? "ok" : "FAIL", first, after, sought, twice, lines, seen.c_str(), again.c_str()); fails += !ok; pm_engine_close(f);
    }
    {   /* ... and the film, late as well, gives its added pictures up in the same job: the app still says why the engine stopped */
        pm_engine *f = pm_engine_open(&c, err, sizeof(err)); static std::string said; said.clear(); pm_engine_tell(f, [](void *, const char *line) { said += line; said += '\n'; }, nullptr);
        const int k = pm_engine_decide(f, PM_SMOOTHER_AUTO, 24, 120, err, sizeof(err)); int64_t at = 100000000; pm_engine_pair(f, at, 1, 1.0, err, sizeof(err)); pm_engine_failed(f, "planted");
        for (int n = 0; n < 24 * 40; ++n) { at += 41667; const int64_t there = at + 500000; const pm_pair_work work = { 1, 1, 0, 200000, 0, 1 }; pm_engine_came(f, &at, &there, 1, &work); }
        const std::string seen = LiveSeen(); const bool gave = said.find("pictures a frame") != said.npos, ok = k > 1 && gave && seen.rfind("the engine stopped (planted)", 0) == 0;
        printf("%s an engine that failed in a late film: x%d, given up %d, the app sees '%s'\n", ok ? "ok" : "FAIL", k, (int)gave, seen.c_str()); fails += !ok; pm_engine_close(f);
    }

    {   /* a call that does not come back (engines/bounded_engine.h; on every system): the picture it had is given into keeping and let go when it is back, every call behind it answers at once, and the next engine is refused */
        static std::mutex lock; static std::condition_variable on; static bool holds; static int let; holds = false; let = 0; pm_engine *f = pm_engine_open(&c, err, sizeof(err)); static std::string said; said.clear(); pm_engine_tell(f, [](void *, const char *line) { said += line; }, nullptr);
        static const pm::TestStands test{ [](const char *, const char *call) { std::unique_lock<std::mutex> lk(lock); if (!std::strcmp(call, "push")) on.wait(lk, [] { return !holds; }); } }; pm::testStands = &test;
        const pm_yuv in = pl.in(OY); const pm_yuv_out o = pl.out(OY); int k = pm_engine_decide(f, 2, 24, 48, err, sizeof(err)), made = 0;
        for (int i = 0; i < 3; ++i) { pm_engine_pair(f, 41667 * (i + 1), !i, 1.0, err, sizeof(err)); made += pm_engine_push(f, &in, i > 0, err, sizeof(err)) == 0 && pm_engine_have_pair(f) && pm_engine_generate(f, 0.5f, &o) == 0; }
        { const std::lock_guard<std::mutex> lk(lock); holds = true; } const double from = pm::MonoMs(); const int r = pm_engine_push(f, &in, 1, err, sizeof(err)); const double held = pm::MonoMs() - from; const std::string why = err;
        if (r == PM_ENGINE_STUCK) pm_engine_keep(f, [](void *) { ++let; }, OY);
        pm_engine_failed(f, err); const std::string seen = LiveSeen(); const int after = pm_engine_pair(f, 41667 * 5, 1, 1.0, err, sizeof(err)), again = pm_engine_push(f, &in, 0, err, sizeof(err)), rests = pm_engine_rests(f); pm_engine_forget(f); pm_engine_close(f);
        pm_engine *next = pm_engine_open(&c, err, sizeof(err)); char lack[PM_LACK_LINE] = ""; const int away = pm_engine_away(lack, sizeof(lack)), kept = let; const double all = pm::MonoMs() - from;
        { const std::lock_guard<std::mutex> lk(lock); holds = false; on.notify_all(); } for (int i = 0; i < 4000 && pm::EnginesAway::Any(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5)); pm::testStands = nullptr;
        const bool ok = k == 2 && made == 2 && r == PM_ENGINE_STUCK && held > 3900 && held < 11000 && all < held + 2000 && after == 1 && again == -1 && rests && !next && away && *lack && !kept && let == 1 && why.rfind("it stands (push has not come back for ", 0) == 0 && seen.find("does not answer") != seen.npos && said.find("the engine does not answer (") == 0;
        printf("%s a push that stands: %d after %.0f ms ('%s'), then x%d, a push %d, rests %d; the next engine %d, away %d '%s'; its picture let go %d times while it stood, then %d; the app sees '%s'\n", ok ? "ok" : "FAIL", r, held, why.c_str(), after, again, rests, next != nullptr, away, lack, kept, let, seen.c_str());
        fails += !ok; if (next) pm_engine_close(next);
    }

    /* held frames on the CPU engine (pm_engine_set_dedup): the box moves 16 px per drawing (A at 40, B at 56; its
     * centre is x0 + 24). A repeat of A neither makes a pair nor moves it; the pair (A, B) stays through a repeat of B. */
    {
        pm_engine_cfg cc = { W, H, 8, 2, 1, PM_ENGINE_CPU };
        pm_engine *d = pm_engine_open(&cc, err, sizeof(err));
        if (!d) { printf("FAIL open (CPU): %s\n", err); return 1; }
        pm_engine_set_dedup(d, 1);
        pm_yuv a = { { Y[0], U[0], V[0] }, { W, W / 2, W / 2 } }, b = { { Y[1], U[1], V[1] }, { W, W / 2, W / 2 } };
        Frame(0, 40, 220);
        Frame(1, 56, 220);
        int ok = pm_engine_push(d, &a, 0, err, sizeof(err)) == 0 && !pm_engine_last_dup(d);
        ok = ok && pm_engine_check_dup(d, &a, 1, err, sizeof(err)) == 1;                      /* A again: a repeat */
        ok = ok && pm_engine_push(d, &a, 1, err, sizeof(err)) == 0 && pm_engine_last_dup(d) && !pm_engine_have_pair(d);
        ok = ok && pm_engine_check_dup(d, &b, 1, err, sizeof(err)) == 0;                      /* B: a new drawing */
        ok = ok && pm_engine_push(d, &b, 1, err, sizeof(err)) == 0 && !pm_engine_last_dup(d) && pm_engine_have_pair(d);
        ok = ok && pm_engine_push(d, &b, 1, err, sizeof(err)) == 0 && pm_engine_last_dup(d);  /* B again: the pair stays */
        pm_engine_generate(d, 0.25f, &out);
        const double c = BoxCentre(OY);                                                       /* (A, B) at 0.25: 44 + 24 = 68 */
        printf("held frames: repeats detected %s, box at t=0.25 %.2f (expected 68.00)\n", ok ? "as expected" : "WRONG", c);
        if (!ok || c < 65 || c > 71) fails++;
        /* the frames really held (VLC keeps the picture dates, so nothing else may wait): drawn on twos, each new drawing's
         * push makes its pair at once, 1 drawing back; and a probe's two pushes of one picture are a pair, then repeats count again */
        pm_engine_forget(d);
        int pushed = 0, late = 0;
        for (int f = 0; f < 12; f++) {
            Frame(0, 40 + 16 * (f / 2), 220);
            if (pm_engine_check_dup(d, &a, f > 0, err, sizeof(err)) == 1) continue;
            late += pm_engine_push(d, &a, f > 0, err, sizeof(err)) != 0 || pm_engine_have_pair(d) != (pushed > 0);
            if (pushed++) { pm_engine_generate(d, 0.5f, &out); const double at = BoxCentre(OY), want = 40 + 16 * (f / 2) - 8 + 24; late += at < want - 3 || at > want + 3; }
        }
        pm_engine_plain(d, 1);
        int probe = pm_engine_push(d, &a, 0, err, sizeof(err)) == 0 && pm_engine_push(d, &a, 1, err, sizeof(err)) == 0 && pm_engine_have_pair(d);
        pm_engine_plain(d, 0);
        probe = probe && !pm_engine_have_pair(d) && pm_engine_push(d, &a, 0, err, sizeof(err)) == 0 && pm_engine_check_dup(d, &a, 1, err, sizeof(err)) == 1;
        printf("frames held: %d drawings of 12 frames, %d not shown at their own push; probe %s\n", pushed, late, probe ? "as expected" : "WRONG");
        if (pushed != 6 || late || !probe) fails++;
        pm_engine_close(d);
    }

    fails += TestTelecinePrior();
    fails += TestDeint();
    printf(fails ? "FAILED (%d)\n" : "OK\n", fails);
    return fails ? 1 : 0;
}
