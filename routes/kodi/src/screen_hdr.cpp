// screen_hdr.cpp: SDR to HDR on our own engines: may this film be handed out as HDR10, has Kodi really switched the screen to it, and the way back to ordinary pictures
#include "../../../base/clock.h"
#include "../../../base/env.h"
#include "../../../platform/store/cost_file.h"
#include "adapter.h"
#if defined(_WIN32)
#include "../../../platform/display/vrr_active.h"    // ProcessPlayerWindow
#include "windows_screen.h"
#endif

namespace pmkodi {

namespace {
// "HDR did not come on here", kept in the one store of what this PC measured (cost_store.h refuse) for this screen at this connector: until the graphics driver or Kodi changes,
// or the user says On and it works
struct No { pm::measure::CostKey key; std::string driver, version; };
No NoOf(const pmk::ScreenHdr& s)
{
    kodi_version_t v{}; kodi::KodiVersion(v);
    No n; n.key.card = s.id; n.key.engine = "kodi"; n.key.method = "hdr.screen";
    n.driver = s.driver; n.version = std::to_string(v.major) + "." + std::to_string(v.minor) + " " + v.revision;
    return n;
}
#if !defined(_WIN32)
pmk::ScreenHdr AskScreen()
{
    const pmk::KodiDraws by = pmk::KodiDrawsBy(pm_env("DISPLAY"), pm_env("WAYLAND_DISPLAY"));
    if (by != pmk::KodiDraws::Gbm) return pmk::JudgeScreen(by, {}, std::nullopt);
    return pmk::JudgeScreen(by, pmvs::DrmConnectors(), pmk::KodiSetting(kodi::vfs::TranslateSpecialProtocol("special://profile/guisettings.xml"), pmk::kKodiHdrSetting));
}
#endif
bool On(const InputSys* in) { return in->plan.cfg.sdrToHdr == 1; }
int SdrToHdrAsked(const InputSys* in, const Settings& set) { return pmk::SdrToHdrWord(in->screen.own, set[ks::kKodi_sdrToHdr], pmk::StoredSdrToHdr()); }
} // namespace

#if defined(_WIN32)
InScreen::InScreen() { const auto it = std::make_shared<pmk::WindowsScreenReader>(); ask = [it] { return it->Plan(pmvs::ProcessPlayerWindow()); }; on = [it](const pmvs::DrmAt&) { return it->On(); }; rest = [it] { it->Rest(); }; }
#else
InScreen::InScreen() : ask(AskScreen), on(pmvs::DrmHdrOn) {}
#endif
void ScreenAsk(InputSys* in)
{
    InScreen& s = in->screen; pmk::EngineCfg& c = in->plan.cfg;
    c.sdrToHdr = SdrToHdrAsked(in, Config(in));
    if (!c.sdrToHdr) s.lack = {};   // nobody misses it any more
    s.is = s.ask();
    if (!TakesHdr10<VIDEOCODEC_PICTURE>()) { s.is = {}; s.is.says = 0; }   // Kodi 21 shows every picture of an add-on as ordinary video, and doesn't offer the setting: no word of it
    else if (!ShowsTenBit()) { s.is.says = 0; s.is.why = "Kodi's renderer takes no 10 bit pictures here"; }
    c.screenPeak = s.is.peak; c.screenFull = s.is.full;
    if (s.is.says == 1 && !On(in)) {
        const No no = NoOf(s.is); const pm::measure::StoredCosts store = pm::cost_file::Load();
        if (store.of(no.key, no.driver, no.version).out) { s.is.says = 0; s.is.why = store.whyOut(no.key) + "; it is tried again with another screen, connector, graphics driver or Kodi, or when you set SDR to HDR to On"; }
    }
    c.screenHdr = s.is.says;
    if (Config(in)[ks::kKodi_kodiUpscale] == Value(ks::kKodi_kodiUpscale, "X2")) c.sdrToHdr = 0;   // the test path scales the engine's pictures itself
    if (ToldOrdinary(in)) {
        if (c.sdrToHdr) Log(ADDON_LOG_INFO, "SDR to HDR: not in this film any more");
        c.sdrToHdr = 0;
    }
    if (!s.is.why.empty() && !IsHdrTransfer(Transfer(in))) Log(ADDON_LOG_INFO, "SDR to HDR: %s; the screen: %s", c.sdrToHdr == 0 ? "off" : c.sdrToHdr == 1 ? "on" : "Auto",
        ((s.is.says == 1 ? "HDR, " : s.is.says == 0 ? "no HDR, " : "not known, ") + s.is.why).c_str());
}

void ScreenTell(InputSys* in)
{
    InScreen& s = in->screen; const pmk::EngineCfg& c = in->plan.cfg; const pmk::IEngine* const e = in->plan.engine.get();
    const pmk::Hdr10 hdr = e ? e->Hdr() : pmk::Hdr10{}; const bool asked = c.sdrToHdr == 1 && !c.hdr;
    s.curve = hdr.curve;
    if (!s.left) s.lack = e ? e->HdrLack() : pm::live::Lack{};   // what ended it in mid-film is still so
    if (!hdr && asked && s.lack.why.empty()) { s.lack.why = "other"; Log(ADDON_LOG_WARNING, "SDR to HDR is on, but %s", e ? "the engine that runs makes none here" : "no engine runs"); }
    s.lack.row = ks::kTable[ks::kRow_sdrToHdr].key; in->plan.live.Lacks(s.lack);
    if (hdr && !s.plays) ShowHdr10(in, pm::HandedOut(in->plan.cfg.matrix, in->plan.cfg.fullRange ? pm::YuvColour::kFull : pm::YuvColour::kLimited, true), hdr.peak, hdr.average);
}

bool ToldHdr10(const InputSys* in) { return in->shown && in->shown->trc == AVCOL_TRC_SMPTE2084 && !in->screen.left; }
bool ToldOrdinary(const InputSys* in) { return in->screen.plays && !ToldHdr10(in); }
void HdrLeave(InputSys* in, const std::string& why, pm::live::Lack lack)
{
    if (in->screen.left.exchange(true)) return;
    Log(ADDON_LOG_WARNING, "SDR to HDR ends for this film: %s. Kodi hears of it behind what it has read ahead", why.c_str());
    lack.row = ks::kTable[ks::kRow_sdrToHdr].key;
    if (lack.why.empty() || in->screen.lack.why.empty()) in->screen.lack = std::move(lack);   // else the plan's own reason says more
    in->plan.live.Lacks(in->screen.lack);
    if (in->screen.rest) in->screen.rest();
    in->screen.tell = true;
}
bool HdrToTell(InputSys* in) { return in->screen.tell.exchange(false); }

bool HdrToldNew(const InputSys* in) { return in->screen.decoders > 0 && in->screen.left; }
void HdrPlays(CodecSys* sys)
{
    ++sys->in->screen.decoders; sys->in->screen.plays = true;
    sys->hdr = {}; sys->hdr.has = true; sys->hdr.told = ToldHdr10(sys->in) && !PcOn(sys);
}
void HdrOver(CodecSys* sys) { if (std::exchange(sys->hdr.has, false)) --sys->in->screen.decoders; }
void HdrRecoloured(CodecSys* sys) { if (sys->hdr.told && !ToldHdr10(sys->in)) { sys->hdr.told = false; sys->hdr.turned = true; } }
bool HdrTurned(const CodecSys* sys) { return sys->hdr.turned; }
bool HdrEnds(CodecSys* sys)
{
    if (!sys->hdr.told) return false;
    if (!sys->in->screen.left && SdrToHdrAsked(sys->in, Settings::Read()) == 0) HdrLeave(sys->in, "you switched it off");
    return sys->in->screen.left;
}
bool Hands10(const CodecSys* sys) { return sys->hdr.told; }

void HdrLook(CodecSys* sys)
{
    InputSys* const in = sys->in; const double now = pm::MonoS();
    if (!sys->hdr.told || in->screen.left) return;
    if (!Eng(sys) || Eng(sys)->Stands() || !Eng(sys)->Hdr()) return in->plan.cfg.sdrToHdr ? HdrLeave(in, "the engine that runs now makes none", { "", "failed" }) : HdrLeave(in, "it is switched off");   // until Kodi has heard, the film's own pictures with the curve
    const pmk::ScreenHdr& screen = in->screen.is;
    if ((!screen.at && !screen.steady) || !sys->hdr.watch.Due(now)) return;
    const bool seen = sys->hdr.watch.Seen();
    const auto is = sys->hdr.watch.Look(now, in->screen.on(screen.at));
    if (!seen && sys->hdr.watch.Seen() && !screen.steady) {
        Log(ADDON_LOG_INFO, "SDR to HDR: the kernel says that Kodi has switched HDR on; whether the screen shows it, nobody here can see");
        if (On(in)) { const No no = NoOf(screen); if (!pm::cost_file::Load().whyOut(no.key).empty()) pm::cost_file::Update([&](pm::measure::StoredCosts& s) { s.allow(no.key); }); }
    }
    if (is == pmk::HdrWatch::Is::WentOff || (is == pmk::HdrWatch::Is::Never && screen.steady)) return HdrLeave(in, "HDR was switched off while the film plays", { "", "other" });
    if (is != pmk::HdrWatch::Is::Never) return;
    const No no = NoOf(screen);
    pm::cost_file::Update([&](pm::measure::StoredCosts& s) { s.refuse(no.key, no.driver, no.version, "HDR did not come on with this screen"); });
    HdrLeave(in, "HDR did not come on with this screen; from now on it stays off until the screen, its connector, the graphics driver or Kodi changes, or you set SDR to HDR to On", { "", "other" });
}

} // namespace pmkodi
