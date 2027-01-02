// tests/e2e/mpv_engine_test_seen.h - part of mpv_engine_test.cpp: Colour vision assist over the films of our own engines. Each film is played twice, without it and with it, and every picture that leaves
// with it is held against the truth in doubles (tests/support/seen_film.h) of the one without: the film's own, the made and the held ones alike, each changed once. Then what is told of them, and where it never runs
#pragma once
#ifdef _WIN32
#include "../../platform/store/setting_seed.h"   // SeedSetting, below this run's own root
#endif
#include "../support/seen_film.h"
#include "mpv_engine_test_hdr.h"

namespace mpv_seen {

using namespace mpv_hdr;
constexpr Tags kPqFilm = kHdrFilm, kHlgFilm{ 1, 9, 9, 18 }, k601Full{ 2, 6, 6, 1 }, kHalfSaid{ 1, 9, 2, 2 };
struct Dolby { uint32_t rpu = 0, profile = 0, full = 0; };   // as the decoder parsed it
struct Film { Tags stream, is; Dolby dolby = {}; uint32_t fps = 24; };
struct Played { std::vector<Pic> out; pmeng_output told = pmSized<pmeng_output>(); std::string err; bool reopen = false; };
// a moving picture of many colours, every ninth step of them none at all
int Light(int s, int x, int y) { return 64 + 4 * (((x + 2 * s) / 4 + y / 8) * 5 % 219); }
int Colour(int s, int x, int y, int c) { return 512 + 96 * (((c ? y / 6 : (x + s) / 10)) % 9 - 4); }

struct Engine {
    const pmeng_api* api; const char* what; uint32_t fmt; std::function<Door(uint32_t, uint32_t)> door; std::string opts; int file = 8600;
    void* Open(Door& d, const Film& f, const std::string& more, pmeng_output& out, std::string& err)
    {
        pmeng_stream st = pmSized<pmeng_stream>(); st.width = W; st.height = H; st.fmt = fmt; st.fps_num = int32_t(f.fps); st.fps_den = 1; st.range = f.stream.range; st.matrix = f.stream.matrix; st.primaries = f.stream.primaries; st.transfer = f.stream.transfer; char no[512] = {};
        void* const h = api->open(&d.dev, &st, ("display_fps=48\ndisplay_fs=1\ntest_pair_ms=0.01\ntest_picture_ms=0.01\nhud_lock=off\ndedup=no\nfile=" + std::to_string(file) + "\n" + opts + more).c_str(), &out, no, sizeof(no)); err = no; return h;
    }
    Pic Drawn(int s) const { Pic p(W, H, fmt); Draw(p, [&](int x, int y) { return Light(s, x, y); }, [&](int x, int y, int c) { return Colour(s, x, y, c); }); return p; }
    static bool Idle(const std::string& err) { return err.find("Frame generation is off") != std::string::npos; }   // an engine that only adds pictures had nothing to do: the player passes the film on as it came
    // these pictures of the film through an open engine; ends: they are its last
    void Feed(void* h, Door& d, const Film& f, uint32_t gives, int from, int to, bool ends, Played& p)
    {
        const auto drain = [&] { for (pmeng_out_info oi = pmSized<pmeng_out_info>(); api->peek(h, &oi, 0) == 1;) {
            pmeng_output is = pmSized<pmeng_output>(); if (api->describe(h, &is) == 1) p.told = is; p.reopen |= is.reopen == 1;
            p.out.emplace_back(W, H, gives); const pmeng_image at = d.out(p.out.back()); if (api->write(h, &at) != PMENG_OK) { p.err = api->last_error(h); return; } d.got(p.out.back()); } };
        for (int s = from; s < to && p.err.empty(); ++s) {
            Pic src = Drawn(s); pmeng_image im = d.in(src); im.range = f.is.range; im.matrix = f.is.matrix; im.primaries = f.is.primaries; im.transfer = f.is.transfer; im.dovi = f.dolby.rpu; im.dovi_rpu_profile = f.dolby.profile; im.dovi_bl_full_range = f.dolby.full;
            if (api->submit(h, &im, int64_t(s) * 1000000 / f.fps, 0) != PMENG_OK) p.err = api->last_error(h); d.sent(); drain();
        }
        if (ends) { api->finish(h); drain(); }
    }
    Played Play(const Film& f, const std::string& more)
    {
        constexpr int kPictures = 5; Played p; ++file; Door d = door(fmt, fmt); pmeng_output out = pmSized<pmeng_output>(); void* const h = Open(d, f, more, out, p.err);
        if (!h && Idle(p.err)) { p.err.clear(); p.told.keep_dynamic_hdr = 1; for (int s = 0; s < kPictures; ++s) p.out.push_back(Drawn(s)); }
        if (!h) return p;
        p.err.clear(); p.told = out; d = door(fmt, out.fmt); Feed(h, d, f, out.fmt, 0, kPictures, true, p); api->close(h); return p;
    }
};
pm::vision::Film As(const Tags& t, const pm::vision::Wish& w) { pm::FilmColour c; c.matrix = t.matrix; c.range = t.range; c.transfer = t.transfer; return pm::vision::FilmOf(w, c); }
pm::test::SeenOff Against(const Pic& was, const Pic& is, const Tags& t, const pm::vision::Wish& w)   // in codes of the film's own depth
{
    const auto at = [per = was.bps == 2 ? 0 : 2](const Pic& p) { return [&p, per](int plane, int x, int y) { return At(p, plane, x, y) >> per; }; }; return pm::test::Against(W, H, was.bps == 2 ? 10 : 8, As(t, w), at(was), at(is));
}
bool Hears(const pmeng_output& o, const char* lack) { const char* const at = std::strstr(o.lacks, lack); return at && (at == o.lacks || at[-1] == ';'); }   // the app; the row alone: it runs
bool Same(const Pic& a, const Pic& b) { return a.p[0] == b.p[0] && a.p[1] == b.p[1] && a.p[2] == b.p[2]; }

}  // namespace mpv_seen

