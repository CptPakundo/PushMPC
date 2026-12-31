// SPDX-License-Identifier: GPL-3.0-or-later
// pm_next_test: the Direct3D 11 output (output_stand.h) when it goes on from one film to the next, when a scaler fails for good, when a picture comes enlarged, and when the
// graphics device is lost. A program of its own: each pair opens three outputs
//   pm_next_test [switch] [card]    switch: only the films in a row, with the steps of every change-over and the time each took; card: on the graphics card, not on WARP
#include <windows.h>
#include <d3d11.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include "output_film.h"
#include "pm_pushcore.h"
#include "../../../../logic/hdr/sdr_curve.h"
#include "../../../../platform/gpu/shader_kept.h"
#include "pm_enlarged.h"

static bool every = false;   // the steps of every change-over

// The next film in the same output (VLC keeps it for the same size and chroma): the picture of an output that opened for it, whatever played before, from its first picture on; and the
// old film's last picture, drawn once more while the next decoder is at work already, stays as it was
static void TestNext()
{
    stand::answer.method = PM_PC_HDR_OFF; stand::screenHdr = false;
    const auto film = [](bool card, bool ten, video_color_space_t space, bool full = false, video_transfer_func_t transfer = TRANSFER_FUNC_BT709, unsigned light = 0) { return stand::Source{ W / 2, H / 2, card, ten, full, space, transfer, light }; };
    const auto pq = TRANSFER_FUNC_SMPTE_ST2084; const auto wide = COLOR_SPACE_BT2020, hd = COLOR_SPACE_BT709, sd = COLOR_SPACE_BT601;
    struct Pair { const char* name; stand::Source a, b; };
    const Pair pairs[] = { { "HDR10, then SDR", film(true, true, wide, false, pq, 1000), film(true, true, hd) }, { "SDR, then HDR10", film(true, true, hd), film(true, true, wide, false, pq, 1000) },
        { "HDR10 of 4000 nits, then one that names none", film(true, true, wide, false, pq, 4000), film(true, true, wide, false, pq) }, { "HLG, then SDR", film(true, true, wide, false, TRANSFER_FUNC_HLG), film(true, true, hd) },
        { "limited, then full", film(true, false, hd), film(true, false, hd, true) }, { "BT.601, then BT.709", film(true, false, sd), film(true, false, hd) },
        { "BT.2020 in the full range, which no driver takes, then BT.709", film(true, true, wide, true), film(true, true, hd) }, { "from the processor, HDR10, then SDR", film(false, true, wide, false, pq, 1000), film(false, true, hd) } };
    const auto by = [] { const size_t end = stand::log.rfind(" scaler with"), at = stand::log.rfind("Using ", end); return at == std::string::npos || end == std::string::npos ? std::string("?") : stand::log.substr(at + 6, end - at - 6); };
    int longest = 0; DWORD plain = 0; std::string steps;   // the longest change-over, and the longest picture with nothing to change: the same card at the same time
    for (const char* scaler : { "auto", "processor", "linear" }) for (const Pair& p : pairs) {
        stand::texts["pushmpc-d3d11-upscale"] = scaler; const stand::Yuv one = Coloured(p.a).codes, two = Coloured(p.b).codes; stand::Seen alone, before; std::string uses;
        stand::log.clear(); { stand::Film f(d.d3ddevice, W, H, p.b); CHECK(f.open, "%s: the output opens", p.name); if (!f.open) return; f.Show(two); alone = f.Show(two); uses = by(); }
        stand::log.clear(); stand::Film f(d.d3ddevice, W, H, p.a); if (!f.open) return;
        before = f.Show(two); const stand::Seen last = f.Show(one);
        f.Next(p.b); const stand::Seen stands = f.Again(one), first = f.Show(two); const DWORD from = GetTickCount(); const stand::Seen then = f.Show(two); plain = std::max(plain, GetTickCount() - from); const size_t at = size_t(H / 2) * W + W / 2;
        if (const size_t said = stand::log.rfind("the output is switched"); every && said != std::string::npos) std::printf("SWITCH %s, %s: %s\n", scaler, p.name, stand::log.substr(said, stand::log.find('\n', said) - said).c_str());
        if (const size_t said = stand::log.rfind("the output is switched"), took = stand::log.find(", in ", said); said != std::string::npos && took != std::string::npos)
            if (const int ms = std::atoi(stand::log.c_str() + took + 5); ms >= longest) { longest = ms; steps = stand::log.substr(took + 2, stand::log.find('\n', took) - took - 2); }
        CHECK(stands == last, "%s, %s: the old film's last picture changes under the next one's colours (%08x, %08x)", scaler, p.name, stands.px[at], last.px[at]);
        CHECK(first == alone && then == alone && by() == uses, "%s, %s: the next film is not drawn as one that plays alone: %08x and %08x, alone %08x; %s against %s", scaler, p.name, first.px[at], then.px[at], alone.px[at], by().c_str(), uses.c_str());
        if (before == alone) std::printf("%s, %s: the same picture either way here\n", scaler, p.name);   // an SDR screen, which VLC makes colours of its own for
    }
    std::printf("the next film: the longest change-over: %s; the longest picture without one: %lu ms\n", steps.c_str(), plain);
    {   // SDR to HDR comes with the next film where the one before needed none, and goes with it
        const pm::hdr::SdrCurve one = pm::hdr::SdrCurveFor(2, 1000, 400, false); stand::texts["pushmpc-d3d11-upscale"] = "auto"; stand::screenHdr = true;
        stand::answer = { sizeof(pm_pc_hdr_info), PM_PC_HDR_CURVE, one.gamma, one.white, one.gain, 0 };
        const stand::Source hdr = film(true, true, wide, false, pq, 1000), sdr = film(true, true, hd); const stand::Yuv h = Coloured(hdr).codes, s = Coloured(sdr).codes; stand::Seen curve, own;
        { stand::Film f(d.d3ddevice, W, H, sdr); curve = f.Show(s); }
        { stand::Film f(d.d3ddevice, W, H, hdr); own = f.Show(h); }
        stand::Film f(d.d3ddevice, W, H, hdr); f.Show(h);
        f.Next(sdr); const bool comes = f.Show(s) == curve && stand::numbers["pushmpc-hdr"] == 1;
        f.Next(hdr); const bool goes = f.Show(h) == own && stand::numbers["pushmpc-hdr"] == 0;
        CHECK(comes && goes, "SDR to HDR behind an HDR10 film: it comes %d, and goes with the next HDR10 film %d", comes, goes);
        const pm::hdr::SdrCurve two = pm::hdr::SdrCurveFor(4, 1400, 600, false); stand::Seen other; const auto told = [](const pm::hdr::SdrCurve& c) { stand::answer.gamma = c.gamma; stand::answer.white = c.white; stand::answer.gain = c.gain; };
        told(two); { stand::Film g(d.d3ddevice, W, H, sdr); other = g.Show(s); }
        told(one); stand::Film g(d.d3ddevice, W, H, sdr); g.Show(s); stand::asked = 0; g.Show(s); const int none = stand::asked; told(two); g.Next(sdr); const bool its = g.Show(s) == other;   // the same colours, another answer: a file of another bit rate
        CHECK(!none && stand::asked == 1 && its && !(other == curve), "two SDR films: the second has its own curve %d, asked %d times for it and %d before", its, stand::asked, none);
        stand::answer.method = PM_PC_HDR_OFF; stand::screenHdr = false;
    }
}
// A scaler that fails at every picture gives way after three of them: the driver's to NIS, NIS to none, said once each; one bad picture changes nothing (TestLock)
static void TestFails()
{
    stand::answer.method = PM_PC_HDR_OFF; stand::screenHdr = false;
    const stand::Source s{ W / 2, H / 2, true }; const stand::Yuv codes = Coloured(s).codes; constexpr int kMany = 12; std::string log;
    const auto by = [&](const char* scaler, bool strange, bool bare) {
        stand::texts["pushmpc-d3d11-upscale"] = scaler; stand::log.clear(); stand::Seen seen; stand::Film f(d.d3ddevice, W, H, s);
        if (f.open) { f.Show(codes); f.strange = strange; f.bare = bare; for (int i = 0; i < kMany; ++i) seen = f.Show(codes); }
        log = stand::log; return seen;
    };
    const auto times = [&](const char* what) { int n = 0; for (size_t at = 0; (at = log.find(what, at)) != std::string::npos; ++at) ++n; return n; };
    const stand::Seen none = by("linear", false, false), nis = by("nis", false, false);
    for (const char* scaler : { "auto", "nis", "processor" }) {
        const stand::Seen seen = by(scaler, true, false); const int said = times("could not draw"), driver = times("NIS from here on");
        const bool ran = log.find("Using Linear Sampler scaler with") == std::string::npos || log.find("Using Linear Sampler scaler with") > log.find("could not draw");   // "processor" on a device whose driver has none: nothing there can fail
        CHECK(seen == none && said == int(ran) + driver && driver <= 1 && times("no scaler from here on") == int(ran), "%s, no scaler can do the pictures: not the picture without one (%d: %08x, %08x), or said %d times", scaler, seen == none, seen.px[size_t(H / 2) * W + W / 2], none.px[size_t(H / 2) * W + W / 2], said);
    }
    const stand::Seen seen = by("processor", false, true);
    if (times("could not draw")) CHECK(seen == nis && times("NIS from here on") == 1 && times("could not draw") == 1, "the driver's scaler fails: not NIS's picture (%d), or said %d times", seen == nis, times("could not draw"));
    else std::printf("the driver's scaler: %s\n", times("Using Video Processor") ? "takes these pictures too, its failure is not seen" : "not on this device");
    stand::texts["pushmpc-d3d11-upscale"] = "auto";
}

