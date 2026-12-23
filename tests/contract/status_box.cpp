// Module "status_box": the status text in every player: the latch and the rows (logic/status/status_now.h), when the box shows and its two parts
// (status_box.h), the worker that paints it (platform/os/status_box.h), and that its settings open no engine again. Times are handed in; only the
// worker's row runs on the clock, and waits for what it looks at.
#include "logic_test.h"
#include "logic/status/live.h"
#include "platform/core/core_notes.h"
#include "platform/os/status_box.h"
#include "platform/store/settings_watch.h"

using namespace pm;
namespace {
std::string Said(const live::StatusNow& s, OsdDetail d, double ms)
{
    std::string t = stored::Bytes(OsdPlainText(s.Lines(d, ms))); for (char& c : t) if (c == '\n') c = '|';
    return t;
}
live::Facts Film(int mult, int level = 4)
{
    live::Facts f; f.gpu.family = kRtx50; f.w = 1920; f.h = 1080; f.outW = 3840; f.outH = 2160; f.fps = 24; f.outFps = 24.0 * mult;
    f.st.fg = mult > 1; f.st.fgMethod = FgMethod::Dlssg; f.st.multiplier = mult; f.st.sr = true; f.st.srMethod = Upscaler::Rtx; f.st.srLevel = level;
    return f;
}
live::Facts All(int mult)   // everything MPC-HC's route knows
{
    live::Facts f = Film(mult); f.ver.pushmpc = L"1.0.0"; f.measuredFps = 71.9; f.gpuMs = 9.4; f.now.emplace(); f.counts = live::Counts{};
    f.pic.cadence = L"24p"; f.pic.format = L"P010"; f.pic.picture = L"drawn animation"; f.outside.refreshHz = 144; f.outside.decoding = L"D3D11";
    f.stats.emplace(); f.stats->intervalsMs = { 13.0, 14.0, 15.0 }; f.stats->queue = 3;
    return f;
}
#define ROW(ok, name, got) CHECK_MSG(ok, "status_box: %s: %s", name, std::string(got).c_str())
}

