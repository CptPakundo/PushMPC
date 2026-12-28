// screen_hdr.cpp: SDR to HDR on our own engines: may this film be handed out as HDR10, has Kodi really switched the screen to it, and the way back to ordinary pictures
#include "../../../base/clock.h"
#include "../../../base/env.h"
#include "../../../platform/store/cost_file.h"
#include "adapter.h"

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
pmk::ScreenHdr AskScreen()
{
    const pmk::KodiDraws by = pmk::KodiDrawsBy(pm_env("DISPLAY"), pm_env("WAYLAND_DISPLAY"));
    if (by != pmk::KodiDraws::Gbm) return pmk::JudgeScreen(by, {}, std::nullopt);
    return pmk::JudgeScreen(by, pmvs::DrmConnectors(), pmk::KodiSetting(kodi::vfs::TranslateSpecialProtocol("special://profile/guisettings.xml"), pmk::kKodiHdrSetting));
}
bool On(const InputSys* in) { return in->plan.cfg.sdrToHdr == 1; }
// the user's word: the add-on's own setting. Auto there takes PushMPC's Off but not its On, which was said for another player: On switches HDR on where nobody can tell what the screen
// shows, and tries again where it did not come on, so it has to be said here
int SdrToHdrAsked(const Settings& set)
{
    const int own = set[ks::kKodi_sdrToHdr];
    return own == pm::wire::kUnset && pmk::StoredSdrToHdr() == 0 ? 0 : own;
}
} // namespace

InScreen::InScreen() : ask(AskScreen) {}
void ScreenAsk(InputSys* in)
{
    InScreen& s = in->screen; pmk::EngineCfg& c = in->plan.cfg;
    c.sdrToHdr = SdrToHdrAsked(Config(in));
    s.is = s.ask();
    if (!TakesHdr10<VIDEOCODEC_PICTURE>()) { s.is = {}; s.is.says = 0; }   // Kodi 21 shows every picture of an add-on as ordinary video, and doesn't offer the setting: no word of it
    else if (!ShowsTenBit()) { s.is.says = 0; s.is.why = "Kodi's renderer takes no 10 bit pictures here"; }
    c.screenPeak = s.is.peak;
    if (s.is.says == 1 && !On(in)) {
        const No no = NoOf(s.is); const pm::measure::StoredCosts store = pm::cost_file::Load();
        if (store.of(no.key, no.driver, no.version).out) { s.is.says = 0; s.is.why = store.whyOut(no.key) + "; it is tried again with another screen, connector, graphics driver or Kodi, or when you set SDR to HDR to On"; }
    }
    c.screenHdr = s.is.says;
    if (Config(in)[ks::kKodi_kodiUpscale] == Value(ks::kKodi_kodiUpscale, "X2")) c.sdrToHdr = 0;   // the test path scales the engine's pictures itself
    if (s.plays && !ToldHdr10(in)) {   // Kodi was told ordinary pictures for this film
        if (c.sdrToHdr) Log(ADDON_LOG_INFO, "SDR to HDR: not in this film any more");
        c.sdrToHdr = 0;
    }
    if (!s.is.why.empty() && !IsHdrTransfer(Transfer(in))) Log(ADDON_LOG_INFO, "SDR to HDR: %s; the screen: %s", c.sdrToHdr == 0 ? "off" : c.sdrToHdr == 1 ? "on" : "Auto",
        ((s.is.says == 1 ? "HDR, " : s.is.says == 0 ? "no HDR, " : "not known, ") + s.is.why).c_str());
}

void ScreenTell(InputSys* in)
{
    const pmk::Hdr10 hdr = in->plan.engine ? in->plan.engine->Hdr() : pmk::Hdr10{};
    if (hdr && !in->screen.plays) ShowHdr10(in, pm::HandedOut(in->plan.cfg.matrix, in->plan.cfg.fullRange ? pm::YuvColour::kFull : pm::YuvColour::kLimited, true), hdr.peak, hdr.average);
}

bool ToldHdr10(const InputSys* in) { return in->shown && in->shown->trc == AVCOL_TRC_SMPTE2084 && !in->screen.left; }
void HdrLeave(InputSys* in, const char* why)
{
    if (in->screen.left.exchange(true)) return;
    Log(ADDON_LOG_WARNING, "SDR to HDR ends for this film: %s. Kodi hears of it behind what it has read ahead", why);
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
    if (!sys->in->screen.left && SdrToHdrAsked(Settings::Read()) == 0) HdrLeave(sys->in, "you switched it off");
    return sys->in->screen.left;
}
bool Hands10(const CodecSys* sys) { return sys->hdr.told; }

void HdrLook(CodecSys* sys)
{
    InputSys* const in = sys->in; const double now = pm::MonoS();
    if (!sys->hdr.told || in->screen.left) return;
    if (!Eng(sys) || Eng(sys)->Stands() || !Eng(sys)->Hdr()) return HdrLeave(in, "the engine that runs now makes none");   // until Kodi has heard, the film's own pictures with the curve
    if (!in->screen.is.at || !sys->hdr.watch.Due(now)) return;
    const bool seen = sys->hdr.watch.Seen();
    const auto is = sys->hdr.watch.Look(now, in->screen.on(in->screen.is.at));
    if (!seen && sys->hdr.watch.Seen()) {
        Log(ADDON_LOG_INFO, "SDR to HDR: the kernel says that Kodi has switched HDR on; whether the screen shows it, nobody here can see");
        if (On(in)) { const No no = NoOf(in->screen.is); if (!pm::cost_file::Load().whyOut(no.key).empty()) pm::cost_file::Update([&](pm::measure::StoredCosts& s) { s.allow(no.key); }); }
    }
    if (is == pmk::HdrWatch::Is::WentOff) HdrLeave(in, "HDR was switched off while the film plays");
    if (is != pmk::HdrWatch::Is::Never) return;
    const No no = NoOf(in->screen.is);
    pm::cost_file::Update([&](pm::measure::StoredCosts& s) { s.refuse(no.key, no.driver, no.version, "HDR did not come on with this screen"); });
    HdrLeave(in, "HDR did not come on with this screen; from now on it stays off until the screen, its connector, the graphics driver or Kodi changes, or you set SDR to HDR to On");
}

} // namespace pmkodi