// NIS is wanted for the first time while a film plays: its shaders take about a second to compile. The next film's first picture does not wait for them: it has its own colours and plain
// scaling, and NIS follows by itself
static void TestLater()
{
    const auto film = [](bool full) { return stand::Source{ W / 2, H / 2, true, false, full, COLOR_SPACE_BT709, TRANSFER_FUNC_BT709, 0 }; };
    const stand::Source a = film(false), b = film(true); const stand::Yuv one = Coloured(a).codes, two = Coloured(b).codes; stand::Seen nis, plain;
    const auto alone = [&](const char* scaler) { stand::texts["pushmpc-d3d11-upscale"] = scaler; stand::Film f(d.d3ddevice, W, H, b); f.Show(two); return f.Show(two); };
    plain = alone("linear"); nis = alone("nis"); stand::log.clear();
    stand::Film f(d.d3ddevice, W, H, a); f.Show(one); pm::ShadersKept::Forget(); f.Next(b);
    const DWORD from = GetTickCount(); const stand::Seen first = f.Show(two); const DWORD took = GetTickCount() - from; stand::Seen then = first; constexpr DWORD kMostMs = 120000;   // a bound for a busy machine, not a judgement
    while (!(then == nis) && GetTickCount() - from < kMostMs) { Sleep(20); then = f.Show(two); }
    std::printf("the next film: its first picture after %lu ms without NIS's shaders, NIS after %lu ms\n", took, GetTickCount() - from);
    CHECK(first == plain && then == nis && !(plain == nis), "NIS wanted for the first time in a film: the first picture is the plain one %d, NIS follows %d", first == plain, then == nis);
    // it takes far longer than it should: said, and the film goes on
    pm::ShadersKept::Forget(); f.Next(a); f.Show(one); stand::log.clear(); stand::ahead += 11 * CLOCK_FREQ; f.Next(b);
    if (f.Show(two) == plain) CHECK(stand::log.find("are not made after 10 s") != std::string::npos || (stand::ahead += 11 * CLOCK_FREQ, !(f.Show(two) == plain) || stand::log.find("are not made after 10 s") != std::string::npos), "shaders that do not come: nothing said: %s", stand::log.c_str());
    for (const DWORD since = GetTickCount(); !(f.Show(two) == nis) && GetTickCount() - since < kMostMs; ) Sleep(20);
    // a compile that fails: one try and one word for each film, never at each change-over or picture; plain scaling, and the first film for which it works has NIS
    const auto said = [] { int n = 0; for (size_t at = 0; (at = stand::log.find("PushMPC NIS: not in this film", at)) != std::string::npos; ++at) ++n; return n; };
    f.Next(a); f.Show(one); pm::ShadersKept::Forget(); pm::ShadersKept::Fail("pushmpc_nis"); stand::log.clear(); int tries[2] = {}, words[2] = {}; bool stays = true;
    for (int i = 0; i < 2; ++i) {
        f.Next(i ? a : b); for (const DWORD since = GetTickCount(); said() <= i && GetTickCount() - since < kMostMs; ) { f.Show(i ? one : two); Sleep(20); }
        for (int j = 0; j < 5; ++j) { const stand::Seen now = f.Show(i ? one : two); stays = stays && (i || now == plain); }
        tries[i] = pm::ShadersKept::Fail("pushmpc_nis"); words[i] = said();
    }
    CHECK(tries[0] == 1 && tries[1] == 1 && words[0] == 1 && words[1] == 2 && stays, "NIS that cannot be compiled: tried %d and %d times in two films, said %d and %d times, plain meanwhile %d", tries[0], tries[1], words[0], words[1], stays);
    pm::ShadersKept::Fail(""); f.Next(b); for (const DWORD since = GetTickCount(); !(f.Show(two) == nis) && GetTickCount() - since < kMostMs; ) Sleep(20);
    CHECK(f.Show(two) == nis, "NIS does not come back with the first film it can be made for");
    stand::texts["pushmpc-d3d11-upscale"] = "auto";
}

