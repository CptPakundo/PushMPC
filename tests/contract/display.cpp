// Module "display": contract check of the pure display model (logic/display/identity.h) over synthetic display lists:
// no OS calls. Four tables (lists -> kind/identity/features/rate; window -> screen; before/after -> events; when to ask
// again); one row per situation; then the one reader (platform/display/reader.h) over a driver that does not answer until
// told to. Generic names only ("ScreenA", maker "AAA").
#include "logic_test.h"
#include "../../logic/display/ask.h"
#include "../../logic/display/film_screen.h"
#include "../../logic/display/identity.h"
#include <cstring>
#include <functional>
#ifdef _WIN32
#include "../../platform/display/reader.h"
#include <future>
#endif

using namespace pm::display;

namespace {
constexpr int64_t kW = 1920, kH = 1080;                        // one synthetic screen's desktop size
constexpr uint32_t kHz60 = 60, kHz120 = 120, kHz144 = 144, kHz240 = 240;
constexpr double kPeak = 1000;                                 // any reported peak
DisplayFacts S(const std::string& session, const std::string& name, uint32_t serial, int64_t col, uint32_t hz,
               Transport t = Transport::Dp, const std::function<void(DisplayFacts&)>& mod = {})
{
    DisplayFacts f;
    f.session = session; f.attachment = "port-" + session; f.transport = t;
    if (!name.empty()) { f.edidValid = true; f.edid = {"AAA", name, "", serial, 0}; }
    f.desktop = {col * kW, 0, (col + 1) * kW, kH}; f.refresh = {hz, 1};
    if (mod) mod(f);
    return f;
}
const std::vector<DisplayFacts> kThree = {S("1", "ScreenA", 1, 0, kHz60), S("2", "ScreenB", 1, 1, kHz144), S("3", "ScreenC", 1, 2, kHz240)};
auto Clone(bool src) { return [src](DisplayFacts& f) { f.mirrorGroup = "g"; f.syncSource = src; f.desktop = {0, 0, kW, kH}; }; }
}  // namespace

// what a player says of its screen, film by film: a step is "open <film> <said> <kept>", "say <said>" or "late"; said: 1, 0, ? (cannot tell), - (nothing). What Auto and the user's own On then go by
LOGIC_MODULE(film_screen)
{
    const auto of = [](char c) { return ScreenSaid{ c == '1' ? 1 : c == '0' ? 0 : -1 }; };
    const struct { const char *id, *steps, *goes, *own; } rows[] = {
        { "the first film goes by what was said last time", "o7-1", "1", "1" }, { "... and what is said with it wins", "o701", "0", "0" }, { "nothing is known", "o7--", "?", "?" }, { "the player cannot tell now", "o7?1", "?", "?" },
        { "HDR goes in the film and stays away, a seek too", "o7-1 s0 s1 o711 o7-1", "10000", "10000" }, { "the next film has it again", "o7-1 s0 o8-1", "101", "101" }, { "it comes on in the film: from the next one", "o7-0 s1 o7-0 o8-1", "0001", "0001" },
        { "a late film: none by Auto, a seek too; the user's On has it", "o7-1 l o711 o8-1", "1001", "1111" }, { "nobody can tell for a while: the film stays as it is", "o7-1 s?", "11", "11" }, { "films without a number", "o-10 s0 o-1-", "101", "101" } };
    for (const auto& r : rows) {
        FilmScreen f; std::string goes, own; ScreenSaid now;
        for (const char* s = r.steps; *s; s += std::strcspn(s, " "), s += *s == ' ') {
            if (*s == 'o') now = f.Opens(s[1] == '-' ? "" : std::string(1, s[1]), s[2] == '-' ? std::nullopt : std::optional(of(s[2])), of(s[3]));
            else if (*s == 'l') f.Late();
            else if (f.Says(of(s[1]))) now = { 0 };
            own += now.hdr < 0 ? '?' : char('0' + now.hdr); goes += f.IsLate() ? '0' : own.back();
        }
        CHECK_MSG(goes == r.goes && own == r.own, "%s: '%s', by the user's On '%s'", r.id, goes.c_str(), own.c_str());
    }
    CHECK(SaidOf(1, 203).peak == 0 && SaidOf(1, 204).peak == 204 && SaidOf(0, 800).peak == 0 && ReadSaid(SaidText({ 1, 800 })) == (ScreenSaid{ 1, 800 }) && !ReadSaid("").Known() && !ReadSaid(SaidText({})).Known());
}

