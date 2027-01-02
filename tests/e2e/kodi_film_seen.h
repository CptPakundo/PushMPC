// tests/e2e/kodi_film_seen.h - part of kodi_film_test.cpp: Colour vision assist in Kodi. Each film is played twice, without it and with it: every picture that Kodi gets with it, the film's own, a made one or
// one that stands in, is the one without it, changed once (tests/support/seen_film.h)
#pragma once
#include "../support/seen_film.h"

struct SeenFilm : Film {
    static inline AVColorTransferCharacteristic light = AVCOL_TRC_UNSPECIFIED;
    SeenFilm(int W, int H, int bits, int x, const char* engine, double fps = kFps) : Film(W, H, bits, x, (trc = light, engine), false, fps) { trc = AVCOL_TRC_UNSPECIFIED; HdrPlays(&sys); }
    ~SeenFilm() { HdrOver(&sys); }
    // what the film is, by the test's own word and not by what Kodi's host made of it: no matrix is named and it is small, so its codes are BT.601's, limited; its transfer says how it holds light
    static pm::vision::Film As(const pm::vision::Wish& w) { return { w, { pm::YuvColour::kBt601, pm::YuvColour::kLimited }, light == AVCOL_TRC_SMPTE2084 ? pm::Light::Pq : light == AVCOL_TRC_ARIB_STD_B67 ? pm::Light::Hlg : pm::Light::Sdr }; }
    void Run(int from, int n) { for (int i = from; i < from + n; ++i) Next(Deep(Clean(i % grain_film::kDrawn, w, h, false), bits).data(), i, i * kStep); }
};
bool StoreSeen(const pm::vision::Wish& w)
{
    constexpr const wchar_t* kWord[] = { L"Off", L"RedWeak", L"GreenWeak", L"BlueWeak" };
    return pm::test::SeedSetting(ks::kRow_colourVision, kWord[uint32_t(w.kind)]) && pm::test::SeedSetting(ks::kRow_colourVisionStrength, std::to_wstring(w.percent).c_str());
}
pm::test::SeenOff SeenAgainst(const Shown& was, const Shown& is, int w, int h, int bits, const pm::vision::Film& f)
{
    if (was.luma.size() != is.luma.size() || was.colour.size() != is.colour.size() || was.pts != is.pts || was.real != is.real) return { 9999 };
    const auto at = [&](const Shown& s) { return [&, bits, w, h](int plane, int x, int y) { const size_t cw = size_t(w) / 2, i = plane ? size_t(plane - 1) * cw * (size_t(h) / 2) + size_t(y) * cw + size_t(x) : size_t(y) * w + size_t(x); const auto& v = plane ? s.colour : s.luma; return bits > 8 ? int(CodeIn(v, i)) : int(v[i]); }; };
    return pm::test::Against(w, h, bits, f, at(was), at(is));
}
pm::test::SeenOff SeenAll(const std::vector<Shown>& was, const std::vector<Shown>& is, int w, int h, int bits, const pm::vision::Film& f)
{
    pm::test::SeenOff all; if (was.size() != is.size() || was.empty()) return { 9999 }; for (size_t i = 0; i < was.size(); ++i) all.Add(SeenAgainst(was[i], is[i], w, h, bits, f)); return all;
}
void Seen(const char* engine)
{
    constexpr int W = 320, H = 192, kPictures = 6; using pm::vision::Kind; using pm::vision::Wish; CHECK(Set(false), "store GrainRemoval"); double worst = 0;
    { const SeenFilm f(W, H, 8, 1, engine); if (!Eng(&f.sys) || Eng(&f.sys)->IsGpu() != (engine[0] == 'G')) return Skipped("no Vulkan engine"); }
    struct Row { const char* name; int bits, x; AVColorTransferCharacteristic trc; Wish wish; bool copied; };
    for (const Row& r : { Row{ "an ordinary film", 8, 2, AVCOL_TRC_BT709, { Kind::Green }, false }, Row{ "... with nothing else to do", 8, 1, AVCOL_TRC_BT709, { Kind::Red, 50 }, false }, Row{ "... of 10 bits", 10, 2, AVCOL_TRC_BT709, { Kind::Blue }, true },
                          Row{ "a PQ film", 10, 2, AVCOL_TRC_SMPTE2084, { Kind::Green }, false }, Row{ "an HLG film", 10, 1, AVCOL_TRC_ARIB_STD_B67, { Kind::Red }, true } }) {   // copied: Kodi's buffers cannot be written in place
        std::vector<Shown> out[2]; pm::vision::Film as; std::string says; int refused = 0;
        for (const bool on : { false, true }) { CHECK(StoreSeen(on ? r.wish : Wish{}), "store ColourVision"); SeenFilm::light = r.trc; SeenFilm f(W, H, r.bits, r.x, engine); if (r.copied) InPlaceOff(&f.sys); f.Run(0, kPictures); Flush(&f.sys); f.Run(kPictures, 3); f.End(); as = f.As(r.wish); says = Recorded(); refused += f.refused; out[on] = std::move(f.out); }
        const pm::test::SeenOff is = SeenAll(out[0], out[1], W, H, r.bits, as); worst = std::max(worst, is.off);
        CHECK(is.Right() && !refused && says.find("ColourVision") == says.npos, "the assist, %s, %s: %zu pictures (%zu without), off by %.2f codes, %d greys moved, each picture by %.0f; the app hears '%s'", engine, r.name, out[1].size(), out[0].size(), is.off, is.greys, is.moved, says.c_str());
    }
    std::printf("  the assist, %s: %.2f codes off at most\n", engine, worst); SeenFilm::light = AVCOL_TRC_BT709;
    // switched on, made weaker and switched off in a film that plays: from the next picture on
    { CHECK(StoreSeen({}), "store ColourVision"); SeenFilm never(W, H, 8, 1, engine); never.Run(0, 12); SeenFilm f(W, H, 8, 1, engine); int at = 3; f.Run(0, at); const Wish turns[] = { { Kind::Green }, { Kind::Green, 50 }, {} };
      for (const Wish& w : turns) { const size_t from = f.out.size(); CHECK(StoreSeen(w), "store ColourVision"); EngineAgain(&f.sys); f.Run(at, 3); at += 3; pm::test::SeenOff all; for (size_t i = from; i < f.out.size(); ++i) for (const Shown& n : never.out) if (n.pts == f.out[i].pts) all.Add(SeenAgainst(n, f.out[i], W, H, 8, f.As(w)));
        CHECK(all.pictures >= 2 && all.Right(w.On()), "the assist, %s, turned to %u at %u %% in a running film: %d pictures, off by %.2f codes, moved by %.0f", engine, uint32_t(w.kind), w.percent, all.pictures, all.off, all.moved); } }
    // a film whose own pictures do not keep up with it: it stays, for all of the film, and the app says so
    { CHECK(StoreSeen({ Kind::Green }), "store ColourVision"); SeenFilm f(1920, 1080, 8, 1, engine, 1e8); const std::string says = Recorded(); CHECK(says.find("ColourVision stays") != says.npos && f.in.plan.cfg.vision.On(), "the assist, %s, no time for it: the app hears '%s', asked for %d", engine, says.c_str(), int(f.in.plan.cfg.vision.On()));
      f.Run(0, 3); size_t moved = 0; for (const Shown& s : f.out) moved += s.luma != Clean(int(s.pts / kStep) % grain_film::kDrawn, f.w, f.h, false); CHECK(!f.out.empty() && moved == f.out.size(), "... and only %zu of %zu pictures were changed", moved, f.out.size()); }
    SeenFilm::light = AVCOL_TRC_UNSPECIFIED; CHECK(StoreSeen({}), "store ColourVision");
}
// an engine that gives no picture: the film's own stands in, packed as Kodi takes it and with the curve where Kodi was told HDR10, and has the assist all the same, whoever was to lay it
void SeenStoodIn()
{
    constexpr int W = 320, H = 180, kPictures = 5; const pm::vision::Wish green{ pm::vision::Kind::Green };
    struct Row { int bits; MakesHdr::Lays lays; bool hdr, sees; };
    for (const Row& r : { Row{ 8, MakesHdr::Packed, false, true }, Row{ 10, MakesHdr::Packed, false, false }, Row{ 8, MakesHdr::None, false, false }, Row{ 10, MakesHdr::None, false, true }, Row{ 8, MakesHdr::None, true, false }, Row{ 10, MakesHdr::Packed, true, true } }) {
        std::vector<Shown> out[2]; pm::vision::Film as; int refused = 0;
        for (const bool on : { false, true }) {
            CHECK(StoreSeen(on ? green : pm::vision::Wish{}), "store ColourVision"); SeenFilm f(W, H, r.bits, 2, "CPU"); f.sys.io.cfg.semiPlanar = r.lays == MakesHdr::Packed; if (r.hdr) ShowHdr10(&f.in, pm::HandedOut(1, 1, true), 1000, 500);
            auto none = std::make_unique<MakesHdr>(W, H, -1, 1, r.lays, r.hdr ? 0 : r.bits); none->sees = r.sees && on; if (!f.Takes(std::move(none))) return; if (r.hdr) HdrPlays(&f.sys);
            f.Run(0, kPictures); as = f.As(green); refused += f.refused; out[on] = std::move(f.out); if (r.hdr) HdrOver(&f.sys);
        }
        if (r.hdr) as.codes = { 9, 1 }, as.light = pm::Light::Pq; const pm::test::SeenOff is = SeenAll(out[0], out[1], W, H, r.hdr ? 10 : r.bits, as); size_t hdr = 0; for (const Shown& s : out[1]) hdr += s.hdr;
        CHECK(is.Right() && !refused && hdr == (r.hdr ? out[1].size() : 0), "the assist over what stands in, %d bit, layout %d, HDR %d, its engine's own %d: %zu pictures (%zu without), off by %.2f codes, %d greys moved, moved by %.0f, %zu in HDR10", r.bits, int(r.lays), r.hdr, r.sees, out[1].size(), out[0].size(), is.off, is.greys, is.moved, hdr);
    }
    CHECK(StoreSeen({}), "store ColourVision");
}