// The texts that are this build's own stay kept, however many others a long list of films brings
static void TestKept()
{
    using Kept = pm::ShadersKept; constexpr int kFilms = 200; int made = 0;
    const auto get = [&](const std::string& name, Kept::Text kind) { ComPtr<ID3DBlob> b; (void)Kept::Get(name, kind, &b, [&](ID3DBlob** to) { ++made; return D3DCreateBlob(4, to); }); };
    get("one of ours", Kept::Text::Fixed); for (int i = 0; i < kFilms; ++i) get("film " + std::to_string(i), Kept::Text::Made);
    const int all = std::exchange(made, 0); get("one of ours", Kept::Text::Fixed); get("film " + std::to_string(kFilms - 1), Kept::Text::Made); const int again = std::exchange(made, 0); get("film 0", Kept::Text::Made);
    CHECK(all == kFilms + 1 && !again && made == 1, "kept shaders: %d compiled, %d of ours and the newest again, the oldest again %d", all, again, made);
}

// A picture that comes with an enlarged one (pm_enlarged.h, from the filter's graph): the window shows that one, any other is the scaler's, and nothing is opened or measured
// beside it. What the output asks for lies on the device while it enlarges, and goes with it
struct Flat final : pmpc::Enlarged {   // one colour, light alone
    ComPtr<ID3D11ShaderResourceView> y, uv; ULONG refs = 1;
    explicit Flat(uint8_t light)
    {
        std::vector<uint8_t> px(size_t(W) * H * 3 / 2, 128); std::memset(px.data(), light, size_t(W) * H);
        const ComPtr<ID3D11Texture2D> t = Tex(DXGI_FORMAT_NV12, D3D11_BIND_SHADER_RESOURCE, px.data(), W); y = View(t.Get(), DXGI_FORMAT_R8_UNORM); uv = View(t.Get(), DXGI_FORMAT_R8G8_UNORM);
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { return --refs; }   // the test's own
    void STDMETHODCALLTYPE Look(pmpc::EnlargedLook* o) override { *o = { y.Get(), uv.Get(), W, H, 8, 1, 1 }; }
};
static void TestEnlarged()
{
    const std::wstring folder = std::wstring(_wgetenv(L"PM_TEST_SCRATCH") ? _wgetenv(L"PM_TEST_SCRATCH") : L".") + L"\\pmml";   // a runtime with the marks of one: nothing here runs a model
    CreateDirectoryW(folder.c_str(), nullptr); CreateDirectoryW((folder + L"\\graphs").c_str(), nullptr); CreateDirectoryW((folder + L"\\graphs\\anime-sr").c_str(), nullptr);
    CloseHandle(CreateFileW((folder + L"\\graphs\\anime-sr\\ArtCNN_C4F16.onnx").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr)); SetEnvironmentVariableW(L"PMML_RUNTIME", folder.c_str());
    const pmpc::BridgeFns was = pmv::B.fns; static int none; pmpc::BridgeFns& b = pmv::B.fns;   // the filter has the core
    b.busy = [] { return 1; }; b.update = [](pm_pc*, const pm_pc_cfg*, char*, size_t) { return -1; }; b.output = [](pm_pc*, pm_pc_info*) { return -1; }; b.close = [](pm_pc*) {};
    b.measureOpen = [](const pm_pc_cfg*, void*, void*, char*, size_t) { return reinterpret_cast<pm_pc*>(&none); }; b.measurePush = [](pm_pc*, void*, unsigned, int64_t, int, char*, size_t) { stand::Never("a second look at the picture"); return -1; };
    stand::answer.method = PM_PC_HDR_OFF; stand::screenHdr = false; const stand::Source s{ W / 2, H / 2, true }; const stand::Yuv film = stand::Grey(std::vector<uint8_t>(size_t(s.w) * s.h, 60)); constexpr uint8_t kLight = 200; Flat big(kLight);
    const auto middle = [](const stand::Seen& x) { return int(x.px[size_t(H / 2) * W + W / 2] & 255); };
    for (const char* mode : { "anime", "auto" }) {
        stand::texts["pushmpc-d3d11-upscale"] = mode; stand::log.clear(); int plain = 0, enlarged = 0, again = 0, after = 0; pm_enlarged_wish asks = {};
        {
            stand::Film f(d.d3ddevice, W, H, s); CHECK(f.open, "%s: the output opens", mode); if (!f.open) break; plain = middle(f.Show(film)); asks = pmpc::WishOf(d.d3ddevice);
            f.with = [&](ID3D11Texture2D* t) { t->SetPrivateDataInterface(PM_ENLARGED_PICTURE, &big); }; enlarged = middle(f.Show(film)); again = middle(f.Again(film));
            f.Crop(4); const int cropped = middle(f.Show(film)); const bool part = !pmpc::WishOf(d.d3ddevice).width; f.Crop(0); const int whole = middle(f.Show(film));
            CHECK(!asks.width || (cropped == plain && part && whole == enlarged && pmpc::WishOf(d.d3ddevice).width), "%s: cropped, the window shows %d, asked for none %d; whole again %d", mode, cropped, part, whole);
            f.with = nullptr; after = middle(f.Show(film)); f.Close();
            CHECK(!pmpc::WishOf(d.d3ddevice).width, "%s: a closed output still asks", mode);
        }
        if (!std::strcmp(mode, "auto") && !asks.width) { std::printf("Auto's anime upscaler is not for this device's scaler or size: %s\n", stand::log.c_str()); continue; }
        std::printf("an enlarged picture, %s: asks for %ux%u, model %d; the window's light %d, with it %d, again %d, without it %d\n", mode, asks.width, asks.height, asks.model, plain, enlarged, again, after);
        CHECK(asks.width > s.w && asks.height > s.h && (asks.model >= 0) == !std::strcmp(mode, "anime"), "%s: it asks for %ux%u, model %d", mode, asks.width, asks.height, asks.model);
        CHECK(std::abs(enlarged - (kLight - 16) * 255 / 219) <= 2 && again == enlarged && std::abs(plain - (60 - 16) * 255 / 219) <= 2 && after == plain, "%s: the window shows %d, with the enlarged one %d, once more %d, without it %d", mode, plain, enlarged, again, after);
        d.d3dcontext->Flush();   // Direct3D lets go of a released texture then
        CHECK(big.refs == 1, "%s: %lu still hold the enlarged picture", mode, big.refs - 1);
    }
    {   // colours the driver refuses, twice in a row: each is a film of its own for the upscaler, which stays
        stand::texts["pushmpc-d3d11-upscale"] = "anime"; const stand::Source b{ W / 2, H / 2, true, false, true }; stand::Film f(d.d3ddevice, W, H, s); int its[3] = {}; f.Show(film); its[0] = int(pmpc::WishOf(d.d3ddevice).film);
        pm::ShadersKept::Forget(); pm::ShadersKept::Fail("ps_"); stand::log.clear();
        for (int i = 1; i < 3; ++i) { f.Next(b); f.Show(film); f.Show(film); its[i] = int(pmpc::WishOf(d.d3ddevice).film); }
        pm::ShadersKept::Fail(""); CHECK(stand::log.find("not switched") != std::string::npos && its[0] && its[1] > its[0] && its[2] > its[1], "films whose colours are refused: numbers %d, %d, %d; %s", its[0], its[1], its[2], stand::log.c_str());
    }
    { stand::texts["pushmpc-d3d11-upscale"] = "anime"; stand::Film f(d.d3ddevice, W / 4, H / 4, s); if (f.open) f.Show(film); CHECK(!pmpc::WishOf(d.d3ddevice).width, "a window smaller than the film asks for enlarged pictures"); }
    pmv::B.fns = was; stand::texts["pushmpc-d3d11-upscale"] = "auto"; SetEnvironmentVariableW(L"PMML_RUNTIME", nullptr);
}
// the graphics device is lost while a film plays: the output asks the film for its picture anew, once a card is there, and for nothing else: sound, subtitles, speed and pause
// go on. A film the user stopped is not started, one chosen in that moment gets its picture, and an output that loses its device again within a minute says so and leaves it
static void TestGone()
{
    stand::texts["pushmpc-d3d11-upscale"] = "linear"; const stand::Source s{ W / 2, H / 2, true }; const stand::Yuv film = stand::Grey(std::vector<uint8_t>(size_t(s.w) * s.h, 60)); stand::Playlist& l = stand::list;
    constexpr mtime_t kTurn = CLOCK_FREQ, kMinute = 61 * CLOCK_FREQ; std::unique_ptr<stand::Film> f;
    const auto opens = [&](const char* id, bool playlist) { f.reset(); stand::gone = false; stand::back = true; l.there = playlist; l.now = &l.films[0]; for (stand::Input& i : l.films) i = { .o = i.o, .item = &l.entries[&i - l.films] }; l.asked.clear(); stand::log.clear(); f = std::make_unique<stand::Film>(d.d3ddevice, W, H, s); CHECK(f->open, "%s: the output opens", id); if (f->open) f->Show(film); return f->open; };
    const auto turns = [&](int n) { for (int i = 0; i < n; ++i) { stand::ahead += kTurn; f->Show(film); } return l.asked; };
    const auto said = [](const char* what) { int n = 0; for (size_t at = 0; (at = stand::log.find(what, at)) != std::string::npos; ++at) ++n; return n; };
    const std::string kAnew = "film 0: picture anew;";
    if (opens("the device is lost", true)) {
        CHECK(turns(3).empty(), "a device that stays: asked \"%s\"", l.asked.c_str());
        l.now->paused = true; l.now->rate = 1.5f; l.now->sound = 2; l.now->subtitles = 5; stand::gone = true; stand::back = false; CHECK(turns(4).empty(), "no card yet: asked \"%s\"", l.asked.c_str());
        stand::back = true; const std::string one = turns(3); CHECK(one == kAnew + " time 90;" && said("starts anew") == 1 && said("the graphics device is gone") == 1, "asked \"%s\"; %s", one.c_str(), stand::log.c_str());
        std::printf("a lost graphics device: \"%s\"\n", one.c_str());
        l.now = &l.films[1]; l.now->at = 4 * CLOCK_FREQ; CHECK(turns(2) == one + "film 1: picture anew; time 4;", "another film chosen meanwhile: \"%s\"", l.asked.c_str());
        l.now->picture = -1; (void)turns(1); l.now->picture = 0;   // a film just chosen: its tracks are not known yet
        l.now->item = &l.entries[2]; CHECK(turns(1) == one + "film 1: picture anew; time 4;film 1: picture anew; time 4;", "another film whose input lies where the last one's did: \"%s\"", l.asked.c_str());
        const std::string two = l.asked; CHECK(turns(25) == two && said("did not start anew") == 1, "an output that stays: asked once, said once: \"%s\"; %s", l.asked.c_str(), stand::log.c_str());
        const int before = l.calls; f.reset(); Sleep(50); CHECK(l.calls == before, "the playlist is asked behind the output's end");
    }
    if (opens("lost again right behind it", true)) { stand::gone = true; CHECK(turns(8).empty() && said("for the second time") == 1, "a loss right behind the last: \"%s\"; %s", l.asked.c_str(), stand::log.c_str());
        l.now = &l.films[1]; CHECK(turns(2) == "film 1: picture anew; time 90;", "the next film behind that: \"%s\"", l.asked.c_str()); }
    stand::ahead += kMinute;
    if (opens("stopped by the user", true)) { stand::gone = true; stand::back = false; (void)turns(1); l.now = nullptr; stand::back = true; CHECK(turns(3).empty(), "a film the user stopped: \"%s\"", l.asked.c_str()); }
    stand::ahead += kMinute;
    if (opens("no seeking", true)) { l.now->seeks = false; stand::gone = true; CHECK(turns(3) == kAnew, "a film that cannot be sought: \"%s\"", l.asked.c_str()); }
    stand::ahead += kMinute;
    if (opens("sound with a visualisation", true)) { l.now->picture = -1; stand::gone = true; CHECK(turns(60).empty() && said("no picture track") == 1 && !said("did not start anew"), "sound with a visualisation: \"%s\"; %s", l.asked.c_str(), stand::log.c_str());
        l.now = &l.films[1]; CHECK(turns(3) == "film 1: picture anew; time 90;", "the next film behind it: \"%s\"", l.asked.c_str()); }
    stand::ahead += kMinute;
    if (opens("no card comes back", true)) { stand::gone = true; stand::back = false; CHECK(turns(25).empty() && turns(8).starts_with(kAnew), "no card for half a minute: \"%s\"", l.asked.c_str()); }
    stand::ahead += kMinute;
    if (opens("a program without a playlist", false)) { stand::gone = true; CHECK(turns(8).empty() && said("the program that plays the film has to open it again") == 1, "no playlist: \"%s\"; %s", l.asked.c_str(), stand::log.c_str()); }
    f.reset(); stand::gone = false; l.there = false; stand::texts["pushmpc-d3d11-upscale"] = "auto";
}
int main(int argc, char** argv)
{
    if (!Device(argc, argv)) return 1;
    every = argc > 1 && !std::strcmp(argv[1], "switch");
    TestNext();
    if (!every) { TestLater(); TestKept(); TestFails(); TestEnlarged(); TestGone(); }
    std::printf(fails ? "pm_next_test: %d FAILED\n" : "pm_next_test: passed\n", fails);
    return fails ? 1 : 0;
}