// one engine and one way its pictures go in and out. more: for every open of it
static void TestSeen(logic_test::Counts& lt_counts_, const pmeng_api* api, const char* what, const std::string& engine, uint32_t fmt, const std::function<Door(uint32_t, uint32_t)>& door, const std::string& more)
{
    using namespace mpv_seen; using pm::vision::Kind; using pm::vision::Wish; Engine e{ api, what, fmt, door, (engine.empty() ? "" : "backend=" + engine + "\n") + more };
    const auto ask = [](const Wish& w) { constexpr const char* kWord[] = { "Off", "RedWeak", "GreenWeak", "BlueWeak" }; return std::string("colour_vision=") + kWord[uint32_t(w.kind)] + "\ncolour_vision_strength=" + std::to_string(w.percent) + "\n"; };
    constexpr Wish green{ Kind::Green }; double worst = 0;
    struct Row { const char* name; Film film; Wish wish; const char* more; }; const Row rows[] = {
        { "an ordinary film", { kSdr, kSdr }, green, "smoother=2\n" }, { "... with nothing else to do", { kSdr, kSdr }, { Kind::Red, 50 }, "smoother=off\n" }, { "... of BT.601, full range", { k601Full, k601Full }, { Kind::Blue }, "smoother=2\n" },
        { "a PQ film", { kPqFilm, kPqFilm }, green, "smoother=2\n" }, { "an HLG film, known by its first picture", { kHalfSaid, kHlgFilm }, green, "smoother=2\n" }, { "an ordinary film that the stream calls a PQ one", { kPqFilm, kSdr }, { Kind::Red }, "smoother=off\n" },
        { "a PQ film with Dolby Vision's data beside it (profile 8)", { kPqFilm, kPqFilm, { 1, 1, 0 } }, green, "smoother=off\n" },
        { "a film that does not keep up with it: it stays, and the app hears so", { kSdr, kSdr, {}, 100000000 }, green, "smoother=off\n" } };
    for (const Row& r : rows) {
        const Played off = e.Play(r.film, r.more), on = e.Play(r.film, r.more + ask(r.wish)); pm::test::SeenOff all; bool same = off.out.size() == on.out.size() && !off.out.empty();
        for (size_t i = 0; same && i < on.out.size(); ++i) all.Add(Against(off.out[i], on.out[i], r.film.is, r.wish));
        const bool software = std::strstr(on.told.description, "(software, ");   // Vulkan on the processor: what a picture takes there is not known before it is measured, and nothing is said of it
        const bool hdr = r.film.is.transfer != 1, told = !on.told.keep_dynamic_hdr && off.told.keep_dynamic_hdr && !on.told.replace_static_hdr && (on.told.hdr_output != 0) == hdr && (on.told.transfer == 0 || on.told.transfer == r.film.stream.transfer) && Hears(on.told, "ColourVision") && Hears(on.told, "ColourVision stays ") == (r.film.fps > 1000 && !software); worst = std::max(worst, all.off);
        CHECK_MSG(same && on.err.empty() && off.err.empty() && all.Right() && told, "the assist, %s, %s: %zu pictures (%zu without), off by %.2f codes, %d greys moved, each picture by %.0f; told: keeps the data %d (%d without), HDR %d, '%s'; %s %s",
                  what, r.name, on.out.size(), off.out.size(), all.off, all.greys, all.moved, int(on.told.keep_dynamic_hdr), int(off.told.keep_dynamic_hdr), int(on.told.hdr_output), on.told.lacks, on.err.c_str(), off.err.c_str());
    }
    std::printf("the assist, %s: %.2f codes off at most\n", what, worst);
    // where it never runs: every picture to the bit, and its data stays
    struct Never { const char* name; Film film; const char* more; const char* lacks; }; const Never never[] = { { "Dolby Vision's own colours", { kPqFilm, kPqFilm, { 1, 0, 1 } }, "", "ColourVision dolby 0.0 0.0" }, { "a film that is written to a file", { kSdr, kSdr }, "written=1\n", "" }, { "a host that shows the film's own pictures", { kSdr, kSdr }, "own_pictures=1\n", "" } };
    for (const Never& n : never) {
        const Played off = e.Play(n.film, std::string("smoother=2\n") + n.more), on = e.Play(n.film, std::string("smoother=2\n") + n.more + ask(green)); bool same = off.out.size() == on.out.size() && !off.out.empty(); for (size_t i = 0; same && i < on.out.size(); ++i) same = Same(off.out[i], on.out[i]);
        CHECK_MSG(same && on.told.keep_dynamic_hdr && (*n.lacks ? Hears(on.told, n.lacks) : !std::strstr(on.told.lacks, "ColourVision")), "no assist, %s, %s: the same pictures %d (%zu, %zu), keeps the data %d, '%s'; %s %s", what, n.name, int(same), on.out.size(), off.out.size(), int(on.told.keep_dynamic_hdr), on.told.lacks, on.err.c_str(), off.err.c_str());
    }
#ifdef _WIN32
    // on, another strength and off again while the film plays: each time the filter is asked for anew, and what opens then has it from its first picture on
    CHECK(pm::Root() != pm::names::kRegRoot); if (pm::Root() == pm::names::kRegRoot) return;
    const Film film{ kSdr, kSdr }; const Played plain = e.Play(film, "smoother=off\n"); ++e.file;
    // these two alone: a save of the whole set would leave a user's every other choice in the root, where the calibration pin's rows want none (pin_seed.h OwnSettings)
    const auto set = [](const Wish& w) { const std::string word = pm::settings::kWords_colourVision[int(w.kind)].word; return pm::test::SeedSetting(pm::settings::kRow_colourVisionStrength, std::to_wstring(w.percent).c_str()) && pm::test::SeedSetting(pm::settings::kRow_colourVision, std::wstring(word.begin(), word.end()).c_str()); };
    const Wish turns[] = { {}, green, { Kind::Green, 50 }, {} }; bool stored = set(turns[0]);
    for (size_t t = 0; t < std::size(turns); ++t) {
        Door d = door(fmt, fmt); pmeng_output out = pmSized<pmeng_output>(); Played p; void* const h = e.Open(d, film, "smoother=off\n", out, p.err); if (!h && !turns[t].On() && Engine::Idle(p.err)) { stored = stored && (t + 1 == std::size(turns) || set(turns[t + 1])); continue; }
        if (!h) { CHECK_MSG(false, "the assist, %s, in a running film: %s", what, p.err.c_str()); break; }
        p.err.clear(); d = door(fmt, out.fmt); e.Feed(h, d, film, out.fmt, 0, 2, false, p); const pm::test::SeenOff a = p.out.empty() ? pm::test::SeenOff{ 99 } : Against(plain.out[0], p.out[0], kSdr, turns[t]); const bool early = p.reopen, runs = turns[t].On(), last = t + 1 == std::size(turns);
        if (!last) stored = stored && set(turns[t + 1]); int s = 2; for (const ULONGLONG from = GetTickCount64(); !last && !p.reopen && p.err.empty() && GetTickCount64() - from < 10000; ++s) { e.Feed(h, d, film, out.fmt, s, s + 1, false, p); Sleep(50); }
        api->close(h); CHECK_MSG(stored && a.Right(runs) && !early && p.reopen == !last, "the assist, %s, turn %zu in a running film: off by %.2f codes, moved by %.0f, opened anew %d (before the change %d); %s", what, t, a.off, a.moved, int(p.reopen), int(early), p.err.c_str());
    }
    CHECK(set({}));
#endif
}
// frames in host memory, of every layout
static void TestSeenHost(logic_test::Counts& lt_counts_, const pmeng_api* api, const std::string& engine, const std::string& more)
{
    const auto door = [](uint32_t in, uint32_t) { Door d; d.fmt = in; return d; };
    for (const auto& f : kFormats) TestSeen(lt_counts_, api, (engine + ", " + f.second).c_str(), engine, f.first, door, more);
}