LOGIC_MODULE(status_box)
{
    {   // one change line from one latch
        live::StatusNow s; const auto none = OsdWhy::None;
        const bool open = s.Take(Film(3), none, {}, 1000), same = s.Take(Film(3), none, {}, 1500);
        const bool first = s.Take(Film(2), OsdWhy::GpuOver, {}, 9000), second = s.Take(Film(2, 3), none, {}, 10000);
        const std::string t = Said(s, OsdDetail::Basic, 10500);
        ROW(!open && !same && first && second && t.find("3x") != t.npos && t.find("level 4") != t.npos && t.find("level 3") != t.npos && t.find("the GPU could not keep up") != t.npos,
            "two steps inside the window are one line from the state before the first, with its reason", t);
        ROW(Said(s, OsdDetail::Basic, 12999) == t && Said(s, OsdDetail::Basic, 13000).find('|') == t.npos && s.Next(10500) == 13000, "the line goes after its time", Said(s, OsdDetail::Basic, 13000));
        s.Take(Film(2, 3), OsdWhy::Setting, {}, 20000); s.Take(Film(4, 3), none, {}, 35000);
        ROW(stored::Bytes(OsdPlainText({ s.Change() })).find(stored::Bytes(OsdWhyText(OsdWhy::Setting))) == t.npos, "a reason waits fifteen seconds for its change, not longer", stored::Bytes(OsdPlainText({ s.Change() })));
        live::Facts down = Film(4, 3); down.st.fgLevel = 1; down.foreign = true; s.Take(down, none, {}, 40000);
        ROW(stored::Bytes(OsdPlainText({ s.Change() })).find(stored::Bytes(OsdWhyText(OsdWhy::GpuShared))) != t.npos, "a step down names its reason itself", stored::Bytes(OsdPlainText({ s.Change() })));
    }
    {   // a quick graph before the real one, and a graph without a picture: no change, but Brief starts over for the real one
        live::StatusNow s; live::Facts quick = Film(2); quick.passing = true; live::Facts opened = Film(3); opened.settled = false;
        const bool a = s.Take(quick, OsdWhy::None, {}, 0), b = s.Take(opened, OsdWhy::None, {}, 10), c = s.Take(Film(3), OsdWhy::None, {}, 20);
        ROW(!a && !b && c && s.Changes() == 0, "the graph after a quick one is news, no change", std::to_string(s.Changes()));
    }
    {   // the rows of a route that knows everything, as the filter wrote them before
        live::StatusNow s; s.Take(All(3), OsdWhy::None, {}, 0); live::Facts f = All(3); f.counts->late = 2; s.Take(f, OsdWhy::None, {}, 6000);
        const std::string basic0 = Said(s, OsdDetail::Basic, 0), basic = Said(s, OsdDetail::Basic, 6000), full = Said(s, OsdDetail::Detailed, 6000), stats = Said(s, OsdDetail::Stats, 6000);
        const std::string head = "\u25CF 3x DLSS Frame Generation   RTX Video Super Resolution level 4   24 \u2192 71.9 fps", ver = "Versions: PushMPC 1.0.0";
        const std::string body = "|Video: 1920\u00D71080 24.000 fps \u2192 3840\u00D72160 \u00B7 P010 \u00B7 D3D11|PushMPC GPU: 9.4 of 41.7 ms per source frame \u00B7 measured on this PC|Auto now: steady, nothing to check|Picture: drawn animation|Display: 144 Hz|" + ver;
        ROW(basic0 == head + "|" + ver && basic == head, "Basic: the headline, the versions for the first five seconds", basic0 + " // " + basic);
        ROW(full == head + body + "|Frames: since open: ! 2 late, 0 generated + 0 real dropped", "Detailed: every row, the late pictures counted from the video's start", full);
        ROW(stats == head + body + "|Delivery: interval, last 2 s: min 13.00 avg 14.00 max 15.00 ms \u00B7 queue 3|Frames: since open: ! 2 late, 0 generated + 0 real dropped", "Stats: the figures after them", stats);
    }
    {   // a route without facts leaves the rows out
        live::StatusNow s; live::Facts f = live::EngineFacts("portable-vulkan", 1280, 720, 1280, 720, 25, 2); s.Take(f, OsdWhy::None, {}, 0);
        const std::string t = Said(s, OsdDetail::Stats, 0);
        ROW(t == "\u25CF 2x GPU engine (Vulkan)   25 \u2192 50 fps|Video: 1280\u00D7720 25.000 fps \u2192 1280\u00D7720", "an engine that knows little says little", t);
        live::StatusNow q; q.Take(live::EngineFacts("portable-cpu", 640, 360, 0, 0, 0, 1), OsdWhy::None, {}, 0);
        ROW(Said(q, OsdDetail::Stats, 0) == "\u25CF CPU engine|Video: 640\u00D7360", "no rate and no output size known: neither is said", Said(q, OsdDetail::Stats, 0));
        f.off = L"this video is interlaced"; s.Take(f, OsdWhy::None, {}, 1); const std::string why = Said(s, OsdDetail::Stats, 1); f.offByChoice = true; s.Take(f, OsdWhy::None, {}, 2);
        ROW(why == "! PushMPC off: this video is interlaced" && Said(s, OsdDetail::Stats, 2) == "\u25CF PushMPC off", "off: the reason, unless the user wants it so", why + " // " + Said(s, OsdDetail::Stats, 2));
    }
    {   // when it shows
        const auto at = [](bool on, bool always, double news, double ms) { const StatusWhen w = StatusWhenOf({ on, always }, news, ms); return w.show ? w.share : 0.0f; };
        ROW(at(false, true, 0, 1) == 0, "Off shows nothing", "");
        ROW(at(true, false, 100, 100) == 1 && at(true, false, 100, 3099) == 1 && at(true, false, 100, 3100) == 0 && StatusWhenOf({ true, false }, 100, 200).next == 3100, "Brief ends after three seconds", "");
        ROW(at(true, true, 0, 9999) == 1 && at(true, true, 0, 10000) == kStatusRest && at(true, true, 20000, 20001) == 1, "Always rests at 40 % until there is news", std::to_string(at(true, true, 0, 10000)));
    }
    const OsdLetters ls = OsdLettersFrom(kOsdLetterTable);
    {   // two parts: each painted when it changed, the graphs at most once a second
        live::StatusNow s; s.Take(All(3), OsdWhy::None, {}, 0);
        OsdGraphLive<> g; int64_t t = 0;
        const auto feed = [&](int n) { for (int i = 0; i < n; ++i) { OsdFrameSample x; t += i % 37 ? 138889 : 400000; x.qpc = x.presentQpc = t; x.targetUs = 13889; x.kind = i % 3 ? kOsdFrGen : kOsdFrReal; g.Feed(x, 1e7, true); } };
        feed(600);
        const OsdLook look{ true, true, true, false }; const StatusAsk ask{ 1920, 1080 }; StatusPainter p;
        const auto paint = [&](double ms, float share = 1.0f) { return p.Paint(s.Lines(OsdDetail::Stats, ms), look, ask, ls, &g, t, share); };
        const StatusPicture a = paint(6000), b = paint(6100);
        ROW(a.text && a.graphs && b.text == a.text && b.graphs == a.graphs && a.text->canvas.y + a.text->canvas.h == a.graphs->canvas.y && a.text->canvas.x == a.graphs->canvas.x && a.text->canvas.w == a.graphs->canvas.w,
            "the parts stand one under the other and stay while nothing changes", "");
        feed(36); const StatusPicture c = paint(6600); feed(40); const StatusPicture d = paint(7100);
        ROW(c.graphs == a.graphs && d.text == a.text && d.graphs != a.graphs && d.graphs->serial > a.graphs->serial, "new pictures: the graphs alone, after a second", "");
        s.Take(Film(2), OsdWhy::None, {}, 8000); const StatusPicture e = paint(8000), r = paint(8000, kStatusRest);
        size_t off = 0; for (size_t i = 0; i < e.text->canvas.bgra.size(); ++i) off += std::abs(int(r.text->canvas.bgra[i]) - int(std::lround(e.text->canvas.bgra[i] * 0.4))) > 1;
        ROW(e.text != d.text && r.text != e.text && off == 0 && r.graphs != e.graphs, "a word: the text; at rest both, at 40 % of every byte", std::to_string(off));
        OsdStackSnap snap; const OsdStackSnap* data = nullptr; OsdWidthLatch latch; const auto lines = FitOsdLines(s.Lines(OsdDetail::Stats, 8000), [&](wchar_t ch) { return double(ls.glyph[OsdGlyphIndex(ch)][1] * OsdScale(1080, float(ls.cellH))); }, OsdMaxAdvance(1920, 1080, float(ls.cellH)), kOsdLines);
        StatusPainter fresh; const StatusPicture two = fresh.Paint(s.Lines(OsdDetail::Stats, 8000), look, ask, ls, &g, t, 1.0f);
        const OsdLayout lo = OsdStackedLayout(lines, ls.glyph, float(ls.cellH), 1920, 1080, false, g, t, 1e7, &latch, snap, data);
        OsdCanvas whole; OsdPaint(whole, lo, { data->g1.geom, data->g2.geom, data->t3 }, ls, OsdInk::Srgb, 1920, 1080);
        std::vector<uint8_t> both = two.text->canvas.bgra; both.insert(both.end(), two.graphs->canvas.bgra.begin(), two.graphs->canvas.bgra.end());
        ROW(both == whole.bgra, "the two parts are the whole box", std::to_string(both.size()) + " of " + std::to_string(whole.bgra.size()) + " bytes");
        ROW(!p.Paint({}, look, ask, ls, &g, t, 1.0f).text, "no lines: no picture", "");
        StatusPainter quick({ kOsdStackThrottleMs, false }); const auto fast = [&](double ms) { return quick.Paint(s.Lines(OsdDetail::Stats, 8000), look, ask, ls, &g, t + int64_t(ms * 1e4), 1.0f).graphs; };
        const auto q0 = fast(0), q1 = fast(50), q2 = fast(110);
        ROW(q0 && q1 == q0 && q2 != q0 && two.text->under.bare == OsdUnderOf(OsdInk::Srgb).bare && r.text->under.share == kStatusRest, "a route's own pace: the graphs ten times a second; a part says what the film keeps under it", "");
        // a player that takes the pictures of a source frame at once: the 90 s line alone, and the whole again when they come one by one
        const auto pairs = [&](int n, int64_t soon) { for (int i = 0; i < n; ++i) { OsdFrameSample x; t += i & 1 ? soon : 416667 - soon; x.qpc = x.presentQpc = t; x.targetUs = 20833; x.kind = i & 1 ? kOsdFrGen : kOsdFrReal; g.Feed(x, 1e7, true); } };
        float wide = 0;
        const auto tall = [&] { StatusPainter q; auto one = s.Lines(OsdDetail::Stats, 8000); one.resize(1); one[0].resize(1); const StatusPicture now = q.Paint(one, look, ask, ls, &g, t, 1.0f); wide = now.graphs ? float(now.graphs->canvas.w) : 0.0f; return now.graphs ? now.graphs->canvas.h : 0; };
        const int all = tall(); pairs(400, 900); const int line = tall(); const bool room = wide >= OsdStatsMinW({}, ls.glyph, float(ls.cellH), 1920, 1080); pairs(400, 208333); const int back = tall();
        ROW(all == back && line > 0 && std::abs(all - line - int(OsdGraphStackH(1080) - OsdGraphStackH(1080, false))) <= 1 && room, "bursts: the 90 s line alone, in a box as wide as before", std::to_string(room) + " " + std::to_string(all) + " " + std::to_string(line) + " " + std::to_string(back));
    }
    {   // the worker: nothing of it while Off; then the box, its paintings' time with the host's account, and gone with Stop
        auto notes = std::make_shared<CoreNotes>(); std::atomic<int> painted{ 0 }, given{ 0 };
        StatusBox box; Settings s{}; s.osd = OsdMode::Off; s.osdDetail = OsdDetail::Stats;
        box.Cost([&, notes](double ms) { ++painted; notes->Work(measure::element::StatusText, ms); }); box.Given([&](const StatusBox::Picture&) { ++given; return true; });
        live::StatusNow now; now.Take(Film(3), OsdWhy::None, {}, MonoMs());
        const auto until = [&](auto&& ok) { for (int i = 0; i < 1500 && !ok(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10)); return ok(); };   // a bound for a busy machine, not a judgement
        box.Look(s); box.Told(now, false); const bool off = !box.Get(1920, 1080, OsdInk::Srgb); std::this_thread::sleep_for(std::chrono::milliseconds(300));
        ROW(off && !box.Get(1920, 1080, OsdInk::Srgb) && painted == 0, "Off makes nothing", std::to_string(painted));
        s.osd = OsdMode::Always; s.osdDetail = OsdDetail::Basic; box.Look(s); StatusBox::Picture p;
        const bool on = until([&] { return (p = box.Get(1920, 1080, OsdInk::Srgb)) != nullptr && given > 0; });
        ROW(on && p->text && !p->graphs && given == 1 && painted == 1, "on: the box comes from its own thread, told once, handed over once", std::to_string(painted) + " " + std::to_string(given));
        std::this_thread::sleep_for(std::chrono::milliseconds(300)); box.Told(now, false); std::this_thread::sleep_for(std::chrono::milliseconds(300));
        ROW(box.Get(1920, 1080, OsdInk::Srgb) == p && painted == 1, "the same facts again paint nothing", std::to_string(painted));
        ROW(until([&] { const auto q = box.Get(3840, 2160, OsdInk::Pq); return q && q->text->canvas.h > p->text->canvas.h; }), "another output: another box", "");
        static std::string told; told.clear(); PushCoreApi api{}; int core = 0;
        api.accountNote = [](PushCore*, const PushCoreAccountNote* x, uint32_t, uint32_t n) { for (uint32_t i = 0; i < n; ++i) told += std::to_string(x[i].element) + (x[i].to100ns > x[i].from100ns ? "+ " : "- "); return 0; };
        notes->Give(api, reinterpret_cast<PushCore*>(&core)); const std::string one = std::to_string(int(measure::element::StatusText)) + "+ ";
        ROW(told == one + one, "each painting's time goes to the account as the status text's", told);
        box.Stop(); const int was = painted; std::this_thread::sleep_for(std::chrono::milliseconds(150)); ROW(painted == was, "Stop ends it", "");
        ROW(until([&] { return box.Get(1920, 1080, OsdInk::Srgb) != nullptr; }), "and asking again begins again", "");
    }
    {   // Brief counts from the first picture that is there, not from its painting's start: a busy PC takes nothing of it
        std::atomic<double> shown{ 0 }, gone{ 0 }; std::atomic<int> painted{ 0 };
        StatusBox box; Settings s{}; s.osd = OsdMode::Brief; s.osdDetail = OsdDetail::Basic; box.Look(s);
        box.Cost([&](double) { if (!painted++) std::this_thread::sleep_for(std::chrono::milliseconds(1000)); });   // as slow as that
        box.Given([&](const StatusBox::Picture& p) { (p ? shown : gone) = MonoMs(); return true; });
        live::StatusNow now; now.Take(Film(3), OsdWhy::None, {}, MonoMs()); box.Told(now, true);
        for (int i = 0; i < 3000 && gone == 0; ++i) { box.Get(1920, 1080, OsdInk::Srgb); std::this_thread::sleep_for(std::chrono::milliseconds(10)); }
        ROW(shown > 0 && gone - shown >= kStatusBriefMs, "a slow first painting takes nothing of Brief", std::to_string(int(gone - shown)) + " ms shown");
    }
    {   // who could not take the box gets it again, and Brief counts from the one that was taken
        std::atomic<double> taken{ 0 }, gone{ 0 }; std::atomic<int> refused{ 0 };
        StatusBox box; Settings s{}; s.osd = OsdMode::Brief; s.osdDetail = OsdDetail::Basic; box.Look(s);
        box.Given([&](const StatusBox::Picture& p) { if (p && refused < 5) { ++refused; return false; } (p ? taken : gone) = MonoMs(); return true; });
        live::StatusNow now; now.Take(Film(3), OsdWhy::None, {}, MonoMs()); box.Told(now, true);
        for (int i = 0; i < 3000 && gone == 0; ++i) { box.Get(1920, 1080, OsdInk::Srgb); std::this_thread::sleep_for(std::chrono::milliseconds(10)); }
        ROW(refused == 5 && taken > 0 && gone - taken >= kStatusBriefMs, "a box that could not be taken comes again", std::to_string(refused) + " refused, " + std::to_string(taken > 0 ? int(gone - taken) : 0) + " ms shown");
    }
    {   // a seek ends the painter during the first painting: nothing was shown, so Brief has not begun
        std::atomic<double> shown{ 0 }, gone{ 0 }; std::atomic<bool> paints{ false }, stops{ false };
        StatusBox box; Settings s{}; s.osd = OsdMode::Brief; s.osdDetail = OsdDetail::Basic; box.Look(s);
        box.Cost([&](double) { if (!paints.exchange(true)) { while (!stops) std::this_thread::sleep_for(std::chrono::milliseconds(1)); std::this_thread::sleep_for(std::chrono::milliseconds(1000)); } });
        box.Given([&](const StatusBox::Picture& p) { (p ? shown : gone) = MonoMs(); return true; });
        live::StatusNow now; now.Take(Film(3), OsdWhy::None, {}, MonoMs()); box.Told(now, true);
        for (int i = 0; i < 3000 && !paints; ++i) { box.Get(1920, 1080, OsdInk::Srgb); std::this_thread::sleep_for(std::chrono::milliseconds(10)); }
        stops = true; box.Stop(); const bool nothing = shown == 0;
        for (int i = 0; i < 3000 && gone == 0; ++i) { box.Get(1920, 1080, OsdInk::Srgb); std::this_thread::sleep_for(std::chrono::milliseconds(10)); }
        ROW(nothing && shown > 0 && gone - shown >= kStatusBriefMs, "a painting that a seek ended takes nothing of Brief", std::to_string(int(gone - shown)) + " ms shown");
    }
    {   // the end of the box that could not be taken is told again, though the film is paused and nobody asks
        std::atomic<int> refused{ 0 }; std::atomic<bool> shown{ false }, gone{ false };
        StatusBox box; Settings s{}; s.osd = OsdMode::Brief; s.osdDetail = OsdDetail::Basic; box.Look(s);
        box.Given([&](const StatusBox::Picture& p) { if (p) shown = true; else if (refused < 3) { ++refused; return false; } else gone = true; return true; });
        live::StatusNow now; now.Take(Film(3), OsdWhy::None, {}, MonoMs()); box.Told(now, true);
        for (int i = 0; i < 3000 && !shown; ++i) { box.Get(1920, 1080, OsdInk::Srgb); std::this_thread::sleep_for(std::chrono::milliseconds(10)); }
        for (int i = 0; i < 1500 && !gone; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        ROW(shown && refused == 3 && gone, "the box's end is told until it is taken, also in a pause", std::to_string(refused) + " refused");
    }
    {   // its settings are no engine's: told, but nothing opens again
        SettingsWatch w, v; Settings s = w.Last(); s.osd = OsdMode::Always; s.osdDetail = OsdDetail::Stats; s.osdCorner = OsdCorner::TopRight; Settings t = s; t.smoother = t.smoother == 3 ? 2 : 3;
        const bool status = w.Look([&] { return s; }), other = v.Look([&] { return t; });
        ROW(!status && w.Last().osd == OsdMode::Always && other, "a change of the status rows opens nothing again, another one does", std::to_string(status) + std::to_string(other));
        int takes = 0; for (int r = 0; r < kRouteCount; ++r) for (const int row : { settings::kRow_osd, settings::kRow_osdDetail, settings::kRow_osdCorner }) takes += int(settings::kTable[row].routes >> r & 1u);
        ROW(takes == 3 * kRouteCount, "every player's route takes them", std::to_string(takes));
    }
}
