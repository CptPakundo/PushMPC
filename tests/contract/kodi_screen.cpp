// logic_test module "kodi_screen": does the screen Kodi draws on show HDR (routes/kodi/src/screen_hdr.h over platform/display/drm_screens.h): Kodi's own rule, asked from
// outside. A yes switches SDR to HDR on by itself, and a wrong one is a washed-out film: whatever could not be read is "cannot tell"
#include "logic_test.h"
#include <functional>
#include "../../routes/kodi/src/screen_hdr.h"
#include "hdr_edids.inc"

using namespace pmk; using pm::display::Tri; using pm::hdr::EdidCaps; using pm::hdr::ParseEdid; using pmvs::DrmConnector;

LOGIC_MODULE(kodi_screen)
{
    // what Kodi draws through, by the two names it asks for
    const struct { const char *x11, *wayland; KodiDraws by; } draws[] = { { nullptr, nullptr, KodiDraws::Gbm }, { ":0", nullptr, KodiDraws::X11 }, { nullptr, "wayland-0", KodiDraws::Desktop }, { ":0", "wayland-0", KodiDraws::Desktop } };
    for (const auto& d : draws) CHECK(KodiDrawsBy(d.x11, d.wayland, true) == d.by && KodiDrawsBy(d.x11, d.wayland, false) == KodiDraws::Elsewhere);

    // the kernel's facts, on real EDIDs
    const EdidCaps monitor = ParseEdid(kMonitorHdr10Mode, sizeof(kMonitorHdr10Mode)), tv = ParseEdid(kTvGameModeOn, sizeof(kTvGameModeOn)), sdr = ParseEdid(kMonitorBaseOnly, sizeof(kMonitorBaseOnly));
    EdidCaps noPq = monitor, noType1 = monitor, torn = monitor; noPq.eotfPq = false; noType1.staticType1 = false; torn.badChecksums = 1;
    CHECK(monitor.staticType1 && tv.staticType1 && !sdr.staticType1);
    const auto judged = [](Tri atomic, bool takes, const EdidCaps& e) { DrmConnector c; c.at = { 0, 77 }; c.facts.attachment = "0-11-1"; c.facts.driver = "nvidia-drm 610.1"; JudgeHdr(c, atomic, takes, e); return c; };
    const struct { Tri atomic; bool takes; const EdidCaps* edid; Tri is; } facts[] = {
        { Tri::Yes, true, &monitor, Tri::Yes }, { Tri::Yes, true, &tv, Tri::Yes }, { Tri::No, true, &tv, Tri::No }, { Tri::Yes, false, &tv, Tri::No }, { Tri::Unknown, true, &tv, Tri::Unknown },
        { Tri::Yes, true, &sdr, Tri::No }, { Tri::Yes, true, &noPq, Tri::No }, { Tri::Yes, true, &noType1, Tri::No }, { Tri::Yes, true, &torn, Tri::Unknown } };
    for (const auto& f : facts) { const DrmConnector c = judged(f.atomic, f.takes, *f.edid); CHECK_MSG(c.facts.hdrCapable == f.is && c.why.empty() == (f.is == Tri::Yes), "fact %d: %d, '%s'", int(&f - facts), int(c.facts.hdrCapable), c.why.c_str()); }
    CHECK(judged(Tri::Yes, true, EdidCaps{}).facts.hdrCapable == Tri::Unknown);

    // the answer: 1 only without a desktop, with one screen, everything read and Kodi's own setting not off
    const std::vector<DrmConnector> none, one{ judged(Tri::Yes, true, tv) }, two{ one[0], one[0] }, cannot{ judged(Tri::Yes, true, sdr) }, unread{ judged(Tri::Yes, true, EdidCaps{}) };
    const std::optional<std::string> absent = "", on = "true", off = "false", lost;
    const struct { KodiDraws by; const std::vector<DrmConnector>* live; const std::optional<std::string>* set; int says; } rows[] = {
        { KodiDraws::Gbm, &one, &absent, 1 }, { KodiDraws::Gbm, &one, &on, 1 }, { KodiDraws::Gbm, &one, &off, 0 }, { KodiDraws::Gbm, &one, &lost, -1 }, { KodiDraws::Gbm, &two, &on, -1 }, { KodiDraws::Gbm, &none, &on, -1 },
        { KodiDraws::Gbm, &cannot, &on, 0 }, { KodiDraws::Gbm, &unread, &on, -1 }, { KodiDraws::X11, &one, &on, 0 }, { KodiDraws::Desktop, &one, &on, -1 }, { KodiDraws::Elsewhere, &one, &on, -1 } };
    for (const auto& r : rows) { const ScreenHdr s = JudgeScreen(r.by, *r.live, *r.set); CHECK_MSG(s.says == r.says && s.why.empty() == (r.by == KodiDraws::Elsewhere), "row %d: says %d, '%s'", int(&r - rows), s.says, s.why.c_str()); }
    const ScreenHdr yes = JudgeScreen(KodiDraws::Gbm, one, on), other = JudgeScreen(KodiDraws::Gbm, { judged(Tri::Yes, true, monitor) }, on);
    CHECK(yes.at.card == 0 && yes.at.connector == 77 && yes.driver == "nvidia-drm 610.1" && yes.peak == tv.maxNits && yes.id != other.id && yes.id.ends_with(" at 0-11-1") && !JudgeScreen(KodiDraws::X11, one, on).at);

    // on Windows: its own word, or none
    const ScreenHdr unsaid = WindowsScreen(false, true, 900, 300), lit = WindowsScreen(true, true, 900, 300), dark = WindowsScreen(true, false, 0, 0);
    CHECK(unsaid.says == -1 && !unsaid.peak && !unsaid.why.empty() && lit.says == 1 && lit.peak == 900 && lit.full == 300 && !lit.at && lit.steady && !unsaid.steady && dark.says == 0 && !dark.why.empty());

    // the user's word: the add-on's own setting where it has one, whose Auto takes PushMPC's Off alone; else PushMPC's
    const struct { bool own; int addOn, app, is; } words[] = { { true, -1, -1, -1 }, { true, -1, 0, 0 }, { true, -1, 1, -1 }, { true, 1, 0, 1 }, { true, 0, 1, 0 }, { false, -1, -1, -1 }, { false, -1, 0, 0 }, { false, -1, 1, 1 } };
    for (const auto& w : words) CHECK_MSG(SdrToHdrWord(w.own, w.addOn, w.app) == w.is, "own %d, the add-on's %d, PushMPC's %d: %d", int(w.own), w.addOn, w.app, SdrToHdrWord(w.own, w.addOn, w.app));

    // while it plays: a second without HDR, in which pictures went out, is a no; it was on before: it left. What the kernel does not answer is none
    const auto look = [](const std::vector<std::pair<double, int>>& at) { HdrWatch w; for (const auto& [t, v] : at) if (w.Due(t)) if (const auto is = w.Look(t, v); is != HdrWatch::Is::Fine) return std::pair(is, t); return std::pair(HdrWatch::Is::Fine, 0.0); };
    const auto steady = [](double from, double to, int v, std::vector<std::pair<double, int>> a = {}) { for (double t = from; t < to; t += 1 / 48.0) a.push_back({ t, v }); return a; };
    const auto never = look(steady(100, 110, 0)), left = look(steady(102, 110, 0, steady(100, 102, 1)));
    CHECK_MSG(never.first == HdrWatch::Is::Never && never.second >= 101 && never.second < 101.4, "never on: judged %d at %.2f", int(never.first), never.second);
    CHECK_MSG(left.first == HdrWatch::Is::WentOff && left.second >= 102.7 && left.second < 103.4, "it left: judged %d at %.2f", int(left.first), left.second);
    CHECK(look(steady(100, 160, 1)).first == HdrWatch::Is::Fine && look(steady(100, 160, -1)).first == HdrWatch::Is::Fine && look(steady(100.9, 160, 1, steady(100, 100.9, 0))).first == HdrWatch::Is::Fine);
    CHECK(look({ { 100, 0 }, { 400, 0 }, { 400.3, 1 } }).first == HdrWatch::Is::Fine);   // a pause between two looks is no time without HDR
}