LOGIC_MODULE(display)
{
    // kinds P/V/R/U; ids U(nique)/A(mbiguous)/N(one); keys: same letter = same key, '-' = no key; y/n per display for
    // HDR pin / peak; rate: the presentation rate, -1 = not known.
    struct Row { const char* label; std::vector<DisplayFacts> live; const char *kinds, *ids, *keys, *pin, *peak; std::vector<int> rate;
                 std::vector<std::vector<ScreenId>> alias = {}; };
    const auto noPort = [](DisplayFacts& f) { f.attachment.clear(); };
    const auto peak = [](DisplayFacts& f) { f.osPeak = kPeak; };
    const Row rows[] = {
        {"no displays", {}, "", "", "", "", "", {}},
        {"one screen", {S("1", "ScreenA", 1, 0, kHz60, Transport::Hdmi, peak)}, "P", "U", "a", "y", "y", {kHz60}},
        {"three extended", kThree, "PPP", "UUU", "abc", "yyy", "nnn", {kHz60, kHz144, kHz240}},
        {"two identical models, same serial", {S("1", "ScreenA", 0, 0, kHz60), S("2", "ScreenA", 0, 1, kHz60)}, "PP", "AA", "ab", "yy", "nn", {kHz60, kHz60}},
        {"two identical models, connection unknown", {S("1", "ScreenA", 0, 0, kHz60, Transport::Dp, noPort), S("2", "ScreenA", 0, 1, kHz60, Transport::Dp, noPort)}, "PP", "NN", "--", "nn", "nn", {kHz60, kHz60}},
        {"two live members of one alias set", {kThree[0], kThree[1]}, "PP", "AA", "ab", "yy", "nn", {kHz60, kHz144}, {{kThree[0].edid, kThree[1].edid}}},
        {"USB dock with a real sink", {S("1", "ScreenA", 1, 0, kHz60, Transport::IndirectWired)}, "P", "U", "a", "y", "n", {kHz60}},
        {"two virtual screens, canned EDID", {S("1", "ScreenV", 0, 0, kHz60, Transport::IndirectVirtual, peak), S("2", "ScreenV", 0, 1, kHz60, Transport::IndirectVirtual)}, "VV", "AA", "ab", "nn", "nn", {kHz60, kHz60}},
        {"wireless, no EDID", {S("1", "", 0, 0, kHz60, Transport::Wireless)}, "V", "N", "-", "n", "n", {kHz60}},
        {"no EDID, transport unknown", {S("1", "", 0, 0, 0, Transport::Unknown)}, "U", "N", "-", "n", "n", {-1}},
        {"remote session", {S("1", "ScreenA", 1, 0, kHz60, Transport::Dp, [](DisplayFacts& f) { f.remoteSession = true; })}, "R", "U", "a", "n", "n", {kHz60}},
        {"clone, sync source known", {S("1", "ScreenA", 1, 0, kHz240, Transport::Dp, Clone(true)), S("2", "ScreenB", 1, 0, kHz60, Transport::Hdmi, Clone(false))}, "PP", "UU", "ab", "nn", "nn", {kHz240, kHz240}},
        {"clone, sync source unknown", {S("1", "ScreenA", 1, 0, kHz240, Transport::Dp, Clone(false)), S("2", "ScreenB", 1, 0, kHz60, Transport::Hdmi, Clone(false))}, "PP", "UU", "ab", "nn", "nn", {-1, -1}},
    };
    const char kindCh[] = {'P', 'V', 'R', 'U'}, idCh[] = {'U', 'A', 'N'};
    for (const Row& r : rows) {
        const auto d = Resolve(r.live, r.alias);
        std::string kinds, ids, keys, pin, pk;
        std::vector<std::string> seen; std::vector<int> rate;
        for (size_t i = 0; i < d.size(); ++i) {
            kinds += kindCh[int(d[i].kind)]; ids += idCh[int(d[i].id)];
            size_t k = 0; while (k < seen.size() && seen[k] != d[i].key) ++k;
            if (k == seen.size()) seen.push_back(d[i].key);
            keys += d[i].key.empty() ? '-' : char('a' + k);
            pin += Eligible(Feature::HdrPin, d[i]) ? 'y' : 'n';
            pk += Eligible(Feature::Peak, d[i]) ? 'y' : 'n';
            const auto pr = PresentRate(i, r.live);
            rate.push_back(pr ? int(pr->num / pr->den) : -1);
        }
        CHECK_EQ(r.label + std::string(": ") + kinds + " " + ids + " " + keys + " " + pin + " " + pk,
                 r.label + std::string(": ") + r.kinds + " " + r.ids + " " + r.keys + " " + r.pin + " " + r.peak);
        CHECK(rate == r.rate);
    }
    // identity over time: the same screen on another connector with another product code is one screen; a stored alias
    // set (TV inputs, receiver) makes its members one screen
    const auto later = S("9", "ScreenA", 1, 0, kHz60, Transport::Hdmi, [](DisplayFacts& f) { f.edid.product = 1; });
    CHECK_EQ(Resolve({later})[0].key, Resolve({kThree[0]})[0].key);
    CHECK_EQ(Resolve({kThree[1]}, {{kThree[0].edid, kThree[1].edid}})[0].key, Resolve({kThree[0]})[0].key);

#ifdef _WIN32
    // the rate the Windows reader takes: the path's own, of several screens showing one picture the first listed; not read: none (-1)
    const auto path = [](UINT32 source, UINT32 hz) { DISPLAYCONFIG_PATH_INFO p{}; p.sourceInfo.id = source; p.targetInfo.refreshRate = { hz, hz ? 1u : 0u }; return p; };
    const std::vector<DISPLAYCONFIG_PATH_INFO> paths = { path(0, kHz240), path(1, kHz144), path(0, kHz60), path(2, 0) };
    std::string hz; for (size_t i = 0; i < paths.size(); ++i) { const auto r = pm::RateOf(paths, i); hz += std::to_string(r ? int(r->num / r->den) : -1) + " "; }
    CHECK_EQ(hz, std::string("240 144 240 -1 "));
#endif

    // window -> screen over the three extended screens (screen 0 | 1 | 2 side by side); -1 = not known
    struct Win { const char* label; std::optional<Rect> w; const std::vector<DisplayFacts>* live; int want; };
    const std::vector<DisplayFacts> none;
    const std::vector<DisplayFacts> clone = {S("1", "ScreenA", 1, 0, kHz60, Transport::Hdmi, Clone(false)), S("2", "ScreenB", 1, 0, kHz240, Transport::Dp, Clone(true))};
    const std::vector<DisplayFacts> cloneNoSrc = {clone[0], S("2", "ScreenB", 1, 0, kHz240, Transport::Dp, Clone(false))};
    const std::vector<DisplayFacts> stacked = {S("1", "ScreenA", 1, 0, kHz60), S("2", "ScreenB", 1, 0, kHz240)};   // both at 0,0, no clone
    const int64_t kWin = 1000, kMost = 600, kHalf = kWin / 2;  // a 1000-wide window, 60/40 and 50/50 splits
    const Win wins[] = {
        {"inside screen 0", Rect{0, 0, kWin, kWin}, &kThree, 0},
        {"spanning 60/40", Rect{kW - kMost, 0, kW - kMost + kWin, kWin}, &kThree, 0},
        {"spanning 40/60 (moved)", Rect{kW - (kWin - kMost), 0, kW + kMost, kWin}, &kThree, 1},
        {"equal halves: centre's screen", Rect{kW - kHalf, 0, kW + kHalf, kWin}, &kThree, 1},
        {"off every screen", Rect{-kWin, -kWin, -kHalf, -kHalf}, &kThree, -1},
        {"window unknown", std::nullopt, &kThree, -1},
        {"no displays", Rect{0, 0, kWin, kWin}, &none, -1},
        {"clone group: its sync source", Rect{0, 0, kWin, kWin}, &clone, 1},
        {"clone group, source unknown", Rect{0, 0, kWin, kWin}, &cloneNoSrc, -1},
        {"overlapping screens, no clone: layout not known", Rect{0, 0, kWin, kWin}, &stacked, -1},
    };
    for (const Win& w : wins) {
        const auto s = ScreenOf(w.w, *w.live);
        CHECK_EQ(w.label + std::string(" ") + std::to_string(s ? int(*s) : -1), w.label + std::string(" ") + std::to_string(w.want));
        const auto r = w.want < 0 ? std::nullopt : PresentRate(size_t(w.want), *w.live);
        CHECK(RateAt(w.w, *w.live) == (r ? double(r->num) / r->den : 0.0));   // the rate of that screen, or not known
    }

    // before/after -> events (A added, R removed, M mode, H HDR, V player moved), the session handle after each letter
    struct Ch { const char* label; std::function<void(std::vector<DisplayFacts>&)> edit; const char *pBefore, *pAfter, *want; };
    const Ch chs[] = {
        {"no change", [](auto&) {}, "1", "1", ""},
        {"unplug", [](auto& l) { l.erase(l.begin() + 1); }, "1", "1", "R2"},
        {"hot-plug", [](auto& l) { l.push_back(S("4", "ScreenD", 1, 3, kHz60)); }, "1", "1", "A4"},
        {"mode change", [](auto& l) { l[0].refresh = {kHz120, 1}; }, "1", "1", "M1"},
        {"HDR toggle", [](auto& l) { l[2].hdrOn = true; }, "1", "1", "H3"},
        {"player moved", [](auto&) {}, "1", "2", "V2"},
    };
    for (const Ch& c : chs) {
        auto after = kThree; c.edit(after);
        std::string got;
        for (const Event& e : Diff(kThree, after, c.pBefore, c.pAfter)) got += "ARMHV"[int(e.what)] + e.session;
        CHECK_EQ(c.label + std::string(" ") + got, c.label + std::string(" ") + c.want);
    }

    // last question and the facts then, now -> why the display is asked again (- nothing, F first, A asked about something else, S screen changed, T timer)
    const Question q0{ 1, 1, pm::VrrMode::Auto, true };
    struct Ask { const char* label; std::function<void(Question&, pm::Display&, int64_t&)> edit; char want; };
    const Ask asks[] = {
        {"nothing moved", [](auto&, auto&, auto&) {}, '-'},
        {"a second old", [](auto&, auto&, auto& ms) { ms = kAskEveryMs; }, 'T'},
        {"same model, same mode, other screen", [](auto& q, auto&, auto&) { q.screen = 2; }, 'A'},
        {"VRR setting", [](auto& q, auto&, auto&) { q.vrr = pm::VrrMode::Off; }, 'A'},
        {"other vendor", [](auto& q, auto&, auto&) { q.nvidia = false; }, 'A'},
        {"rate", [](auto&, auto& d, auto&) { d.refreshHz = kHz144; }, 'S'},
        {"HDR", [](auto&, auto& d, auto&) { d.hdr = true; }, 'S'},
        {"fullscreen", [](auto&, auto& d, auto&) { d.fullscreen = true; }, 'S'},
        {"no screen: the last answer stands", [](auto& q, auto& d, auto& ms) { q.screen = 0; d = {}; ms = kAskEveryMs; }, '-'},
    };
    pm::Display seen; seen.refreshHz = kHz240;
    CHECK(WakeOf({}, q0, seen, 0) == Wake::First);
    CHECK_EQ(AgeMs({}, kAskEveryMs), int64_t(-1));
    for (const Ask& a : asks) {
        Question q = q0; pm::Display d = seen; int64_t age = 0; a.edit(q, d, age);
        const int64_t begun = 7;
        CHECK_EQ(a.label + std::string(" ") + "-FAST"[int(WakeOf({ begun, q0, seen }, q, d, begun + age))], a.label + std::string(" ") + a.want);
    }

#ifdef _WIN32
    // The reader over a driver that stays in its call until the gate opens. "waited" is read from the fake (still inside), never from a clock.
    struct Fake {
        std::mutex m; std::condition_variable cv; bool open = false, gaveUp = false; int inside = 0, calls = 0; double hz = kHz240;
        void Gate(bool o) { std::lock_guard<std::mutex> lk(m); open = o; cv.notify_all(); }
        bool Until(const std::function<bool()>& f) { std::unique_lock<std::mutex> lk(m); return cv.wait_for(lk, std::chrono::seconds(10), f); }   // 10 s: only a failing run gets there
    };
    const auto fk = std::make_shared<Fake>();
    pm::DisplayIo io;
    io.look = [fk](HWND) { std::lock_guard<std::mutex> lk(fk->m); pm::ScreenLook l; l.mon = HMONITOR(1); l.d.refreshHz = fk->hz; return l; };
    io.light = [](HMONITOR) { OutputLuminance o; o.peakNits = kPeak; return o; };
    io.driver = [fk](pm::Display& d, HWND, const MONITORINFOEXW&, pm::VrrMode, bool) {
        std::unique_lock<std::mutex> lk(fk->m); ++fk->calls; ++fk->inside; fk->cv.notify_all();
        fk->gaveUp |= !fk->cv.wait_for(lk, std::chrono::seconds(10), [&] { return fk->open; });
        --fk->inside; fk->cv.notify_all(); d.vrr = true;
    };
    std::vector<std::thread> threads;
    pm::DisplayReader rd([&](std::function<void()> f) { threads.emplace_back(std::move(f)); }, io);
    const pm::DisplayReader::Want w;
    const auto inside = [&] { std::lock_guard<std::mutex> lk(fk->m); return fk->inside > 0 && !fk->gaveUp; };
    CHECK(!rd.Latest() && !rd.Now(w)->d.vrr);                               // not started: nothing known, an open gets Windows' own facts
    rd.Start(w);
    CHECK(fk->Until([&] { return fk->inside == 1; }));
    CHECK(!rd.Latest() && inside());                                        // the tick before the first answer does not wait
    auto open = std::async(std::launch::async, [&] { return rd.Now(w); });
    CHECK(open.wait_for(std::chrono::milliseconds(50)) == std::future_status::timeout);   // the open waits for the first answer
    fk->Gate(true);
    const auto first = open.get();
    CHECK(first->d.vrr && first->d.refreshHz == kHz240 && first->light.peakNits == kPeak && first->asked.atMs > 0);
    const uint32_t ch = rd.Changes();
    fk->Gate(false);
    { std::lock_guard<std::mutex> lk(fk->m); fk->hz = kHz60; }               // the screen's rate changes; its driver answer hangs
    CHECK(fk->Until([&] { return fk->inside == 1; }));
    rd.Ask(w);
    CHECK(rd.Latest() && rd.Latest()->d.refreshHz == kHz240 && rd.Changes() == ch && inside());   // the tick goes on with the old answer
    { std::lock_guard<std::mutex> lk(fk->m); fk->hz = kHz144; }              // and changes again while that answer is on its way
    fk->Gate(true);
    const auto now = rd.Now(w);
    CHECK(now->d.refreshHz == kHz144 && rd.Changes() != ch);                // a change during an answer is newer than the answer
    fk->Gate(false);
    { std::lock_guard<std::mutex> lk(fk->m); fk->hz = kHz120; }
    auto stopped = std::async(std::launch::async, [&] { return rd.Now(w); });
    CHECK(fk->Until([&] { return fk->inside == 1; }));
    while (stopped.wait_for(std::chrono::milliseconds(1)) != std::future_status::ready) rd.Cancel();   // a stop ends an open's wait
    CHECK(inside() && !stopped.get()->d.vrr);
    rd.Stop();                                                              // closing while the driver hangs
    CHECK(inside() && !rd.Latest());
    rd.Start(w);                                                            // the next file: its own state and thread
    CHECK(fk->Until([&] { return fk->inside == 2; }) && !rd.Latest());
    rd.Stop();
    CHECK(inside());
    fk->Gate(true);
    for (auto& t : threads) t.join();                                       // and once the driver answers, both threads end
    CHECK(threads.size() == 2 && !rd.Latest() && !fk->gaveUp);
    // the host player from the exe name (MPC-BE support; window class and reopen per host; moved from auto_test, R-c05g1)
    using pm::Host;
    const struct { const wchar_t* exe; Host host; } hosts[] = { { L"C:\\Program Files\\MPC-HC\\mpc-hc64.exe", Host::MpcHc }, { L"E:\\x\\MPC-BE x64\\MPC-BE64.EXE", Host::MpcBe },
        { L"PotPlayerMini64.exe", Host::PotPlayer }, { L"logic_test.exe", Host::Other } };
    for (const auto& h : hosts) CHECK(pm::HostFromExe(h.exe) == h.host);
    CHECK(wcscmp(pm::HostWindowClass(Host::MpcBe), L"MPC-BE") == 0 && wcscmp(pm::HostWindowClass(Host::MpcHc), L"MediaPlayerClassicW") == 0 && pm::HostWindowClass(Host::Other) == nullptr);
    CHECK(pm::HostCanReopen(Host::MpcBe) && !pm::HostCanReopen(Host::PotPlayer));
#endif
}
